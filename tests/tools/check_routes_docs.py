#!/usr/bin/env python3
"""门禁：README 的 API 清单必须覆盖 src/server.cpp 里注册的路由族。

按"族"比对（`/api/` 之后的第一段）：README 用 `{a,b}` 这种分组写法，逐条列不现实，
但**整族漏掉**就是真漏了 —— 例如源码有 `/api/user/alter` 而 README 一字未提 `/api/user`。

判据：
  1. 源码里出现的每一族，README 必须提到；
  2. README 里点名、但源码里根本没有的族，报出来（文档臆造）。
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "src" / "server.cpp"
README = ROOT / "README.md"
ROUTE_RE = re.compile(r"/api/[a-z0-9_]+")


def families(text):
    return set(ROUTE_RE.findall(text))


def main():
    if not SRC.exists() or not README.exists():
        print("FAIL 找不到 src/server.cpp 或 README.md")
        return 1
    src = families(SRC.read_text(encoding="utf-8", errors="replace"))
    doc = families(README.read_text(encoding="utf-8"))

    missing = sorted(src - doc)
    phantom = sorted(doc - src)

    if missing:
        print(f"FAIL README 漏了 {len(missing)} 个路由族：")
        for r in missing:
            print(f"  - {r}")
    if phantom:
        print(f"FAIL README 提到源码里不存在的路由族 {len(phantom)} 个：")
        for r in phantom:
            print(f"  - {r}")
    if missing or phantom:
        return 1
    print(f"OK {len(src)} 个路由族与 README 一致")
    return 0


if __name__ == "__main__":
    sys.exit(main())
