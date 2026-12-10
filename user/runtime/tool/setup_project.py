from pathlib import Path
import re

TOOL_DIR = Path(__file__).resolve().parent
APP_ROOT = TOOL_DIR.parent.parent.parent.parent

CMAKE_ROOT = APP_ROOT / "CMakeLists.txt"
TOOLCHAIN_CMAKE = APP_ROOT / "cmake" / "gcc-arm-none-eabi.cmake"
MAIN_C = APP_ROOT / "Core" / "Src" / "main.c"

RE_ENABLE_LANG = re.compile(r"^([ \t]*enable_language\s*\([^)]*\)[ \t]*\r?\n)", re.MULTILINE)
RE_LINKER_FLAG = re.compile(
    r'(-T\s+\\?"\$\{CMAKE_SOURCE_DIR\}/)([^"\\]+\.ld)(\\?")'
)
RE_USER_INCLUDES = re.compile(r"^([ \t]*/\*\s*USER CODE BEGIN Includes\s*\*/[ \t]*\r?\n)", re.MULTILINE)
RE_FREERTOS_INIT = re.compile(r"^([ \t]*MX_FREERTOS_Init\s*\(\s*\)\s*;[^\r\n]*\r?\n)", re.MULTILINE)
RE_KERNEL_INIT = re.compile(r"^([ \t]*osKernelInitialize\s*\(\s*\)\s*;[^\r\n]*\r?\n)", re.MULTILINE)

OPT_BLOCK = (
    'set(CMAKE_C_FLAGS_DEBUG "-Os -g3" CACHE STRING "" FORCE)\n'
    "add_compile_options(-Os)\n"
)

USER_SUBDIR_BLOCK = (
    "\n# Add custom User\n"
    "add_subdirectory(Core/user)\n"
    "target_link_libraries(${CMAKE_PROJECT_NAME}\n"
    "    service_lib\n"
    "    app_lib\n"
    ")\n"
)

MAIN_INCLUDES = (
    '#include "app/start/appstart.h"\n'
    '#include "app/start/command.h"\n'
)

MAIN_APPSTART_BLOCK = (
    "  if (appstart_Init(&huart1, &huart2, &hcrc, command_list) != appstart_OK) {\n"
    "    while (1);\n"
    "  }\n"
)


def patch_root_cmake() -> bool:
    if not CMAKE_ROOT.is_file():
        print(f"[ERROR] Khong tim thay {CMAKE_ROOT}")
        return False

    content = CMAKE_ROOT.read_text(encoding="utf-8")
    changed = False

    if "add_compile_options(-Os)" not in content:
        m = RE_ENABLE_LANG.search(content)
        if not m:
            print(f"[ERROR] Khong tim thay enable_language(...) trong {CMAKE_ROOT}")
            return False
        insert_pos = m.end()
        content = content[:insert_pos] + "\n" + OPT_BLOCK + content[insert_pos:]
        changed = True
        print("[SETUP] Da them cau hinh -Os vao CMakeLists.txt")
    else:
        print("[SKIP] CMakeLists.txt da co cau hinh -Os")

    if "add_subdirectory(Core/user)" not in content:
        if not content.endswith("\n"):
            content += "\n"
        content += USER_SUBDIR_BLOCK
        changed = True
        print("[SETUP] Da them add_subdirectory(Core/user) vao CMakeLists.txt")
    else:
        print("[SKIP] CMakeLists.txt da co add_subdirectory(Core/user)")

    if changed:
        CMAKE_ROOT.write_text(content, encoding="utf-8")
    return True


def patch_toolchain_cmake() -> bool:
    if not TOOLCHAIN_CMAKE.is_file():
        print(f"[ERROR] Khong tim thay {TOOLCHAIN_CMAKE}")
        return False

    content = TOOLCHAIN_CMAKE.read_text(encoding="utf-8")
    if "Core/user/custom.ld" in content:
        print("[SKIP] gcc-arm-none-eabi.cmake da tro sang Core/user/custom.ld")
        return True

    new_content, count = RE_LINKER_FLAG.subn(r"\1Core/user/custom.ld\3", content, count=1)
    if count == 0:
        print(f"[ERROR] Khong tim thay co -T \"${{CMAKE_SOURCE_DIR}}/...ld\" trong {TOOLCHAIN_CMAKE}")
        return False

    TOOLCHAIN_CMAKE.write_text(new_content, encoding="utf-8")
    print("[SETUP] Da doi linker script sang Core/user/custom.ld")
    return True


def patch_main_c() -> bool:
    if not MAIN_C.is_file():
        print(f"[ERROR] Khong tim thay {MAIN_C}")
        return False

    content = MAIN_C.read_text(encoding="utf-8")
    changed = False

    if '#include "app/start/appstart.h"' not in content:
        m = RE_USER_INCLUDES.search(content)
        if not m:
            print(f"[ERROR] Khong tim thay USER CODE BEGIN Includes trong {MAIN_C}")
            return False
        content = content[: m.end()] + MAIN_INCLUDES + content[m.end() :]
        changed = True
        print("[SETUP] Da them include appstart/command vao main.c")
    else:
        print("[SKIP] main.c da co include appstart/command")

    if "appstart_Init(" not in content:
        m = RE_FREERTOS_INIT.search(content) or RE_KERNEL_INIT.search(content)
        if not m:
            print(f"[ERROR] Khong tim thay MX_FREERTOS_Init()/osKernelInitialize() trong {MAIN_C}")
            return False
        content = content[: m.end()] + MAIN_APPSTART_BLOCK + content[m.end() :]
        changed = True
        print("[SETUP] Da them appstart_Init() vao main.c")
    else:
        print("[SKIP] main.c da co appstart_Init()")

    if changed:
        MAIN_C.write_text(content, encoding="utf-8")
    return True


def setup_project() -> bool:
    ok_cmake = patch_root_cmake()
    ok_ld = patch_toolchain_cmake()
    ok_main = patch_main_c()
    if ok_cmake and ok_ld and ok_main:
        print("[OK] Hoan tat setup du an.")
        return True
    return False


if __name__ == "__main__":
    raise SystemExit(0 if setup_project() else 1)
