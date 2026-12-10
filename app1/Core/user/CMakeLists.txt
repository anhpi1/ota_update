# thêm các dòng sau vào <Thư mục dự án>/CMakeLists.txt 

# add_subdirectory(Core/user)
# target_link_libraries(${CMAKE_PROJECT_NAME}
#     service_lib
#     app_lib
# )

# và dòng sau ở sau dòng enable_language(C ASM)
# ghi dòng này 
# set(CMAKE_C_FLAGS_DEBUG "-Os -g3" CACHE STRING "" FORCE)
# add_compile_options(-Os)


# ==========================================
# 1. THƯ VIỆN SERVICE & DRIVER (Nằm ở FLASH_SERVICE)
# ==========================================
add_library(service_lib OBJECT)

target_sources(service_lib PRIVATE
    # Khối service
    service/logging/serlog.c
    service/cli/sercli.c
    service/backup/serbackup.c
    service/ota/serota.c

    # Khối driver
    driver/uart/drvuart.c
    driver/flash/drvflash.c
    driver/crc/drvcrc.c

    # Khối bootloader
    bootloader.s
    bootloader/bootloader.c
    bootloader/sha/sha256.c

    # Vector table riêng của Service (Sector 7)
    service_vector.s

    # Khối test (nếu có)
    tester/testLog.c

)

target_include_directories(service_lib PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(service_lib PUBLIC
    stm32cubemx
)

# ==========================================
# 2. THƯ VIỆN APP (Nằm ở FLASH_APP1)
# ==========================================
add_library(app_lib OBJECT)

target_sources(app_lib PRIVATE
    app/start/appstart.c
    app/start/command.c
)

target_include_directories(app_lib PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(app_lib PUBLIC
    stm32cubemx
    service_lib
)

# Cấm GCC tự chèn hàm memset/memcpy vào Bootloader (Sector 0)
set_source_files_properties(
    bootloader/bootloader.c
    bootloader/sha/sha256.c
    PROPERTIES COMPILE_FLAGS "-fno-builtin"
)

# Khai bao custom.ld la LINK_DEPENDS de Ninja tu link lai khi linker script thay doi
set_property(TARGET ${CMAKE_PROJECT_NAME} APPEND PROPERTY LINK_DEPENDS "${CMAKE_SOURCE_DIR}/Core/user/custom.ld")

# Nạp cấu hình cầu nối tự động (do tool.py sinh ra)
include(runtime/bridge/bridge_flags.cmake OPTIONAL)
