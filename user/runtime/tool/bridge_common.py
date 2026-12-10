import json
from pathlib import Path
import re
import shutil
import subprocess

from build_project import APP_ROOT, build_env

TOOL_DIR = Path(__file__).resolve().parent
RUNTIME_DIR = TOOL_DIR.parent
BRIDGE_DIR = RUNTIME_DIR / "bridge"
GEN_SRC_DIR = BRIDGE_DIR / "gen_src"
ABI_PATH = BRIDGE_DIR / "bridge_abi.json"
STATE_PATH = BRIDGE_DIR / "bridge_state.json"

SER_TBL_PTR_SYM = "g_serTablePtr"
APP_TBL_PTR_SYM = "g_appTablePtr"
SER_MAGIC = 0x53415049  # "SAPI"
APP_MAGIC = 0x41415049  # "AAPI"
ABI_VERSION = 1

RE_NINJA_BUILD = re.compile(
    r"^build\s+([^\s:]+\.obj):\s+\S+\s+(.+?)(?:\s+\|\||\s+\||$)"
)
RE_TARGET_FROM_OBJ = re.compile(r"^(?:(.+?)/)?CMakeFiles/([^/]+)\.dir/")
RE_NM_LINE = re.compile(r"^(.+?):\s*[0-9a-fA-F]+\s+([A-Za-z])\s+(\S+)$")


def to_cmake_path(path: Path) -> str:
    return path.resolve().as_posix()


def clean_bridge_for_factory() -> None:
    BRIDGE_DIR.mkdir(parents=True, exist_ok=True)
    for name in (
        "bridge_flags.cmake",
        "bridge_abi.json",
        "bridge_state.json",
        "bridge_ser.s",
        "bridge_app.s",
        "bridge_ser.h",
        "bridge_app.h",
        "bridge_ser_table.s",
        "bridge_app_table.s",
        "bridge_ser_asm.s",
        "bridge_app_asm.s",
        "bridge_app_builtins.h",
        "bridge_app_vars.h",
        "bridge_ser_vars.h",
    ):
        p = BRIDGE_DIR / name
        if p.is_file():
            p.unlink()
    if GEN_SRC_DIR.exists():
        shutil.rmtree(GEN_SRC_DIR)


def load_state() -> dict:
    if STATE_PATH.is_file():
        return json.loads(STATE_PATH.read_text(encoding="utf-8"))
    return {
        "ser_stubs": [],
        "app_stubs": [],
        "swapped_sources": [],
        "ser_sources": [],
        "app_sources": [],
        "ser_defines": [],
        "app_defines": [],
        "link_flags": [],
        "ser_include_headers": [],
        "app_include_headers": [],
        "app_builtins": [],
        "app_var_entries": [],
        "ser_var_entries": [],
    }


def save_state(state: dict) -> Path:
    BRIDGE_DIR.mkdir(parents=True, exist_ok=True)
    STATE_PATH.write_text(json.dumps(state, indent=2), encoding="utf-8")
    return STATE_PATH


def load_abi() -> dict:
    if ABI_PATH.is_file():
        return json.loads(ABI_PATH.read_text(encoding="utf-8"))
    return {
        "abi_version": ABI_VERSION,
        "ser_table": [],
        "app_table": [],
    }


def save_abi(abi: dict) -> Path:
    BRIDGE_DIR.mkdir(parents=True, exist_ok=True)
    ABI_PATH.write_text(json.dumps(abi, indent=2), encoding="utf-8")
    return ABI_PATH


def alloc_slot(abi: dict, table_key: str, symbol: str) -> int:
    table: list[str] = abi[table_key]
    if symbol in table:
        return table.index(symbol)
    table.append(symbol)
    return len(table) - 1


def unescape_ninja(raw: str) -> str:
    return raw.replace("$:", ":").replace("$ ", " ").strip()


