#!/usr/bin/env python3
"""Independent ITCH 5.0 decoder for cross-checking `itch_replay --crosscheck`.

Deliberately written from the spec, not from src/itch.hpp: separate offsets,
separate book model (dict of live orders), separate formatting. Outputs the
same line format so the two can be diffed.

Container auto-detection mirrors the C++ side:
    raw    — concatenated messages      (first byte is a known type)
    prefix — [u16 BE length][message]   (emi.nasdaq.com samples)

Symbol interning also mirrors book.hpp: a symbol is interned by its first add
and stays listed (as `- 0 - 0`) even when all its orders are gone.

    itch_replay tests/data/sample.itch --max-msgs 2000000 --crosscheck > /tmp/cc.txt
    python3 tools/crosscheck.py tests/data/sample.itch 2000000 > /tmp/py.txt
    diff /tmp/cc.txt /tmp/py.txt
"""
import struct
import sys

LEN = {ord(t): n for t, n in {
    'S': 12, 'R': 39, 'H': 25, 'Y': 20, 'L': 26, 'V': 35, 'W': 12, 'K': 28,
    'J': 35, 'h': 21, 'A': 36, 'F': 40, 'E': 31, 'C': 36, 'X': 23, 'D': 19,
    'U': 35, 'P': 44, 'Q': 40, 'B': 19, 'I': 50, 'N': 20}.items()}
MAX_LEN = 64  # largest message is 50 bytes; 64 is a safe read multiple


def main(path: str, limit: int) -> None:
    with open(path, 'rb') as f:
        data = f.read(limit * MAX_LEN)  # enough bytes for `limit` messages

    prefix_mode = len(data) > 0 and data[0] not in LEN
    orders = {}   # ref -> [stock(bytes8), side(bytes1), shares, price]
    seen = set()  # interned symbols (mirrors sym_ids_)
    counts = {}
    off = 0
    msgs = 0
    while off < len(data) and msgs < limit:
        if prefix_mode:
            if off + 2 > len(data):
                break
            declared = (data[off] << 8) | data[off + 1]
            if off + 2 + declared > len(data):
                break
            t = data[off + 2]
            L = LEN.get(t)
            if L is None or L != declared:  # resync by declared length
                off += 2 + declared
                continue
            msg_at = off + 2
            off += 2 + declared
        else:
            t = data[off]
            L = LEN.get(t)
            if L is None or off + L > len(data):
                break
            msg_at = off
            off += L

        if t in (ord('A'), ord('F')):
            ref, side, shares, stock, price = struct.unpack_from('>QcI8sI', data, msg_at + 11)
            seen.add(stock)
            orders[ref] = [stock, side, shares, price]
        elif t in (ord('E'), ord('C')):
            ref, shares = struct.unpack_from('>QI', data, msg_at + 11)
            o = orders[ref]
            o[2] -= shares
            if o[2] == 0:
                del orders[ref]
        elif t == ord('X'):
            ref, shares = struct.unpack_from('>QI', data, msg_at + 11)
            o = orders[ref]
            o[2] -= shares
            if o[2] == 0:
                del orders[ref]
        elif t == ord('D'):
            (ref,) = struct.unpack_from('>Q', data, msg_at + 11)
            del orders[ref]
        elif t == ord('U'):
            orig, new, shares, price = struct.unpack_from('>QQII', data, msg_at + 11)
            o = orders.pop(orig)
            orders[new] = [o[0], o[1], shares, price]
        counts[t] = counts.get(t, 0) + 1
        msgs += 1

    print(f"msgs {msgs}")
    for t in sorted(counts):
        print(f"type {chr(t)} {counts[t]}")

    agg = {}  # stock -> {0: {price: shares}, 1: {...}}
    for stock, side, shares, price in orders.values():
        d = agg.setdefault(stock, ({}, {}))
        m = d[0] if side == b'B' else d[1]
        m[price] = m.get(price, 0) + shares

    def px(p):
        return f"{p / 10000:.4f}" if p is not None else "-"

    for stock in sorted(seen):
        bids, asks = agg.get(stock, ({}, {}))
        bp = max(bids) if bids else None
        ap = min(asks) if asks else None
        bs = bids[bp] if bp is not None else 0
        as_ = asks[ap] if ap is not None else 0
        print(f"top {stock.decode('ascii'):8} {px(bp)} {bs} {px(ap)} {as_}")


if __name__ == '__main__':
    main(sys.argv[1], int(sys.argv[2]))
