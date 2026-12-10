#include "serota.h"
#include <stdint.h>
#include <string.h>
#include "stm32f4xx_hal.h"
#include "cmsis_os2.h"
#include "driver/flash/drvflash.h"
#include "service/backup/serbackup.h"
#include "driver/crc/drvcrc.h"
#include "bootloader/bootloader.h"
#include "bootloader/sha/sha256.h"

/* ========================================================================== */
/* 1. HẰNG SỐ CẤU HÌNH & KIỂM TRA KÍCH THƯỚC KHUNG TIN                        */
/* ========================================================================== */

#define SEROTA_SERBACKUP_ID             0x01

/* Kích thước khung và Payload (tính theo byte, căn chẵn 4-byte) */
#define SEROTA_MSG_MAX_LENGTH           252
#define SEROTA_MAX_PAY_LOAD_LENGTH      (SEROTA_MSG_MAX_LENGTH - 16U)
#define SEROTA_MSG_MAX_DATA_LENGTH      (SEROTA_MAX_PAY_LOAD_LENGTH - 4U) /* Trừ 4 byte trường pack_index */

/* Kích thước Payload cố định của từng loại bản tin (byte) */
#define SEROTA_MSG_MAX_PREPARE_LENGTH   44
#define SEROTA_MSG_MAX_ACK_LENGTH       4
#define SEROTA_MSG_MAX_RESP_LENGTH      4

/* Giá trị cố định trong Header và trường đệm dự phòng */
#define SEROTA_MAGIC                    0x544F
#define SEROTA_VERSION                  0x01
#define SEROTA_FLAG                     0x0000
#define SEROTA_RESERVED                 0x00
#define SEROTA_RESERVED2                0x0000

#if (SEROTA_MSG_MAX_LENGTH < 60U || ((SEROTA_MSG_MAX_LENGTH % 4U) != 0U))
    #error "SEROTA_MSG_MAX_LENGTH must be >= 60 bytes to fit all message types"
#endif

/* ========================================================================== */
/* 2. CẤU TRÚC PAYLOAD TỪNG LOẠI BẢN TIN                                      */
/* ========================================================================== */

/* --- Bản tin PREPARE (Master -> Slave, 44 bytes) --- */
typedef enum {
    serota_SECTOR_5=0x05,
    serota_SECTOR_6=0x06,
    serota_SECTOR_7=0x07
} serota_SectorUpdate;

typedef struct{
    uint8_t sector_update;
    uint8_t img_type;
    uint16_t chunk_size;
    uint32_t total_size;
    uint32_t total_packets;
    uint8_t sha256[32];
}serota_MsgPrepare;

/* --- Bản tin DATA (Master -> Slave, 4 + data_len bytes) --- */
typedef struct{
    uint32_t pack_index;
    uint8_t data[SEROTA_MSG_MAX_DATA_LENGTH];
} serota_MsgData;

/* --- Bản tin END_UPDATE & REBOOT (Master -> Slave, không có Payload: 0 byte) --- */

/* --- Bản tin ACK (Slave -> Master, 4 bytes) --- */
typedef struct{
    uint32_t pack_index;
}serota_MsgAck;

/* --- Bản tin RESP (Slave -> Master, 4 bytes) --- */


typedef enum {
    serota_RESP_OK                = 0x00,
    serota_RESP_ERR_FLASH_FAIL    = 0x01,
    serota_RESP_ERR_HASH_MISMATCH = 0x02
} serota_RespCode;

typedef struct {
    uint8_t  req_type;     /* Lệnh Master gửi: PREPARE / END_UPDATE / REBOOT / ABORT */
    uint8_t  resp_code;    /* Mã kết quả từ serota_RespCode */
    uint16_t resume_index; /* Chỉ số gói bắt đầu gửi (1..total_packets) cho PREPARE, còn lại = 0 */
} serota_MsgResp;

/* ========================================================================== */
/* 3. CẤU TRÚC KHUNG TRUYỀN CHUẨN                                             */
/* ========================================================================== */

typedef enum {
    serota_TYPE_PREPARE=0x01,
    serota_TYPE_DATA=0x02,
    serota_TYPE_END_UPDATE=0x03,
    serota_TYPE_REBOOT=0x04,
    serota_TYPE_ABORT=0x05,
    serota_TYPE_ACK=0x81,
    serota_TYPE_RESP=0x82
} serota_Type;

/* Hợp nhất các loại Payload trên cùng một vùng đệm */
typedef union {
    uint32_t          word[SEROTA_MAX_PAY_LOAD_LENGTH / 4U];
    uint8_t           bytes[SEROTA_MAX_PAY_LOAD_LENGTH];
    serota_MsgPrepare prepare;
    serota_MsgData    data;
    serota_MsgAck     ack;
    serota_MsgResp    resp;
} serota_Payload;

/* Bố cục Header (12 bytes) nối liền vùng Payload */
typedef struct {
    uint16_t       magic;
    uint8_t        version;
    uint8_t        type;
    uint32_t       session_id;
    uint16_t       payload_length;
    uint16_t       flags;
    serota_Payload payload;
} serota_Msg_data;

/* Bộ đệm khung truyền/nhận căn chẵn 4-byte phục vụ tính CRC-32 và truyền byte */
typedef union {
    uint32_t        word[SEROTA_MSG_MAX_LENGTH / 4U]; /* Đặt đầu để = {0} xóa sạch toàn bộ khung */
    uint8_t         bytes[SEROTA_MSG_MAX_LENGTH];
    serota_Msg_data msg;
} serota_Msg;

/* ========================================================================== */
/* 4. MÁY TRẠNG THÁI & BIẾN NỘI BỘ MODULE                                     */
/* ========================================================================== */

typedef enum{
    serota_STATE_IDLE=0,
    serota_STATE_DATA=1,
    serota_STATE_END_UPDATE=2,
    serota_STATE_REBOOT=3
}serota_State;

/* Callback giao tiếp phần cứng truyền/nhận */
static serota_WriteFn serota_Write = NULL;
static serota_ReadFn  serota_Read  = NULL;
static serota_Msg serota_msg_tx = {0};
static serota_Msg serota_msg_rx = {0};