def parse_build_ninja(build_dir: Path) -> dict[Path, dict[str, str]]:
    ninja_path = build_dir / "build.ninja"
    mapping: dict[Path, dict[str, str]] = {}
    if not ninja_path.is_file():
        print(f"[ERROR] Khong tim thay {ninja_path}")
        return mapping

    for line in ninja_path.read_text(encoding="utf-8", errors="replace").splitlines():
        m = RE_NINJA_BUILD.match(line)
        if not m:
            continue
        obj_rel = unescape_ninja(m.group(1)).replace("\\", "/")
        src_raw = unescape_ninja(m.group(2))

        src_path = Path(src_raw)
        if not src_path.is_absolute():
            src_path = (build_dir / src_path).resolve()
        else:
            src_path = src_path.resolve()

        obj_abs = (build_dir / obj_rel).resolve()

        m_tgt = RE_TARGET_FROM_OBJ.match(obj_rel)
        if not m_tgt:
            continue
        target_name = m_tgt.group(2)

        try:
            rel_src = src_path.relative_to(APP_ROOT.resolve()).as_posix()
        except ValueError:
            rel_src = src_path.name

        mapping[obj_abs] = {
            "source": to_cmake_path(src_path),
            "rel_source": rel_src,
            "target": target_name,
        }

    return mapping


