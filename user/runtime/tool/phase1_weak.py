from pathlib import Path
import re

from build_project import get_build_dir
from extract_symbols import collect_objs_from_map
from bridge_common import (
    GEN_SRC_DIR,
    alloc_slot,
    emit_all_bridge_files,
    load_abi,
    parse_build_ninja,
    scan_obj_symbols,
    to_cmake_path,
)


def patch_c_weak_defs(text: str, symbols: list[str], orig_prefix: str) -> tuple[str, list[str]]:
    missing: list[str] = []
    for sym in symbols:
        orig_name = f"{orig_prefix}{sym}"
        # 1) Same-line: __weak / __WEAK / __attribute__((weak)) ... <sym>(
        pat_inline = re.compile(
            rf"(^[ \t]*)(?:__weak\b|__WEAK\b|__attribute__\s*\(\(\s*(?:weak|__weak__)\s*\)\))([ \t]*[^\n;]*?)\b{re.escape(sym)}(\s*\()",
            re.MULTILINE,
        )
        new_text, count = pat_inline.subn(rf"\1\2{orig_name}\3", text, count=1)
        if count > 0:
            text = new_text
            continue

        # 2) Two-line: __weak or __attribute__((weak)) on previous line
        pat_multiline = re.compile(
            rf"(^[ \t]*)(?:__weak\b|__WEAK\b|__attribute__\s*\(\(\s*(?:weak|__weak__)\s*\)\))[ \t]*\r?\n([ \t]*[^\n;]*?)\b{re.escape(sym)}(\s*\()",
            re.MULTILINE,
        )
        new_text, count = pat_multiline.subn(rf"\1\2{orig_name}\3", text, count=1)
        if count > 0:
            text = new_text
            continue

        missing.append(sym)
    return text, missing


def patch_asm_weak_defs(text: str, symbols: list[str], orig_prefix: str) -> tuple[str, list[str]]:
    missing: list[str] = []
    for sym in symbols:
        orig_name = f"{orig_prefix}{sym}"
        pat_weak = re.compile(
            rf"(^[ \t]*)\.weak([ \t]+){re.escape(sym)}\b", re.MULTILINE
        )
        text_after_weak, c_weak = pat_weak.subn(
            rf"\1.global\2{orig_name}", text, count=1
        )
        if c_weak == 0:
            missing.append(sym)
            continue

        pat_tset = re.compile(
            rf"(^[ \t]*)\.thumb_set([ \t]+){re.escape(sym)}(\s*,)", re.MULTILINE
        )
        text_after_tset, c_tset = pat_tset.subn(
            rf"\1.thumb_set\2{orig_name}\3", text_after_weak, count=1
        )
        if c_tset > 0:
            text = text_after_tset
            continue

        pat_label = re.compile(rf"(^[ \t]*){re.escape(sym)}(\s*:)", re.MULTILINE)
        text_after_lbl, c_lbl = pat_label.subn(
            rf"\1{orig_name}\2", text_after_weak, count=1
        )
        if c_lbl > 0:
            pat_type = re.compile(
                rf"(^[ \t]*\.type[ \t]+){re.escape(sym)}(\s*,)", re.MULTILINE
            )
            text_after_lbl = pat_type.sub(rf"\1{orig_name}\2", text_after_lbl, count=1)
            pat_size = re.compile(
                rf"(^[ \t]*\.size[ \t]+){re.escape(sym)}(\s*,\s*\.-){re.escape(sym)}\b",
                re.MULTILINE,
            )
            text_after_lbl = pat_size.sub(
                rf"\1{orig_name}\2{orig_name}", text_after_lbl, count=1
            )
            text = text_after_lbl
            continue

        missing.append(sym)
    return text, missing


def patch_c_undef_guards(
    text: str, define_map: dict[str, str]
) -> tuple[str, list[str]]:
    if not define_map:
        return text, []

    guarded: list[str] = []
    pat_undef = re.compile(
        r"^([ \t]*#[ \t]*undef[ \t]+([A-Za-z_]\w*)\b[^\r\n]*)", re.MULTILINE
    )

    def _replace(match: re.Match[str]) -> str:
        line = match.group(1)
        sym = match.group(2)
        target = define_map.get(sym)
        if not target:
            return line
        guarded.append(sym)
        return f"{line}\n#ifndef {sym}\n#define {sym} {target}\n#endif"

    new_text = pat_undef.sub(_replace, text)
    return new_text, guarded


