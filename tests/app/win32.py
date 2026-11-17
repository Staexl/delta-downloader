"""Win32 helpers for driving the real Delta window: find it, move it, minimise it, close it like a
user would, read its caption colour, track its process tree, and fill a native file dialog."""
import ctypes
import ctypes.wintypes as wt
import time

user32 = ctypes.WinDLL("user32", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
dwmapi = ctypes.WinDLL("dwmapi")

# Real coordinates for windows of per-monitor aware processes.
try:
    user32.SetProcessDpiAwarenessContext.restype = wt.BOOL
    user32.SetProcessDpiAwarenessContext.argtypes = [ctypes.c_void_p]
    user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))   # PER_MONITOR_AWARE_V2
except Exception:
    pass

WM_CLOSE = 0x0010
WM_SETTEXT = 0x000C
WM_GETTEXT = 0x000D
WM_GETTEXTLENGTH = 0x000E
WM_SYSCOMMAND = 0x0112
WM_COMMAND = 0x0111
BM_CLICK = 0x00F5
SC_MINIMIZE = 0xF020
SC_MAXIMIZE = 0xF030
SC_RESTORE = 0xF120
SC_CLOSE = 0xF060
SW_SHOWNOACTIVATE = 4
SW_MAXIMIZE = 3
SW_RESTORE = 9
SWP_NOSIZE = 0x0001
SWP_NOMOVE = 0x0002
SWP_NOZORDER = 0x0004
SWP_NOACTIVATE = 0x0010
GW_OWNER = 4
SYNCHRONIZE = 0x00100000
PROCESS_TERMINATE = 0x0001
PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
TH32CS_SNAPPROCESS = 0x00000002
WAIT_OBJECT_0 = 0
DWMWA_CAPTION_COLOR = 35
MONITOR_DEFAULTTOPRIMARY = 1

WNDENUMPROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)

user32.FindWindowW.restype = wt.HWND
user32.FindWindowW.argtypes = [wt.LPCWSTR, wt.LPCWSTR]
user32.FindWindowExW.restype = wt.HWND
user32.FindWindowExW.argtypes = [wt.HWND, wt.HWND, wt.LPCWSTR, wt.LPCWSTR]
user32.GetWindowThreadProcessId.restype = wt.DWORD
user32.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
user32.IsWindowVisible.argtypes = [wt.HWND]
user32.IsWindow.argtypes = [wt.HWND]
user32.IsIconic.argtypes = [wt.HWND]
user32.IsZoomed.argtypes = [wt.HWND]
user32.GetWindowTextW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
user32.GetClassNameW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
user32.PostMessageW.argtypes = [wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM]
user32.SendMessageW.restype = ctypes.c_ssize_t
user32.SendMessageW.argtypes = [wt.HWND, wt.UINT, wt.WPARAM, ctypes.c_void_p]
user32.GetWindowRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
user32.SetWindowPos.argtypes = [wt.HWND, wt.HWND, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, wt.UINT]
user32.ShowWindow.argtypes = [wt.HWND, ctypes.c_int]
user32.GetWindow.restype = wt.HWND
user32.GetWindow.argtypes = [wt.HWND, wt.UINT]
user32.GetDlgItem.restype = wt.HWND
user32.GetDlgItem.argtypes = [wt.HWND, ctypes.c_int]
user32.EnumWindows.argtypes = [WNDENUMPROC, wt.LPARAM]
user32.EnumChildWindows.argtypes = [wt.HWND, WNDENUMPROC, wt.LPARAM]
user32.GetDpiForWindow.restype = wt.UINT
user32.GetDpiForWindow.argtypes = [wt.HWND]
user32.MonitorFromWindow.restype = wt.HANDLE
user32.MonitorFromWindow.argtypes = [wt.HWND, wt.DWORD]
user32.GetDlgCtrlID.argtypes = [wt.HWND]
user32.IsWindowEnabled.argtypes = [wt.HWND]
dwmapi.DwmGetWindowAttribute.argtypes = [wt.HWND, wt.DWORD, ctypes.c_void_p, wt.DWORD]
kernel32.OpenProcess.restype = wt.HANDLE
kernel32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
kernel32.WaitForSingleObject.restype = wt.DWORD
kernel32.WaitForSingleObject.argtypes = [wt.HANDLE, wt.DWORD]
kernel32.TerminateProcess.argtypes = [wt.HANDLE, wt.UINT]
kernel32.CloseHandle.argtypes = [wt.HANDLE]
kernel32.CreateToolhelp32Snapshot.restype = wt.HANDLE
kernel32.CreateToolhelp32Snapshot.argtypes = [wt.DWORD, wt.DWORD]
kernel32.QueryFullProcessImageNameW.argtypes = [wt.HANDLE, wt.DWORD, wt.LPWSTR, ctypes.POINTER(wt.DWORD)]


