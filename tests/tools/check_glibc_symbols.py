#!/usr/bin/env python3
"""检查产物依赖的 glibc 符号版本，挡住「本机编译、老设备跑不起来」。

数据库工具经常要装到老发行版上（CentOS 7 = glibc 2.17、Debian 10 = 2.28、
Ubuntu 18.04 = 2.27）。本机编出来的二进制只要引用了更新的符号，目标机就是
`version `GLIBC_2.28' not found` 直接不启动。

用法：
    tests/tools/check_glibc_symbols.py build/uvcat [--max 2.17]
退出码：0 通过；1 超限；2 用法/文件问题。
"""
import argparse
import re
import subprocess
import sys

SYMBOL_RE = re.compile(r'GLIBC_(\d+)\.(\d+)')


def required_versions(path):
    out = subprocess.run(['objdump', '-T', path], capture_output=True, text=True)
    if out.returncode != 0:
        print('objdump 失败：' + out.stderr.strip(), file=sys.stderr)
        sys.exit(2)
    vers = set()
    for m in SYMBOL_RE.finditer(out.stdout):
        vers.add((int(m.group(1)), int(m.group(2))))
    return vers


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('binary')
    ap.add_argument('--max', default='2.17',
                    help='允许的最高 glibc 版本（默认 2.17 = CentOS 7）')
    a = ap.parse_args()

    lim = tuple(int(x) for x in a.max.split('.'))
    vers = required_versions(a.binary)
    if not vers:
        print('没有找到 GLIBC_* 符号引用（静态链接？）')
        return 0

    top = max(vers)
    print('依赖的 glibc 符号版本：' +
          ', '.join('GBLIC_%d.%d' % v if False else 'GLIBC_%d.%d' % v for v in sorted(vers)))
    print('最高：GLIBC_%d.%d' % top)
    if top > lim:
        over = [v for v in sorted(vers) if v > lim]
        print('超限：%s（上限 GLIBC_%d.%d）' % (
            ', '.join('GLIBC_%d.%d' % v for v in over), lim[0], lim[1]), file=sys.stderr)
        print('处置：用老基线镜像构建（如 ubuntu:18.04 / centos:7 的 gcc 工具链），'
              '或去掉对更新符号的用法。', file=sys.stderr)
        return 1
    print('通过：最高符号不高于 GLIBC_%d.%d' % lim)
    return 0


if __name__ == '__main__':
    sys.exit(main())
