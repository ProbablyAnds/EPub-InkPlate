#!/usr/bin/env python3
"""Build and exercise the touch Library on a disposable SD tree and local GTK display."""
from pathlib import Path
import argparse
import os
import shutil
import subprocess
import tempfile
import time

REPO = Path(__file__).resolve().parents[1]


def run(scratch, screenshots=None, asan=False):
    card = scratch / "card"
    (card / "books").mkdir(parents=True)
    (card / ".fixture-only").touch()
    for name in ("fonts_list.xml", "config.txt"):
        shutil.copyfile(REPO / "SDCard" / name, card / name)
    shutil.copytree(REPO / "SDCard/fonts", card / "fonts")
    build = scratch / "objects"
    makefile = scratch / "library.mk"
    makefile.write_text(r'''include Makefile
override CXXFLAGS += -DRIBBIT_HOST_I6P=1 -DMAIN_FOLDER=\"$(CARD)\" -include cstdint -include unistd.h
override LDFLAGS += -Wl,--wrap=_ZN10BookViewer11displayPageERK6PageIdb -Wl,--wrap=_ZN6Screen6updateEb -Wl,--wrap=statvfs
ifeq ($(SANITIZE),1)
override CXXFLAGS += -O1 -g1 -fno-omit-frame-pointer -fsanitize=address
override CFLAGS += -O1 -g1 -fno-omit-frame-pointer -fsanitize=address
override LDFLAGS += -fsanitize=address
endif
library-fixture: $(filter-out $(BUILD)/src/main.o,$(OBJS)) $(BUILD)/test/library_host.o
	$(CXX) $^ $(LDFLAGS) -o $(BUILD)/library-fixture
''')
    subprocess.run(["make", "-f", str(makefile), "-j4", "TOUCH_TRIAL=1", f"SANITIZE={int(asan)}",
                    f"BUILD={build}", f"CARD={card}", "library-fixture"], cwd=REPO, check=True)
    env = {**os.environ, "GDK_BACKEND": "broadway", "BROADWAY_DISPLAY": ":1",
           "XDG_RUNTIME_DIR": str(scratch)}
    if asan:
        # GTK and fontconfig keep process-global allocations after the window closes.
        env.setdefault("ASAN_OPTIONS", "detect_leaks=0:halt_on_error=1")
    if screenshots:
        screenshots.mkdir(parents=True, exist_ok=True)
        env["RR_HOST_SCREENS"] = str(screenshots.resolve())
    with subprocess.Popen(["broadwayd", "--unixsocket", str(scratch / "web.sock"), ":1"],
                          env=env) as display:
        try:
            for _ in range(100):
                if (scratch / "web.sock").exists():
                    break
                if display.poll() is not None:
                    raise RuntimeError("GTK display exited during startup")
                time.sleep(0.05)
            phases = ("busy", "", "resume-before-reset", "resume", "after-back", "rich-resume",
                      "rich-interrupt", "rich-after-interruption", "rich-invalid", "panel-resume",
                      "panel-wake", "bad-font")
            for phase in phases:
                if phase == "rich-resume":
                    from resume_probe_fixture import build as build_resume_fixture
                    (card / "books/rr-resume-probe.epub").write_bytes(build_resume_fixture())
                command = [str(build / "library-fixture")]
                if phase:
                    command.append(phase)
                subprocess.run(command, cwd=REPO, env=env, check=True, timeout=180)
        finally:
            display.terminate()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--asan", action="store_true", help="run the same phases with AddressSanitizer")
    parser.add_argument("--screenshots", type=Path, help="write fixture renderer PNGs for the 758 × 1024 portrait display")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="ribbit-library-") as scratch:
        run(Path(scratch), args.screenshots, args.asan)
