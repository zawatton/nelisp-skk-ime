"""Read-only, bounded candidate HWND and state-mirror metadata capture.

Use --pipe default for the unsuffixed production mirror. A full private pipe
name uses the host's sanitized suffix. No process is launched, stopped or sent
input/control messages. The capture does not diagnose a defect by itself.
"""
import argparse
import ctypes as c
from ctypes import wintypes as w
import json
from pathlib import Path
import re
import time
import winreg

MODES = {"hiragana", "katakana", "jisx0201", "latin", "wide-latin", "abbrev",
         "candidate", "preedit", "registration", "provider-preview"}

def mirror_name(pipe):
    return "Local\\ddskk-ime-state-v1" + ("" if pipe == "default" else "-" + pipe.replace("\\", "_").replace("/", "_"))


def state_metadata(raw):
    fields = raw.split(b"\0", 1)[0].split(b" ")
    if len(fields) < 8 or fields[0] != b"STATE" or not re.fullmatch(rb"[a-z][a-z0-9-]{0,31}", fields[1]):
        raise ValueError("Invalid state envelope")
    mode = fields[1].decode("ascii")
    return {"mode": mode if mode in MODES else "unknown",
            "candidate_count": 0 if fields[7] == b"-" else fields[7].count(b",") + 1}


def client_metadata(key, pid):
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, key + "\\Clients\\" + str(pid)) as handle:
            before = winreg.QueryValueEx(handle, "revision")[0]
            values = {name: winreg.QueryValueEx(handle, name)[0] for name in ("mode", "open", "composing")}
            after = winreg.QueryValueEx(handle, "revision")[0]
        if not isinstance(before, int) or before & 1 or before != after:
            return {"status": "UNKNOWN", "reason": "unstable client revision"}
        if not isinstance(values["mode"], str) or not re.fullmatch(r"[a-z][a-z0-9-]{0,31}", values["mode"]):
            return {"status": "UNKNOWN", "reason": "invalid client mode"}
        if values["mode"] not in MODES:
            values["mode"] = "unknown"
        if not all(isinstance(values[name], int) for name in ("open", "composing")):
            return {"status": "UNKNOWN", "reason": "invalid client flags"}
        return {"status": "OK", "revision": before, **values}
    except OSError as error:
        return {"status": "UNKNOWN", "winerror": error.winerror}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pid", type=int, required=True)
    parser.add_argument("--pipe", required=True)
    parser.add_argument("--duration", type=float, required=True)
    parser.add_argument("--interval", type=float, default=0.1)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--client-pid", type=int)
    parser.add_argument("--registry-key", default="Software\\NativeIME")
    args = parser.parse_args()
    if args.pid <= 0 or not 0 < args.duration <= 120 or not 0.05 <= args.interval <= 2:
        parser.error("Require positive PID, duration in (0,120], interval in [0.05,2]")
    kernel = c.WinDLL("kernel32", use_last_error=True)
    user = c.WinDLL("user32", use_last_error=True)
    kernel.OpenProcess.argtypes = [w.DWORD, w.BOOL, w.DWORD]
    kernel.OpenProcess.restype = w.HANDLE
    kernel.GetProcessTimes.argtypes = [w.HANDLE] + [c.POINTER(w.FILETIME)] * 4
    kernel.GetExitCodeProcess.argtypes = [w.HANDLE, c.POINTER(w.DWORD)]
    kernel.OpenFileMappingW.argtypes = [w.DWORD, w.BOOL, w.LPCWSTR]
    kernel.OpenFileMappingW.restype = w.HANDLE
    kernel.MapViewOfFile.argtypes = [w.HANDLE, w.DWORD, w.DWORD, w.DWORD, c.c_size_t]
    kernel.MapViewOfFile.restype = c.c_void_p
    kernel.UnmapViewOfFile.argtypes = [c.c_void_p]
    kernel.CloseHandle.argtypes = [w.HANDLE]
    user.GetWindowThreadProcessId.argtypes = [w.HWND, c.POINTER(w.DWORD)]
    user.IsWindowVisible.argtypes = [w.HWND]
    user.GetWindowTextW.argtypes = [w.HWND, w.LPWSTR, c.c_int]
    user.GetWindowRect.argtypes = [w.HWND, c.POINTER(w.RECT)]
    user.GetForegroundWindow.restype = w.HWND
    user.IsIconic.argtypes = [w.HWND]
    user.GetWindow.argtypes = [w.HWND, w.UINT]
    user.GetWindow.restype = w.HWND
    get_style = getattr(user, "GetWindowLongPtrW", user.GetWindowLongW)
    get_style.argtypes = [w.HWND, c.c_int]
    get_style.restype = c.c_ssize_t
    try:
        dwm = c.WinDLL("dwmapi", use_last_error=True)
        get_cloaking = dwm.DwmGetWindowAttribute
        get_cloaking.argtypes = [w.HWND, w.DWORD, c.c_void_p, w.DWORD]
        get_cloaking.restype = w.LONG
    except (OSError, AttributeError):
        get_cloaking = None
    callback = c.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
    user.EnumWindows.argtypes = [callback, w.LPARAM]
    process = mapping = view = None
    unknown = False
    with args.output.open("x", encoding="utf-8") as output:
        def emit(value):
            output.write(json.dumps({"time": time.time(), **value}, ensure_ascii=False) + "\n")
            output.flush()
        try:
            process = kernel.OpenProcess(0x1000, False, args.pid)
            if not process:
                emit({"status": "UNKNOWN", "reason": "OpenProcess", "winerror": c.get_last_error()})
                return 1
            created, exited, system, cpu = (w.FILETIME() for _ in range(4))
            if not kernel.GetProcessTimes(process, c.byref(created), c.byref(exited), c.byref(system), c.byref(cpu)):
                emit({"status": "UNKNOWN", "reason": "GetProcessTimes", "winerror": c.get_last_error()})
                return 1
            emit({"pid": args.pid, "creation_time": created.dwHighDateTime << 32 | created.dwLowDateTime,
                  "mapping": mirror_name(args.pipe), "read_only": True})
            deadline = time.monotonic() + args.duration
            while time.monotonic() < deadline:
                exit_code = w.DWORD()
                if not kernel.GetExitCodeProcess(process, c.byref(exit_code)) or exit_code.value != 259:
                    emit({"status": "UNKNOWN", "reason": "target exited or inaccessible"})
                    unknown = True
                    break
                if not mapping:
                    mapping = kernel.OpenFileMappingW(4, False, mirror_name(args.pipe))
                    if mapping:
                        view = kernel.MapViewOfFile(mapping, 4, 0, 0, 8196)
                state = {"status": "UNKNOWN", "reason": "mirror unavailable", "winerror": c.get_last_error()}
                if view:
                    before = c.c_long.from_address(view).value
                    raw = c.string_at(view + 4, 8192)
                    after = c.c_long.from_address(view).value
                    if before and not before & 1 and before == after:
                        try:
                            state = {"status": "OK", "sequence": before, **state_metadata(raw)}
                        except ValueError:
                            state = {"status": "UNKNOWN", "reason": "invalid state envelope"}
                    else:
                        state = {"status": "UNKNOWN", "reason": "unstable or uninitialized mirror"}
                windows = []
                @callback
                def collect(hwnd, _):
                    pid = w.DWORD()
                    user.GetWindowThreadProcessId(hwnd, c.byref(pid))
                    if pid.value == args.pid:
                        title = c.create_unicode_buffer(256)
                        user.GetWindowTextW(hwnd, title, 256)
                        if title.value == "SKK 候補":
                            rect = w.RECT()
                            user.GetWindowRect(hwnd, c.byref(rect))
                            cloak = {"status": "UNKNOWN", "reason": "DWM API unavailable"}
                            if get_cloaking:
                                flags = w.DWORD()
                                result = get_cloaking(hwnd, 14, c.byref(flags), c.sizeof(flags))
                                cloak = ({"status": "OK", "flags": flags.value} if result == 0 else
                                         {"status": "UNKNOWN", "hresult": f"{result & 0xffffffff:08x}"})
                            owner = user.GetWindow(hwnd, 4)  # GW_OWNER
                            owner_state = {"present": bool(owner)}
                            if owner:
                                owner_state.update(hwnd=owner, visible=bool(user.IsWindowVisible(owner)),
                                                   iconic=bool(user.IsIconic(owner)))
                            c.set_last_error(0)
                            style = get_style(hwnd, -20)  # GWL_EXSTYLE
                            error = c.get_last_error()
                            style_state = ({"status": "UNKNOWN", "winerror": error} if not style and error else
                                           {"status": "OK", "topmost": bool(style & 0x8),
                                            "noactivate": bool(style & 0x08000000)})
                            windows.append({"visible": bool(user.IsWindowVisible(hwnd)),
                                            "foreground": hwnd == user.GetForegroundWindow(),
                                            "iconic": bool(user.IsIconic(hwnd)), "owner": owner_state,
                                            "cloaking": cloak, "extended_style": style_state,
                                            "rect": [rect.left, rect.top, rect.right, rect.bottom]})
                    return True
                enumerated = bool(user.EnumWindows(collect, 0))
                record = {"state": state, "candidate_windows": windows,
                          "window_status": "OK" if enumerated else "UNKNOWN"}
                if args.client_pid:
                    record["client"] = client_metadata(args.registry_key, args.client_pid)
                if (state["status"] == "UNKNOWN" or not enumerated or
                    record.get("client", {}).get("status") == "UNKNOWN" or
                    any(item["cloaking"]["status"] == "UNKNOWN" or
                        item["extended_style"]["status"] == "UNKNOWN" for item in windows)):
                    unknown = True
                emit(record)
                time.sleep(min(args.interval, max(0, deadline - time.monotonic())))
            emit({"capture_complete": True, "had_unknown": unknown, "product_verdict": "UNDETERMINED"})
            return 1 if unknown else 0
        finally:
            if view:
                kernel.UnmapViewOfFile(view)
            for handle in (mapping, process):
                if handle:
                    kernel.CloseHandle(handle)


if __name__ == "__main__":
    raise SystemExit(main())
