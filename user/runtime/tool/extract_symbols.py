import json
from pathlib import Path
import re
import shutil
import subprocess

from build_project import build_env, get_build_dir, get_build_log_path

RE_CROSS_REF = re.compile(
    r"prohibited cross reference from (\S+) to `([^']+)' in (\S+)"
)
RE_MAP_SECTION = re.compile(r"^(\.[A-Za-z0-9_.-]+)(?:\s+0x[0-9a-fA-F]+|\s*$)")
RE_MAP_OBJ = re.compile(r"\s+0x[0-9a-fA-F]+\s+0x[0-9a-fA-F]+\s+([^\s()]+\.obj)\s*$")
RE_NM_SYM = re.compile(r"^[0-9a-fA-F]+\s+([A-Za-z])\s+(\S+)$")

SERVICE_SECTIONS = {".service_text", ".service_data", ".service_bss"}
APP_SECTIONS = {".isr_vector", ".text", ".rodata", ".data", ".bss"}
DATA_SECTIONS = {".data", ".bss", ".rodata", ".service_data", ".service_bss"}


def collect_objs_from_map(build_dir: Path) -> tuple[list[Path], list[Path]]:
    map_files = sorted(build_dir.glob("*.map"))
    if not map_files:
        print(f"[ERROR] Khong tim thay file .map trong {build_dir}")
        return [], []

    map_path = map_files[0]
    runtime_objs: set[Path] = set()
    app_objs: set[Path] = set()
    cur_section = ""

    for line in map_path.read_text(encoding="utf-8", errors="replace").splitlines():
        if line and not line[0].isspace():
            m_sec = RE_MAP_SECTION.match(line)
            cur_section = m_sec.group(1) if m_sec else ""
            continue

        if cur_section not in (".service_text", ".isr_vector", ".text"):
            continue

        m_obj = RE_MAP_OBJ.search(line)
        if not m_obj:
            continue

        raw_path = Path(m_obj.group(1))
        obj_path = raw_path if raw_path.is_absolute() else (build_dir / raw_path)
        if not obj_path.is_file():
            continue

        if cur_section == ".service_text":
            runtime_objs.add(obj_path)
        else:
            app_objs.add(obj_path)

    return sorted(runtime_objs), sorted(app_objs)


def scan_nm_symbols(obj_files: list[Path]) -> tuple[set[str], set[str]]:
    weak_funcs: set[str] = set()
    strong_funcs: set[str] = set()
    if not obj_files:
        return weak_funcs, strong_funcs

    env = build_env()
    nm_exe = shutil.which("arm-none-eabi-nm", path=env.get("PATH", ""))
    if not nm_exe:
        print("[ERROR] Khong tim thay arm-none-eabi-nm trong PATH hoac stm32cube bundles")
        return weak_funcs, strong_funcs

    cmd = [nm_exe, "--defined-only"] + [str(p) for p in obj_files]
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
        print(f"[WARN] arm-none-eabi-nm tra ve code={res.returncode}: {res.stderr.strip()}")
        return weak_funcs, strong_funcs

    for line in res.stdout.splitlines():
        m = RE_NM_SYM.match(line.strip())
        if not m:
            continue
        sym_type, sym_name = m.group(1), m.group(2)
        if sym_type == "W":
            weak_funcs.add(sym_name)
        elif sym_type == "T":
            strong_funcs.add(sym_name)

    return weak_funcs, strong_funcs


def parse_cross_refs(log_path: Path) -> tuple[set[str], set[str], list[dict[str, str]]]:
    app_to_ser_funcs: set[str] = set()
    ser_to_app_funcs: set[str] = set()
    global_vars_map: dict[tuple[str, str], dict[str, str]] = {}

    if not log_path.is_file():
        print(f"[ERROR] Khong tim thay log build: {log_path}")
        return app_to_ser_funcs, ser_to_app_funcs, []

    text = log_path.read_text(encoding="utf-8", errors="replace")
    for line in text.splitlines():
        m = RE_CROSS_REF.search(line)
        if not m:
            continue
        src_sec, sym, dst_sec = m.group(1), m.group(2), m.group(3)

        if src_sec in APP_SECTIONS and dst_sec in SERVICE_SECTIONS:
            direction = "app_to_ser"
        elif src_sec in SERVICE_SECTIONS and dst_sec in APP_SECTIONS:
            direction = "ser_to_app"
        else:
            continue

        if dst_sec in DATA_SECTIONS:
            global_vars_map[(sym, direction)] = {
                "name": sym,
                "direction": direction,
                "dst_section": dst_sec,
            }
        elif direction == "app_to_ser":
            app_to_ser_funcs.add(sym)
        else:
            ser_to_app_funcs.add(sym)

    global_vars = sorted(
        global_vars_map.values(), key=lambda x: (x["direction"], x["name"])
    )
    return app_to_ser_funcs, ser_to_app_funcs, global_vars


def extract_symbols(preset: str = "Debug") -> Path:
    build_dir = get_build_dir(preset)
    log_path = get_build_log_path(preset)
    out_path = build_dir / "extracted_symbols.json"

    runtime_objs, app_objs = collect_objs_from_map(build_dir)
    weak_runtime, strong_runtime = scan_nm_symbols(runtime_objs)
    weak_app, _ = scan_nm_symbols(app_objs)
    app_to_ser, ser_to_app, global_vars = parse_cross_refs(log_path)

    weak_runtime_entries = [
        {"name": name, "overridden_by_app": name in ser_to_app}
        for name in sorted(weak_runtime)
    ]
    weak_app_entries = [
        {"name": name, "overridden_by_runtime": name in strong_runtime}
        for name in sorted(weak_app)
    ]
    bridge_ser_to_app = sorted(ser_to_app - weak_runtime)
    bridge_app_to_ser = sorted(app_to_ser)

    result = {
        "preset": preset,
        "runtime_obj_count": len(runtime_objs),
        "app_obj_count": len(app_objs),
        "weak_runtime_funcs": weak_runtime_entries,
        "weak_app_funcs": weak_app_entries,
        "bridge_app_to_ser": bridge_app_to_ser,
        "bridge_ser_to_app": bridge_ser_to_app,
        "global_vars": global_vars,
    }

    build_dir.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(result, indent=2), encoding="utf-8")

    rt_ovr = sum(1 for w in weak_runtime_entries if w["overridden_by_app"])
    app_ovr = sum(1 for w in weak_app_entries if w["overridden_by_runtime"])
    print(f"[EXTRACT] Da luu {out_path}")
    print(f"  - runtime objs      : {len(runtime_objs)} | app objs: {len(app_objs)}")
    print(f"  - weak_runtime_funcs: {len(weak_runtime_entries)} (App ghi de: {rt_ovr})")
    print(f"  - weak_app_funcs    : {len(weak_app_entries)} (Runtime ghi de: {app_ovr})")
    print(f"  - bridge_app_to_ser : {len(bridge_app_to_ser)}")
    print(f"  - bridge_ser_to_app : {len(bridge_ser_to_app)}")
    print(f"  - global_vars       : {len(global_vars)}")
    return out_path


if __name__ == "__main__":
    extract_symbols("Debug")