/* Ngữ cảnh phiên cập nhật phía Slave */
static serota_State      serota_state        = serota_STATE_IDLE;
static serota_MsgPrepare serota_info_session = {0};
static uint32_t          serota_session_id   = 0;
static uint32_t          serota_curent_pack_index   = 0;
static uint32_t          serota_last_tick        = 0;
static uint8_t           serota_n_retries        = 0;
static uint16_t          serota_resume_start_pack = 1U; /* Chỉ số gói bắt đầu của phiên (1 hoặc k khi Resume) */
static uint8_t           serota_resume_first_pack = 0U; /* Cờ báo gói DATA kế tiếp là gói k cần ghi tiếp từng word */


/* ========================================================================== */
/* 5. NGUYÊN MẪU HÀM NỘI BỘ (SLAVE)                                           */
/* ========================================================================== */

/* Nhóm đóng gói & gửi phản hồi */
static serota_Status serota_SendMsgSlave(uint8_t type, uint16_t length, uint32_t timeout);
static serota_Status serota_SendResp(serota_Type req_type, serota_RespCode resp_code, uint16_t resume_index, uint32_t timeout);
static serota_Status serota_SendAck(uint32_t pack_index, uint32_t timeout);

/* Nhóm lưu/đọc ngữ cảnh Resume & quét NOR Flash */
static serota_Status serota_InvalidateBackupCtx(uint32_t timeout);
static serota_Status serota_PrepareFlashTarget(const serota_MsgPrepare *msg, uint32_t sector_addr, uint32_t timeout);
static serota_Status serota_WriteDataPacket(const serota_MsgData *msg, uint16_t length, uint32_t timeout);

/* Nhóm nhận & xử lý bản tin theo trạng thái */
static serota_Status serota_ProcessingPrepare(const serota_MsgPrepare *msg, uint32_t timeout);
static serota_Status serota_ProcessingData(const serota_MsgData *msg, uint16_t length, uint32_t timeout);
static serota_Status serota_ProcessingEndUpdate(uint32_t timeout);
static serota_Status serota_ProcessingReboot(uint32_t timeout);
static serota_Status serota_ProcessingAbort(uint32_t timeout);

static serota_Status serota_AbortSession(void);

/* ========================================================================== */
/* 5.2. NGUYÊN MẪU HÀM NỘI BỘ (MASTER)                                        */
/* ========================================================================== */

/* Tầng khung Master */
static serota_Status serota_MasterSendMsg(uint8_t type, uint16_t length, uint32_t timeout);
static serota_Status serota_MasterRecvMsg(uint32_t timeout);

/* Tầng chờ phản hồi theo từng loại */
static serota_Status serota_MasterWaitResp(serota_Type req_type, uint32_t timeout);
static serota_Status serota_MasterWaitAck(uint32_t pack_index, uint32_t timeout);

/* 4 pha truyền ảnh (đóng gói payload + vòng retry) */
static serota_Status serota_MasterSendPrepare(uint16_t *out_resume_idx, uint32_t timeout);
static serota_Status serota_MasterSendAllData(const uint8_t *img_addr, uint16_t start_pack, uint32_t timeout);
static serota_Status serota_MasterSendCmd(serota_Type cmd_type, uint32_t timeout);

/* ========================================================================== */
/* 6. ĐỊNH NGHĨA API PUBLIC                                                   */
/* ========================================================================== */

serota_Status serota_Init(serota_WriteFn write_fn, serota_ReadFn read_fn) {
    serota_Status status = serota_OK;
    if ((write_fn == NULL) || (read_fn == NULL)) return serota_ERROR;

    serota_Write = write_fn;
    serota_Read  = read_fn;

    serota_state             = serota_STATE_IDLE;
    serota_session_id        = 0U;
    serota_curent_pack_index = 0U;
    serota_last_tick         = 0U;
    serota_n_retries         = 0U;
    memset(&serota_info_session, 0, sizeof(serota_MsgPrepare));
    memset(&serota_msg_tx, 0, sizeof(serota_Msg));
    memset(&serota_msg_rx, 0, sizeof(serota_Msg));

    if (serota_CheckHealth() != serota_OK) {
        (void)serota_DeInit();
        status = serota_ERROR;
    }
    return status;
}

serota_Status serota_DeInit(void) {
    (void)serota_AbortSession();
    serota_Write = NULL;
    serota_Read  = NULL;
    memset(&serota_msg_tx, 0, sizeof(serota_Msg));
    memset(&serota_msg_rx, 0, sizeof(serota_Msg));
    return serota_OK;
}

serota_Status serota_CheckHealth(void){
    serota_Status status = serota_OK;
    if(serota_Write == NULL || serota_Read == NULL) return serota_ERROR;
    if(drvflash_CheckHealth() != drvflash_OK) return serota_ERROR;
    if(serbackup_CheckHealth() != serbackup_OK) return serota_ERROR;
    if(drvcrc_CheckHealth() != drvcrc_OK) return serota_ERROR;
    return status;
}

