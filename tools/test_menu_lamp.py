#!/usr/bin/env python3
"""Exercise the original 6PLUS fixture's timestamp and lamp/rail acceptance checks."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="ribbit-menu-lamp-") as scratch:
        binary = Path(scratch) / "menu-lamp"
        subprocess.run([
            "c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
            "test/menu_lamp_host.cpp", "-o", binary,
        ], cwd=ROOT, check=True)
        subprocess.run([binary], check=True)