def file_has_matching_undef(src_path: Path, define_map: dict[str, str]) -> bool:
    if not define_map or src_path.suffix.lower() in (".s", ".asm"):
        return False
    raw_text = src_path.read_text(encoding="utf-8", errors="replace")
    pat_undef = re.compile(r"^[ \t]*#[ \t]*undef[ \t]+([A-Za-z_]\w*)\b", re.MULTILINE)
    return any(m.group(1) in define_map for m in pat_undef.finditer(raw_text))


def generate_patched_source(
    src_path: Path,
    gen_path: Path,
    symbols: list[str],
    orig_prefix: str,
    define_map: dict[str, str] | None = None,
) -> tuple[list[str], list[str]]:
    raw_text = src_path.read_text(encoding="utf-8", errors="replace")
    suffix = src_path.suffix.lower()
    guarded: list[str] = []
    if suffix in (".s", ".asm"):
        patched, missing = patch_asm_weak_defs(raw_text, symbols, orig_prefix)
    else:
        if symbols:
            patched, missing = patch_c_weak_defs(raw_text, symbols, orig_prefix)
        else:
            patched, missing = raw_text, []
        if define_map:
            patched, guarded = patch_c_undef_guards(patched, define_map)

    gen_path.parent.mkdir(parents=True, exist_ok=True)
    gen_path.write_text(patched, encoding="utf-8")
    return missing, guarded


