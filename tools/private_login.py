"""Present one reader-issued approval link on the local workstation."""
import atexit
import html
import os
from pathlib import Path
import re
import subprocess
import tempfile
import threading


def show_login(url: bytes):
    """Open a private local page. The URL never enters process arguments or runner output."""
    if not re.fullmatch(rb"https://login\.tailscale\.com/a/[a-zA-Z0-9_-]{1,160}", url):
        raise ValueError("Unexpected reader approval destination.")
    if not (os.getenv("DISPLAY") or os.getenv("WAYLAND_DISPLAY")):
        raise OSError("The private local display is unavailable.")
    runtime = Path(os.environ.get("XDG_RUNTIME_DIR", "/run/user/%d" % os.getuid()))
    meta = runtime.stat()
    if not runtime.is_dir() or meta.st_uid != os.getuid() or meta.st_mode & 0o077:
        raise OSError("The private desktop runtime directory is unavailable.")
    directory = tempfile.TemporaryDirectory(prefix="ribbit-reader-login-", dir=runtime)
    page = Path(directory.name) / "approve.html"
    try:
        with os.fdopen(os.open(page, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "w") as out:
            target = html.escape(url.decode("ascii"), quote=True)
            out.write('<!doctype html><meta charset="utf-8"><meta name="referrer" content="no-referrer">'
                      '<meta name="robots" content="noindex,nofollow"><title>RibbitReader approval</title>'
                      '<style>body{font:1.125rem/1.5 Inter,Roboto,sans-serif;max-width:35em;'
                      'margin:8vh auto;padding:0 1.5rem}a{font-weight:600}</style>'
                      '<h1>Approve this RibbitReader</h1><p>Choose your home tailnet and '
                      '<code>tag:ribbitreader</code>. The reading identity is <code>ribbit-reader</code>. '
                      'The separate <code>ribbit-reader-check</code> identity expires during the test.</p>'
                      f'<p><a rel="noreferrer" href="{target}">Open Tailscale approval</a></p>')
        subprocess.Popen(["xdg-open", str(page)], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                         stderr=subprocess.DEVNULL, start_new_session=True)
    except BaseException:
        directory.cleanup()
        raise
    atexit.register(directory.cleanup)
    expiry = threading.Timer(180, directory.cleanup)
    expiry.daemon = True
    expiry.start()
    return directory.cleanup
