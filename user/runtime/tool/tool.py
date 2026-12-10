import sys

from bridge_common import STATE_PATH, clean_bridge_for_factory
from build_project import build_project
from extract_symbols import extract_symbols
from gen_config_guard import generate_config_guard
from gen_linker import copy_linker_template, populate_custom_ld
from phase1_weak import run_phase1_weak
from phase2a_call import run_phase2a_call
from phase2b_wrap import run_phase2b_wrap
from phase3_vars import run_phase3_vars
from setup_project import setup_project


def run_setup(slot: int = 1) -> None:
    print(f"[MODE] setup (Cau hinh du an ban dau - FLASH_APP{slot})")
    setup_project()
    clean_bridge_for_factory()
    copy_linker_template()
    print("--- [SETUP] Build quet thanh phan Service ---")
    build_project("Debug", reconfigure=True)
    populate_custom_ld("Debug", slot=slot)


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
    print("[MODE] update (Cap nhat)")


def parse_args() -> tuple[str, int]:
    slot = 1
    args = sys.argv[1:]
    filtered: list[str] = []
    i = 0
    while i < len(args):
        if args[i] == "--slot" and i + 1 < len(args):
            try:
                slot = int(args[i + 1])
            except ValueError:
                print(f"Slot khong hop le: {args[i + 1]}")
                sys.exit(1)
            if slot not in (1, 2):
                print("Slot chi ho tro 1 (Slave) hoac 2 (Master).")
                sys.exit(1)
            i += 2
            continue
        filtered.append(args[i])
        i += 1

    if filtered:
        arg = filtered[0].strip().lower()
        if arg in ("setup", "1"):
            return "setup", slot
        if arg in ("factory", "2"):
            return "factory", slot
        if arg in ("update", "3"):
            return "update", slot
        print(f"Mode khong hop le: {filtered[0]}")
        print("Cach dung: python tool.py [setup|factory|update] [--slot 1|2]")
        sys.exit(1)

    print("Chon mode:")
    print("  1. setup   (Cau hinh du an ban dau)")
    print("  2. factory (Xuat xuong)")
    print("  3. update  (Cap nhat)")
    choice = input("Nhap lua chon (1/2/3): ").strip().lower()
    if choice in ("1", "setup"):
        return "setup", slot
    if choice in ("2", "factory"):
        return "factory", slot
    if choice in ("3", "update"):
        return "update", slot

    print("Lua chon khong hop le.")
    sys.exit(1)


def main() -> None:
    mode, slot = parse_args()
    if mode == "setup":
        run_setup(slot=slot)
    elif mode == "factory":
        run_factory()
    else:
        run_update()


if __name__ == "__main__":
    main()
