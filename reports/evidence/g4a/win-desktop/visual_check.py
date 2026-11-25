"""Win 交互式桌面画面目测：同进程内启动 app、配对连接、截图。
不依赖独立桌面/COM/Add-Type，仅用 ctypes Win32 + ffmpeg gdigrab。
"""
import ctypes, ctypes.wintypes as wt, time, subprocess, os, sys

ROOT = r"D:\MyProg\NYCDesk"
APP = ROOT + r"\apps\desktop_ui\build\windows\x64\runner\Debug\nycdesk_desktop_ui.exe"
SHOT = ROOT + r"\reports\evidence\g4a\win-desktop"
FF = subprocess.check_output(["where", "ffmpeg"], shell=True).decode().splitlines()[0].strip()

ctypes.windll.shcore.SetProcessDpiAwareness(2)
u = ctypes.windll.user32
k = ctypes.windll.kernel32

def shot(name):
    subprocess.run([FF, "-hide_banner", "-loglevel", "error", "-f", "gdigrab",
                    "-i", "desktop", "-frames:v", "1", "-y", SHOT + "\\" + name],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

def click(lx, ly):
    u.SetCursorPos(lx, ly); time.sleep(0.3)
    u.mouse_event(0x0002, 0, 0, 0, 0); time.sleep(0.08)
    u.mouse_event(0x0004, 0, 0, 0, 0)
    time.sleep(0.35)

def clear_field():
    # 三击全选（Flutter TextField 支持），再退格
    u.SetCursorPos(*u.GetCursorPos()[0:2] if False else (0, 0))
    pass

def select_all_and_clear():
    # Flutter TextField 对合成 Ctrl+A 不响应；用足够多次退格逐字清空
    for _ in range(40):
        u.keybd_event(0x08, 0, 0, 0); u.keybd_event(0x08, 0, 2, 0)
        time.sleep(0.005)
    time.sleep(0.1)

def typ(s):
    for ch in s:
        if ch == '.': vk, sh = 0xBE, False
        elif ch.isdigit(): vk, sh = 0x30 + int(ch), False
        elif ch == '-': vk, sh = 0xBD, False
        else: vk, sh = 0x41 + ord(ch) - 0x41, True
        if sh: u.keybd_event(0x10, 0, 0, 0)
        u.keybd_event(vk, 0, 0, 0); u.keybd_event(vk, 0, 2, 0)
        if sh: u.keybd_event(0x10, 0, 2, 0)
        time.sleep(0.02)

# 启动 app（同进程子进程，生命周期绑定本脚本）
env = dict(os.environ)
for key in ("HTTPS_PROXY", "https_proxy", "HTTP_PROXY", "http_proxy"):
    env.pop(key, None)
proc = subprocess.Popen([APP], env=env)
print("APP_PID", proc.pid, flush=True)

hwnd = 0
for _ in range(30):
    hwnd = u.FindWindowW(None, "nycdesk_desktop_ui")
    if hwnd: break
    time.sleep(0.5)
print("HWND", hwnd, flush=True)
if not hwnd:
    print("FAIL no window"); sys.exit(1)

u.ShowWindow(hwnd, 9); u.SetForegroundWindow(hwnd); time.sleep(0.8)
shot("script-01-pairing.png")

# 逻辑坐标（DPI aware 下 SetCursorPos 用逻辑像素；截图物理约 1.75x）
# 输入框物理中心：host(244,219) port(244,255) code(244,290) 连接按钮(131,333)
# 逻辑 = 物理 / 0.57
click(424, 381); time.sleep(0.3); select_all_and_clear(); shot("script-01b-host-cleared.png"); typ("127.0.0.1")
click(424, 447); time.sleep(0.3); select_all_and_clear(); typ("47778")
click(424, 509); time.sleep(0.3); select_all_and_clear()
shot("script-02-filled.png")

# 用窗口客户区坐标直接发鼠标消息（物理像素，绕开 DPI 换算）
# 按钮在窗口内约 (131,333)（窗口客户区左上角 = 屏幕 0,0）
WM_LBUTTONDOWN, WM_LBUTTONUP = 0x0201, 0x0202
lparam = (333 << 16) | 131
u.SendMessageW(hwnd, WM_LBUTTONDOWN, 1, lparam)
time.sleep(0.08)
u.SendMessageW(hwnd, WM_LBUTTONUP, 0, lparam)
print("SENT WM_LBUTTON to connect at (131,333)", flush=True)
time.sleep(3)
shot("script-03-after-connect.png")

# 等待画面上屏
for i in range(6):
    time.sleep(2)
    shot("script-04-progress-%d.png" % i)
    print("shot progress", i, flush=True)

# 保持窗口存活到截图完成，然后退出
print("DONE", flush=True)
