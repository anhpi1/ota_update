from pathlib import Path
import re
import shutil

from bridge_common import RUNTIME_DIR, parse_build_ninja
from build_project import get_build_dir

USER_DIR = RUNTIME_DIR.parent
TEMPLATE_LD = USER_DIR / "custom.ld.example"
OUTPUT_LD = USER_DIR / "custom.ld"

TARGET_ARCHIVES = {"libgcc.a", "libg_nano.a", "libc_nano.a", "libm.a"}
APP_STARTUP_SYMS = {"__libc_init_array"}

RE_ARCHIVE_LINE = re.compile(r"([^\\/\s]+\.a)\(([^()\s]+\.o)\)\s*$")
RE_CALLER_SYM = re.compile(r"\(([^()\s]+)\)\s*$")


def copy_linker_template() -> None:
    if not TEMPLATE_LD.is_file():
        raise FileNotFoundError(f"Khong tim thay file mau: {TEMPLATE_LD}")
    shutil.copyfile(TEMPLATE_LD, OUTPUT_LD)
    print(f"[LINKER] Da sao chep {TEMPLATE_LD.name} -> {OUTPUT_LD.name}")


def scan_hal_and_rtos(build_dir: Path) -> tuple[list[str], bool]:
    ninja_map = parse_build_ninja(build_dir)
    hal_objs: set[str] = set()
    has_freertos = False

    for obj_path, info in ninja_map.items():
        target = info["target"]
        rel_src = info["rel_source"]
        if target == "STM32_Drivers" and rel_src.startswith("Drivers/"):
            hal_objs.add(obj_path.name)
        if target == "FreeRTOS" or "FreeRTOS" in rel_src:
            has_freertos = True

    return sorted(hal_objs), has_freertos


def scan_archive_members(map_path: Path) -> tuple[list[str], list[str], list[str]]:
    lines = map_path.read_text(encoding="utf-8", errors="ignore").splitlines()
    extern_syms: list[str] = []
    libgcc_members: list[str] = []
    libc_members: list[str] = []
    seen_syms: set[str] = set()
    seen_gcc: set[str] = set()
    seen_libc: set[str] = set()

    in_section = False
    pending_archive: tuple[str, str] | None = None

    for line in lines:
        stripped = line.strip()
        if not in_section:
            if stripped.startswith("Archive member included"):
                in_section = True
            continue

        if stripped.startswith("Discarded input sections") or stripped.startswith("Allocating common symbols"):
            break
        if not stripped:
            continue

        m_arch = RE_ARCHIVE_LINE.search(line)
        if m_arch and not line.startswith(" "):
            pending_archive = (m_arch.group(1), m_arch.group(2))
            continue

        if pending_archive is not None:
            m_sym = RE_CALLER_SYM.search(line)
            arch_name, member_name = pending_archive
            pending_archive = None
            if not m_sym:
                continue
            sym = m_sym.group(1)
            if arch_name not in TARGET_ARCHIVES or sym in APP_STARTUP_SYMS:
                continue

            if sym not in seen_syms:
                seen_syms.add(sym)
                extern_syms.append(sym)
            if arch_name == "libgcc.a":
                if member_name not in seen_gcc:
                    seen_gcc.add(member_name)
                    libgcc_members.append(member_name)
            else:
                if member_name not in seen_libc:
                    seen_libc.add(member_name)
                    libc_members.append(member_name)

    return extern_syms, libgcc_members, libc_members


def format_extern_block(syms: list[str]) -> str:
    if not syms:
        return ""
    rows: list[str] = []
    chunk_size = 6
    for i in range(0, len(syms), chunk_size):
        rows.append("    " + " ".join(syms[i : i + chunk_size]))
    return "EXTERN(\n" + "\n".join(rows) + "\n)"


