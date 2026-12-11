#!/usr/bin/env python3
"""Look inside an order log from the host.

    olog.py disk.img                      summary
    olog.py disk.img --events out.bin     the event stream, to compare with the Linux build
    olog.py disk.img --orders out.bin     the order stream
"""
import argparse
import zj

ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument("image")
ap.add_argument("--events")
ap.add_argument("--orders")
ap.add_argument("--no-crc", action="store_true", help="skip checksums; for huge logs that will be compared anyway")
a = ap.parse_args()
out = {zj.EVENTS: open(a.events, "wb") if a.events else None, zj.ORDERS: open(a.orders, "wb") if a.orders else None}
count, size = {}, {}
for seq, kind, payload in zj.read_log(a.image, not a.no_crc):
    count[kind] = count.get(kind, 0) + 1
    size[kind] = size.get(kind, 0) + len(payload)
    if out.get(kind):
        out[kind].write(payload)
for kind, name in ((zj.ORDERS, "orders"), (zj.EVENTS, "events"), (zj.DIGEST, "digest")):
    print(f"{name}: {count.get(kind, 0)} records, {size.get(kind, 0)} bytes")
