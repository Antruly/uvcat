#!/usr/bin/env python3
"""
nb3-probe.py —— .nb3 备份文件格式探测

用途：在拿到一个真实的 .nb3 样本后，用它快速判断格式结构。
它**不解析内容**，只做取证式分析：魔数、压缩特征、字符串、结构分块。

用法：
  python3 nb3-probe.py <file.nb3>
"""
import sys, os, struct, zlib, gzip, io, re, hashlib

KNOWN_MAGICS = {
    b'PK\x03\x04': 'ZIP',
    b'\x1f\x8b': 'gzip',
    b'SQLite format 3\x00': 'SQLite',
    b'\xfd7zXZ\x00': 'xz',
    b'\x28\xb5\x2f\xfd': 'zstd',
    b'BZh': 'bzip2',
    b'7z\xbc\xaf\x27\x1c': '7z',
    b'\x04\x22\x4d\x18': 'lz4',
}

def entropy(data):
    if not data: return 0.0
    import collections, math
    c = collections.Counter(data)
    n = len(data)
    return -sum((v/n) * math.log2(v/n) for v in c.values())

def probe(path):
    data = open(path, 'rb').read()
    print(f"文件: {path}")
    print(f"大小: {len(data)} 字节  ({len(data)/1024/1024:.2f} MB)")
    print(f"SHA256: {hashlib.sha256(data).hexdigest()}")
    print()

    head = data[:64]
    print("前 64 字节 (hex):")
    for i in range(0, 64, 16):
        chunk = head[i:i+16]
        hexs = ' '.join(f'{b:02x}' for b in chunk)
        asc = ''.join(chr(b) if 32 <= b < 127 else '.' for b in chunk)
        print(f"  {i:04x}  {hexs:<48}  {asc}")
    print()

    print("魔数识别:")
    found = False
    for magic, name in KNOWN_MAGICS.items():
        if data.startswith(magic):
            print(f"  ✅ {name}")
            found = True
    if not found:
        print("  ❓ 未匹配常见容器格式 → 可能是私有格式")
        # 试试跳过可能的头部
        for off in (4, 8, 16, 32, 64, 128, 256, 512):
            if off >= len(data): break
            for magic, name in KNOWN_MAGICS.items():
                if data[off:off+len(magic)] == magic:
                    print(f"  → 偏移 {off} 处发现 {name}（可能是「头部 + 容器」）")
    print()

    # 熵
    e_head = entropy(data[:4096])
    e_all = entropy(data)
    print(f"熵: 前 4KB={e_head:.3f}, 全文件={e_all:.3f}")
    print("  (接近 8.0 = 压缩或加密；约 4-6 = 结构化文本)")
    print()

    # 尝试 zlib 解压
    for off in (0, 2, 4, 8, 16, 32):
        if off >= len(data): break
        try:
            d = zlib.decompressobj().decompress(data[off:])
            if d:
                print(f"zlib 解压成功 @偏移 {off}，解出 {len(d)} 字节")
                print(f"  解出内容前 128 字节: {d[:128]!r}")
                break
        except Exception:
            pass

    # 字符串提取
    print("可疑字符串（长度 >= 6，前 30 条）:")
    strs = re.findall(rb'[\x20-\x7e]{6,}', data)
    seen = set()
    count = 0
    for s in strs:
        t = s.decode('latin-1')
        if t in seen: continue
        seen.add(t)
        if re.search(r'(?i)(backup|参考实现|version|password|table|schema|sql|nb3)', t):
            print(f"  {t[:100]}")
            count += 1
            if count >= 30: break
    if count == 0:
        print("  (未找到明显线索字符串 —— 可能整体加密)")

    # 尾部
    print()
    print("末 32 字节 (hex):")
    tail = data[-32:]
    print("  " + ' '.join(f'{b:02x}' for b in tail))
    print(f"  ASCII: {''.join(chr(b) if 32 <= b < 127 else '.' for b in tail)}")

if __name__ == '__main__':
    if len(sys.argv) != 2:
        print(__doc__)
        sys.exit(1)
    probe(sys.argv[1])