class PROCESSENTRY32W(ctypes.Structure):
    _fields_ = [("dwSize", wt.DWORD), ("cntUsage", wt.DWORD), ("th32ProcessID", wt.DWORD),
                ("th32DefaultHeapID", ctypes.c_size_t), ("th32ModuleID", wt.DWORD), ("cntThreads", wt.DWORD),
                ("th32ParentProcessID", wt.DWORD), ("pcPriClassBase", ctypes.c_long), ("dwFlags", wt.DWORD),
                ("szExeFile", wt.WCHAR * 260)]


class MONITORINFO(ctypes.Structure):
    _fields_ = [("cbSize", wt.DWORD), ("rcMonitor", wt.RECT), ("rcWork", wt.RECT), ("dwFlags", wt.DWORD)]


class WINDOWPLACEMENT(ctypes.Structure):
    _fields_ = [("length", wt.UINT), ("flags", wt.UINT), ("showCmd", wt.UINT), ("ptMinPosition", wt.POINT),
                ("ptMaxPosition", wt.POINT), ("rcNormalPosition", wt.RECT)]


kernel32.Process32FirstW.argtypes = [wt.HANDLE, ctypes.POINTER(PROCESSENTRY32W)]
kernel32.Process32NextW.argtypes = [wt.HANDLE, ctypes.POINTER(PROCESSENTRY32W)]
user32.GetMonitorInfoW.argtypes = [wt.HANDLE, ctypes.POINTER(MONITORINFO)]
user32.GetWindowPlacement.argtypes = [wt.HWND, ctypes.POINTER(WINDOWPLACEMENT)]


def processes():
    """[(pid, parent_pid, exe_name)] for every running process."""
    snapshot = kernel32.CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)
    result = []
    if snapshot in (None, ctypes.c_void_p(-1).value):
        return result
    try:
        entry = PROCESSENTRY32W()
        entry.dwSize = ctypes.sizeof(entry)
        ok = kernel32.Process32FirstW(snapshot, ctypes.byref(entry))
        while ok:
            result.append((entry.th32ProcessID, entry.th32ParentProcessID, entry.szExeFile))
            ok = kernel32.Process32NextW(snapshot, ctypes.byref(entry))
    finally:
        kernel32.CloseHandle(snapshot)
    return result


def descendants(root_pid):
    """[(pid, name)] of every process below root_pid."""
    table = processes()
    children = {}
    for pid, parent, name in table:
        children.setdefault(parent, []).append((pid, name))
    found, stack = [], [root_pid]
    while stack:
        current = stack.pop()
        for pid, name in children.get(current, []):
            if pid != current and pid not in [p for p, _ in found]:
                found.append((pid, name))
                stack.append(pid)
    return found


def image_path(pid):
    handle = kernel32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, pid)
    if not handle:
        return ""
    try:
        size = wt.DWORD(1024)
        buffer = ctypes.create_unicode_buffer(1024)
        if kernel32.QueryFullProcessImageNameW(handle, 0, buffer, ctypes.byref(size)):
            return buffer.value
        return ""
    finally:
        kernel32.CloseHandle(handle)


class ProcessHandle:
    """A handle opened while the process runs, so waiting on it is safe against PID reuse."""

    def __init__(self, pid, name=""):
        self.pid = pid
        self.name = name
        self.handle = kernel32.OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, False, pid)

    def running(self):
        return bool(self.handle) and kernel32.WaitForSingleObject(self.handle, 0) != WAIT_OBJECT_0

    def wait(self, seconds):
        if not self.handle:
            return True
        return kernel32.WaitForSingleObject(self.handle, int(seconds * 1000)) == WAIT_OBJECT_0

    def kill(self):
        if self.handle and self.running():
            kernel32.TerminateProcess(self.handle, 1)
            return True
        return False

    def close(self):
        if self.handle:
            kernel32.CloseHandle(self.handle)
            self.handle = None


def window_pid(hwnd):
    pid = wt.DWORD()
    user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
    return pid.value


def find_window(class_name, pid=None):
    hwnd = user32.FindWindowW(class_name, None)
    if hwnd and (pid is None or window_pid(hwnd) == pid):
        return hwnd
    return None


def window_text(hwnd):
    buffer = ctypes.create_unicode_buffer(512)
    user32.GetWindowTextW(hwnd, buffer, 512)
    return buffer.value


