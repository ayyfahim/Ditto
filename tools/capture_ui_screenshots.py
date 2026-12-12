"""Automated Windows UI visual verification harness for Ditto Modern UI.

Launches the built portable Ditto.exe on a Windows runner, seeds a realistic
clipboard database (starred, sticky, pasted vs unpasted, multi-line, color
swatch, group, and 40 clips for scrolling), exercises resizing, scrolling to
bottom, focused search + highlighting, empty search state, live Windows
Light/Dark switching, and all modern themes, and captures real PNG screenshots.
"""

import ctypes
from ctypes import wintypes
import os
import shutil
import sqlite3
import struct
import subprocess
import sys
import time
import winreg
import zipfile
import zlib

user32 = ctypes.windll.user32
gdi32 = ctypes.windll.gdi32
kernel32 = ctypes.windll.kernel32
dwmapi = ctypes.windll.dwmapi

# Win32 constants
WM_SETTEXT = 0x000C
LVM_GETITEMCOUNT = 0x1004
LVM_GETTOPINDEX = 0x1027
LVM_GETCOUNTPERPAGE = 0x1028
WM_MOUSEMOVE = 0x0200
WM_LBUTTONDOWN = 0x0201
WM_LBUTTONUP = 0x0202
WM_MOUSEWHEEL = 0x020A
WM_SETTINGCHANGE = 0x001A
EM_SETSEL = 0x00B1
HWND_BROADCAST = 0xFFFF
SMTO_ABORTIFHUNG = 0x0002
PW_RENDERFULLCONTENT = 0x00000002
BI_RGB = 0
DIB_RGB_COLORS = 0
WHEEL_DELTA = 120


class RECT(ctypes.Structure):
    _fields_ = [
        ("left", ctypes.c_long),
        ("top", ctypes.c_long),
        ("right", ctypes.c_long),
        ("bottom", ctypes.c_long),
    ]


class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [
        ("biSize", wintypes.DWORD),
        ("biWidth", ctypes.c_long),
        ("biHeight", ctypes.c_long),
        ("biPlanes", wintypes.WORD),
        ("biBitCount", wintypes.WORD),
        ("biCompression", wintypes.DWORD),
        ("biSizeImage", wintypes.DWORD),
        ("biXPelsPerMeter", ctypes.c_long),
        ("biYPelsPerMeter", ctypes.c_long),
        ("biClrUsed", wintypes.DWORD),
        ("biClrImportant", wintypes.DWORD),
    ]


class BITMAPINFO(ctypes.Structure):
    _fields_ = [
        ("bmiHeader", BITMAPINFOHEADER),
        ("bmiColors", wintypes.DWORD * 3),
    ]


# Explicit 64-bit safe prototypes for all Win32 calls
user32.FindWindowW.argtypes = [wintypes.LPCWSTR, wintypes.LPCWSTR]
user32.FindWindowW.restype = wintypes.HWND
user32.FindWindowExW.argtypes = [wintypes.HWND, wintypes.HWND, wintypes.LPCWSTR, wintypes.LPCWSTR]
user32.FindWindowExW.restype = wintypes.HWND
user32.GetWindowRect.argtypes = [wintypes.HWND, ctypes.POINTER(RECT)]
user32.GetWindowRect.restype = wintypes.BOOL
user32.MoveWindow.argtypes = [wintypes.HWND, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, wintypes.BOOL]
user32.MoveWindow.restype = wintypes.BOOL
user32.IsWindowVisible.argtypes = [wintypes.HWND]
user32.IsWindowVisible.restype = wintypes.BOOL
user32.PrintWindow.argtypes = [wintypes.HWND, wintypes.HDC, wintypes.UINT]
user32.PrintWindow.restype = wintypes.BOOL
user32.GetWindowDC.argtypes = [wintypes.HWND]
user32.GetWindowDC.restype = wintypes.HDC
user32.ReleaseDC.argtypes = [wintypes.HWND, wintypes.HDC]
user32.ReleaseDC.restype = ctypes.c_int
user32.SendMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
user32.SendMessageW.restype = ctypes.c_ssize_t
user32.RedrawWindow.argtypes = [wintypes.HWND, ctypes.c_void_p, ctypes.c_void_p, wintypes.UINT]
user32.RedrawWindow.restype = wintypes.BOOL
user32.SendMessageTimeoutW.argtypes = [
    wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPCWSTR,
    wintypes.UINT, wintypes.UINT, ctypes.POINTER(ctypes.c_ulonglong),
]
user32.SendMessageTimeoutW.restype = ctypes.c_ssize_t
user32.SetForegroundWindow.argtypes = [wintypes.HWND]
user32.SetForegroundWindow.restype = wintypes.BOOL
user32.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
user32.GetWindowThreadProcessId.restype = wintypes.DWORD
user32.AttachThreadInput.argtypes = [wintypes.DWORD, wintypes.DWORD, wintypes.BOOL]
user32.AttachThreadInput.restype = wintypes.BOOL
user32.SetFocus.argtypes = [wintypes.HWND]
user32.SetFocus.restype = wintypes.HWND
kernel32.GetCurrentThreadId.argtypes = []
kernel32.GetCurrentThreadId.restype = wintypes.DWORD
dwmapi.DwmIsCompositionEnabled.argtypes = [ctypes.POINTER(wintypes.BOOL)]
dwmapi.DwmIsCompositionEnabled.restype = ctypes.c_long

