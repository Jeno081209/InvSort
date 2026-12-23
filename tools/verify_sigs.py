# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Jeno081209

#!/usr/bin/env python3
"""verify_sigs.py — 构建前强制校验：src/Sig.cpp 里每一条字节模式必须在目标库中
恰好命中一次（UNIQUE）。任何一条 MISSING / AMBIGUOUS 都让构建失败。

用法: python3 tools/verify_sigs.py <libminecraftpe.so>
"""
import re
import sys


def parse_patterns(path):
    src = open(path, encoding="utf-8").read()
    body = src[src.index("kEntries{{"):]
    entries = []
    for m in re.finditer(r'\{Id::(\w+),\s*((?:"[^"]*"\s*)+)\}', body):
        name = m.group(1)
        parts = re.findall(r'"([^"]*)"', m.group(2))
        tokens = " ".join(parts).split()
        entries.append((name, tokens))
    return entries


def matches(data, tokens):
    n = len(tokens)
    mask = bytes(0 if t in ("?", "??") else int(t, 16) for t in tokens)
    wild = bytes(1 if t in ("?", "??") else 0 for t in tokens)
    fixed = [i for i, t in enumerate(tokens) if t not in ("?", "??")]
    if not fixed:
        return []
    first = fixed[0]
    anchor_len = min(8, n - first)
    if any(wild[first + i] for i in range(anchor_len)):
        anchor, off = bytes([mask[first]]), first
    else:
        anchor, off = mask[first:first + anchor_len], first
    hits = []
    i = data.find(anchor)
    while i >= 0:
        s = i - off
        if s >= 0 and s + n <= len(data):
            ok = True
            for k in range(n):
                if not wild[k] and data[s + k] != mask[k]:
                    ok = False
                    break
            if ok:
                hits.append(s)
        i = data.find(anchor, i + 1)
    return hits


def main():
    if len(sys.argv) != 2:
        print(__doc__, file=sys.stderr)
        return 2
    lib = sys.argv[1]
    data = open(lib, "rb").read()
    import os
    sig = "src/engine/Sig.cpp" if os.path.exists("src/engine/Sig.cpp") else "src/Sig.cpp"
    entries = parse_patterns(sig)
    if not entries:
        print("verify_sigs: 没从 src/Sig.cpp 解析出任何模式", file=sys.stderr)
        return 2
    bad = 0
    for name, tokens in entries:
        hits = matches(data, tokens)
        status = "UNIQUE" if len(hits) == 1 else ("MISSING" if not hits else "AMBIGUOUS")
        print(f"  {name:24s} {status:9s} {('0x%x' % hits[0]) if hits else ''}")
        if status != "UNIQUE":
            bad += 1
    if bad:
        print(f"verify_sigs: {bad} 条签名不是唯一命中，拒绝构建", file=sys.stderr)
        return 1
    print(f"verify_sigs: {len(entries)} 条签名全部唯一命中")
    return 0


if __name__ == "__main__":
    sys.exit(main())