serota_Status serota_MasterUpdate(uint8_t sector, uint32_t timeout) {
    serota_Status status = serota_OK;
    if (serota_CheckHealth() != serota_OK) return serota_ERROR;
    if ((sector < 5U) || (sector > 7U)) return serota_ERROR;
    if (serota_state != serota_STATE_IDLE) return serota_ERROR;

    /* 1. Đọc BootMetaTable đang active (Sector 1 / 2) */
    const BootMetaBuffer *m1 = (const BootMetaBuffer *)&_meta_slot1_start;
    const BootMetaBuffer *m2 = (const BootMetaBuffer *)&_meta_slot2_start;
    uint8_t v1 = (m1->meta.magic == BOOT_META_MAGIC);
    uint8_t v2 = (m2->meta.magic == BOOT_META_MAGIC);

    const BootMetaBuffer *active = NULL;
    if (v1 && v2) {
        active = (m1->meta.seq_num >= m2->meta.seq_num) ? m1 : m2;
    } else if (v1) {
        active = m1;
    } else if (v2) {
        active = m2;
    } else {
        return serota_ERROR;
    }

    const BootSlotMeta *slot = &active->meta.slots[sector - 5U];
    if ((slot->state != STATE_STABLE) && (slot->state != STATE_TESTING)) return serota_ERROR;
    if ((slot->type != SLOT_TYPE_APP) && (slot->type != SLOT_TYPE_SERVICE)) return serota_ERROR;
    if ((slot->image_size == 0U) || ((slot->image_size % 4U) != 0U)) return serota_ERROR;

    /* 2. Lấy địa chỉ bắt đầu của ảnh nguồn trên Flash */
    drvflash_SectorInfo flash_info = {0};
    if (drvflash_GetSectorInfo(sector, &flash_info) != drvflash_OK) return serota_ERROR;
    if (slot->image_size > flash_info.size) return serota_ERROR;
    const uint8_t *img_addr = (const uint8_t *)flash_info.address;

    /* 3. Khởi tạo ngữ cảnh phiên dùng chung */
    serota_info_session.sector_update = sector;
    serota_info_session.img_type      = slot->type;
    serota_info_session.chunk_size    = SEROTA_MSG_MAX_DATA_LENGTH;
    serota_info_session.total_size    = slot->image_size;
    serota_info_session.total_packets = (slot->image_size + SEROTA_MSG_MAX_DATA_LENGTH - 1U) / SEROTA_MSG_MAX_DATA_LENGTH;
    memcpy(serota_info_session.sha256, slot->sha256, SHA256_BLOCK_SIZE);

    uint32_t sid = HAL_GetTick();
    serota_session_id        = (sid != 0U) ? sid : 1U;
    serota_curent_pack_index = 0U;
    serota_n_retries         = 0U;
    serota_last_tick         = HAL_GetTick();

    /* 4. Chạy tuần tự 4 pha cập nhật */
    uint16_t resume_idx = 1U;
    status = serota_MasterSendPrepare(&resume_idx, timeout);
    if (status == serota_OK) {
        status = serota_MasterSendAllData(img_addr, resume_idx, timeout);
    }
    if (status == serota_OK) {
        status = serota_MasterSendCmd(serota_TYPE_END_UPDATE, timeout);
    }
    if (status == serota_OK) {
        status = serota_MasterSendCmd(serota_TYPE_REBOOT, timeout);
    }

    /* 5. Dọn ngữ cảnh phiên (không gọi drvflash_Lock vì Master chỉ đọc) */
    serota_state             = serota_STATE_IDLE;
    serota_session_id        = 0U;
    serota_curent_pack_index = 0U;
    serota_last_tick         = 0U;
    serota_n_retries         = 0U;
    memset(&serota_info_session, 0, sizeof(serota_MsgPrepare));

    return status;
}

serota_Status serota_MasterAbort(uint32_t timeout) {
    serota_Status status = serota_OK;
    if (serota_CheckHealth() != serota_OK) return serota_ERROR;

    uint32_t sid = HAL_GetTick();
    serota_session_id = (sid != 0U) ? sid : 1U;

    status = serota_MasterSendCmd(serota_TYPE_ABORT, timeout);

    serota_state             = serota_STATE_IDLE;
    serota_session_id        = 0U;
    serota_curent_pack_index = 0U;
    serota_last_tick         = 0U;
    serota_n_retries         = 0U;
    memset(&serota_info_session, 0, sizeof(serota_MsgPrepare));

    return status;
}

/* ========================================================================== */
/* 7. ĐỊNH NGHĨA HÀM NỘI BỘ (SLAVE)                                           */
/* ========================================================================== */

/* Các hàm nội bộ đang chờ viết thân hàm */
static serota_Status serota_SendMsgSlave(uint8_t type, uint16_t length, uint32_t timeout) {
    if (serota_CheckHealth() != serota_OK) return serota_ERROR;
    if ((length > SEROTA_MAX_PAY_LOAD_LENGTH) || ((length % 4U) != 0U)) return serota_ERROR;

    serota_msg_tx.msg.magic          = SEROTA_MAGIC;
    serota_msg_tx.msg.version        = SEROTA_VERSION;
    serota_msg_tx.msg.type           = type;
    serota_msg_tx.msg.session_id     = serota_session_id;
    serota_msg_tx.msg.payload_length = length;
    serota_msg_tx.msg.flags          = SEROTA_FLAG;

    uint32_t crc_words = (12U + length) / 4U;
    uint32_t crc       = 0U;
    if (drvcrc_CaculateCRC(serota_msg_tx.word, crc_words, &crc, timeout) != drvcrc_OK) return serota_ERROR;

    serota_msg_tx.word[crc_words] = crc; /* Ghi thẳng 4 byte CRC ngay sau payload */
    return serota_Write(serota_msg_tx.bytes, 16U + length, timeout);
}

static serota_Status serota_SendResp(serota_Type req_type, serota_RespCode resp_code, uint16_t resume_index, uint32_t timeout) {
    serota_msg_tx.msg.payload.resp.req_type     = (uint8_t)req_type;
    serota_msg_tx.msg.payload.resp.resp_code    = (uint8_t)resp_code;
    serota_msg_tx.msg.payload.resp.resume_index = resume_index;

    return serota_SendMsgSlave(serota_TYPE_RESP, SEROTA_MSG_MAX_RESP_LENGTH, timeout);
}
static serota_Status serota_SendAck(uint32_t pack_index, uint32_t timeout) {
    serota_msg_tx.msg.payload.ack.pack_index = pack_index;

    return serota_SendMsgSlave(serota_TYPE_ACK, SEROTA_MSG_MAX_ACK_LENGTH, timeout);
}

static serota_Status serota_InvalidateBackupCtx(uint32_t timeout) {
    serota_Status status = serota_OK;
    if (serota_CheckHealth() != serota_OK) return serota_ERROR;

    serota_MsgPrepare empty_ctx = {0};
    serbackup_Status bk_status = serbackup_SaveCheckpoint(
        SEROTA_SERBACKUP_ID,
        (const uint8_t *)&empty_ctx,
        (uint16_t)sizeof(serota_MsgPrepare),
        timeout
    );
    if (bk_status != serbackup_OK) {
        status = serota_ERROR;
    }

    return status;
}

