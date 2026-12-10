import json
from pathlib import Path
import re

from bridge_common import (
    APP_TBL_PTR_SYM,
    BRIDGE_DIR,
    SER_TBL_PTR_SYM,
    alloc_slot,
    emit_all_bridge_files,
    load_abi,
    load_state,
    to_cmake_path,
)
from build_project import APP_ROOT, get_build_dir

APP_VARS_HEADER_PATH = BRIDGE_DIR / "bridge_app_vars.h"
SER_VARS_HEADER_PATH = BRIDGE_DIR / "bridge_ser_vars.h"

HEADER_SEARCH_ROOTS = (
    APP_ROOT / "Core" / "Inc",
    APP_ROOT / "Drivers" / "STM32F4xx_HAL_Driver" / "Inc",
    APP_ROOT / "Drivers" / "CMSIS" / "Device" / "ST" / "STM32F4xx" / "Include",
    APP_ROOT / "Middlewares" / "Third_Party" / "FreeRTOS" / "Source" / "include",
    APP_ROOT / "Core" / "user",
)

RE_C_COMMENTS = re.compile(r"//[^\n]*|/\*.*?\*/", re.DOTALL)


def find_extern_var_info(var_name: str) -> dict:
    pat = re.compile(
        rf"\bextern\s+([^;{{}}()\n]+?)\s+\b{re.escape(var_name)}\b\s*((?:\[[^\]\n]*\]\s*)*);"
    )
    found_type: str | None = None
    found_is_array = False
    headers: list[str] = []

    for root in HEADER_SEARCH_ROOTS:
        if not root.is_dir():
            continue
        for hdr in sorted(root.rglob("*.h")):
            if BRIDGE_DIR in hdr.parents:
                continue
            text = hdr.read_text(encoding="utf-8", errors="replace")
            clean = RE_C_COMMENTS.sub("", text)
            m = pat.search(clean)
            if not m:
                continue

            raw_type = " ".join(m.group(1).split())
            arr_part = m.group(2).strip()
            if arr_part.count("[") > 1:
                raise ValueError(
                    f"[PHASE3] Khong ho tro mang nhieu chieu cho bien '{var_name}': {raw_type} {var_name}{arr_part}"
                )

            is_array = bool(arr_part)
            if found_type is None:
                found_type = raw_type
                found_is_array = is_array
            if hdr.name not in headers:
                headers.append(hdr.name)

    if found_type is None:
        raise RuntimeError(
            f"[PHASE3] Khong tim thay khai bao extern trong header cho bien '{var_name}'"
        )

    return {
        "base_type": found_type,
        "is_array": found_is_array,
        "headers": headers,
    }


def emit_vars_header(
    path: Path,
    guard_name: str,
    tbl_ptr_sym: str,
    var_entries: list[dict],
) -> None:
    inc_headers: list[str] = []
    for item in var_entries:
        for h in item["headers"]:
            if h not in inc_headers:
                inc_headers.append(h)

    lines = [
        f"#ifndef {guard_name}",
        f"#define {guard_name}",
        "",
        "#include <stdint.h>",
    ]
    for h in inc_headers:
        lines.append(f'#include "{h}"')
    lines.extend(
        [
            "",
            f"extern const uintptr_t *const {tbl_ptr_sym};",
            "",
        ]
    )

    for item in var_entries:
        name = item["name"]
        base_type = item["base_type"]
        slot_word = item["slot"] + 3
        addr_expr = f"{tbl_ptr_sym}[{slot_word}U]"
        if item["is_array"]:
            lines.append(f"#define {name} (({base_type} *)({addr_expr}))")
        else:
            lines.append(f"#define {name} (*(({base_type} *)({addr_expr})))")

    lines.extend(["", f"#endif /* {guard_name} */", ""])
    path.write_text("\n".join(lines), encoding="utf-8")


def run_phase3_vars(preset: str = "Debug") -> None:
    build_dir = get_build_dir(preset)
    extracted_path = build_dir / "extracted_symbols.json"
    if not extracted_path.is_file():
        print(f"[ERROR] Khong tim thay {extracted_path}")
        return

    extracted = json.loads(extracted_path.read_text(encoding="utf-8"))
    global_vars: list[dict] = extracted.get("global_vars", [])

    abi = load_abi()
    state = load_state()

    ser_include_headers: list[str] = list(state.get("ser_include_headers", []))
    app_include_headers: list[str] = list(state.get("app_include_headers", []))

    app_var_entries: list[dict] = []  # 3A: App -> Service (SER_TBL)
    ser_var_entries: list[dict] = []  # 3B: Service -> App (APP_TBL)

    for item in sorted(global_vars, key=lambda x: x["name"]):
        name = item["name"]
        direction = item["direction"]
        info = find_extern_var_info(name)

        if direction == "app_to_ser":
            slot = alloc_slot(abi, "ser_table", name)
            app_var_entries.append(
                {
                    "name": name,
                    "slot": slot,
                    "base_type": info["base_type"],
                    "is_array": info["is_array"],
                    "headers": info["headers"],
                }
            )
        elif direction == "ser_to_app":
            slot = alloc_slot(abi, "app_table", name)
            ser_var_entries.append(
                {
                    "name": name,
                    "slot": slot,
                    "base_type": info["base_type"],
                    "is_array": info["is_array"],
                    "headers": info["headers"],
                }
            )

    emit_all_bridge_files(
        abi=abi,
        ser_stubs=state["ser_stubs"],
        app_stubs=state["app_stubs"],
        swapped_sources=state["swapped_sources"],
        ser_sources=state["ser_sources"],
        app_sources=state["app_sources"],
        ser_defines=state["ser_defines"],
        app_defines=state["app_defines"],
        link_flags=state.get("link_flags", []),
        ser_include_headers=ser_include_headers,
        app_include_headers=app_include_headers,
        app_var_entries=app_var_entries,
        ser_var_entries=ser_var_entries,
    )

    print(
        f"[PHASE3] Hoan tat global_vars bridge (inline table macro): "
        f"3A(App->Ser)={len(app_var_entries)}, 3B(Ser->App)={len(ser_var_entries)}"
    )


if __name__ == "__main__":
    run_phase3_vars("Debug")
