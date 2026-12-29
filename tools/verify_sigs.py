# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Jeno081209

#!/usr/bin/env python3
"""verify_sigs.py — 构建前强制校验。

src/engine/Sig.cpp 有两张表：
  · kEntries  —— 26.62 / 26.66 主表（6 条）
  · kAlt2670  —— 26.70 专用替代表（UpdateTransactions / CopyItemStackBase 2 条）

语义（与运行时 resolveAll 一致，整表切换，不做逐条 fallback）：
  · 若 26.70 替代表两条都在目标库唯一命中 -> 认定 26.70：
      替代表两条必须 UNIQUE；主表中被替换的两条不再要求命中；
      其余主表条目必须 UNIQUE。
  · 否则 -> 旧构建：
      主表 6 条必须全部 UNIQUE；替代表必须 0 命中（防止指纹误触发）。

用法: python3 tools/verify_sigs.py <libminecraftpe.so>
"""
import re
import sys


def parse_tables(path):
    src = open(path, encoding="utf-8").read()
    alts = []
    if "kAlt2670{{" in src:
        head = src.index("kAlt2670{{")
        tail = src.index("}};", head)
        for m in re.finditer(r'\{Id::(\w+),\s*((?:"[^"]*"\s*)+)\}', src[head:tail]):
            alts.append((m.group(1), " ".join(re.findall(r'"([^"]*)"', m.group(2))).split()))
    body = src[src.index("kEntries{{"):]
    entries = [(m.group(1), " ".join(re.findall(r'"([^"]*)"', m.group(2))).split())
               for m in re.finditer(r'\{Id::(\w+),\s*((?:"[^"]*"\s*)+)\}', body)]
    return alts, entries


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


def status_of(data, tokens):
    hits = matches(data, tokens)
    if len(hits) == 1:
        return "UNIQUE", hits[0]
    return ("MISSING" if not hits else "AMBIGUOUS"), (hits[0] if hits else None)


def main():
    if len(sys.argv) != 2:
        print(__doc__, file=sys.stderr)
        return 2
    lib = sys.argv[1]
    data = open(lib, "rb").read()
    sig = "src/engine/Sig.cpp"
    alts, entries = parse_tables(sig)
    if not entries:
        print("verify_sigs: 没从 src/engine/Sig.cpp 解析出任何模式", file=sys.stderr)
        return 2

    alt_res = [(name, status_of(data, toks)) for name, toks in alts]
    is2670 = bool(alt_res) and all(st == "UNIQUE" for _, (st, _) in alt_res)
    print(f"  build: {'26.70 (alt 指纹命中)' if is2670 else '26.62/26.66 (主表)'}")

    bad = 0
    for name, toks in alts:
        st, addr = status_of(data, toks)
        if is2670:
            print(f"  alt_{name:22s} {st:9s} {'0x%x' % addr if addr else ''}")
            if st != "UNIQUE":
                bad += 1
        else:
            # 旧构建：替代表必须 0 命中，否则指纹会误触发整表切换
            if st != "MISSING":
                print(f"  alt_{name:22s} {st:9s} (旧构建上不应命中)")
                bad += 1
    alt_names = {name for name, _ in alts}
    for name, toks in entries:
        if is2670 and name in alt_names:
            continue  # 26.70 上由替代表替换，旧模式不解析、不要求命中
        st, addr = status_of(data, toks)
        print(f"  {name:26s} {st:9s} {'0x%x' % addr if addr else ''}")
        if st != "UNIQUE":
            bad += 1
    if bad:
        print(f"verify_sigs: {bad} 条签名不满足语义，拒绝构建", file=sys.stderr)
        return 1
    if is2670:
        print(f"verify_sigs: 26.70 替代表 {len(alts)} 条 UNIQUE + 主表其余 {len(entries) - len(alts)} 条 UNIQUE")
    else:
        print(f"verify_sigs: {len(entries)} 条签名全部唯一命中，替代表 0 命中")
    return 0


if __name__ == "__main__":
    sys.exit(main())