def run_phase1_weak(preset: str = "Debug") -> None:
    build_dir = get_build_dir(preset)
    gen_root = GEN_SRC_DIR

    runtime_objs, app_objs = collect_objs_from_map(build_dir)
    ninja_map = parse_build_ninja(build_dir)

    rt_syms_by_obj = scan_obj_symbols(runtime_objs)
    app_syms_by_obj = scan_obj_symbols(app_objs)

    weak_ser_all: set[str] = set()
    strong_ser_all: set[str] = set()
    for w_set, t_set in rt_syms_by_obj.values():
        weak_ser_all |= w_set
        strong_ser_all |= t_set

    weak_app_all: set[str] = set()
    strong_app_all: set[str] = set()
    for w_set, t_set in app_syms_by_obj.values():
        weak_app_all |= w_set
        strong_app_all |= t_set

    # 1A: weak_service - strong_service
    weak_1a = sorted(weak_ser_all - strong_ser_all)
    # 1B: weak_app - strong_app
    weak_1b = sorted(weak_app_all - strong_app_all)

    abi = load_abi()
    ser_stubs: list[dict] = []
    app_stubs: list[dict] = []
    ser_defines: list[str] = []
    app_defines: list[str] = []
    swapped_sources: list[dict[str, str]] = []
    swapped_by_orig: dict[str, str] = {}

    # 1A: weak gốc nằm ở Service
    for f in weak_1a:
        orig_sym = f"__ser_orig_{f}"
        ser_sym = f"__ser_{f}"
        app_sym = f"__app_{f}"

        ser_slot = alloc_slot(abi, "ser_table", orig_sym)
        app_slot = alloc_slot(abi, "app_table", app_sym)

        ser_stubs.append({"name": ser_sym, "slot": app_slot, "is_weak": False})
        app_stubs.append({"name": app_sym, "slot": ser_slot, "is_weak": True})
        ser_defines.append(f"{f}={ser_sym}")
        app_defines.append(f"{f}={app_sym}")

    # 1B: weak gốc nằm ở App
    for f in weak_1b:
        orig_sym = f"__app_orig_{f}"
        app_sym = f"__app_{f}"
        ser_sym = f"__ser_{f}"

        app_slot = alloc_slot(abi, "app_table", orig_sym)
        ser_slot = alloc_slot(abi, "ser_table", ser_sym)

        app_stubs.append({"name": app_sym, "slot": ser_slot, "is_weak": False})
        ser_stubs.append({"name": ser_sym, "slot": app_slot, "is_weak": True})
        app_defines.append(f"{f}={app_sym}")
        ser_defines.append(f"{f}={ser_sym}")

    ser_define_map = dict(d.split("=", 1) for d in ser_defines)
    app_define_map = dict(d.split("=", 1) for d in app_defines)

    # Copy + patch các file nguồn Service chứa weak 1A hoặc #undef trùng tên đổi
    weak_1a_set = set(weak_1a)
    missing_total: list[str] = []
    undef_guarded_total: list[str] = []
    for obj_path in runtime_objs:
        info = ninja_map.get(obj_path.resolve())
        if not info:
            continue
        file_weaks = sorted(rt_syms_by_obj[obj_path.resolve()][0] & weak_1a_set)
        orig_src = Path(info["source"])
        if not file_weaks and not file_has_matching_undef(orig_src, ser_define_map):
            continue
        gen_src = gen_root / info["rel_source"]
        missing, guarded = generate_patched_source(
            orig_src, gen_src, file_weaks, "__ser_orig_", ser_define_map
        )
        missing_total.extend(f"{info['rel_source']}:{s}" for s in missing)
        undef_guarded_total.extend(f"{info['rel_source']}:{s}" for s in guarded)
        gen_cmake = to_cmake_path(gen_src)
        swapped_by_orig[info["source"]] = gen_cmake
        swapped_sources.append(
            {
                "orig_source": info["source"],
                "gen_source": gen_cmake,
                "target": info["target"],
            }
        )

    # Copy + patch các file nguồn App chứa weak 1B hoặc #undef trùng tên đổi
    weak_1b_set = set(weak_1b)
    for obj_path in app_objs:
        info = ninja_map.get(obj_path.resolve())
        if not info:
            continue
        file_weaks = sorted(app_syms_by_obj[obj_path.resolve()][0] & weak_1b_set)
        orig_src = Path(info["source"])
        if not file_weaks and not file_has_matching_undef(orig_src, app_define_map):
            continue
        gen_src = gen_root / info["rel_source"]
        missing, guarded = generate_patched_source(
            orig_src, gen_src, file_weaks, "__app_orig_", app_define_map
        )
        missing_total.extend(f"{info['rel_source']}:{s}" for s in missing)
        undef_guarded_total.extend(f"{info['rel_source']}:{s}" for s in guarded)
        gen_cmake = to_cmake_path(gen_src)
        swapped_by_orig[info["source"]] = gen_cmake
        swapped_sources.append(
            {
                "orig_source": info["source"],
                "gen_source": gen_cmake,
                "target": info["target"],
            }
        )

    # Danh sách file nguồn hoạt động của từng phân vùng để gắn -D chính xác
    ser_sources: list[dict[str, str]] = []
    for obj_path in runtime_objs:
        info = ninja_map.get(obj_path.resolve())
        if not info:
            continue
        # Bỏ qua file bảng vector tĩnh của Service (không chứa lời gọi hàm)
        if info["rel_source"].endswith("service_vector.s"):
            continue
        ser_sources.append(
            {
                "active_source": swapped_by_orig.get(info["source"], info["source"]),
                "target": info["target"],
            }
        )

    app_sources: list[dict[str, str]] = []
    for obj_path in app_objs:
        info = ninja_map.get(obj_path.resolve())
        if not info:
            continue
        app_sources.append(
            {
                "active_source": swapped_by_orig.get(info["source"], info["source"]),
                "target": info["target"],
            }
        )

    emit_all_bridge_files(
        abi=abi,
        ser_stubs=ser_stubs,
        app_stubs=app_stubs,
        swapped_sources=swapped_sources,
        ser_sources=ser_sources,
        app_sources=app_sources,
        ser_defines=ser_defines,
        app_defines=app_defines,
    )

    print(
        f"[PHASE1] Hoan tat weak bridge: 1A(Service)={len(weak_1a)}, "
        f"1B(App)={len(weak_1b)}, file patch={len(swapped_sources)}, "
        f"undef_guard={len(undef_guarded_total)}"
    )
    for g in undef_guarded_total:
        print(f"  [UNDEF_GUARD] {g}")
    if missing_total:
        print(f"[WARN] Khong tim thay dinh nghia weak de patch ({len(missing_total)}):")
        for m in missing_total:
            print(f"  - {m}")


if __name__ == "__main__":
    run_phase1_weak("Debug")