gdi32.CreateCompatibleDC.argtypes = [wintypes.HDC]
gdi32.CreateCompatibleDC.restype = wintypes.HDC
gdi32.CreateDIBSection.argtypes = [
    wintypes.HDC, ctypes.POINTER(BITMAPINFO), wintypes.UINT,
    ctypes.POINTER(ctypes.c_void_p), wintypes.HANDLE, wintypes.DWORD,
]
gdi32.CreateDIBSection.restype = wintypes.HBITMAP
gdi32.SelectObject.argtypes = [wintypes.HDC, wintypes.HGDIOBJ]
gdi32.SelectObject.restype = wintypes.HGDIOBJ
gdi32.DeleteObject.argtypes = [wintypes.HGDIOBJ]
gdi32.DeleteObject.restype = wintypes.BOOL
gdi32.DeleteDC.argtypes = [wintypes.HDC]
gdi32.DeleteDC.restype = wintypes.BOOL


def send_string_message(hwnd, msg, wparam, text):
    buf = ctypes.create_unicode_buffer(text)
    ptr = ctypes.addressof(buf)
    return user32.SendMessageW(hwnd, msg, wparam, ptr)


def focus_window_control(hwnd_target):
    """Attach thread input and genuinely move keyboard focus to hwnd_target."""
    pid = wintypes.DWORD(0)
    target_tid = user32.GetWindowThreadProcessId(hwnd_target, ctypes.byref(pid))
    my_tid = kernel32.GetCurrentThreadId()
    attached = False
    if target_tid and target_tid != my_tid:
        attached = bool(user32.AttachThreadInput(my_tid, target_tid, True))
    try:
        user32.SetForegroundWindow(hwnd_target)
        user32.SetFocus(hwnd_target)
    finally:
        if attached:
            user32.AttachThreadInput(my_tid, target_tid, False)


def write_png_rgb(path, width, height, rgb_bytes):
    """Write an RGB PNG using only Python stdlib (zlib + struct)."""
    def chunk(tag, data):
        return (
            struct.pack(">I", len(data))
            + tag
            + data
            + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
        )

    raw = bytearray()
    stride = width * 3
    for y in range(height):
        raw.append(0)
        row_start = y * stride
        raw.extend(rgb_bytes[row_start : row_start + stride])

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(bytes(raw), 6)) + chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)