static serota_Status serota_PrepareFlashTarget(const serota_MsgPrepare *msg, uint32_t sector_addr, uint32_t timeout) {
    serota_Status status = serota_OK;
    if (serota_CheckHealth() != serota_OK) return serota_ERROR;
    if (msg == NULL)                       return serota_ERROR;
    if (msg->total_size == 0U)             return serota_ERROR;
    if ((msg->total_size % 4U) != 0U)      return serota_ERROR;
    if (msg->chunk_size == 0U)             return serota_ERROR;

    /* Đọc ngữ cảnh cũ từ serbackup và đối chiếu từng trường để quyết định Resume */
    serota_MsgPrepare saved_ctx = {0};
    uint8_t has_old_ctx = 0U;
    uint8_t is_resume   = 0U;

    serbackup_Status bk_status = serbackup_LoadCheckpoint(
        SEROTA_SERBACKUP_ID,
        (uint8_t *)&saved_ctx,
        (uint16_t)sizeof(serota_MsgPrepare),
        timeout
    );
    if ((bk_status == serbackup_OK) && (saved_ctx.total_size != 0U)) {
        has_old_ctx = 1U;
        if ((saved_ctx.sector_update == msg->sector_update) &&
            (saved_ctx.img_type      == msg->img_type) &&
            (saved_ctx.chunk_size    == msg->chunk_size) &&
            (saved_ctx.total_size    == msg->total_size) &&
            (saved_ctx.total_packets == msg->total_packets) &&
            (memcmp(saved_ctx.sha256, msg->sha256, SHA256_BLOCK_SIZE) == 0)) {
            is_resume = 1U;
        }
    }

    if (is_resume != 0U) {
        //nếu có bản resume thì quét flash để tìm gói tiếp theo cần ghi
        uint16_t resume_idx = 1U;
        for (uint32_t offset = msg->total_size; offset >= 4U; offset -= 4U) {
            uint32_t word_offset = offset - 4U;
            uint32_t flash_word  = *(const uint32_t *)(sector_addr + word_offset);
            if (flash_word != 0xFFFFFFFFU) {
                resume_idx = (uint16_t)((word_offset / (uint32_t)msg->chunk_size) + 1U);
                break;
            }
        }

        uint32_t resume_addr = sector_addr + (uint32_t)(resume_idx - 1U) * (uint32_t)msg->chunk_size;
        if (drvflash_SetWritePtr(msg->sector_update, resume_addr) != drvflash_OK) {
            return serota_ERROR;
        }

        serota_curent_pack_index = (uint32_t)(resume_idx - 1U);
        serota_resume_start_pack = resume_idx;
        serota_resume_first_pack = 1U;
    } else {
        // nếu không có bản resume thì xóa ngữ cảnh cũ và xóa sector flash để chuẩn bị ghi từ đầu
        if (has_old_ctx != 0U) {
            (void)serota_InvalidateBackupCtx(timeout);
        }
        if (drvflash_Erase(msg->sector_update, timeout) != drvflash_OK) {
            return serota_ERROR;
        }
        bk_status = serbackup_SaveCheckpoint(
            SEROTA_SERBACKUP_ID,
            (const uint8_t *)msg,
            (uint16_t)sizeof(serota_MsgPrepare),
            timeout
        );
        if (bk_status != serbackup_OK) {
            return serota_ERROR;
        }

        serota_curent_pack_index = 0U;
        serota_resume_start_pack = 1U;
        serota_resume_first_pack = 0U;
    }

    return status;
}

static serota_Status serota_WriteDataPacket(const serota_MsgData *msg, uint16_t length, uint32_t timeout) {
    serota_Status status = serota_OK;
    if (serota_CheckHealth() != serota_OK) return serota_ERROR;
    if (msg == NULL)                       return serota_ERROR;
    if (length == 0U)                      return serota_ERROR;
    if ((length % 4U) != 0U)               return serota_ERROR;

    uint8_t sector = serota_info_session.sector_update;

    if (serota_resume_first_pack == 0U) {
        if (drvflash_Write(sector, msg->data, (uint32_t)length, timeout) != drvflash_OK) {
            return serota_ERROR;
        }
        return status;
    }

    drvflash_SectorInfo info = {0};
    if (drvflash_GetSectorInfo(sector, &info) != drvflash_OK) {
        return serota_ERROR;
    }

    uint32_t pack_addr = info.address + (msg->pack_index - 1U) * (uint32_t)serota_info_session.chunk_size;

    for (uint16_t i = 0U; i < length; i += 4U) {
        uint32_t flash_word = *(const uint32_t *)(pack_addr + i);
        uint32_t new_word   = (uint32_t)msg->data[i] |
                              ((uint32_t)msg->data[i + 1U] << 8) |
                              ((uint32_t)msg->data[i + 2U] << 16) |
                              ((uint32_t)msg->data[i + 3U] << 24);

        if (flash_word == new_word) {
            continue;
        }
        if ((flash_word & new_word) != new_word) {
            return serota_ERROR; /* Xung đột bit 0: không thể kéo bit 1 -> 0 */
        }

        if (drvflash_SetWritePtr(sector, pack_addr + i) != drvflash_OK) {
            return serota_ERROR;
        }
        if (drvflash_Write(sector, &msg->data[i], 4U, timeout) != drvflash_OK) {
            return serota_ERROR;
        }
    }

    if (drvflash_SetWritePtr(sector, pack_addr + (uint32_t)length) != drvflash_OK) {
        return serota_ERROR;
    }

    serota_resume_first_pack = 0U;
    return status;
}



