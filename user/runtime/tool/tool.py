import sys

from bridge_common import STATE_PATH, clean_bridge_for_factory
from build_project import build_project
from extract_symbols import extract_symbols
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