def capture_window_png(hwnd, out_path):
    """Capture a Win32 window via PrintWindow into a PNG file."""
    user32.RedrawWindow(hwnd, None, None, 0x0001 | 0x0080 | 0x0100 | 0x0400)
    time.sleep(0.3)

    rc = RECT()
    if not user32.GetWindowRect(hwnd, ctypes.byref(rc)):
        raise RuntimeError(f"GetWindowRect failed for hwnd={hwnd}")

    width = rc.right - rc.left
    height = rc.bottom - rc.top
    if width <= 0 or height <= 0:
        raise RuntimeError(f"Invalid window size {width}x{height}")

    hdc_win = user32.GetWindowDC(hwnd)
    hdc_mem = gdi32.CreateCompatibleDC(hdc_win)

    bmi = BITMAPINFO()
    bmi.bmiHeader.biSize = ctypes.sizeof(BITMAPINFOHEADER)
    bmi.bmiHeader.biWidth = width
    bmi.bmiHeader.biHeight = -height  # top-down
    bmi.bmiHeader.biPlanes = 1
    bmi.bmiHeader.biBitCount = 32
    bmi.bmiHeader.biCompression = BI_RGB

    bits_ptr = ctypes.c_void_p()
    hbmp = gdi32.CreateDIBSection(hdc_mem, ctypes.byref(bmi), DIB_RGB_COLORS, ctypes.byref(bits_ptr), None, 0)
    if not hbmp or not bits_ptr.value:
        gdi32.DeleteDC(hdc_mem)
        user32.ReleaseDC(hwnd, hdc_win)
        raise RuntimeError("CreateDIBSection failed")

    old_bmp = gdi32.SelectObject(hdc_mem, hbmp)

    ok = user32.PrintWindow(hwnd, hdc_mem, PW_RENDERFULLCONTENT)
    buf_size = width * height * 4
    bgra = ctypes.string_at(bits_ptr.value, buf_size)

    if not ok or not any(bgra):
        ok = user32.PrintWindow(hwnd, hdc_mem, 0)
        bgra = ctypes.string_at(bits_ptr.value, buf_size)

    gdi32.SelectObject(hdc_mem, old_bmp)
    gdi32.DeleteObject(hbmp)
    gdi32.DeleteDC(hdc_mem)
    user32.ReleaseDC(hwnd, hdc_win)

    rgb = bytearray(width * height * 3)
    rgb[0::3] = bgra[2::4]
    rgb[1::3] = bgra[1::4]
    rgb[2::3] = bgra[0::4]

    write_png_rgb(out_path, width, height, rgb)
    print(f"Saved {out_path} ({width}x{height}, ok={ok})")


def set_windows_light_mode(use_light: bool):
    """Toggle Windows AppsUseLightTheme registry value and broadcast ImmersiveColorSet."""
    key_path = r"Software\Microsoft\Windows\CurrentVersion\Themes\Personalize"
    with winreg.CreateKey(winreg.HKEY_CURRENT_USER, key_path) as key:
        val = 1 if use_light else 0
        winreg.SetValueEx(key, "AppsUseLightTheme", 0, winreg.REG_DWORD, val)
        winreg.SetValueEx(key, "SystemUsesLightTheme", 0, winreg.REG_DWORD, val)

    res = ctypes.c_ulonglong(0)
    user32.SendMessageTimeoutW(
        HWND_BROADCAST, WM_SETTINGCHANGE, 0, "ImmersiveColorSet", SMTO_ABORTIFHUNG, 2000, ctypes.byref(res)
    )


def seed_database(db_path):
    """Insert rich realistic clips into Ditto.db for visual testing."""
    conn = sqlite3.connect(db_path)
    cur = conn.cursor()
    cur.execute("DELETE FROM Data")
    cur.execute("DELETE FROM Main")

    now = int(time.time())
    # Tuple: (text, dont_auto_delete, sticky_order, is_group, was_pasted)
    # Note: In Ditto's schema, unpasted clips have lastPasteDate == lDate; pasted clips have lastPasteDate > lDate.
    clips = [
        ("261-015-511@buft.edu.bd", 1, 300.0, 0, True),
        ("saifulislamfahimsawda", 1, 200.0, 0, True),
        ("youtube.com/@TheIronDisciplineDoctrine", 1, 100.0, 0, False),
        ("Skip to content\r\n\u00bb ayyfahim/Ditto \u2014 clipboard manager", 0, 0.0, 0, False),
        (
            "https://github.com/sabrogden/Ditto Hey, I want a proper theme for the UI redesign for this. "
            "It should match my Windows automatic light or dark mode cleanly with zero scroll or resize bugs.",
            0,
            0.0,
            0,
            False,
        ),
        ("#0A84FF", 0, 0.0, 0, False),
        ("Work Snippets", 0, 0.0, 1, False),
        ("in:description", 0, 0.0, 0, False),
        ("https://github.com/ayyfahim/Ditto", 0, 0.0, 0, True),
        ("git push origin modern-ui --force-with-lease", 0, 0.0, 0, False),
        ("msbuild CP_Main_10.sln /p:Configuration=Release /p:Platform=x64 /m", 0, 0.0, 0, False),
        ("#30D158", 0, 0.0, 0, False),
        ("const theme = CGetSetOptions::m_Theme;\r\nModernUI::ApplyWindowThemeEffects(m_hWnd, theme);", 0, 0.0, 0, False),
    ]

    for i in range(14, 42):
        clips.append((f"Sample clipboard entry #{i} \u2014 verifying smooth vertical scrolling and crisp typography", 0, 0.0, 0, False))

    total = len(clips)
    for idx, (text, dont_del, sticky, is_grp, was_pasted) in enumerate(clips):
        clip_order = float(total - idx) * 10.0
        l_date = now - idx
        last_paste_date = (now + 10) if was_pasted else l_date
        cur.execute(
            """
            INSERT INTO Main (
                lDate, mText, lShortCut, lDontAutoDelete, CRC, bIsGroup, lParentID,
                QuickPasteText, clipOrder, clipGroupOrder, globalShortCut,
                lastPasteDate, stickyClipOrder, stickyClipGroupOrder,
                MoveToGroupShortCut, GlobalMoveToGroupShortCut
            ) VALUES (?, ?, 0, ?, ?, ?, -1, '', ?, ?, 0, ?, ?, 0.0, 0, 0)
            """,
            (l_date, text, dont_del, idx + 1000, is_grp, clip_order, clip_order, last_paste_date, sticky),
        )
        main_id = cur.lastrowid
        cur.execute(
            "INSERT INTO Data (lParentID, strClipBoardFormat, ooData) VALUES (?, 'CF_UNICODETEXT', ?)",
            (main_id, (text + "\x00").encode("utf-16-le")),
        )

    conn.commit()
    conn.close()
    print(f"Seeded {len(clips)} clips into {db_path}")


