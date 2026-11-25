"""Desktop main-control E2E: autoconnect to host-B P2P port, screenshot at multiple times."""
import ctypes, time, subprocess, os

ROOT = r"D:\MyProg\NYCDesk"
APP = ROOT + r"\apps\desktop_ui\build\windows\x64\runner\Debug\nycdesk_desktop_ui.exe"
SHOT = ROOT + r"\reports\evidence\g4a\dual-e2e\desktop"
FF = r"C:\Users\DHL\AppData\Local\Microsoft\WinGet\Packages\Gyan.FFmpeg_Microsoft.Winget.Source_8wekyb3d8bbwe\ffmpeg-8.1.1-full_build\bin\ffmpeg.exe"

ctypes.windll.shcore.SetProcessDpiAwareness(2)
u = ctypes.windll.user32

def shot(name):
    subprocess.run([FF, "-hide_banner", "-loglevel", "error", "-f", "gdigrab",
                    "-i", "desktop", "-frames:v", "1", "-y", os.path.join(SHOT, name)],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

env = dict(os.environ)
for k in ("HTTPS_PROXY", "https_proxy", "HTTP_PROXY", "http_proxy"):
    env.pop(k, None)
# host-B P2P listens on 0.0.0.0:47802 with --require-code 310002.
# Desktop app always sends a code (default 000000), so the host must also run SRP,
# otherwise the client-side SRP gate times out (SRP_TIMEOUT). Use the matching code.
env["NYCDESK_AUTOCONNECT"] = "127.0.0.1:47802:310002"
log = open(os.path.join(SHOT, "app.out"), "w")
err = open(os.path.join(SHOT, "app.err"), "w")
proc = subprocess.Popen([APP], env=env, stdout=log, stderr=err)
print("APP_PID", proc.pid, flush=True)

hwnd = 0
for _ in range(30):
    hwnd = u.FindWindowW(None, "nycdesk_desktop_ui")
    if hwnd:
        break
    time.sleep(0.5)
print("HWND", hwnd, flush=True)
if hwnd:
    u.ShowWindow(hwnd, 9)
    u.SetForegroundWindow(hwnd)

# Connect + SRP + decode + texture present; take several shots over time.
for i in range(10):
    time.sleep(2)
    shot("desktop-%02d.png" % (i + 1))
    print("shot", i + 1, flush=True)

proc.terminate()
try:
    proc.wait(timeout=5)
except Exception:
    proc.kill()
log.close(); err.close()
print("DONE", flush=True)
