import sys

from bridge_common import STATE_PATH, clean_bridge_for_factory, load_state, scan_obj_symbols
from build_project import build_project, get_build_dir
from extract_symbols import collect_objs_from_map, extract_symbols
from gen_config_guard import generate_config_guard
from gen_linker import copy_linker_template, populate_custom_ld, toggle_app_slot
from phase1_weak import run_phase1_weak
from phase2a_call import run_phase2a_call
from phase2b_wrap import run_phase2b_wrap
from phase3_vars import run_phase3_vars
from setup_project import setup_project


def run_setup() -> None:
    print("[MODE] setup (Cau hinh du an ban dau)")
    setup_project()
    clean_bridge_for_factory()
    copy_linker_template()
    print("--- [SETUP] Build quet thanh phan Service ---")
    build_project("Debug", reconfigure=True)
    populate_custom_ld("Debug")


def verify_renamed_symbols(preset: str = "Debug") -> None:
    state = load_state()
    build_dir = get_build_dir(preset)
    runtime_objs, app_objs = collect_objs_from_map(build_dir)

    rt_syms = scan_obj_symbols(runtime_objs)
    app_syms = scan_obj_symbols(app_objs)

    strong_ser_all: set[str] = set()
    for _, t_set in rt_syms.values():
        strong_ser_all |= t_set

    strong_app_all: set[str] = set()
    for _, t_set in app_syms.values():
        strong_app_all |= t_set

    ser_orig_names = {d.split("=", 1)[0] for d in state.get("ser_defines", []) if "=" in d}
    app_orig_names = {d.split("=", 1)[0] for d in state.get("app_defines", []) if "=" in d}

    leaked_ser = sorted(strong_ser_all & ser_orig_names)
    leaked_app = sorted(strong_app_all & app_orig_names)

    if leaked_ser or leaked_app:
        print("[ERROR] Phat hien symbol doi ten van giu ten goc trong .obj:")
        for sym in leaked_ser:
            print(f"  - Service: {sym}")
        for sym in leaked_app:
            print(f"  - App: {sym}")
        sys.exit(1)

    print("[VERIFY] Khong co symbol doi ten bi lot ten goc.")


def run_factory() -> None:
    print("[MODE] factory (Xuat xuong)")
    clean_bridge_for_factory()
    generate_config_guard()
    print("--- [FACTORY] Build 1 (Raw scan) ---")
    build_project("Debug", reconfigure=True)
    extract_symbols("Debug")
    print("--- [FACTORY] Phase 1 (Weak bridge) ---")
    run_phase1_weak("Debug")
    print("--- [FACTORY] Build 2 (After Phase 1) ---")
    build_project("Debug", reconfigure=True)
    extract_symbols("Debug")
    print("--- [FACTORY] Phase 2A (Regular .obj calls) ---")
    run_phase2a_call("Debug")
    print("--- [FACTORY] Build 3 (After Phase 2A) ---")
    build_project("Debug", reconfigure=True)
    extract_symbols("Debug")
    print("--- [FACTORY] Phase 2B (.a & builtin wrap) ---")
    run_phase2b_wrap("Debug")
    print("--- [FACTORY] Build 4 (After Phase 2B) ---")
    build_project("Debug", reconfigure=True)
    extract_symbols("Debug")
    print("--- [FACTORY] Phase 3 (Global vars inline macro) ---")
    run_phase3_vars("Debug")
    print("--- [FACTORY] Build 5 (Final verification) ---")
    build_project("Debug", reconfigure=True)
    extract_symbols("Debug")
    verify_renamed_symbols("Debug")
    if STATE_PATH.is_file():
        STATE_PATH.unlink()


def run_update() -> None:
    print("[MODE] update (Cap nhat App sang slot trong)")
    toggle_app_slot()
    print("--- [UPDATE] Bien dich ban cap nhat ---")
    build_project("Debug", reconfigure=False)


def select_mode() -> str:
    if len(sys.argv) >= 2:
        arg = sys.argv[1].strip().lower()
        if arg in ("setup", "1"):
            return "setup"
        if arg in ("factory", "2"):
            return "factory"
        if arg in ("update", "3"):
            return "update"
        print(f"Mode khong hop le: {sys.argv[1]}")
        print("Cach dung: python tool.py [setup|factory|update]")
        sys.exit(1)

    print("Chon mode:")
    print("  1. setup   (Cau hinh du an ban dau)")
    print("  2. factory (Xuat xuong)")
    print("  3. update  (Cap nhat)")
    choice = input("Nhap lua chon (1/2/3): ").strip().lower()
    if choice in ("1", "setup"):
        return "setup"
    if choice in ("2", "factory"):
        return "factory"
    if choice in ("3", "update"):
        return "update"

    print("Lua chon khong hop le.")
    sys.exit(1)


def main() -> None:
    mode = select_mode()
    if mode == "setup":
        run_setup()
    elif mode == "factory":
        run_factory()
    else:
        run_update()


if __name__ == "__main__":
    main()
