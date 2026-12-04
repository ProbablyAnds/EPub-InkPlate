#!/usr/bin/env python3
"""Run adapter, key lifecycle and bounded socket tests against the local pinned client."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
APP = HERE.parents[1]
sys.path.insert(0, str(APP / "tools"))
from stage_microlink import stage


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("microlink_repo", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="rr-tunnel-host-") as base:
        out = Path(base)
        component = out / "microlink"
        stage(args.microlink_repo, component)
        fake = out / "include"
        # These platform declarations are provided by host_shim.h. Leave
        # MicroLink's real public configuration and function headers intact.
        for name in ["esp_err.h", "microlink_internal.h", "ml_filter.h", "esp_random.h", "esp_timer.h",
                     "mbedtls/platform_util.h", "mbedtls/sha256.h", "nvs.h", "cJSON.h", "lwip/netif.h",
                     "freertos/FreeRTOS.h", "freertos/task.h", "reader_paths.hpp", "controllers/clock.hpp"]:
            path = fake / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.touch()
        crypto = component / "components/wireguard_lwip/src/crypto/refc"
        flags = ["-g", "-I", str(fake), "-I", str(component / "include"), "-I", str(component / "src"), "-I", str(crypto),
                 "-I", str(APP / "src"), "-include", str(HERE / "host_shim.h"),
                 "-DRR_HAS_MICROLINK=1", "-DEPUB_INKPLATE_BUILD=1", "-DINKPLATE_6PLUS=1",
                 "-DCONFIG_ML_PACKET_FILTER_ENFORCE=1", "-DCONFIG_ML_DERP_VERIFY_CERT=1",
                 "-DCONFIG_MBEDTLS_CERTIFICATE_BUNDLE=1", "-DCONFIG_ML_MAX_PEERS=1"]
        # Compile the actual identity implementation and caller-bounded I/O
        # from the integration sources. Host WireGuard underlay is not started.
        for src in [component / "src/rr_reader.c", component / "src/rr_relay.c",
                    component / "src/nacl_box.c", component / "src/rr_tcp.inc"]:
            subprocess.run(["cc", "-std=gnu11", *flags, "-x", "c", "-c", str(src),
                            "-o", str(out / (src.stem + ".o"))], check=True)
        subprocess.run(["cc", "-O2", "-c", str(crypto / "x25519.c"), "-o", str(out / "x25519.o")], check=True)
        subprocess.run(["c++", "-std=c++23", *flags, str(HERE / "host.cpp"),
                        str(APP / "src/controllers/native_tunnel.cpp"), *map(str, sorted(out.glob("*.o"))),
                        "-lcrypto", "-lcjson", "-o", str(out / "run")], check=True)
        subprocess.run([out / "run"], check=True, timeout=15)


if __name__ == "__main__":
    main()
