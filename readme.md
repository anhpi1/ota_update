# Hướng Dẫn Cấu Hình & Vận Hành OTA Dual-Slot (STM32F411)

Tài liệu này trình bày theo đúng trình tự thao tác từ đầu đến cuối để dựng bản **Full OTA qua UART** với kiến trúc Dual-Slot (`app1` tại Slot 1 `0x08020000` làm Slave, `app2` tại Slot 2 `0x08040000` làm Master) và thư viện tĩnh đóng băng `Service` (Sector 7 `0x08060000`).

---

## Phần 1: Cấu Hình STM32CubeMX Cơ Bản (Bắt Buộc Để OTA Chạy)

Tạo một dự án STM32F411CEU6 mới trên STM32CubeMX và thiết lập các mục nền tảng sau:

> [!WARNING]
> **Tuyệt đối KHÔNG bật `#define USER_VECT_TAB_ADDRESS`** trong mã nguồn, vì `SystemInit()` sẽ ghi đè thanh ghi `SCB->VTOR` về địa chỉ mặc định của Flash và làm hỏng định tuyến bảng ngắt của Bootloader.

### 1.1. Pinout & Configuration
- **System Core:**
  - **RCC** > Mode > HSE: `Crystal/Ceramic Resonator`
  - **SYS** > Mode > Debug: `Serial Wire`
  - **SYS** > Timebase Source: `TIM1` (tách riêng khỏi `SysTick` dùng cho FreeRTOS)
- **Computing:**
  - **CRC** > `Activate` (bắt buộc cho CRC-32 phần cứng của `serota` và `serbackup`)
- **Middleware and Software Packs:**
  - **FREERTOS** > Mode > Interface: `CMSIS_V2`
  - Không tạo task trên giao diện CubeMX (các luồng hệ thống được khởi tạo tập trung trong `Core/user/app/start/appstart.c`).

### 1.2. Clock Configuration
- **PLL Source Mux:** `HSE`
- **HCLK:** `100 MHz`

### 1.3. Project Manager
- **Toolchain / IDE:** `CMake`
- **Code Generator:**
  - Bật `Generate peripheral initialization as a pair of '.c/.h' files per peripheral`
- **Project:**
  - Giữ `main.c` mặc định để `tool.py setup` tự chèn lời gọi `appstart_Init(...)` (hoặc bật `Do not generate the main()` nếu tự quản lý `main()` riêng).

---

## Phần 2: Cấu Hình UART & Chuẩn Bị Thư Mục Dự Án

Bản Full OTA hiện tại dùng 2 cổng UART độc lập: `USART1` cho Debug/CLI và `USART2` cho kênh truyền dữ liệu OTA.

### 2.1. Cấu hình UART trong STM32CubeMX
- **Connectivity:**
  - **USART1 (Debug / CLI):**
    - Mode: `Asynchronous` (115200 bps, 8N1)
    - DMA Settings > thêm `USART1_RX` và `USART1_TX`
  - **USART2 (Kênh truyền OTA):**
    - Mode: `Asynchronous` (115200 bps, 8N1)
    - DMA Settings > thêm `USART2_RX` và `USART2_TX`
- **Project Manager > Advanced Settings:**
  - **Register CallBack** > UART: `ENABLE` (bắt buộc để `drvuart` đăng ký callback DMA không xung đột HAL).

### 2.2. Generate Code & Copy thư mục `user`
1. Nhấn **Generate Code** từ STM32CubeMX và build thử với Linker Script gốc để chắc chắn dự án nền biên dịch sạch.
2. Copy thư mục `user/` từ gốc repo vào `<Thư mục dự án>/Core` (đường dẫn đích: `<Thư mục dự án>/Core/user`).

---

## Phần 3: Sử Dụng `tool.py` & Vận Hành OTA

