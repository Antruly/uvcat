#!/usr/bin/env python3
"""验收脚本运行环境：为本机 uvcat API 请求自动附加本地登录令牌。

只影响通过 `PYTHONPATH=scripts` 启动的测试脚本；不修改产品代码。
优先级：UVCAT_TEST_TOKEN 环境变量（CI 在启动服务后用 local-login 获取）；
未设置时在首次请求时自动调用 /api/auth/local-login（仅本机回环允许）。
/api/auth/* 路径不自动附加，便于测试认证流程本身。
"""
import json
import os
import urllib.error
import urllib.parse
import urllib.request

_API = os.environ.get("UVCAT_API", "http://127.0.0.1:8730").rstrip("/")
_API_HOST = urllib.parse.urlparse(_API).netloc
_TOKEN = os.environ.get("UVCAT_TEST_TOKEN", "").strip()
_ORIG_URLOPEN = urllib.request.urlopen
_PATCHED = False


def _ensure_token(force=False):
    global _TOKEN
    if force:
        _TOKEN = ""
    if _TOKEN or os.environ.get("UVCAT_TEST_NO_AUTH") == "1":
        return _TOKEN
    try:
        req = urllib.request.Request(
            _API + "/api/auth/local-login",
            data=b"{}",
            headers={"Content-Type": "application/json"},
            method="POST",
        )
        with _ORIG_URLOPEN(req, timeout=5) as resp:
            _TOKEN = (json.loads(resp.read().decode("utf-8")) or {}).get("token", "")
    except Exception:
        _TOKEN = ""
    return _TOKEN


def _needs_auth(url):
    try:
        p = urllib.parse.urlparse(url)
    except Exception:
        return False
    if p.netloc != _API_HOST:
        return False
    path = p.path or "/"
    if path.startswith("/api/auth/"):
        return False
    return True


def _wrap_request(req, force_token=None):
    if _needs_auth(req.full_url):
        if force_token is not None:
            req.remove_header("Authorization")
            req.add_header("Authorization", "Bearer " + force_token)
        elif not req.has_header("Authorization"):
            tok = _ensure_token()
            if tok:
                req.add_header("Authorization", "Bearer " + tok)
    return req


def _patched_urlopen(url, *args, **kwargs):
    had_explicit_auth = isinstance(url, urllib.request.Request) and url.has_header("Authorization")
    injected = False
    if isinstance(url, urllib.request.Request):
        if _needs_auth(url.full_url) and not url.has_header("Authorization"):
            tok = _ensure_token()
            if tok:
                url.add_header("Authorization", "Bearer " + tok)
                injected = True
    elif isinstance(url, str) and _needs_auth(url):
        tok = _ensure_token()
        headers = {}
        if tok:
            headers["Authorization"] = "Bearer " + tok
            injected = True
        url = urllib.request.Request(url, headers=headers)
    try:
        return _ORIG_URLOPEN(url, *args, **kwargs)
    except urllib.error.HTTPError as e:
        # 服务重启后旧本地令牌失效：重新 local-login 并重试一次
        # （脚本自己显式携带 Authorization 的认证用例不干预）
        if e.code == 401 and not had_explicit_auth and isinstance(url, urllib.request.Request):
            newtok = _ensure_token(force=True)
            if newtok:
                _wrap_request(url, force_token=newtok)
                return _ORIG_URLOPEN(url, *args, **kwargs)
        raise


if not _PATCHED:
    urllib.request.urlopen = _patched_urlopen
    _PATCHED = True
