#!/usr/bin/env python3
"""Exercise the original 6PLUS panel startup and selected lamp against scripted physical reads."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="ribbit-panel-power-") as scratch:
        binary = Path(scratch) / "panel-power"
        subprocess.run([
            "c++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-DINKPLATE_6PLUS=1",
            "-DEPUB_INKPLATE_BUILD=1", "-Itest/panel_power_stubs", "-Icomponents/inkplate_screen/src",
            "test/original_panel_power_host.cpp", "-o", binary,
        ], cwd=ROOT, check=True)
        subprocess.run([binary], check=True)
