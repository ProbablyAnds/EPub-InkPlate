#!/usr/bin/env python3
"""Apply the reader integration to a verified local MicroLink source snapshot."""
import argparse
import hashlib
from pathlib import Path
import shutil
import subprocess
import tempfile

PIN = "ebfd26ac770422f84492756efc298a11363d0f30"
# Includes every file in components/microlink from the locally reviewed pin.
# Normalize Git/archive CRLF differences when calculating this manifest.
COMPONENT_SHA256 = "f3486c39d4e2e4dcc2edd4807e9f7b57c0068a008034ef89fcbbb54387aba141"
HERE = Path(__file__).resolve().parent / "microlink"
ADDITIONS = {"rr_reader.c": "src", "rr_relay.c": "src", "rr_microlink.h": "include", "rr_tcp.inc": "src"}


def files(root):
    return sorted(path for path in root.rglob("*") if path.is_file())


def digest(root, paths):
    h = hashlib.sha256()
    for path in paths:
        if path.is_symlink():
            raise ValueError("unexpected symlink inside MicroLink source")
        h.update(path.relative_to(root).as_posix().encode() + b"\0")
        h.update(hashlib.sha256(path.read_bytes().replace(b"\r\n", b"\n")).digest())
    return h.hexdigest()


def stage(repo, dest):
    original = (repo / "components/microlink").resolve()
    paths = files(original)
    if digest(original, paths) != COMPONENT_SHA256:
        raise ValueError(f"local component differs from reviewed MicroLink {PIN}")
    if dest.name != "microlink" or dest.is_symlink() or original == dest.resolve() or dest.resolve().is_relative_to(original):
        raise ValueError("supply a separate build output directory named microlink")
    marker = dest / ".rr-stage"
    version = PIN + "\n" + digest(HERE, files(HERE)) + "\n"
    if dest.exists() and not marker.is_file():
        raise ValueError("destination is not a managed build output")
    if marker.is_file() and marker.read_text() == version:
        return
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="stage-", dir=dest.parent) as tmp:
        working = Path(tmp) / "component"
        shutil.copytree(original, working)
        patch = HERE / "reader.patch"
        # All patched upstream files are text. Preserve untouched binary assets.
        for line in patch.read_text().splitlines():
            if line.startswith("--- a/"):
                dst = working / line[6:]
                dst.write_bytes(dst.read_bytes().replace(b"\r\n", b"\n"))
        subprocess.run(["patch", "--batch", "--fuzz=0", "-s", "-p1", "-i", str(patch)],
                       cwd=working, check=True)
        for name, folder in ADDITIONS.items():
            shutil.copyfile(HERE / name, working / folder / name)
        for path in files(working):
            output = dest / path.relative_to(working)
            if output.is_symlink():
                raise ValueError("unexpected symlink in staged component")
            if not output.is_file() or path.read_bytes() != output.read_bytes():
                output.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(path, output)
        marker.write_text(version)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("microlink_repo", type=Path)
    parser.add_argument("component_output", type=Path)
    args = parser.parse_args()
    try:
        stage(args.microlink_repo, args.component_output)
    except (ValueError, OSError, subprocess.CalledProcessError) as e:
        parser.exit(1, f"MicroLink staging failed: {e}\n")
