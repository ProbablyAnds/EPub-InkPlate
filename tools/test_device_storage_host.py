#!/usr/bin/env python3
"""Exercise the original reader storage and time services on a disposable volume."""
from pathlib import Path
import subprocess
import tempfile

ROOT=Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(prefix="ribbit-storage-") as folder:
    scratch=Path(folder)
    subprocess.run([
        "c++","-O1","-std=c++23","-DEPUB_LINUX_BUILD=1","-DDATE_TIME_RTC=1",
        "-DRIBBIT_STORAGE_TEST",f'-DMAIN_FOLDER="{scratch / "card"}"',"-Isrc","-Ilib_linux/EPub_InkPlate/src",
        "-Icomponents/global/src","-Icomponents/himem/src","-Icomponents/sys_functions/include",
        "test/device_storage_host.cpp","src/models/card_storage.cpp","src/models/edition_digest.cpp",
        "-lcrypto","-o",scratch/"storage"
    ],cwd=ROOT,check=True)
    subprocess.run([scratch/"storage"],cwd=ROOT,check=True)
