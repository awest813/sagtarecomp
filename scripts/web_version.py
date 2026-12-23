"""Marks a web build's page with the version of the game code it belongs to.

The page asks for ps2web.wasm?v=<version>, an address whose contents never
change, so servers can let browsers keep the file for good. Browsers then also
keep the machine code they made from it: without that, every visit starts with
seconds of slow frames and broken sound while the code is optimized again. And
no page is ever given the code of another build.
"""

import hashlib
import os
import re
import sys

# Minified builds may drop the quotes and turn the attributes around
MARK = re.compile(rb'(?=<meta [^>]*ps2web-version)(<meta [^>]*content=)"?none"?')


def version_of(build_dir):
    digest = hashlib.sha256()
    for name in ("ps2web.wasm", "ps2web.data"):
        with open(os.path.join(build_dir, name), "rb") as f:
            while chunk := f.read(1 << 20):
                digest.update(chunk)
    return digest.hexdigest()[:16]


def stamped_page(build_dir, version=None):
    """The build's page as bytes. A page without the mark still works, but its code is fetched anew."""
    with open(os.path.join(build_dir, "ps2web.html"), "rb") as f:
        page = f.read()
    version = version or version_of(build_dir)
    page, marked = MARK.subn(lambda m: m.group(1) + b'"' + version.encode() + b'"', page, count=1)
    if not marked:
        print("Warning: ps2web.html has no place for its version (built from an older web/shell.html?)", file=sys.stderr)
    return page
