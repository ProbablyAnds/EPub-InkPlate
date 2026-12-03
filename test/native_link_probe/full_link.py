#!/usr/bin/env python3
"""Compare a full reader link with and without the pinned native client. Never flashes a device."""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

PIN = "ebfd26ac770422f84492756efc298a11363d0f30"
API = ["microlink_init", "microlink_start", "microlink_stop", "microlink_destroy", "microlink_tcp_connect"]
READER = Path(__file__).resolve().parents[2]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("microlink", type=Path, help="clean local MicroLink Git checkout at the reviewed revision")
    parser.add_argument("--jobs", type=int, default=2)
    args = parser.parse_args()
    candidate = args.microlink.resolve()
    revision = subprocess.check_output(["git", "-C", candidate, "rev-parse", "HEAD"], text=True).strip()
    dirty = subprocess.check_output(["git", "-C", candidate, "status", "--porcelain"], text=True).strip()
    if revision != PIN or dirty:
        parser.error("Use a clean checkout at the reviewed MicroLink revision.")
    if not os.environ.get("IDF_PATH") or args.jobs < 1:
        parser.error("Run in an ESP-IDF 5.5.4 environment with at least one build job.")
    with tempfile.TemporaryDirectory(prefix="rr-native-link-") as temp:
        app = Path(temp) / "reader"
        shutil.copytree(READER, app, ignore=shutil.ignore_patterns(".git", "build*", "bin", "SDCard", "lib_linux"))
        project = app / "CMakeLists.txt"
        project.write_text(project.read_text().replace(
            "list(APPEND EXTRA_COMPONENT_DIRS",
            'list(APPEND EXTRA_COMPONENT_DIRS "${RR_MICROLINK_ROOT}/components/microlink" '
            '"${CMAKE_SOURCE_DIR}/managed_components/espressif__mdns"'))
        component = app / "src/CMakeLists.txt"
        cmake = component.read_text().replace("set(components\n", "set(components\n    microlink\n    espressif__mdns\n")
        roots = ",".join("--undefined=" + name for name in API)
        component.write_text(cmake + '\nif(RR_NATIVE_FORCE_LINK)\n'
                            f'  target_link_options(${{COMPONENT_LIB}} INTERFACE "-Wl,{roots}")\nendif()\n')
        env = dict(os.environ, IDF_COMPONENT_MANAGER="0", IDF_TARGET="esp32")
        result = {}
        for label, forced in [("with_native", "ON"), ("control", "OFF")]:
            subprocess.run(["idf.py", "-D", "DEVICE=INKPLATE_6PLUS", "-D", "APP_VERSION=3.0.0-rrui-native-link",
                            "-D", f"RR_MICROLINK_ROOT={candidate}", "-D", f"RR_NATIVE_FORCE_LINK={forced}",
                            "reconfigure"], cwd=app, env=env, check=True)
            subprocess.run(["ninja", "-C", "build", "-j", str(args.jobs)], cwd=app, env=env, check=True)
            image = (app / "build/EPub-InkPlate.bin").read_bytes()
            link_map = (app / "build/EPub-InkPlate.map").read_text()
            retained = [name for name in API if re.search(r"0x[0-9a-f]+\s+" + name + r"$", link_map, re.M)]
            if retained != (API if forced == "ON" else []):
                raise RuntimeError("Unexpected retained native API set")
            result[label] = {"bytes": len(image), "sha256": sha256(image).hexdigest(), "retained": retained}
        print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