serota_Status serota_ProcessingMsg(uint32_t timeout) {
    if (serota_CheckHealth() != serota_OK) return serota_ERROR;

    /* 1. Nhận khung thô từ tầng vật lý */
    uint16_t rx_len = 0U;
    if (serota_Read(serota_msg_rx.bytes, &rx_len, timeout) != serota_OK) {
        if (serota_state != serota_STATE_IDLE) {
            (void)serota_AbortSession();
        }
        return serota_ERROR;
    }

    /* 2. Kiểm tra quá hạn phiên theo tick (chặn trường hợp gói rác đến liên tục) */
    if (serota_state != serota_STATE_IDLE) {
        uint32_t elapsed = HAL_GetTick() - serota_last_tick;
        if (elapsed >= timeout) {
            (void)serota_AbortSession();
            return serota_ERROR;
        }
    }

    /* 3. Kiểm tra kích thước khung cơ bản */
    if (rx_len < 16U)                     return serota_ERROR;
    if (rx_len > SEROTA_MSG_MAX_LENGTH)   return serota_ERROR;
    if ((rx_len % 4U) != 0U)              return serota_ERROR;

    /* 4. Xác thực Header */
    serota_Msg_data *hdr = &serota_msg_rx.msg;
    if (hdr->magic != SEROTA_MAGIC)                       return serota_ERROR;
    if (hdr->version != SEROTA_VERSION)                   return serota_ERROR;
    if (hdr->flags != SEROTA_FLAG)                        return serota_ERROR;
    if (hdr->session_id == 0U)                            return serota_ERROR;
    if ((hdr->type & 0x80U) != 0U)                        return serota_ERROR; /* Slave chỉ nhận bản tin từ Master */
    if ((hdr->payload_length % 4U) != 0U)                 return serota_ERROR;
    if (rx_len != (uint16_t)(16U + hdr->payload_length))  return serota_ERROR;

    /* 5. Kiểm tra CRC-32 phần cứng */
    uint32_t crc_words = (12U + hdr->payload_length) / 4U;
    uint32_t crc_calc  = 0U;
    if (drvcrc_CaculateCRC(serota_msg_rx.word, crc_words, &crc_calc, timeout) != drvcrc_OK) {
        return serota_ERROR;
    }
    if (crc_calc != serota_msg_rx.word[crc_words]) {
        return serota_ERROR;
    }

    /* 6. Kiểm tra độ dài Payload khớp đúng loại bản tin */
    switch (hdr->type) {
        case serota_TYPE_PREPARE:
            if (hdr->payload_length != SEROTA_MSG_MAX_PREPARE_LENGTH) return serota_ERROR;
            break;

        case serota_TYPE_DATA:
            if (hdr->payload_length < 8U) return serota_ERROR;
            break;

        case serota_TYPE_END_UPDATE:
        case serota_TYPE_REBOOT:
        case serota_TYPE_ABORT:
            if (hdr->payload_length != 0U) return serota_ERROR;
            break;

        default:
            return serota_ERROR;
    }

    /* 7. Kiểm tra session_id và điều phối sang hàm xử lý tương ứng */
    if ((serota_state != serota_STATE_IDLE) && (hdr->session_id != serota_session_id)) {
        return serota_ERROR;
    }

    serota_Status status = serota_ERROR;
    switch (hdr->type) {
        case serota_TYPE_PREPARE:
            if (serota_state == serota_STATE_IDLE) {
                serota_session_id = hdr->session_id;
            }
            status = serota_ProcessingPrepare(&hdr->payload.prepare, timeout);
            if ((status != serota_OK) && (serota_state == serota_STATE_IDLE)) {
                serota_session_id = 0U;
            }
            break;

        case serota_TYPE_DATA:
            status = serota_ProcessingData(&hdr->payload.data, (uint16_t)(hdr->payload_length - 4U), timeout);
            break;

        case serota_TYPE_END_UPDATE:
            status = serota_ProcessingEndUpdate(timeout);
            break;

        case serota_TYPE_REBOOT:
            status = serota_ProcessingReboot(timeout);
            break;

        case serota_TYPE_ABORT:
            if (serota_state == serota_STATE_IDLE) {
                serota_session_id = hdr->session_id;
            }
            status = serota_ProcessingAbort(timeout);
            break;

        default:
            status = serota_ERROR;
            break;
    }

    if (status == serota_OK) {
        serota_last_tick = HAL_GetTick();
    }

    return status;
}

static serota_Status serota_ProcessingPrepare(const serota_MsgPrepare *msg, uint32_t timeout) {
    serota_Status status = serota_OK;
    if(serota_CheckHealth() != serota_OK) return serota_ERROR;
    if (serota_state == serota_STATE_DATA) {
        if (serota_curent_pack_index != (uint32_t)(serota_resume_start_pack - 1U)) return serota_ERROR;
        return serota_SendResp(serota_TYPE_PREPARE, serota_RESP_OK, serota_resume_start_pack, timeout);
    }
    if(serota_state != serota_STATE_IDLE) return serota_ERROR; // Chỉ chấp nhận bản tin PREPARE khi đang ở trạng thái PREPARE
    if(msg == NULL)                       return serota_ERROR;

    // kiểm tra tham số gói tin

    if(msg->sector_update < 5)                          return serota_ERROR;
    if(msg->sector_update > 7)                          return serota_ERROR;
    if((msg->img_type != SLOT_TYPE_APP) && (msg->img_type != SLOT_TYPE_SERVICE)) return serota_ERROR;
    if(msg->chunk_size < 4)                             return serota_ERROR;
    if(msg->chunk_size > SEROTA_MSG_MAX_DATA_LENGTH)    return serota_ERROR;
    if(msg->chunk_size % 4U != 0)                       return serota_ERROR;
    if(msg->total_size == 0)                            return serota_ERROR; 

    drvflash_Status flash_status = drvflash_OK;
    drvflash_SectorInfo info = {0};
    flash_status = drvflash_GetSectorInfo(msg->sector_update, &info);
    if(flash_status != drvflash_OK)     return serota_ERROR;
    if (msg->total_size > info.size)    return serota_ERROR; // Kích thước tổng quá lớn so với dung lượng sector
    if (msg->total_size % 4 != 0)       return serota_ERROR; // Kích thước tổng không chia hết cho 4 byte
    if (msg->total_packets != (msg->total_size + msg->chunk_size - 1) / msg->chunk_size) return serota_ERROR; // Số gói tin tính toán không khớp với trường total_packets

    // mở khóa flash đích
    flash_status = drvflash_Unlock(msg->sector_update, timeout);
    if(flash_status != drvflash_OK) {
        return serota_ERROR;
    }

    // chuẩn bị Flash đích (Resume nếu khớp serbackup, ngược lại xóa nạp mới)
    if (serota_PrepareFlashTarget(msg, info.address, timeout) != serota_OK) {
        status = serota_ERROR;
        goto end;
    }

    // lưu thông tin phiên cập nhật
    memcpy(&serota_info_session, msg, sizeof(serota_MsgPrepare));

    // gửi phản hồi OK kèm resume_index và chuyển trạng thái nhận DATA
    (void)serota_SendResp(serota_TYPE_PREPARE, serota_RESP_OK, serota_resume_start_pack, timeout);
    serota_state = serota_STATE_DATA;

    end:
    if(status != serota_OK) {
        (void)serota_SendResp(serota_TYPE_PREPARE, serota_RESP_ERR_FLASH_FAIL, 0U, timeout);
        (void)serota_AbortSession();
        drvflash_Lock(msg->sector_update);
    }
    return status;
}

