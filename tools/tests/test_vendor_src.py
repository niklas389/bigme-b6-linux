#!/usr/bin/env python3
"""Self-test for tools/vendor_src.sh (no network): pin table format, and the pins match docs/vendor-sources.md."""
import os
import re
import subprocess

R = os.path.join(os.path.dirname(__file__), "..", "..")
out = subprocess.run(["sh", os.path.join(R, "tools/vendor_src.sh"), "--self-test"], capture_output=True, text=True)
assert out.returncode == 0 and "self-test OK" in out.stdout, out
pins = re.findall(r"^\S+ \S+ ([0-9a-f]{40}) ", open(os.path.join(R, "tools/vendor_src.sh")).read(), re.M)
doc = open(os.path.join(R, "docs/vendor-sources.md")).read()
assert len(pins) == 3 and all(p[:12] in doc for p in pins), pins
print("vendor_src self-test OK")
