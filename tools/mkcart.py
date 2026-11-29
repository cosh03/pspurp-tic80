#!/usr/bin/env python3
"""mkcart.py <code.lua> <out.tic>: a minimal .tic cart (code chunk only; TIC-80 gives it the default palette)."""
import struct, sys
code = open(sys.argv[1], 'rb').read()
assert len(code) < 65536
open(sys.argv[2], 'wb').write(struct.pack('<BHB', 5, len(code), 0) + code)