static serota_Status serota_ProcessingData(const serota_MsgData *msg, uint16_t length, uint32_t timeout){
    serota_Status status = serota_OK;
    if(serota_CheckHealth() != serota_OK)       return serota_ERROR;
    if((serota_state != serota_STATE_DATA) && (serota_state != serota_STATE_END_UPDATE)) return serota_ERROR; // Chấp nhận DATA ở DATA và gói lặp cuối ở END_UPDATE
    if(msg == NULL)                             return serota_ERROR;
    if(length == 0)                             return serota_ERROR; 
    if(length > SEROTA_MSG_MAX_DATA_LENGTH)     return serota_ERROR; // Kích thước gói tin quá lớn
    if(length % 4U != 0)                        return serota_ERROR; // Kích thước gói tin không chia hết cho 4 byte
    
    // kiểm tra thông tin gói tin
    // gói lặp không ghi gửi ack
    if (msg->pack_index == 0) return serota_ERROR;
    if(msg->pack_index == serota_curent_pack_index) {
        if(serota_n_retries > 3) {
            (void)serota_AbortSession();
            return serota_ERROR; // Quá số lần thử, báo lỗi
        }
        status = serota_SendAck(serota_curent_pack_index, timeout); // Gửi ACK gói tin hiện tại để Master gửi lại
        if(status != serota_OK) return serota_ERROR;
        serota_n_retries++;
        return serota_OK;
    }

    if(msg->pack_index > serota_info_session.total_packets) return serota_ERROR; // Gói tin vượt quá số lượng gói tin dự kiến
    if(msg->pack_index == serota_info_session.total_packets) {
        uint32_t expected_length = serota_info_session.total_size - (serota_info_session.chunk_size * (serota_info_session.total_packets - 1));
        if(length != expected_length) return serota_ERROR; // Gói tin cuối cùng có kích thước không đúng với dự kiến
    } else if(length != serota_info_session.chunk_size) return serota_ERROR; // Gói tin không phải cuối cùng có kích thước không đúng với dự kiến  
    


    // ghi dữ liệu vào flash
    if(msg->pack_index != serota_curent_pack_index + 1) return serota_ERROR; // Gói tin không đúng thứ tự

    if (serota_WriteDataPacket(msg, length, timeout) != serota_OK) {
        (void)serota_InvalidateBackupCtx(timeout);
        (void)serota_SendResp(serota_TYPE_DATA, serota_RESP_ERR_FLASH_FAIL, 0U, timeout);
        (void)serota_AbortSession();
        return serota_ERROR;
    }

    serota_curent_pack_index++;
    serota_n_retries = 0;
    if (serota_curent_pack_index == serota_info_session.total_packets) {
        serota_state = serota_STATE_END_UPDATE;
    }

    (void)serota_SendAck(serota_curent_pack_index, timeout);

    return status;
}


static serota_Status serota_ProcessingEndUpdate(uint32_t timeout) {
    serota_Status status = serota_OK;
    if (serota_CheckHealth() != serota_OK) return serota_ERROR;
    if (serota_state == serota_STATE_REBOOT) {
        return serota_SendResp(serota_TYPE_END_UPDATE, serota_RESP_OK, 0U, timeout);
    }
    if (serota_state != serota_STATE_END_UPDATE) return serota_ERROR;
    if (serota_curent_pack_index != serota_info_session.total_packets) return serota_ERROR;

    drvflash_SectorInfo info = {0};
    drvflash_Status flash_status = drvflash_GetSectorInfo(serota_info_session.sector_update, &info);
    if (flash_status != drvflash_OK) return serota_ERROR;
    

    /* Khóa Flash trước khi băm toàn ảnh (dù khớp hay lệch đều phải khóa) */
    drvflash_Lock(serota_info_session.sector_update);

    /* Tính SHA-256 trực tiếp trên vùng Flash vừa nạp (cần #include "bootloader/sha/sha256.h") */
    SHA256_CTX ctx;
    uint8_t calc_hash[SHA256_BLOCK_SIZE] = {0};
    sha256_init(&ctx);
    sha256_update(&ctx, (const BYTE *)info.address, serota_info_session.total_size);
    sha256_final(&ctx, calc_hash);

    if (memcmp(calc_hash, serota_info_session.sha256, SHA256_BLOCK_SIZE) != 0) {
        (void)serota_InvalidateBackupCtx(timeout);
        (void)serota_SendResp(serota_TYPE_END_UPDATE, serota_RESP_ERR_HASH_MISMATCH, 0U, timeout);
        (void)serota_AbortSession();
        return serota_ERROR;
    }

    (void)serota_SendResp(serota_TYPE_END_UPDATE, serota_RESP_OK, 0U, timeout);
    serota_state = serota_STATE_REBOOT;
    return status;
}


