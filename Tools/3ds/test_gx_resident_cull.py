#!/usr/bin/env python3
"""Run the resident culling tests under AddressSanitizer and UBSan."""

import argparse
import os
from pathlib import Path
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    if args.output:
        args.output.mkdir(parents=True, exist_ok=True)
    root = Path(__file__).resolve().parents[2] / "Source/platforms/3ds"
    with tempfile.TemporaryDirectory(dir=args.output) as temp:
        test = Path(temp) / "gx_resident_cull_test"
        subprocess.run([
            os.environ.get("CXX", "c++"), "-std=c++20", "-Wall", "-Wextra", "-Werror",
            "-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
            "-I", str(root / "runtime"), str(root / "tests/gx_resident_cull_test.cpp"),
            "-o", str(test),
        ], check=True)
        subprocess.run([str(test)], check=True)
    print("Resident culling tests passed")


if __name__ == "__main__":
    main()