def class_name(hwnd):
    buffer = ctypes.create_unicode_buffer(256)
    user32.GetClassNameW(hwnd, buffer, 256)
    return buffer.value


def is_visible(hwnd):
    return bool(user32.IsWindowVisible(hwnd))


def exists(hwnd):
    return bool(hwnd) and bool(user32.IsWindow(hwnd))


def rect(hwnd):
    value = wt.RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(value))
    return (value.left, value.top, value.right - value.left, value.bottom - value.top)


def placement(hwnd):
    value = WINDOWPLACEMENT()
    value.length = ctypes.sizeof(value)
    user32.GetWindowPlacement(hwnd, ctypes.byref(value))
    normal = value.rcNormalPosition
    return {"showCmd": value.showCmd, "normal": (normal.left, normal.top, normal.right - normal.left, normal.bottom - normal.top)}


def move(hwnd, x, y, width, height):
    """Moves and sizes the window the way a drag of its frame would (no activation)."""
    return bool(user32.SetWindowPos(hwnd, None, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE))


def raise_window(hwnd):
    """Puts the window above other ordinary windows without activating it (keyboard focus stays where it is)."""
    return bool(user32.SetWindowPos(hwnd, None, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE))


def work_area(hwnd):
    info = MONITORINFO()
    info.cbSize = ctypes.sizeof(info)
    user32.GetMonitorInfoW(user32.MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), ctypes.byref(info))
    work = info.rcWork
    return (work.left, work.top, work.right - work.left, work.bottom - work.top)


def dpi(hwnd):
    return user32.GetDpiForWindow(hwnd) or 96


def syscommand(hwnd, command):
    """What the caption buttons do: minimise, maximise, restore or close."""
    return bool(user32.PostMessageW(hwnd, WM_SYSCOMMAND, command, 0))


def is_minimized(hwnd):
    return bool(user32.IsIconic(hwnd))


def is_maximized(hwnd):
    return bool(user32.IsZoomed(hwnd))


def caption_color(hwnd):
    """The caption colour set through DwmSetWindowAttribute, as #rrggbb, or None."""
    value = wt.DWORD()
    if dwmapi.DwmGetWindowAttribute(hwnd, DWMWA_CAPTION_COLOR, ctypes.byref(value), ctypes.sizeof(value)) != 0:
        return None
    colour = value.value
    return "#%02x%02x%02x" % (colour & 0xFF, (colour >> 8) & 0xFF, (colour >> 16) & 0xFF)


def top_windows():
    found = []

    def callback(hwnd, _):
        found.append(hwnd)
        return True

    user32.EnumWindows(WNDENUMPROC(callback), 0)
    return found


def child_windows(parent):
    found = []

    def callback(hwnd, _):
        found.append(hwnd)
        return True

    user32.EnumChildWindows(parent, WNDENUMPROC(callback), 0)
    return found


def owned_dialog(owner, timeout=10.0):
    """Waits for a visible standard dialog (#32770) owned by `owner`."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        for hwnd in top_windows():
            if class_name(hwnd) == "#32770" and user32.GetWindow(hwnd, GW_OWNER) == owner and is_visible(hwnd):
                return hwnd
        time.sleep(0.1)
    return None


def fill_file_dialog(dialog, path, timeout=10.0):
    """Types a full path into a common Open dialog's file name box and presses Open (IDOK)."""
    deadline = time.monotonic() + timeout
    edit = None
    while time.monotonic() < deadline and not edit:
        combo = user32.GetDlgItem(dialog, 0x47C)          # cmb13: the file name box
        if combo:
            edit = user32.FindWindowExW(combo, None, "Edit", None)
            if not edit:
                inner = user32.FindWindowExW(combo, None, "ComboBox", None)
                edit = user32.FindWindowExW(inner, None, "Edit", None) if inner else None
        if not edit:
            for child in child_windows(dialog):
                if class_name(child) == "Edit" and user32.GetDlgCtrlID(child) == 0x47C:
                    edit = child
                    break
        if not edit:
            time.sleep(0.1)
    if not edit:
        return False
    text = ctypes.create_unicode_buffer(path)
    user32.SendMessageW(edit, WM_SETTEXT, 0, ctypes.cast(text, ctypes.c_void_p))
    ok_button = user32.GetDlgItem(dialog, 1)
    if ok_button:
        user32.PostMessageW(ok_button, BM_CLICK, 0, 0)
    else:
        user32.PostMessageW(dialog, WM_COMMAND, 1, 0)
    return True