Bộ script tự động hóa nằm tại `Core/user/runtime/tool/tool.py`, giúp cấu hình CMake/Linker Script và tự động sinh bảng cầu nối ABI 2 chiều (`Service <-> App`) gồm 5 tệp trong `Core/user/runtime/bridge/` (`bridge_ser.s`, `bridge_app.s`, `bridge_ser.h`, `bridge_app.h`, `bridge_flags.cmake`).

### 3.1. Chạy `tool.py` để cấu hình và đóng băng ABI
Mở terminal tại thư mục gốc dự án (`app1` hoặc `app2`):

1. **Bước 1 — Cấu hình dự án ban đầu (`setup`):**
   ```bash
   python Core/user/runtime/tool/tool.py setup
   ```
   Tự động cấu hình `-Os` và `add_subdirectory(Core/user)` trong `CMakeLists.txt`, đổi Linker Script sang `Core/user/custom.ld`, chèn `appstart_Init(&huart1, &huart2, &hcrc, command_list)` vào `Core/Src/main.c`, và sinh cấu trúc `custom.ld`. *(Nếu chạy lại CubeMX Generate Code thì chạy lại lệnh này để khôi phục).*

2. **Bước 2 — Đóng băng ABI & sinh cầu nối xuất xưởng (`factory`):**
   ```bash
   python Core/user/runtime/tool/tool.py factory
   ```
   Tự động quét symbol qua 4 pha (`Weak` -> `Call` -> `Wrap/Builtin` -> `Global Vars`), sinh `bridge_abi.json` + 5 tệp trong `Core/user/runtime/bridge/` và build kiểm chứng lần cuối.

3. **Bước 3 — Đổi sang Slot trống & build bản cập nhật App (`update`):**
   ```bash
   python Core/user/runtime/tool/tool.py update
   ```
   Tự động đảo `REGION_ALIAS("FLASH_APP", ...)` giữa `FLASH_APP1` và `FLASH_APP2` trong `Core/user/custom.ld` rồi build lại mà không thay đổi `bridge_abi.json` hay `Service`.

4. **Bước 4 — Build thường ngày (giữ nguyên Slot hiện tại):**
   ```bash
   cmake --build build/Debug
   ```

### 3.2. Đấu nối phần cứng & Chạy cập nhật OTA giữa 2 board

| Thuộc tính | `app1` (Slave / Node Nhận) | `app2` (Master / Node Mồi) |
| :--- | :--- | :--- |
| **Phân vùng Flash** | Slot 1 — Sector 5 (`0x08020000`) | Slot 2 — Sector 6 (`0x08040000`) |
| **Cấu hình `custom.ld`** | `REGION_ALIAS("FLASH_APP", FLASH_APP1);` | `REGION_ALIAS("FLASH_APP", FLASH_APP2);` |
| **Vai trò** | Nhận khung `serota` qua `USART2`, ghi Flash, hỗ trợ `Resume` & `ABORT` | Phát firmware từ Flash sang Slave qua `USART2` |

- **Kênh OTA (`USART2`):** Nối chéo 2 board:
  - `PA2 (USART2_TX - Board 2)` ↔ `PA3 (USART2_RX - Board 1)`
  - `PA3 (USART2_RX - Board 2)` ↔ `PA2 (USART2_TX - Board 1)`
  - Nối chung `GND`.
- **Kênh Debug / CLI (`USART1`):** Nối `PA9 (TX)`, `PA10 (RX)`, `GND` của từng board tới USB-to-UART trên PC (`115200 bps`).
- **Kích hoạt OTA:** Mở Serial Terminal trên cổng `USART1` của **Board 2 (`app2`)** (có thể dùng [serial_server.py](serial_server.py)) và gõ:
  ```text
  ota_start
  ```
- Giao thức `serota` (Stop-and-Wait, CRC-32, SHA-256, `Resume` khi mất điện qua Sector 3) sẽ tự động xóa/kiểm tra Slot đích trên Board 1, truyền gói dữ liệu, xác thực SHA-256, ghi `BootMetaTable` Ping-Pong và gửi lệnh `REBOOT`.
