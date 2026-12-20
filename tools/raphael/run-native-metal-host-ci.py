#!/usr/bin/env python3
"""Run reproducible NativeMetal host checks without Apple SDKs or hardware."""

from __future__ import annotations

import subprocess
import tempfile
from pathlib import Path


def run_native_metal_checks(repo: Path, temp: Path) -> None:
    schema = repo / "schema/include"
    abi_test = temp / "native_adreno_abi_v2_layout_test"
    subprocess.run(
        [
            "c++",
            "-std=c++20",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-fsanitize=address,undefined",
            "-fno-omit-frame-pointer",
            f"-I{repo / 'xnu/gpu-abi'}",
            str(repo / "tools/raphael/test-native-adreno-abi-v2-layout.cpp"),
            "-o",
            str(abi_test),
        ],
        check=True,
    )
    subprocess.run([str(abi_test)], check=True)

    shim = repo / "cpp/compiler-shim"
    shim_bin = temp / "compiler_shim_test"
    subprocess.run(
        [
            "c++",
            "-std=c++20",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-fsanitize=address,undefined",
            "-fno-omit-frame-pointer",
            f"-I{schema}",
            f"-I{shim / 'include'}",
            str(shim / "src/compiler_shim.cpp"),
            str(shim / "tests/compiler_shim_test.cpp"),
            "-o",
            str(shim_bin),
        ],
        check=True,
    )
    subprocess.run([str(shim_bin)], check=True)

    pm4 = repo / "cpp/pm4-a740"
    pm4_bin = temp / "pm4_a740_test"
    subprocess.run(
        [
            "c++",
            "-std=c++20",
            "-Wall",
            "-Wextra",
            "-Wno-missing-field-initializers",
            "-Werror",
            "-fsanitize=address,undefined",
            "-fno-omit-frame-pointer",
            f"-I{schema}",
            f"-I{pm4 / 'include'}",
            f"-I{pm4 / 'third_party/mesa-registers/generated'}",
            *(str(pm4 / "src" / source) for source in (
                "ib_writer.cpp",
                "emitter.cpp",
                "sysmem_3d.cpp",
                "gmem_a740.cpp",
                "ubwc_a740.cpp",
                "descriptors_a740.cpp",
            )),
            str(pm4 / "tests/pm4_a740_test.cpp"),
            "-o",
            str(pm4_bin),
        ],
        check=True,
    )
    outputs = [str(temp / f"pm4-{name}.rd") for name in (
        "full", "split", "3d", "gmem", "ubwc", "msaa", "layer67", "layer8a",
        "fusion", "p01", "sds",
    )]
    subprocess.run([str(pm4_bin), *outputs], check=True)

    subprocess.run(
        ["cargo", "test", "--locked", "--workspace", "--all-targets"],
        cwd=repo,
        check=True,
    )


def main() -> int:
    repo = Path(__import__("sys").argv[1]).resolve()
    with tempfile.TemporaryDirectory(prefix="raphael-native-metal-ci-") as td:
        run_native_metal_checks(repo, Path(td))
    print("PASS: NativeMetal host-only checks; no Apple SDK or device used")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
