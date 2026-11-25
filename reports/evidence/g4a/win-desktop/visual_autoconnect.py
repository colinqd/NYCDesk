"""Win 交互式桌面画面目测（自动连接版）。
通过 NYCDESK_AUTOCONNECT 让桌面 app 启动即连接 host，绕开无法自动化的 Flutter 按钮点击。
在真实交互式桌面窗口中渲染 FFI 纹理，用 ffmpeg gdigrab 截图证明画面上屏。
"""
import ctypes, time, subprocess, os, sys

ROOT = r"D:\MyProg\NYCDesk"
APP = ROOT + r"\apps\desktop_ui\build\windows\x64\runner\Debug\nycdesk_desktop_ui.exe"
SHOT = ROOT + r"\reports\evidence\g4a\win-desktop"
FF = subprocess.check_output(["where", "ffmpeg"], shell=True).decode().splitlines()[0].strip()

ctypes.windll.shcore.SetProcessDpiAwareness(2)
u = ctypes.windll.user32

def shot(name):
    subprocess.run([FF, "-hide_banner", "-loglevel", "error", "-f", "gdigrab",
                    "-i", "desktop", "-frames:v", "1", "-y", os.path.join(SHOT, name)],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

env = dict(os.environ)
for key in ("HTTPS_PROXY", "https_proxy", "HTTP_PROXY", "http_proxy"):
    env.pop(key, None)
env["NYCDESK_AUTOCONNECT"] = "127.0.0.1:47778"
proc = subprocess.Popen([APP], env=env)
print("APP_PID", proc.pid, flush=True)

hwnd = 0
for _ in range(30):
    hwnd = u.FindWindowW(None, "nycdesk_desktop_ui")
    if hwnd:
        break
    time.sleep(0.5)
print("HWND", hwnd, flush=True)
if not hwnd:
    print("FAIL no window")
    sys.exit(1)

u.ShowWindow(hwnd, 9)
u.SetForegroundWindow(hwnd)
time.sleep(1)
shot("auto-00-launch.png")
print("shot launch", flush=True)

# 自动连接需要几秒：连接握手 + 解码首帧 + 纹理注册 + MarkTextureFrameAvailable
for i in range(10):
    time.sleep(2)
    shot("auto-%02d.png" % (i + 1))
    print("shot", i + 1, flush=True)

print("DONE", flush=True)
