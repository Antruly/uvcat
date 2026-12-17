#!/usr/bin/env python3
"""本机验收脚本的测试凭据读取（避免把口令硬编码进仓库）。

优先级：
  1. 环境变量（CI 用 GitHub Actions 动态生成后写入 GITHUB_ENV）；
  2. 未入库的本地文件 tests/fixtures/credentials.env（KEY=VALUE 每行一条，
     已加入 .gitignore；也可用 UVCAT_TEST_CREDENTIALS 指定路径）。
"""
import os

_REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
_LOADED = False


def _load_file():
    global _LOADED
    if _LOADED:
        return
    _LOADED = True
    path = os.environ.get(
        "UVCAT_TEST_CREDENTIALS",
        os.path.join(_REPO, "tests", "fixtures", "credentials.env"))
    try:
        with open(path, "r", encoding="utf-8") as f:
            for line in f:
                line = line.strip()
                if not line or line.startswith("#") or "=" not in line:
                    continue
                k, v = line.split("=", 1)
                k = k.strip()
                v = v.strip()
                if len(v) >= 2 and v[0] == v[-1] and v[0] in ("'", '"'):
                    v = v[1:-1]
                os.environ.setdefault(k, v)
    except OSError:
        pass


def cred(key):
    """返回测试凭据；环境变量优先，其次本地 credentials.env。"""
    if key not in os.environ:
        _load_file()
    val = os.environ.get(key)
    if val is None:
        raise RuntimeError(
            "缺少测试凭据 " + key +
            "：请设置环境变量或在 tests/fixtures/credentials.env 中配置")
    return val
