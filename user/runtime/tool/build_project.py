import os
from pathlib import Path
import subprocess

TOOL_DIR = Path(__file__).resolve().parent
APP_ROOT = TOOL_DIR.parent.parent.parent.parent


def get_build_dir(preset: str = "Debug") -> Path:
    return APP_ROOT / "build" / preset


def get_build_log_path(preset: str = "Debug") -> Path:
    return get_build_dir(preset) / "last_build.log"


def build_env() -> dict[str, str]:
    env = os.environ.copy()
    local_app_data = env.get("LOCALAPPDATA", "")
    extra_bins: list[str] = []

    if local_app_data:
        bundles = Path(local_app_data) / "stm32cube" / "bundles"
        for tool_name in ("gnu-tools-for-stm32", "ninja", "cmake"):
            tool_root = bundles / tool_name
            if tool_root.is_dir():
                for bin_dir in sorted(tool_root.glob("*/bin"), reverse=True):
                    if bin_dir.is_dir():
                        extra_bins.append(str(bin_dir))
                        break

    if extra_bins:
        env["PATH"] = os.pathsep.join(extra_bins) + os.pathsep + env.get("PATH", "")
    return env


def run_cmd(cmd: list[str], env: dict[str, str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        cmd,
        cwd=APP_ROOT,
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        encoding="utf-8",
        errors="replace",
    )


def build_project(preset: str = "Debug", reconfigure: bool = False) -> tuple[int, str]:
    env = build_env()
    logs: list[str] = []
    build_dir = get_build_dir(preset)
    build_log = get_build_log_path(preset)

    ninja_file = build_dir / "build.ninja"
    if reconfigure or not ninja_file.is_file():
        print(f"[BUILD] Cau hinh CMake preset '{preset}'...")
        res_cfg = run_cmd(["cmake", "--preset", preset], env)
        logs.append(res_cfg.stdout)
        if res_cfg.returncode != 0:
            build_dir.mkdir(parents=True, exist_ok=True)
            output = "\n".join(logs)
            build_log.write_text(output, encoding="utf-8")
            print(f"[ERROR] CMake configure that bai (code={res_cfg.returncode}). Xem: {build_log}")
            return res_cfg.returncode, output

    print(f"[BUILD] Bien dich preset '{preset}'...")
    res_build = run_cmd(["cmake", "--build", "--preset", preset], env)
    logs.append(res_build.stdout)
    output = "\n".join(logs)
    build_dir.mkdir(parents=True, exist_ok=True)
    build_log.write_text(output, encoding="utf-8")

    if res_build.returncode == 0:
        print(f"[OK] Bien dich thanh cong. Log: {build_log}")
    else:
        cross_refs = sum(
            1 for line in output.splitlines() if "prohibited cross reference" in line
        )
        print(
            f"[BUILD] Ket thuc voi code={res_build.returncode} "
            f"(prohibited cross reference: {cross_refs}). Log: {build_log}"
        )

    return res_build.returncode, output


if __name__ == "__main__":
    code, _ = build_project("Debug")
    raise SystemExit(code)