def scan_obj_symbols(obj_files: list[Path]) -> dict[Path, tuple[set[str], set[str]]]:
    result: dict[Path, tuple[set[str], set[str]]] = {
        p.resolve(): (set(), set()) for p in obj_files
    }
    if not obj_files:
        return result

    env = build_env()
    nm_exe = shutil.which("arm-none-eabi-nm", path=env.get("PATH", ""))
    if not nm_exe:
        print("[ERROR] Khong tim thay arm-none-eabi-nm")
        return result

    cmd = [nm_exe, "--defined-only", "-A"] + [str(p.resolve()) for p in obj_files]
    res = subprocess.run(
        cmd,
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    if res.returncode != 0:
        print(f"[WARN] arm-none-eabi-nm code={res.returncode}: {res.stderr.strip()}")
        return result

    for line in res.stdout.splitlines():
        m = RE_NM_LINE.match(line.strip())
        if not m:
            continue
        obj_path = Path(m.group(1)).resolve()
        sym_type, sym_name = m.group(2), m.group(3)
        if obj_path not in result:
            continue
        if sym_type == "W":
            result[obj_path][0].add(sym_name)
        elif sym_type == "T":
            result[obj_path][1].add(sym_name)

    return result


def emit_bridge_asm(
    path: Path,
    section_name: str,
    symbol_name: str,
    magic: int,
    abi_version: int,
    entries: list[str],
    stubs: list[dict],
    tbl_ptr_sym: str,
) -> None:
    lines = [
        ".syntax unified",
        ".cpu cortex-m4",
        ".thumb",
        "",
        f'.section {section_name}, "a"',
        f".global {symbol_name}",
        ".balign 4",
        f"{symbol_name}:",
        f"    .word 0x{magic:08X}",
        f"    .word {abi_version}",
        f"    .word {len(entries)}",
    ]
    for idx, sym in enumerate(entries):
        lines.append(f"    .word {sym}  /* [{idx}] */")

    lines.extend(
        [
            "",
            ".macro BRIDGE_TAIL_JUMP sym, tbl_ptr_sym, slot_idx, is_weak",
            '.section .text.\\sym, "ax", %progbits',
            ".if \\is_weak",
            "    .weak \\sym",
            ".else",
            "    .global \\sym",
            ".endif",
            "    .thumb_func",
            "    .type \\sym, %function",
            "\\sym:",
            "    ldr     r12, =\\tbl_ptr_sym",
            "    ldr     r12, [r12]",
            "    add.w   r12, r12, #(((\\slot_idx + 3) * 4) & ~0xFFF)",
            "    ldr     pc, [r12, #(((\\slot_idx + 3) * 4) & 0xFFF)]",
            "    .size \\sym, .-\\sym",
            ".endm",
            "",
        ]
    )
    for s in stubs:
        is_weak = 1 if s["is_weak"] else 0
        lines.append(
            f"BRIDGE_TAIL_JUMP {s['name']}, {tbl_ptr_sym}, {s['slot']}, {is_weak}"
        )
    lines.append("")
    path.write_text("\n".join(lines), encoding="utf-8")


def emit_bridge_header(
    path: Path,
    guard_name: str,
    tbl_ptr_sym: str,
    defines: list[str],
    builtin_decls: list[str],
    var_entries: list[dict],
) -> bool:
    if not defines and not builtin_decls and not var_entries:
        if path.is_file():
            path.unlink()
        return False

    lines = [
        f"#ifndef {guard_name}",
        f"#define {guard_name}",
        "",
    ]

    if defines:
        for d in sorted(defines):
            if "=" in d:
                k, v = d.split("=", 1)
                lines.append(f"#define {k} {v}")
            else:
                lines.append(f"#define {d}")
        lines.append("")

    if var_entries or builtin_decls:
        lines.append("#ifndef __ASSEMBLER__")
        lines.append("")

    if var_entries:
        inc_headers: list[str] = []
        for item in var_entries:
            for h in item["headers"]:
                if h not in inc_headers:
                    inc_headers.append(h)
        lines.append("#include <stdint.h>")
        for h in inc_headers:
            lines.append(f'#include "{h}"')
        lines.extend(["", f"extern const uintptr_t *const {tbl_ptr_sym};", ""])
        for item in var_entries:
            name = item["name"]
            base_type = item["base_type"]
            slot_word = item["slot"] + 3
            addr_expr = f"{tbl_ptr_sym}[{slot_word}U]"
            if item["is_array"]:
                lines.append(f"#define {name} (({base_type} *)({addr_expr}))")
            else:
                lines.append(f"#define {name} (*(({base_type} *)({addr_expr})))")
        lines.append("")

    if builtin_decls:
        lines.extend(["#include <stddef.h>", "#include <string.h>", ""])
        lines.extend(builtin_decls)
        lines.append("")

    if var_entries or builtin_decls:
        lines.append("#endif /* !__ASSEMBLER__ */")
        lines.append("")

    lines.extend([f"#endif /* {guard_name} */", ""])
    path.write_text("\n".join(lines), encoding="utf-8")
    return True


def emit_bridge_cmake(
    path: Path,
    swapped_sources: list[dict[str, str]],
    ser_sources: list[dict[str, str]],
    app_sources: list[dict[str, str]],
    ser_defines: list[str],
    app_defines: list[str],
    link_flags: list[str],
    ser_include_headers: list[str],
    app_include_headers: list[str],
) -> None:
    lines = [
        "# Auto-generated by bridge_common.py - DO NOT EDIT",
        "",
        "add_library(bridge_ser_lib OBJECT",
        "    runtime/bridge/bridge_ser.s",
        ")",
        "add_library(bridge_app_lib OBJECT",
        "    runtime/bridge/bridge_app.s",
        ")",
        "target_link_libraries(${CMAKE_PROJECT_NAME}",
        "    bridge_ser_lib",
        "    bridge_app_lib",
        ")",
        "",
    ]

    if swapped_sources:
        lines.append("# Thay the file nguon goc bang ban sao trong build/<preset>/gen_src/")
        for item in swapped_sources:
            lines.append(
                f'set_source_files_properties("{item["orig_source"]}" '
                f'TARGET_DIRECTORY {item["target"]} '
                f"PROPERTIES HEADER_FILE_ONLY TRUE)"
            )
            lines.append(
                f'target_sources({item["target"]} PRIVATE "{item["gen_source"]}")'
            )
        lines.append("")

    if ser_defines and ser_sources:
        defs_str = ";".join(ser_defines)
        lines.append("# Dinh tuyen macro -D phia Service (theo tung file nguon)")
        lines.append(f'set(_BRIDGE_SER_DEFS "{defs_str}")')
        for item in ser_sources:
            lines.append(
                f'set_source_files_properties("{item["active_source"]}" '
                f'TARGET_DIRECTORY {item["target"]} '
                f'PROPERTIES COMPILE_DEFINITIONS "${{_BRIDGE_SER_DEFS}}")'
            )
        lines.append("")

    if app_defines and app_sources:
        asm_app_sources = [
            item for item in app_sources if not item["active_source"].lower().endswith(".c")
        ]
        if asm_app_sources:
            defs_str = ";".join(app_defines)
            lines.append("# Dinh tuyen macro -D phia App (chi cho file ASM .s/.S)")
            lines.append(f'set(_BRIDGE_APP_DEFS "{defs_str}")')
            for item in asm_app_sources:
                lines.append(
                    f'set_source_files_properties("{item["active_source"]}" '
                    f'TARGET_DIRECTORY {item["target"]} '
                    f'PROPERTIES COMPILE_DEFINITIONS "${{_BRIDGE_APP_DEFS}}")'
                )
            lines.append("")

    if link_flags:
        lines.append("# Phase 2B: -Wl,--wrap cho ham thu vien .a")
        lines.append("target_link_options(${CMAKE_PROJECT_NAME} PRIVATE")
        for flag in link_flags:
            lines.append(f"    {flag}")
        lines.append(")")
        lines.append("")

    if ser_include_headers and ser_sources:
        opts = ";".join(f"-include;{h}" for h in ser_include_headers)
        lines.append("# Ep nap header cau noi phia Service")
        lines.append(f'set(_BRIDGE_SER_INC_OPTS "{opts}")')
        for item in ser_sources:
            src = item["active_source"]
            if not src.lower().endswith(".c"):
                continue
            lines.append(
                f'set_source_files_properties("{src}" '
                f'TARGET_DIRECTORY {item["target"]} '
                f'PROPERTIES COMPILE_OPTIONS "${{_BRIDGE_SER_INC_OPTS}}")'
            )
        lines.append("")

    if app_include_headers and app_sources:
        opts = ";".join(f"-include;{h}" for h in app_include_headers)
        lines.append("# Ep nap header cau noi phia App (ca .c va .s)")
        lines.append(f'set(_BRIDGE_APP_INC_OPTS "{opts}")')
        for item in app_sources:
            src = item["active_source"]
            lines.append(
                f'set_source_files_properties("{src}" '
                f'TARGET_DIRECTORY {item["target"]} '
                f'PROPERTIES COMPILE_OPTIONS "${{_BRIDGE_APP_INC_OPTS}}")'
            )
        lines.append("")

    path.write_text("\n".join(lines), encoding="utf-8")


def emit_all_bridge_files(
    abi: dict,
    ser_stubs: list[dict],
    app_stubs: list[dict],
    swapped_sources: list[dict[str, str]],
    ser_sources: list[dict[str, str]],
    app_sources: list[dict[str, str]],
    ser_defines: list[str],
    app_defines: list[str],
    link_flags: list[str] | None = None,
    ser_include_headers: list[str] | None = None,
    app_include_headers: list[str] | None = None,
    app_builtins: list[str] | None = None,
    app_var_entries: list[dict] | None = None,
    ser_var_entries: list[dict] | None = None,
) -> None:
    prev_state = load_state()
    link_flags = link_flags if link_flags is not None else list(prev_state.get("link_flags", []))
    app_builtins = app_builtins if app_builtins is not None else list(prev_state.get("app_builtins", []))
    app_var_entries = app_var_entries if app_var_entries is not None else list(prev_state.get("app_var_entries", []))
    ser_var_entries = ser_var_entries if ser_var_entries is not None else list(prev_state.get("ser_var_entries", []))

    BRIDGE_DIR.mkdir(parents=True, exist_ok=True)
    ser_hdr_path = BRIDGE_DIR / "bridge_ser.h"
    app_hdr_path = BRIDGE_DIR / "bridge_app.h"

    has_ser_hdr = emit_bridge_header(
        ser_hdr_path,
        "BRIDGE_SER_H",
        APP_TBL_PTR_SYM,
        [],
        [],
        ser_var_entries,
    )
    has_app_hdr = emit_bridge_header(
        app_hdr_path,
        "BRIDGE_APP_H",
        SER_TBL_PTR_SYM,
        app_defines,
        app_builtins,
        app_var_entries,
    )

    ser_inc = [to_cmake_path(ser_hdr_path)] if has_ser_hdr else []
    app_inc = [to_cmake_path(app_hdr_path)] if has_app_hdr else []

    save_abi(abi)
    save_state(
        {
            "ser_stubs": ser_stubs,
            "app_stubs": app_stubs,
            "swapped_sources": swapped_sources,
            "ser_sources": ser_sources,
            "app_sources": app_sources,
            "ser_defines": ser_defines,
            "app_defines": app_defines,
            "link_flags": link_flags,
            "ser_include_headers": ser_inc,
            "app_include_headers": app_inc,
            "app_builtins": app_builtins,
            "app_var_entries": app_var_entries,
            "ser_var_entries": ser_var_entries,
        }
    )
    emit_bridge_asm(
        BRIDGE_DIR / "bridge_ser.s",
        ".ser_api_table",
        "g_serApiTable",
        SER_MAGIC,
        abi["abi_version"],
        abi["ser_table"],
        ser_stubs,
        APP_TBL_PTR_SYM,
    )
    emit_bridge_asm(
        BRIDGE_DIR / "bridge_app.s",
        ".app_api_table",
        "g_appApiTable",
        APP_MAGIC,
        abi["abi_version"],
        abi["app_table"],
        app_stubs,
        SER_TBL_PTR_SYM,
    )
    emit_bridge_cmake(
        BRIDGE_DIR / "bridge_flags.cmake",
        swapped_sources,
        ser_sources,
        app_sources,
        ser_defines,
        [],
        link_flags,
        ser_inc,
        app_inc,
    )
