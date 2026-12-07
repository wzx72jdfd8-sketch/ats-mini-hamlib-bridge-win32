#!/usr/bin/env python3
"""Decode atsmini.ico.b64 to atsmini.ico for a local Visual Studio build."""
import base64
from pathlib import Path

root = Path(__file__).resolve().parent
data = base64.b64decode("".join((root / "atsmini.ico.b64").read_text().split()))
(root / "atsmini.ico").write_bytes(data)
print("Wrote", root / "atsmini.ico", f"({len(data)} bytes)")
