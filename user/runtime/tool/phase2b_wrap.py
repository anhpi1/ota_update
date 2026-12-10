from pathlib import Path
import re

from bridge_common import (
    BRIDGE_DIR,
    alloc_slot,
    emit_all_bridge_files,
    load_abi,
    load_state,
    to_cmake_path,
)
from build_project import get_build_log_path
from extract_symbols import (
    APP_SECTIONS,
    DATA_SECTIONS,
    RE_CROSS_REF,
    SERVICE_SECTIONS,
)

BUILTIN_HEADER_PATH = BRIDGE_DIR / "bridge_app_builtins.h"

RE_LD_CALLER_IN_FUNC = re.compile(r"ld(?:\.exe)?:\s+(.+?):\s+in function\b")
RE_LD_CALLER_INLINE = re.compile(r"ld(?:\.exe)?:\s+(.+?):\(\.")
RE_UNDEF_REF = re.compile(r"undefined reference to `([^']+)'")

BUILTIN_ASM_DECLS: dict[str, str] = {
    "memset": 'extern void *memset(void *, int, size_t) __asm__("__app_call_memset");',
    "memcpy": 'extern void *memcpy(void *__restrict, const void *__restrict, size_t) __asm__("__app_call_memcpy");',
    "memmove": 'extern void *memmove(void *, const void *, size_t) __asm__("__app_call_memmove");',
}


def is_archive_caller(caller_token: str) -> bool:
    return ".a(" in caller_token


def parse_phase2b_targets(log_path: Path) -> tuple[set[str], set[str], set[str]]:
    app_to_ser: set[str] = set()
    ser_to_app: set[str] = set()
    ser_archive_undefs: set[str] = set()

    if not log_path.is_file():
        print(f"[ERROR] Khong tim thay log build: {log_path}")
        return app_to_ser, ser_to_app, ser_archive_undefs

    cur_is_archive = False
    for line in log_path.read_text(encoding="utf-8", errors="replace").splitlines():
        m_hdr = RE_LD_CALLER_IN_FUNC.search(line)
        if m_hdr:
            cur_is_archive = is_archive_caller(m_hdr.group(1))
            continue

        m_inline = RE_LD_CALLER_INLINE.search(line)
        line_is_archive = (
            is_archive_caller(m_inline.group(1)) if m_inline else cur_is_archive
        )

        m_ref = RE_CROSS_REF.search(line)
        if m_ref:
            src_sec, sym, dst_sec = m_ref.group(1), m_ref.group(2), m_ref.group(3)
            if dst_sec in DATA_SECTIONS:
                continue
            if src_sec in APP_SECTIONS and dst_sec in SERVICE_SECTIONS:
                app_to_ser.add(sym)
            elif src_sec in SERVICE_SECTIONS and dst_sec in APP_SECTIONS:
                ser_to_app.add(sym)
            continue

        m_undef = RE_UNDEF_REF.search(line)
        if m_undef and line_is_archive:
            ser_archive_undefs.add(m_undef.group(1))

    return app_to_ser, ser_to_app, ser_archive_undefs


def emit_builtin_header(path: Path, builtin_syms: list[str]) -> None:
    lines = [
        "#ifndef BRIDGE_APP_BUILTINS_H",
        "#define BRIDGE_APP_BUILTINS_H",
        "",
        "#include <stddef.h>",
        "#include <string.h>",
        "",
    ]
    for sym in builtin_syms:
        lines.append(BUILTIN_ASM_DECLS[sym])
    lines.extend(["", "#endif /* BRIDGE_APP_BUILTINS_H */", ""])
    path.write_text("\n".join(lines), encoding="utf-8")