static serota_Status serota_ProcessingReboot(uint32_t timeout) {
    if (serota_CheckHealth() != serota_OK) return serota_ERROR;
    if (serota_state != serota_STATE_REBOOT) return serota_ERROR;

    /* 1. Chọn bảng BootMetaTable đang active và sector dự phòng (Sector 1 / 2) */
    const BootMetaBuffer *m1 = (const BootMetaBuffer *)&_meta_slot1_start;
    const BootMetaBuffer *m2 = (const BootMetaBuffer *)&_meta_slot2_start;
    uint8_t v1 = (m1->meta.magic == BOOT_META_MAGIC);
    uint8_t v2 = (m2->meta.magic == BOOT_META_MAGIC);

    BootMetaBuffer new_buf;
    const BootMetaBuffer *active = NULL;
    uint8_t inactive_sector = 1U;

    if (v1 && v2) {
        if (m1->meta.seq_num >= m2->meta.seq_num) {
            active = m1;
            inactive_sector = 2U;
        } else {
            active = m2;
            inactive_sector = 1U;
        }
    } else if (v1) {
        active = m1;
        inactive_sector = 2U;
    } else if (v2) {
        active = m2;
        inactive_sector = 1U;
    }

    if (active != NULL) {
        memcpy(&new_buf, active, sizeof(BootMetaBuffer));
    } else {
        memset(&new_buf, 0xFF, sizeof(BootMetaBuffer));
        new_buf.meta.magic   = BOOT_META_MAGIC;
        new_buf.meta.seq_num = 0U;
    }

    /* 2. Cập nhật thông tin slot mới */
    uint8_t slot_idx = serota_info_session.sector_update - 5U;
    BootSlotMeta *slot = &new_buf.meta.slots[slot_idx];

    new_buf.meta.seq_num++;
    memcpy(slot->sha256, serota_info_session.sha256, SHA256_BLOCK_SIZE);
    slot->boot_count = 0xFFU;
    slot->state      = STATE_TESTING;
    slot->type       = serota_info_session.img_type;
    slot->reserved   = 0xFFU;
    slot->image_size = serota_info_session.total_size;

    /* 3. Vô hiệu hóa ID_OTA_CTX rồi xóa và ghi bảng mới sang sector dự phòng */
    (void)serota_InvalidateBackupCtx(timeout);

    if (drvflash_Unlock(inactive_sector, timeout) != drvflash_OK) {
        (void)serota_SendResp(serota_TYPE_REBOOT, serota_RESP_ERR_FLASH_FAIL, 0U, timeout);
        (void)serota_AbortSession();
        return serota_ERROR;
    }

    drvflash_Status fs = drvflash_Erase(inactive_sector, timeout);
    if (fs == drvflash_OK) {
        fs = drvflash_Write(inactive_sector, new_buf.bytes, sizeof(BootMetaBuffer), timeout);
    }
    drvflash_Lock(inactive_sector);

    if (fs != drvflash_OK) {
        (void)serota_SendResp(serota_TYPE_REBOOT, serota_RESP_ERR_FLASH_FAIL, 0U, timeout);
        (void)serota_AbortSession();
        return serota_ERROR;
    }

    /* 4. Phản hồi OK, chờ xả TX rồi khởi động lại MCU */
    (void)serota_SendResp(serota_TYPE_REBOOT, serota_RESP_OK, 0U, timeout);
    osDelay(100U);
    NVIC_SystemReset();
    return serota_OK;
}

static serota_Status serota_ProcessingAbort(uint32_t timeout) {
    serota_Status status = serota_OK;
    if (serota_CheckHealth() != serota_OK) return serota_ERROR;

    (void)serota_InvalidateBackupCtx(timeout);
    (void)serota_SendResp(serota_TYPE_ABORT, serota_RESP_OK, 0U, timeout);
    (void)serota_AbortSession();
    return status;
}

static serota_Status serota_AbortSession(void) {
    if ((serota_info_session.sector_update >= 5U) && (serota_info_session.sector_update <= 7U)) {
        (void)drvflash_Lock(serota_info_session.sector_update);
    }
    serota_state             = serota_STATE_IDLE;
    serota_session_id        = 0U;
    serota_curent_pack_index = 0U;
    serota_last_tick         = 0U;
    serota_n_retries         = 0U;
    serota_resume_start_pack = 1U;
    serota_resume_first_pack = 0U;
    memset(&serota_info_session, 0, sizeof(serota_MsgPrepare));
    return serota_OK;
}

/* ========================================================================== */
/* 8. ĐỊNH NGHĨA HÀM NỘI BỘ (MASTER)                                          */
/* ========================================================================== */

static serota_Status serota_MasterSendMsg(uint8_t type, uint16_t length, uint32_t timeout) {
    if (serota_CheckHealth() != serota_OK) return serota_ERROR;
    if ((length > SEROTA_MAX_PAY_LOAD_LENGTH) || ((length % 4U) != 0U)) return serota_ERROR;

    serota_msg_tx.msg.magic          = SEROTA_MAGIC;
    serota_msg_tx.msg.version        = SEROTA_VERSION;
    serota_msg_tx.msg.type           = type;
    serota_msg_tx.msg.session_id     = serota_session_id;
    serota_msg_tx.msg.payload_length = length;
    serota_msg_tx.msg.flags          = SEROTA_FLAG;

    uint32_t crc_words = (12U + length) / 4U;
    uint32_t crc       = 0U;
    if (drvcrc_CaculateCRC(serota_msg_tx.word, crc_words, &crc, timeout) != drvcrc_OK) return serota_ERROR;

    serota_msg_tx.word[crc_words] = crc;
    return serota_Write(serota_msg_tx.bytes, (uint16_t)(16U + length), timeout);
}

