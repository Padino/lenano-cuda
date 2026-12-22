#!/usr/bin/env python3
"""Parse a (possibly remote) GGUF header without downloading the tensor data.

Fetches the first N bytes of a GGUF via HTTP Range (growing until the header fits),
parses KV metadata + tensor infos, and emits JSON with per-tensor type/shape/bytes/offset.
Pure stdlib (no numpy). Used by Lenano docs/MODEL_AND_MATH_AUDIT.md.

usage: gguf_remote_header.py <url-or-path> [out.json]
"""
import json, struct, sys, urllib.request

QK_K = 256
# type id -> (name, block_elems, block_bytes)  (from gguf-py/gguf/constants.py GGML_QUANT_SIZES)
T = {
    0: ("F32", 1, 4), 1: ("F16", 1, 2), 2: ("Q4_0", 32, 18), 3: ("Q4_1", 32, 20),
    6: ("Q5_0", 32, 22), 7: ("Q5_1", 32, 24), 8: ("Q8_0", 32, 34), 9: ("Q8_1", 32, 36),
    10: ("Q2_K", 256, 2 + 2 + QK_K // 16 + QK_K // 4), 11: ("Q3_K", 256, 2 + QK_K // 4 + QK_K // 8 + 12),
    12: ("Q4_K", 256, 2 + 2 + QK_K // 2 + 12), 13: ("Q5_K", 256, 2 + 2 + QK_K // 2 + QK_K // 8 + 12),
    14: ("Q6_K", 256, 2 + QK_K // 2 + QK_K // 4 + QK_K // 16), 15: ("Q8_K", 256, 4 + QK_K + QK_K // 8),
    16: ("IQ2_XXS", 256, 2 + QK_K // 4), 17: ("IQ2_XS", 256, 2 + QK_K // 4 + QK_K // 32),
    18: ("IQ3_XXS", 256, 2 + QK_K // 4 + QK_K // 8), 19: ("IQ1_S", 256, 2 + QK_K // 8 + QK_K // 16),
    20: ("IQ4_NL", 32, 18), 21: ("IQ3_S", 256, 2 + QK_K // 4 + QK_K // 8 + QK_K // 32 + 4),
    22: ("IQ2_S", 256, 2 + QK_K // 4 + QK_K // 16), 23: ("IQ4_XS", 256, 2 + 2 + QK_K // 2 + QK_K // 64),
    24: ("I8", 1, 1), 25: ("I16", 1, 2), 26: ("I32", 1, 4), 27: ("I64", 1, 8), 28: ("F64", 1, 8),
    29: ("IQ1_M", 256, QK_K // 8 + QK_K // 16 + QK_K // 32), 30: ("BF16", 1, 2),
    34: ("TQ1_0", 256, 2 + 4 * 13), 35: ("TQ2_0", 256, 2 + 64), 39: ("MXFP4", 32, 17),
    40: ("NVFP4", 64, 36), 41: ("Q1_0", 128, 18), 42: ("Q2_0", 64, 18), 43: ("F8_E4M3", 1, 1),
    143: ("PTQ1_0", 128, 28),
}


class Need(Exception):
    pass


class R:
    def __init__(self, b):
        self.b, self.o = b, 0

    def take(self, n):
        if self.o + n > len(self.b):
            raise Need()
        v = self.b[self.o:self.o + n]
        self.o += n
        return v

    def u(self, fmt):
        s = struct.calcsize(fmt)
        return struct.unpack("<" + fmt, self.take(s))[0]

    def s(self):
        return self.take(self.u("Q")).decode("utf-8", "replace")


SC = {0: "B", 1: "b", 2: "H", 3: "h", 4: "I", 5: "i", 6: "f", 7: "?", 10: "Q", 11: "q", 12: "d"}


def val(r, t):
    if t in SC:
        return r.u(SC[t])
    if t == 8:
        return r.s()
    if t == 9:
        et, n = r.u("I"), r.u("Q")
        if et in SC and n > 64:  # skip big numeric arrays (keep length only)
            r.take(struct.calcsize(SC[et]) * n)
            return {"_array": SC[et], "len": n}
        items = [val(r, et) for _ in range(n)]
        if et == 8 and n > 64:
            return {"_array": "str", "len": n}
        return items
    raise ValueError(f"bad kv type {t}")


def parse(b):
    r = R(b)
    if r.take(4) != b"GGUF":
        raise ValueError("not gguf")
    ver, nt, nkv = r.u("I"), r.u("Q"), r.u("Q")
    kv = {}
    for _ in range(nkv):
        k = r.s()
        t = r.u("I")
        v = val(r, t)
        if isinstance(v, str) and len(v) > 400:
            v = v[:200] + f"...<{len(v)} chars>"
        kv[k] = v
    tensors = []
    for _ in range(nt):
        name = r.s()
        nd = r.u("I")
        dims = [r.u("Q") for _ in range(nd)]
        tt = r.u("I")
        off = r.u("Q")
        tn, be, bb = T.get(tt, (f"T{tt}", 1, 0))
        ne = 1
        for d in dims:
            ne *= d
        tensors.append({"name": name, "type": tn, "dims": dims, "n_el": ne,
                        "bytes": ne // be * bb, "offset": off})
    align = kv.get("general.alignment", 32)
    data_start = (r.o + align - 1) // align * align
    return {"version": ver, "n_tensors": nt, "n_kv": nkv, "header_bytes": r.o,
            "data_start": data_start, "kv": kv, "tensors": tensors}


def fetch(src, n):
    if src.startswith("http"):
        req = urllib.request.Request(src, headers={"Range": f"bytes=0-{n - 1}", "User-Agent": "lenano-audit"})
        with urllib.request.urlopen(req, timeout=120) as f:
            return f.read()
    with open(src, "rb") as f:
        return f.read(n)


def main():
    src = sys.argv[1]
    n = 8 << 20
    while True:
        b = fetch(src, n)
        try:
            out = parse(b)
            break
        except Need:
            if len(b) < n:
                raise
            n *= 2
    out["source"] = src
    js = json.dumps(out, indent=1)
    if len(sys.argv) > 2:
        open(sys.argv[2], "w").write(js)
    else:
        print(js)


if __name__ == "__main__":
    main()
