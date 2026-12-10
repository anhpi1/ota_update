from pathlib import Path
import re

from build_project import get_build_dir, get_build_log_path
from extract_symbols import (
    APP_SECTIONS,
    DATA_SECTIONS,
    RE_CROSS_REF,
    SERVICE_SECTIONS,
    collect_objs_from_map,
)
from bridge_common import (
    alloc_slot,
    emit_all_bridge_files,
    load_abi,
    load_state,
    scan_obj_symbols,
)

RE_LD_CALLER_IN_FUNC = re.compile(r"ld(?:\.exe)?:\s+(.+?):\s+in function\b")
RE_LD_CALLER_INLINE = re.compile(r"ld(?:\.exe)?:\s+(.+?):\(\.")


def is_archive_caller(caller_token: str) -> bool:
    return ".a(" in caller_token


def is_bridge_obj(obj_path: Path) -> bool:
    parts = obj_path.as_posix()
    return "bridge_ser_lib.dir" in parts or "bridge_app_lib.dir" in parts


def parse_obj_cross_ref_calls(log_path: Path) -> tuple[set[str], set[str], set[str], set[str]]:
    """
    Trả về:
      - app_to_ser_obj_caller: hàm được gọi từ .obj tự biên dịch thuộc App sang Service
      - ser_to_app_obj_caller: hàm được gọi từ .obj tự biên dịch thuộc Service sang App
      - app_to_ser_all: tất cả hàm app_to_ser (để thống kê phần bỏ qua cho Phase 2B)
      - ser_to_app_all: tất cả hàm ser_to_app (để thống kê phần bỏ qua cho Phase 2B)
    """
    app_to_ser_obj: set[str] = set()
    ser_to_app_obj: set[str] = set()
    app_to_ser_all: set[str] = set()
    ser_to_app_all: set[str] = set()

    if not log_path.is_file():
        print(f"[ERROR] Khong tim thay log build: {log_path}")
        return app_to_ser_obj, ser_to_app_obj, app_to_ser_all, ser_to_app_all

    cur_is_archive = False
    for line in log_path.read_text(encoding="utf-8", errors="replace").splitlines():
        m_hdr = RE_LD_CALLER_IN_FUNC.search(line)
        if m_hdr:
            cur_is_archive = is_archive_caller(m_hdr.group(1))
            continue

        m_ref = RE_CROSS_REF.search(line)
        if not m_ref:
            continue

        m_inline = RE_LD_CALLER_INLINE.search(line)
        line_is_archive = (
            is_archive_caller(m_inline.group(1)) if m_inline else cur_is_archive
        )

        src_sec, sym, dst_sec = m_ref.group(1), m_ref.group(2), m_ref.group(3)
        if dst_sec in DATA_SECTIONS:
            continue

        if src_sec in APP_SECTIONS and dst_sec in SERVICE_SECTIONS:
            app_to_ser_all.add(sym)
            if not line_is_archive:
                app_to_ser_obj.add(sym)
        elif src_sec in SERVICE_SECTIONS and dst_sec in APP_SECTIONS:
            ser_to_app_all.add(sym)
            if not line_is_archive:
                ser_to_app_obj.add(sym)

    return app_to_ser_obj, ser_to_app_obj, app_to_ser_all, ser_to_app_all


