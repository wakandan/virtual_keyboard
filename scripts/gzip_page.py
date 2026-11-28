"""Gzip the web page for embedding in the firmware (deterministic output)."""
import gzip
import sys

src, dst = sys.argv[1], sys.argv[2]
with open(src, "rb") as f:
    data = f.read()
with open(dst, "wb") as f:
    f.write(gzip.compress(data, compresslevel=9, mtime=0))
print(f"page: {len(data)} bytes -> {dst} ({len(gzip.compress(data, 9, mtime=0))} gzipped)")