def run_phase2b_wrap(preset: str = "Debug") -> None:
    log_path = get_build_log_path(preset)
    app_to_ser, ser_to_app, ser_archive_undefs = parse_phase2b_targets(log_path)

    abi = load_abi()
    state = load_state()

    ser_stubs: list[dict] = list(state["ser_stubs"])
    app_stubs: list[dict] = list(state["app_stubs"])
    ser_defines: list[str] = list(state["ser_defines"])
    app_defines: list[str] = list(state["app_defines"])
    link_flags: list[str] = list(state.get("link_flags", []))
    ser_include_headers: list[str] = list(state.get("ser_include_headers", []))
    app_include_headers: list[str] = list(state.get("app_include_headers", []))

    existing_app_def_keys = {d.split("=", 1)[0] for d in app_defines}
    existing_app_stub_names = {s["name"] for s in app_stubs}
    existing_ser_stub_names = {s["name"] for s in ser_stubs}
    existing_link_flags = set(link_flags)

    # 2B.1: App (.obj) -> Service (.a / builtin)
    builtin_syms: list[str] = []
    macro_syms: list[str] = []
    for f in sorted(app_to_ser):
        app_call_sym = f"__app_call_{f}"
        ser_slot = alloc_slot(abi, "ser_table", f)
        if app_call_sym not in existing_app_stub_names:
            app_stubs.append({"name": app_call_sym, "slot": ser_slot, "is_weak": False})
            existing_app_stub_names.add(app_call_sym)

        if f in BUILTIN_ASM_DECLS:
            builtin_syms.append(f)
        elif f not in existing_app_def_keys:
            app_defines.append(f"{f}={app_call_sym}")
            existing_app_def_keys.add(f)
            macro_syms.append(f)

    # 2B.2: Service (.a) -> App (.obj)
    wrap_2b2: list[str] = []
    for f in sorted(ser_to_app):
        wrap_sym = f"__wrap_{f}"
        real_sym = f"__real_{f}"
        app_slot = alloc_slot(abi, "app_table", real_sym)
        if wrap_sym not in existing_ser_stub_names:
            ser_stubs.append({"name": wrap_sym, "slot": app_slot, "is_weak": False})
            existing_ser_stub_names.add(wrap_sym)
        flag = f"-Wl,--wrap={f}"
        if flag not in existing_link_flags:
            link_flags.append(flag)
            existing_link_flags.add(flag)
        wrap_2b2.append(f)

    # Undefined reference tu member .a toi weak App da doi ten o Phase 1 (vd: _read)
    wrap_undef_weak: list[str] = []
    for f in sorted(ser_archive_undefs):
        orig_sym = f"__app_orig_{f}"
        if orig_sym not in abi["app_table"]:
            continue
        app_slot = abi["app_table"].index(orig_sym)
        wrap_sym = f"__wrap_{f}"
        if wrap_sym not in existing_ser_stub_names:
            ser_stubs.append({"name": wrap_sym, "slot": app_slot, "is_weak": False})
            existing_ser_stub_names.add(wrap_sym)
        flag = f"-Wl,--wrap={f}"
        if flag not in existing_link_flags:
            link_flags.append(flag)
            existing_link_flags.add(flag)
        wrap_undef_weak.append(f)

    app_builtins = [BUILTIN_ASM_DECLS[sym] for sym in builtin_syms]

    emit_all_bridge_files(
        abi=abi,
        ser_stubs=ser_stubs,
        app_stubs=app_stubs,
        swapped_sources=state["swapped_sources"],
        ser_sources=state["ser_sources"],
        app_sources=state["app_sources"],
        ser_defines=ser_defines,
        app_defines=app_defines,
        link_flags=link_flags,
        ser_include_headers=ser_include_headers,
        app_include_headers=app_include_headers,
        app_builtins=app_builtins,
    )

    print(
        f"[PHASE2B] Hoan tat .a/builtin bridge: "
        f"2B.1(macro={len(macro_syms)}, builtin_asm={len(builtin_syms)}), "
        f"2B.2(wrap={len(wrap_2b2)}), "
        f"undef_weak_wrap={len(wrap_undef_weak)}"
    )


if __name__ == "__main__":
    run_phase2b_wrap("Debug")