def write_settings(settings_path, theme_name, show_scrollbar=1, lines_per_row=2, db_name="Ditto.db"):
    """Write portable Ditto.Settings in UTF-16 LE with BOM as expected by CGetSetOptions."""
    db_line = f"DBPath3={db_name}\r\n" if db_name else ""
    content = (
        "[Ditto]\r\n"
        f"{db_line}"
        "ShowStartupMessage=0\r\n"
        "DoNotHideOnDeactivate=1\r\n"
        "UseModernScrollBar=1\r\n"
        f"ShowScrollBar={show_scrollbar}\r\n"
        f"LinesPerRow={lines_per_row}\r\n"
        "ShowTextForFirstTenHotKeys=1\r\n"
        "ShowIfClipWasPasted=1\r\n"
        f"Theme2={theme_name}\r\n"
        "QuickPasteSize=480,540\r\n"
        "QuickPastePoint=120,80\r\n"
        "Position=3\r\n"
    )
    with open(settings_path, "w", encoding="utf-16") as f:
        f.write(content)


def wait_for_qpaste_window(timeout=15.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        hwnd = user32.FindWindowW("QPasteClass", None)
        if hwnd and user32.IsWindowVisible(hwnd):
            return hwnd
        time.sleep(0.2)
    return user32.FindWindowW("QPasteClass", None)


def launch_and_open(ditto_exe):
    proc = subprocess.Popen([ditto_exe], cwd=os.path.dirname(ditto_exe))
    time.sleep(2.5)
    subprocess.run([ditto_exe, "/open"], cwd=os.path.dirname(ditto_exe), timeout=10)
    hwnd = wait_for_qpaste_window(15.0)
    if not hwnd:
        raise RuntimeError("QPasteClass window never appeared!")
    user32.SetForegroundWindow(hwnd)
    user32.MoveWindow(hwnd, 100, 60, 480, 540, True)
    time.sleep(0.8)
    return proc, hwnd


def stop_ditto(ditto_exe, proc):
    try:
        subprocess.run([ditto_exe, "/exit"], cwd=os.path.dirname(ditto_exe), timeout=10)
    except Exception:
        pass
    try:
        proc.wait(timeout=5)
    except Exception:
        proc.kill()
    time.sleep(0.5)


def check_scroll_position(hwnd_list, bottom):
    count, page, top = (
        user32.SendMessageW(hwnd_list, msg, 0, 0)
        for msg in (LVM_GETITEMCOUNT, LVM_GETCOUNTPERPAGE, LVM_GETTOPINDEX)
    )
    expected = count - page if bottom else 0
    if not 0 < page < count or top != expected:
        raise RuntimeError(f"Unexpected scroll position: {top=}, {expected=}, {page=}, {count=}")


def drag_scrollbar_to_top(hwnd, hwnd_list):
    # The MFC overlay has a generated class name. Find its narrow, tall child window.
    child = None
    rc = RECT()
    while True:
        child = user32.FindWindowExW(hwnd, child, None, None)
        if not child:
            raise RuntimeError("Visible vertical scrollbar missing after resize")
        if user32.IsWindowVisible(child) and user32.GetWindowRect(child, ctypes.byref(rc)):
            width, height = rc.right - rc.left, rc.bottom - rc.top
            if 0 < width <= 24 and height > 150:
                break

    x = width // 2
    user32.SendMessageW(child, WM_LBUTTONDOWN, 1, ((height - 6) << 16) | x)
    try:
        for y in (height // 2, 1):
            user32.SendMessageW(child, WM_MOUSEMOVE, 1, (y << 16) | x)
    finally:
        user32.SendMessageW(child, WM_LBUTTONUP, 0, (1 << 16) | x)
    check_scroll_position(hwnd_list, bottom=False)


def main():
    if len(sys.argv) < 3:
        print("Usage: capture_ui_screenshots.py <portable_zip> <output_dir>")
        sys.exit(1)

    winver = sys.getwindowsversion()
    dwm_enabled = wintypes.BOOL(False)
    dwmapi.DwmIsCompositionEnabled(ctypes.byref(dwm_enabled))
    print(f"Runner Windows version: {winver.major}.{winver.minor}.{winver.build}, DWM composition={bool(dwm_enabled.value)}")

    zip_path = os.path.abspath(sys.argv[1])
    out_dir = os.path.abspath(sys.argv[2])
    os.makedirs(out_dir, exist_ok=True)

    work_dir = os.path.join(out_dir, "_ditto_runtime")
    if os.path.exists(work_dir):
        shutil.rmtree(work_dir)
    os.makedirs(work_dir)

    with zipfile.ZipFile(zip_path, "r") as zf:
        zf.extractall(work_dir)

    ditto_dir = os.path.join(work_dir, "Ditto")
    ditto_exe = os.path.join(ditto_dir, "Ditto.exe")
    settings_path = os.path.join(ditto_dir, "Ditto.Settings")
    db_path = os.path.join(ditto_dir, "Ditto.db")

    # 1. Bootstrap Ditto once so it creates the official Ditto.db schema
    set_windows_light_mode(False)
    write_settings(settings_path, "", db_name="")
    proc = subprocess.Popen([ditto_exe], cwd=ditto_dir)
    for _ in range(40):
        if os.path.exists(db_path) and os.path.getsize(db_path) > 0:
            break
        time.sleep(0.25)
    time.sleep(1.0)
    stop_ditto(ditto_exe, proc)

    if not os.path.exists(db_path):
        raise RuntimeError(f"Ditto.db was not created at {db_path}")

    seed_database(db_path)

    # 2. Test 1-6: Auto mode (Theme2="") starting in Windows Dark mode
    set_windows_light_mode(False)
    write_settings(settings_path, "", show_scrollbar=1)
    proc, hwnd = launch_and_open(ditto_exe)
    try:
        # 01: macOS Auto Dark initial view (with visible vertical scrollbar & mixed indicators)
        capture_window_png(hwnd, os.path.join(out_dir, "01_macos_auto_dark.png"))

        # 02: Incremental live resize stress test (verifies zero badge smearing or horizontal scrollbar)
        for w in [510, 540, 580, 620, 660, 700, 650, 590, 640]:
            user32.MoveWindow(hwnd, 80, 60, w, 560, True)
            time.sleep(0.08)
        time.sleep(0.4)
        capture_window_png(hwnd, os.path.join(out_dir, "02_macos_dark_resized.png"))

        # 03: Scroll to very bottom via WM_MOUSEWHEEL (verifies last row isn't clipped & thumb hits bottom)
        hwnd_list = user32.FindWindowExW(hwnd, 0, "SysListView32", None)
        if not hwnd_list:
            raise RuntimeError("Clip list missing after resize")
        rc_list = RECT()
        user32.GetWindowRect(hwnd_list, ctypes.byref(rc_list))
        cx = (rc_list.left + rc_list.right) // 2
        cy = (rc_list.top + rc_list.bottom) // 2
        lparam = ((cy & 0xFFFF) << 16) | (cx & 0xFFFF)
        for _ in range(18):
            wparam = ((-WHEEL_DELTA) & 0xFFFF) << 16
            user32.SendMessageW(hwnd_list, WM_MOUSEWHEEL, wparam, lparam)
            time.sleep(0.04)
        time.sleep(0.4)
        check_scroll_position(hwnd_list, bottom=True)
        capture_window_png(hwnd, os.path.join(out_dir, "03_macos_dark_scrolled_bottom.png"))

        drag_scrollbar_to_top(hwnd, hwnd_list)
        time.sleep(0.3)
        capture_window_png(hwnd, os.path.join(out_dir, "03b_macos_dragged_top.png"))

        # 04: Focused search box + multi-line/single-line highlight + empty list area below results
        hwnd_edit = user32.FindWindowExW(hwnd, 0, "Edit", None)
        if not hwnd_edit:
            raise RuntimeError("Search edit missing")
        focus_window_control(hwnd_edit)
        send_string_message(hwnd_edit, WM_SETTEXT, 0, "github")
        user32.SendMessageW(hwnd_edit, EM_SETSEL, 6, 6)
        time.sleep(0.7)
        capture_window_png(hwnd, os.path.join(out_dir, "04_macos_dark_search.png"))

        # 05: Empty search state ("No matching clips")
        focus_window_control(hwnd_edit)
        send_string_message(hwnd_edit, WM_SETTEXT, 0, "zzzznotfound")
        user32.SendMessageW(hwnd_edit, EM_SETSEL, 12, 12)
        time.sleep(0.7)
        capture_window_png(hwnd, os.path.join(out_dir, "05_macos_dark_empty_search.png"))

        # 06: Clear search, focus list, then LIVE switch Windows Dark -> Light while open!
        send_string_message(hwnd_edit, WM_SETTEXT, 0, "")
        time.sleep(0.5)
        focus_window_control(hwnd_list)
        user32.MoveWindow(hwnd, 100, 60, 480, 540, True)
        set_windows_light_mode(True)
        send_string_message(hwnd, WM_SETTINGCHANGE, 0, "ImmersiveColorSet")
        time.sleep(1.2)
        capture_window_png(hwnd, os.path.join(out_dir, "06_macos_auto_light_live.png"))
    finally:
        stop_ditto(ditto_exe, proc)

    # 3. Test 7: Win11 Fluent Dark (with resize test)
    set_windows_light_mode(False)
    write_settings(settings_path, "Win11 Fluent Dark", show_scrollbar=1)
    proc, hwnd = launch_and_open(ditto_exe)
    try:
        for w in [520, 580, 640, 560]:
            user32.MoveWindow(hwnd, 100, 60, w, 540, True)
            time.sleep(0.08)
        time.sleep(0.4)
        capture_window_png(hwnd, os.path.join(out_dir, "07_win11_fluent_dark.png"))
    finally:
        stop_ditto(ditto_exe, proc)

    # 4. Test 8: Win11 Fluent Light
    set_windows_light_mode(True)
    write_settings(settings_path, "Win11 Fluent Light", show_scrollbar=1)
    proc, hwnd = launch_and_open(ditto_exe)
    try:
        capture_window_png(hwnd, os.path.join(out_dir, "08_win11_fluent_light.png"))
    finally:
        stop_ditto(ditto_exe, proc)

    # 5. Test 9: macOS Glass Dark
    set_windows_light_mode(False)
    write_settings(settings_path, "macOS Glass Dark", show_scrollbar=1)
    proc, hwnd = launch_and_open(ditto_exe)
    try:
        capture_window_png(hwnd, os.path.join(out_dir, "09_macos_glass_dark.png"))
    finally:
        stop_ditto(ditto_exe, proc)

    # 6. Test 10: macOS Glass Light
    set_windows_light_mode(True)
    write_settings(settings_path, "macOS Glass Light", show_scrollbar=1)
    proc, hwnd = launch_and_open(ditto_exe)
    try:
        capture_window_png(hwnd, os.path.join(out_dir, "10_macos_glass_light.png"))
    finally:
        stop_ditto(ditto_exe, proc)

    shutil.rmtree(work_dir, ignore_errors=True)
    print("All UI screenshots captured successfully!")


if __name__ == "__main__":
    main()
