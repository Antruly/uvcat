#!/usr/bin/env python3
"""Static checks for the Windows service install feature (issue #164).

Verifies the Inno Setup script, launcher batch file, documentation markers and
(if present) the cross-compiled Windows executables produced by
packaging/windows/build_windows.sh and build_windows_win7.sh.

This script never starts uvcat and never touches any network port.
"""
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

failures = []
passes = 0


def check(name, cond, detail=""):
    global passes
    if cond:
        passes += 1
        print("PASS %s" % name)
    else:
        failures.append((name, detail))
        print("FAIL %s%s" % (name, (": " + detail) if detail else ""))


def read(rel):
    with open(os.path.join(ROOT, rel), "r", encoding="utf-8", errors="replace") as f:
        return f.read()


def check_iss():
    s = read("packaging/windows/uvcat.iss")
    check("iss installservice task",
          re.search(r'Name:\s*"installservice".*Flags:\s*unchecked', s) is not None)
    check("iss installservice description",
          "安装为 Windows 服务（开机自动启动，需要管理员权限）" in s)
    check("iss autostart skipped when service selected",
          "Tasks: autostart and not installservice" in s)
    check("iss postinstall launcher skips service task",
          "uvcat-run.bat" in s and "Tasks: not installservice" in s)
    check("iss code checks WizardIsTaskSelected",
          "WizardIsTaskSelected('installservice')" in s and "CurStepChanged" in s)
    check("iss launches elevated service install",
          "ShellExec('runas'" in s and "--service-install --port 8730 --bind 127.0.0.1" in s)
    check("iss passes web-root and programdata data dir",
          "{app}\\web" in s and "{commonappdata}\\uvcat" in s)
    check("iss uninstall removes service via elevated run",
          "CurUninstallStepChanged" in s and "--service-uninstall" in s and "RegKeyExists" in s)
    check("iss reports failures to user",
          "MsgBox(" in s and "ServiceSetupFailed" in s and "service-setup.log" in s)
    check("iss preserves icon settings",
          "SetupIconFile=uvcat.ico" in s and "MinVersion=6.1sp1" in s)


def check_bat_and_docs():
    bat = read("packaging/windows/uvcat-run.bat")
    check("bat detects running service", "sc query uvcat" in bat and "http://127.0.0.1:8730/" in bat)
    check("bat keeps console launcher path", 'uvcat.exe" --web-root "%~dp0web" %*' in bat)
    notes = read("packaging/windows/WINDOWS-NOTES.txt") + read("packaging/windows/WINDOWS-NOTES-win7.txt")
    for flag in ("--service-install", "--service-uninstall", "--service-run", "%ProgramData%\\uvcat"):
        check("notes document %s" % flag, flag in notes)
    readme = read("README.md") + read("packaging/README.md")
    check("readme documents service task and data dir",
          "安装为 Windows 服务（开机自动启动，需要管理员权限）" in readme and
          "--service-install" in readme and
          "--service-uninstall" in readme and
          "%ProgramData%\\uvcat" in readme)


def objdump_imports(path):
    try:
        out = subprocess.check_output(["objdump", "-p", path], text=True,
                                      stderr=subprocess.DEVNULL)
    except Exception:
        return None
    dlls = re.findall(r"DLL Name:\s*(\S+)", out)
    return out, set(d.lower() for d in dlls)


def check_exe(rel, require_no_win8):
    path = os.path.join(ROOT, rel)
    if not os.path.isfile(path):
        print("SKIP %s (not built)" % rel)
        return
    info = objdump_imports(path)
    check("%s readable by objdump" % rel, info is not None)
    if not info:
        return
    out, dlls = info
    check("%s imports advapi32" % rel, "advapi32.dll" in dlls, str(sorted(dlls)))
    for sym in ("CreateServiceW", "ChangeServiceConfig2W", "StartServiceW",
                "DeleteService", "RegisterServiceCtrlHandlerExW",
                "StartServiceCtrlDispatcherW"):
        check("%s uses %s" % (rel, sym), re.search(r"\b%s\b" % sym, out) is not None)
    if require_no_win8:
        win8 = ("GetSystemTimePreciseAsFileTime", "SetThreadDescription",
                "GetDpiForWindow", "CreateFile2")
        check("%s has no Win8+ imports" % rel,
              not any(w in out for w in win8))
    with open(path, "rb") as f:
        data = f.read()
    pe = int.from_bytes(data[0x3C:0x40], "little")
    nsec = int.from_bytes(data[pe + 6:pe + 8], "little")
    opt = int.from_bytes(data[pe + 20:pe + 22], "little")
    sec = pe + 24 + opt
    has_rsrc = any(data[sec + i * 40:sec + i * 40 + 8].rstrip(b"\0") == b".rsrc"
                   for i in range(nsec))
    check("%s has icon resource section" % rel, has_rsrc)


def main():
    check_iss()
    check_bat_and_docs()
    check_exe("build-win/uvcat.exe", True)
    check_exe("build-win7/uvcat.exe", True)
    print("PASS %d FAIL %d" % (passes, len(failures)))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
