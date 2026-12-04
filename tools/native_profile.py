"""Read the reader's private catalog address without putting it in command arguments or logs."""
from dataclasses import dataclass, field
import ipaddress
import json
import os
from pathlib import Path
import re
import stat
from urllib.parse import urlsplit


@dataclass(frozen=True)
class NativeProfile:
    origin: str = field(repr=False)
    peer: str = field(repr=False)
    url: str = field(repr=False)


def load_native_profile(path: Path) -> NativeProfile:
    flags = os.O_RDONLY | os.O_CLOEXEC | os.O_NOFOLLOW | os.O_NONBLOCK
    with os.fdopen(os.open(path, flags), "rb") as stream:
        meta = os.fstat(stream.fileno())
        if (not stat.S_ISREG(meta.st_mode) or meta.st_uid != os.getuid() or meta.st_mode & 0o077
                or not 0 < meta.st_size <= 8192):
            raise ValueError("Expected a private reader profile owned by the current user.")
        data = stream.read(8193)
    try:
        profile = json.loads(data)
        origin, peer, path = (profile[k] for k in ("https_origin", "peer_ipv4", "opds_path"))
        if not all(isinstance(v, str) and v.isascii() for v in (origin, peer, path)):
            raise ValueError
        # Require an origin and a separate absolute path. Never resolve a second authority.
        parts = urlsplit(origin)
        host = parts.hostname or ""
        label = r"[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?"
        if (not re.fullmatch(rf"{label}(?:\.{label})+", host) or len(host) > 253
                or origin.lower() not in ("https://" + host, "https://" + host + ":443")
                or host.rsplit(".", 1)[1].isdigit() or not path.startswith("/") or path.startswith("//")
                or "\\" in path or "#" in path or any(not 33 <= ord(c) <= 126 for c in path)
                or len(origin) + len(path) > 768):
            raise ValueError
        if ipaddress.IPv4Address(peer) not in ipaddress.IPv4Network("100.64.0.0/10"):
            raise ValueError
    except (KeyError, TypeError, ValueError, UnicodeError):
        raise ValueError("Invalid private catalog profile.") from None
    return NativeProfile(origin, peer, origin + path)