def run_phase2a_call(preset: str = "Debug") -> None:
    build_dir = get_build_dir(preset)
    log_path = get_build_log_path(preset)

    runtime_objs, app_objs = collect_objs_from_map(build_dir)
    rt_non_bridge = [p for p in runtime_objs if not is_bridge_obj(p)]
    app_non_bridge = [p for p in app_objs if not is_bridge_obj(p)]

    rt_syms_by_obj = scan_obj_symbols(rt_non_bridge)
    app_syms_by_obj = scan_obj_symbols(app_non_bridge)

    defined_ser_objs: set[str] = set()
    defined_ser_strong: set[str] = set()
    for w_set, t_set in rt_syms_by_obj.values():
        defined_ser_objs |= w_set | t_set
        defined_ser_strong |= t_set

    defined_app_objs: set[str] = set()
    for w_set, t_set in app_syms_by_obj.values():
        defined_app_objs |= w_set | t_set

    app_to_ser_obj, ser_to_app_obj, app_to_ser_all, ser_to_app_all = (
        parse_obj_cross_ref_calls(log_path)
    )

    abi = load_abi()
    state = load_state()

    ser_stubs: list[dict] = list(state["ser_stubs"])
    app_stubs: list[dict] = list(state["app_stubs"])
    ser_defines: list[str] = list(state["ser_defines"])
    app_defines: list[str] = list(state["app_defines"])

    existing_app_def_keys = {d.split("=", 1)[0] for d in app_defines}
    existing_ser_def_keys = {d.split("=", 1)[0] for d in ser_defines}
    existing_app_stub_names = {s["name"] for s in app_stubs}
    existing_ser_stub_names = {s["name"] for s in ser_stubs}

    # 2A.1: App (.obj) -> Service (.obj) + xuat day du toan bo ham public (T) cua Service
    def _is_exportable_ser_func(sym: str) -> bool:
        return not sym.startswith(("__ser_", "__app_", "__wrap_", "Boot_"))

    ser_export_syms = (app_to_ser_obj & defined_ser_objs) | {
        sym for sym in defined_ser_strong if _is_exportable_ser_func(sym)
    }
    call_2a1 = sorted(
        sym for sym in ser_export_syms if sym not in existing_app_def_keys
    )
    for f in call_2a1:
        app_call_sym = f"__app_call_{f}"
        ser_slot = alloc_slot(abi, "ser_table", f)
        if app_call_sym not in existing_app_stub_names:
            app_stubs.append(
                {
                    "name": app_call_sym,
                    "slot": ser_slot,
                    "is_weak": False,
                }
            )
            existing_app_stub_names.add(app_call_sym)
        app_defines.append(f"{f}={app_call_sym}")
        existing_app_def_keys.add(f)

    # 2A.2: Service (.obj) -> App (.obj)
    call_2a2 = sorted(
        sym
        for sym in ser_to_app_obj
        if sym in defined_app_objs and sym not in existing_ser_def_keys
    )
    for f in call_2a2:
        ser_call_sym = f"__ser_call_{f}"
        app_slot = alloc_slot(abi, "app_table", f)
        if ser_call_sym not in existing_ser_stub_names:
            ser_stubs.append(
                {
                    "name": ser_call_sym,
                    "slot": app_slot,
                    "is_weak": False,
                }
            )
            existing_ser_stub_names.add(ser_call_sym)
        ser_defines.append(f"{f}={ser_call_sym}")
        existing_ser_def_keys.add(f)

    emit_all_bridge_files(
        abi=abi,
        ser_stubs=ser_stubs,
        app_stubs=app_stubs,
        swapped_sources=state["swapped_sources"],
        ser_sources=state["ser_sources"],
        app_sources=state["app_sources"],
        ser_defines=ser_defines,
        app_defines=app_defines,
        link_flags=state.get("link_flags", []),
        ser_include_headers=state.get("ser_include_headers", []),
        app_include_headers=state.get("app_include_headers", []),
    )

    defer_2b_app_to_ser = sorted(app_to_ser_all - set(call_2a1))
    defer_2b_ser_to_app = sorted(ser_to_app_all - set(call_2a2))
    print(
        f"[PHASE2A] Hoan tat call bridge (.obj): "
        f"2A.1(App->Ser)={len(call_2a1)}, 2A.2(Ser->App)={len(call_2a2)}"
    )
    print(
        f"[PHASE2A] Chuyen sang Phase 2B (.a/builtin): "
        f"App->Ser={len(defer_2b_app_to_ser)}, Ser->App={len(defer_2b_ser_to_app)}"
    )


if __name__ == "__main__":
    run_phase2a_call("Debug")