def format_service_block(
    hal_objs: list[str],
    has_freertos: bool,
    libgcc_members: list[str],
    libc_members: list[str],
    kind: str,
) -> str:
    lines: list[str] = []

    if kind == "text":
        lines.append("    KEEP(*(.ser_api_table))")
        lines.append("    KEEP(*bridge_ser*(.text .text* .rodata .rodata*))")
        lines.append("")
        sec_hal = ".text .text* .rodata .rodata*"
        sec_rtos = ".text .text* .rodata .rodata*"
        sec_gcc = ".text .text*"
        sec_libc = ".text .text* .rodata .rodata*"
    elif kind == "data":
        sec_hal = ".data .data* .RamFunc .RamFunc*"
        sec_rtos = ".data .data*"
        sec_gcc = ".data .data*"
        sec_libc = ".data .data*"
    else:
        sec_hal = ".bss .bss* COMMON"
        sec_rtos = ".bss .bss* COMMON"
        sec_gcc = ".bss .bss* COMMON"
        sec_libc = ".bss .bss* COMMON"

    if hal_objs:
        lines.append(f"    /* HAL Drivers ({len(hal_objs)} files) */")
        for obj in hal_objs:
            lines.append(f"    KEEP(*{obj}({sec_hal}))")
        lines.append("")

    if has_freertos:
        lines.append("    /* FreeRTOS Kernel */")
        lines.append(f"    KEEP(*FreeRTOS*({sec_rtos}))")
        lines.append("")

    if libgcc_members or libc_members:
        lines.append(
            f"    /* Runtime Libraries (libgcc={len(libgcc_members)}, libc={len(libc_members)}) */"
        )
        for m in libgcc_members:
            lines.append(f"    KEEP(*libgcc.a:{m}({sec_gcc}))")
        for m in libc_members:
            lines.append(f"    KEEP(*{m}({sec_libc}))")

    return "\n".join(lines).rstrip()


def populate_custom_ld(preset: str = "Debug") -> None:
    build_dir = get_build_dir(preset)
    map_files = list(build_dir.glob("*.map"))
    if not map_files:
        log_path = build_dir / "last_build.log"
        raise SystemExit(
            f"[ERROR] Khong tim thay file .map trong {build_dir}.\n"
            f"        Hay bien dich du an thanh cong truoc hoac kiem tra loi bien dich tai: {log_path}"
        )

    hal_objs, has_freertos = scan_hal_and_rtos(build_dir)
    extern_syms, libgcc_members, libc_members = scan_archive_members(map_files[0])

    content = TEMPLATE_LD.read_text(encoding="utf-8")
    replacements = {
        "/* {{SERVICE_EXTERN}} */": format_extern_block(extern_syms),
        "    /* {{SERVICE_TEXT}} */": format_service_block(
            hal_objs, has_freertos, libgcc_members, libc_members, "text"
        ),
        "    /* {{SERVICE_DATA}} */": format_service_block(
            hal_objs, has_freertos, libgcc_members, libc_members, "data"
        ),
        "    /* {{SERVICE_BSS}} */": format_service_block(
            hal_objs, has_freertos, libgcc_members, libc_members, "bss"
        ),
    }

    for marker, block in replacements.items():
        if marker not in content:
            raise ValueError(f"Thieu marker '{marker.strip()}' trong {TEMPLATE_LD}")
        content = content.replace(marker, block, 1)

    OUTPUT_LD.write_text(content, encoding="utf-8")
    print(
        f"[LINKER] Da sinh {OUTPUT_LD.name}: HAL={len(hal_objs)}, "
        f"FreeRTOS={'yes' if has_freertos else 'no'}, "
        f"libgcc={len(libgcc_members)}, libc={len(libc_members)}, EXTERN={len(extern_syms)}"
    )


def toggle_app_slot() -> str:
    if not OUTPUT_LD.is_file():
        raise SystemExit(
            f"[ERROR] Khong tim thay {OUTPUT_LD}. Hay chay 'python tool.py setup' truoc."
        )

    content = OUTPUT_LD.read_text(encoding="utf-8")
    m = re.search(r'REGION_ALIAS\("FLASH_APP",\s*(FLASH_APP[12])\);', content)
    if not m:
        raise SystemExit(
            f'[ERROR] Khong tim thay dong REGION_ALIAS("FLASH_APP", FLASH_APP1/2) trong {OUTPUT_LD}.'
        )

    old_slot = m.group(1)
    new_slot = "FLASH_APP2" if old_slot == "FLASH_APP1" else "FLASH_APP1"
    updated = content[: m.start(1)] + new_slot + content[m.end(1) :]
    OUTPUT_LD.write_text(updated, encoding="utf-8")
    print(f"[UPDATE] Da chuyen slot: {old_slot} -> {new_slot} ({OUTPUT_LD.name})")
    return new_slot
