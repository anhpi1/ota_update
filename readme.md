# Hướng Dẫn Cấu Hình & Vận Hành OTA Dual-Slot (STM32F411)

Tài liệu này hướng dẫn cấu hình đầy đủ để triển khai bản **Full OTA qua UART** với kiến trúc Dual-Slot (`app1` tại Slot 1 `0x08020000` làm Slave, `app2` tại Slot 2 `0x08040000` làm Master) và thư viện tĩnh đóng băng `Service` (Sector 7 `0x08060000`).

---

## Phần 1: Cấu Hình STM32CubeMX Cơ Bản (Bắt Buộc Để OTA Chạy)

> [!WARNING]
> **Tuyệt đối KHÔNG bật `#define USER_VECT_TAB_ADDRESS`** trong mã nguồn, vì `SystemInit()` sẽ ghi đè thanh ghi `SCB->VTOR` về địa chỉ mặc định của Flash và làm hỏng định tuyến bảng ngắt của Bootloader.

### 1.1. Pinout & Configuration
- **System Core:**
  - **RCC** > Mode > HSE: `Crystal/Ceramic Resonator`
  - **SYS** > Mode > Debug: `Serial Wire`
  - **SYS** > Timebase Source: `TIM1` (tách riêng khỏi `SysTick` dùng cho FreeRTOS)
- **Computing:**
  - **CRC** > `Activate` (bắt buộc cho kiểm tra CRC-32 phần cứng của `serota` và `serbackup`)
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
  - Bật `Do not generate the main()` (nếu muốn giữ `main()` quản lý riêng trong `appstart.c`), hoặc giữ `main.c` mặc định để `tool.py setup` tự chèn lời gọi `appstart_Init(...)`.

---

## Phần 2: Cấu Hình UART (Kênh Cập Nhật OTA & Debug CLI)

Bản Full OTA hiện tại dùng 2 cổng UART độc lập: `USART1` cho Debug/CLI và `USART2` cho kênh truyền dữ liệu OTA.

### 2.1. Cấu hình trong STM32CubeMX
- **Connectivity:**
  - **USART1 (Debug / CLI):**
    - Mode: `Asynchronous` (115200 bps, 8N1)
    - DMA Settings > thêm `USART1_RX` và `USART1_TX`
  - **USART2 (Kênh truyền OTA):**
    - Mode: `Asynchronous` (115200 bps, 8N1)
    - DMA Settings > thêm `USART2_RX` và `USART2_TX`
- **Project Manager > Advanced Settings:**
  - **Register CallBack** > UART: `ENABLE` (bắt buộc để `drvuart` đăng ký callback DMA không xung đột HAL).

### 2.2. Đấu nối phần cứng giữa 2 board (`app1` & `app2`)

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

### 2.3. Vận hành cập nhật OTA
- Mở Serial Terminal trên cổng `USART1` của **Board 2 (`app2`)** (có thể dùng [serial_server.py](serial_server.py) hoặc terminal bất kỳ ở `115200 bps`).
- Gõ lệnh kích hoạt cập nhật:
  ```text
  ota_start
  ```
- Luồng giao thức `serota` (Stop-and-Wait, CRC-32, SHA-256, `Resume` khi mất điện qua Sector 3) sẽ tự động xóa/kiểm tra Slot đích trên Board 1, truyền gói dữ liệu, xác thực SHA-256, ghi `BootMetaTable` Ping-Pong và gửi lệnh `REBOOT`.

---

## Phần 3: Hướng Dẫn Sử Dụng `tool.py`

Bộ script tự động hóa nằm tại `Core/user/runtime/tool/tool.py`, giúp cấu hình CMake/Linker Script và tự động sinh bảng cầu nối ABI 2 chiều (`Service <-> App`) gồm 5 tệp trong `Core/user/runtime/bridge/` (`bridge_ser.s`, `bridge_app.s`, `bridge_ser.h`, `bridge_app.h`, `bridge_flags.cmake`).

### 3.1. Chuẩn bị thư mục
1. Tạo dự án từ STM32CubeMX theo Phần 1 và Phần 2, build thử chạy ổn định với Linker Script gốc của CubeMX.
2. Copy thư mục `user` vào `<Thư mục dự án>/Core` (đích: `<Thư mục dự án>/Core/user`).

### 3.2. Chạy `tool.py` theo 2 chế độ
Mở terminal tại thư mục gốc dự án (`app1` hoặc `app2`):

1. **Chế độ `setup` — Cấu hình dự án ban đầu (chạy 1 lần hoặc sau khi Generate Code lại từ CubeMX):**
   ```bash
   python Core/user/runtime/tool/tool.py setup
   ```
   Tự động thực hiện:
   - Chèn cờ `-Os` (`-Os -g3` cho Debug) và `add_subdirectory(Core/user)` kèm liên kết `service_lib`, `app_lib` vào `CMakeLists.txt`.
   - Đổi Linker Script trong `cmake/gcc-arm-none-eabi.cmake` sang `${CMAKE_SOURCE_DIR}/Core/user/custom.ld`.
   - Chèn `#include "app/start/appstart.h"`, `#include "app/start/command.h"` và lời gọi `appstart_Init(&huart1, &huart2, &hcrc, command_list)` vào `Core/Src/main.c`.
   - Quét thành phần `Service` và sinh cấu trúc `Core/user/custom.ld`.

2. **Chế độ `factory` — Đóng băng ABI & sinh cầu nối xuất xưởng:**
   ```bash
   python Core/user/runtime/tool/tool.py factory
   ```
   Tự động chạy chuỗi build phân tích symbol qua 4 pha (`Phase 1 Weak` -> `Phase 2A Call` -> `Phase 2B Wrap/Builtin` -> `Phase 3 Global Vars`), sinh đầy đủ `bridge_abi.json` và 5 tệp cầu nối trong `Core/user/runtime/bridge/`, sau đó build kiểm chứng lần cuối.

3. **Build thường ngày sau khi đã chạy `factory`:**
   ```bash
   cmake --build build/Debug
   ```
