#!/usr/bin/env python3
"""Wine wrapper for the Windows-native MinGW-w64 GCC 8.1 toolchain.

The GCC 8.1 release used for the Windows 7 build is distributed as Windows
executables.  This wrapper lets CMake/Ninja on a Linux host invoke them under
Wine, translating POSIX absolute paths to Wine's Z: drive and keeping the
toolchain DLL directory on WINEPATH.
"""
import os
import shlex
import subprocess
import sys
import tempfile

TOOL_ROOT = os.environ.get("WIN7_TOOL_ROOT", "/tmp/win7tool/mingw64")
WINE = os.environ.get("WINE", "wine")

TOOL_MAP = {
    "x86_64-w64-mingw32-gcc": "gcc.exe",
    "x86_64-w64-mingw32-gcc-8.1.0": "gcc.exe",
    "x86_64-w64-mingw32-g++": "g++.exe",
    "x86_64-w64-mingw32-c++": "g++.exe",
    "x86_64-w64-mingw32-ar": "ar.exe",
    "x86_64-w64-mingw32-ranlib": "ranlib.exe",
    "x86_64-w64-mingw32-windres": "windres.exe",
    "x86_64-w64-mingw32-nm": "nm.exe",
    "x86_64-w64-mingw32-strip": "strip.exe",
    "x86_64-w64-mingw32-objdump": "objdump.exe",
    "x86_64-w64-mingw32-dlltool": "dlltool.exe",
    "x86_64-w64-mingw32-ld": "ld.exe",
    "x86_64-w64-mingw32-as": "as.exe",
}

PATH_PREFIXES = (
    "-I", "-L", "-B", "-isystem", "-iquote", "-idirafter", "-imacros",
    "-include", "-F", "-MF", "-MT", "-MQ", "-o", "--sysroot=",
)


def zpath(p):
    if p.startswith("/") and not p.startswith("//"):
        return "Z:" + p
    return p


def convert_arg(a):
    if not a:
        return a
    if a.startswith("@"):
        return "@" + zpath(a[1:])
    if a.startswith("--sysroot="):
        return a[:len("--sysroot=")] + zpath(a[len("--sysroot="):])
    for pref in PATH_PREFIXES:
        if a.startswith(pref) and len(a) > len(pref):
            val = a[len(pref):]
            if val.startswith("/"):
                return pref + zpath(val)
            return a
    if a.startswith("/"):
        return zpath(a)
    return a


def convert_response_file(path):
    with open(path, "r", encoding="utf-8", errors="surrogateescape") as f:
        tokens = shlex.split(f.read().replace("\\\n", " "))
    tokens = [convert_arg(t) for t in tokens]
    fd, tmp = tempfile.mkstemp(prefix="win7rsp-", suffix=".rsp")
    with os.fdopen(fd, "w", encoding="utf-8") as f:
        f.write(" ".join(shlex.quote(t) for t in tokens))
    return tmp


def main():
    name = os.path.basename(sys.argv[0])
    exe_name = TOOL_MAP.get(name)
    if not exe_name:
        sys.stderr.write("unknown tool wrapper: %s\n" % name)
        return 2
    exe = os.path.join(TOOL_ROOT, "bin", exe_name)
    converted = []
    rsp_files = []
    for a in sys.argv[1:]:
        c = convert_arg(a)
        if c.startswith("@") and len(c) > 1:
            rsp_path = c[1:]
            linux_path = rsp_path[2:] if rsp_path.startswith("Z:") else rsp_path
            if os.path.isfile(linux_path):
                try:
                    tmp = convert_response_file(linux_path)
                    rsp_files.append(tmp)
                    c = "@Z:" + tmp
                except OSError:
                    pass
        converted.append(c)
    # CMake may add the toolchain's own sysroot include dir via -isystem.
    # That moves it ahead of libstdc++ headers and breaks GCC 8.1's
    # #include_next <stdlib.h>; drop it and let GCC use its built-in order.
    filtered = []
    skip_next = False
    sys_inc = ("Z:" + TOOL_ROOT + "/x86_64-w64-mingw32/include").replace("Z://", "Z:/")
    for a in converted:
        if skip_next:
            skip_next = False
            if a.rstrip("/") == sys_inc.rstrip("/"):
                continue
            filtered.extend(["-isystem", a])
            continue
        if a == "-isystem":
            skip_next = True
            continue
        if a.startswith("-isystem") and a[len("-isystem"):].rstrip("/") == sys_inc.rstrip("/"):
            continue
        filtered.append(a)
    if skip_next:
        filtered.append("-isystem")
    converted = filtered
    env = dict(os.environ)
    env.setdefault("WINEPREFIX", os.path.expanduser("~/.wine-uvcat"))
    env.setdefault("WINEDEBUG", "-all")
    env.setdefault("WINEPATH", "Z:" + TOOL_ROOT.replace("/", "\\") + "\\bin")
    try:
        return subprocess.run([WINE, exe] + converted, env=env).returncode
    finally:
        for tmp in rsp_files:
            try:
                os.unlink(tmp)
            except OSError:
                pass


if __name__ == "__main__":
    sys.exit(main())