static serota_Status serota_MasterRecvMsg(uint32_t timeout) {
    if (serota_CheckHealth() != serota_OK) return serota_ERROR;

    uint16_t rx_len = 0U;
    if (serota_Read(serota_msg_rx.bytes, &rx_len, timeout) != serota_OK) return serota_ERROR;

    if (rx_len < 16U)                   return serota_ERROR;
    if (rx_len > SEROTA_MSG_MAX_LENGTH) return serota_ERROR;
    if ((rx_len % 4U) != 0U)            return serota_ERROR;

    serota_Msg_data *hdr = &serota_msg_rx.msg;
    if (hdr->magic != SEROTA_MAGIC)                      return serota_ERROR;
    if (hdr->version != SEROTA_VERSION)                  return serota_ERROR;
    if (hdr->flags != SEROTA_FLAG)                       return serota_ERROR;
    if (hdr->session_id != serota_session_id)            return serota_ERROR;
    if ((hdr->type & 0x80U) == 0U)                       return serota_ERROR; /* Master chỉ nhận phản hồi từ Slave */
    if (hdr->payload_length != 4U)                       return serota_ERROR; /* Cả ACK và RESP đều có payload 4 B */
    if (rx_len != (uint16_t)(16U + hdr->payload_length)) return serota_ERROR;

    uint32_t crc_words = (12U + hdr->payload_length) / 4U;
    uint32_t crc_calc  = 0U;
    if (drvcrc_CaculateCRC(serota_msg_rx.word, crc_words, &crc_calc, timeout) != drvcrc_OK) return serota_ERROR;
    if (crc_calc != serota_msg_rx.word[crc_words]) return serota_ERROR;

    if ((hdr->type != serota_TYPE_ACK) && (hdr->type != serota_TYPE_RESP)) return serota_ERROR;

    return serota_OK;
}

static serota_Status serota_MasterWaitResp(serota_Type req_type, uint32_t timeout) {
    serota_Status status = serota_ERROR;
    uint32_t start_tick = HAL_GetTick();

    while ((HAL_GetTick() - start_tick) < timeout) {
        uint32_t elapsed = HAL_GetTick() - start_tick;
        uint32_t remain  = timeout - elapsed;

        if (serota_MasterRecvMsg(remain) != serota_OK) continue;

        serota_Msg_data *hdr = &serota_msg_rx.msg;
        if (hdr->type != serota_TYPE_RESP) continue;
        if (hdr->payload.resp.req_type != (uint8_t)req_type) continue;

        status = (hdr->payload.resp.resp_code == (uint8_t)serota_RESP_OK) ? serota_OK : serota_ERROR;
        break;
    }

    return status;
}

static serota_Status serota_MasterWaitAck(uint32_t pack_index, uint32_t timeout) {
    serota_Status status = serota_ERROR;
    uint32_t start_tick = HAL_GetTick();

    while ((HAL_GetTick() - start_tick) < timeout) {
        uint32_t elapsed = HAL_GetTick() - start_tick;
        uint32_t remain  = timeout - elapsed;

        if (serota_MasterRecvMsg(remain) != serota_OK) continue;

        serota_Msg_data *hdr = &serota_msg_rx.msg;
        if ((hdr->type == serota_TYPE_ACK) && (hdr->payload.ack.pack_index == pack_index)) {
            status = serota_OK;
            break;
        }
        if ((hdr->type == serota_TYPE_RESP) &&
            (hdr->payload.resp.req_type == (uint8_t)serota_TYPE_DATA) &&
            (hdr->payload.resp.resp_code != (uint8_t)serota_RESP_OK)) {
            status = serota_ERROR;
            break;
        }
    }

    return status;
}

static serota_Status serota_MasterSendPrepare(uint16_t *out_resume_idx, uint32_t timeout) {
    serota_Status status = serota_ERROR;
    if (serota_CheckHealth() != serota_OK) return serota_ERROR;
    if (out_resume_idx == NULL)            return serota_ERROR;

    memcpy(&serota_msg_tx.msg.payload.prepare, &serota_info_session, sizeof(serota_MsgPrepare));

    for (uint8_t retry = 0U; retry <= 3U; retry++) {
        status = serota_MasterSendMsg(serota_TYPE_PREPARE, SEROTA_MSG_MAX_PREPARE_LENGTH, timeout);
        if (status != serota_OK) continue;

        status = serota_MasterWaitResp(serota_TYPE_PREPARE, timeout);
        if (status == serota_OK) {
            uint16_t r_idx = serota_msg_rx.msg.payload.resp.resume_index;
            if ((r_idx < 1U) || (r_idx > serota_info_session.total_packets)) {
                status = serota_ERROR;
                break;
            }
            *out_resume_idx = r_idx;
            break;
        }
    }

    return status;
}

static serota_Status serota_MasterSendAllData(const uint8_t *img_addr, uint16_t start_pack, uint32_t timeout) {
    serota_Status status = serota_OK;
    if (serota_CheckHealth() != serota_OK) return serota_ERROR;
    if (img_addr == NULL)                  return serota_ERROR;
    if ((start_pack < 1U) || (start_pack > serota_info_session.total_packets)) return serota_ERROR;

    uint32_t total_packets = serota_info_session.total_packets;
    uint16_t chunk_size    = serota_info_session.chunk_size;
    uint32_t total_size    = serota_info_session.total_size;

    for (uint32_t i = (uint32_t)start_pack; i <= total_packets; i++) {
        uint32_t offset   = (i - 1U) * (uint32_t)chunk_size;
        uint32_t remain   = total_size - offset;
        uint16_t data_len = (remain > chunk_size) ? chunk_size : (uint16_t)remain;

        serota_msg_tx.msg.payload.data.pack_index = i;
        memcpy(serota_msg_tx.msg.payload.data.data, img_addr + offset, data_len);

        status = serota_ERROR;
        for (uint8_t retry = 0U; retry <= 3U; retry++) {
            status = serota_MasterSendMsg(serota_TYPE_DATA, (uint16_t)(4U + data_len), timeout);
            if (status != serota_OK) continue;

            status = serota_MasterWaitAck(i, timeout);
            if (status == serota_OK) break;
        }

        if (status != serota_OK) break;
        serota_curent_pack_index = i;
    }

    return status;
}

static serota_Status serota_MasterSendCmd(serota_Type cmd_type, uint32_t timeout) {
    serota_Status status = serota_ERROR;
    if (serota_CheckHealth() != serota_OK) return serota_ERROR;
    if ((cmd_type != serota_TYPE_END_UPDATE) &&
        (cmd_type != serota_TYPE_REBOOT) &&
        (cmd_type != serota_TYPE_ABORT)) return serota_ERROR;

    for (uint8_t retry = 0U; retry <= 3U; retry++) {
        status = serota_MasterSendMsg((uint8_t)cmd_type, 0U, timeout);
        if (status != serota_OK) continue;

        status = serota_MasterWaitResp(cmd_type, timeout);
        if (status == serota_OK) break;
    }

    return status;
}