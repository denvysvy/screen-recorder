import os
import ctypes
from contextlib import contextmanager
import webview
from time import sleep
from PIL import Image
from RecordManager import record, stop_record, save_video, clean_recording, preview_video, normalize_region
from DirManager import ask_directory, get_dir, screenshot_dir, BASE_DIR, WEB_DIR
import mss
from LogManager import log


settings = {'fps': '80', 'resolution': '1440p', 'volume': True, 'micro': True}
region = {'top': 0, 'left': 0, 'width': 1920, 'height': 1080}



window = None

class Api:

    def start_record(self, api_settings: dict) -> dict[str, str]:
        global settings
        record(api_settings, region)
        settings = api_settings
        log(log_type="RECORDING", message="Start recording")
        log(log_type="SETTINGS", message=settings)
        return {"status": "recording"}

    def stop_record(self) -> dict:
        warnings = stop_record(settings)
        log(log_type="RECORDING", message="Stop recording")
        return {"status": "stopped", "warnings": warnings}

    def save_file(self, filename: str, filetype: str) -> None:
        save_video(f'{filename}.{filetype}')
        log(log_type="SAVING", file=f"{get_dir()}/{filename}.{filetype}")

    def screen_size_selector(self) -> None:
        window.minimize()
        sleep(0.2)
        try:
            api_selector.screen = save_screen()
            api_selector.selected = False
            open_selector()
        except Exception:
            window.restore()
            raise

    def get_directory(self) -> None:
        ask_directory()
        log(log_type="DIRECTORY", folder=f"{get_dir()}")

    def open_preview(self) -> None:
        os.startfile(preview_video())
        log(log_type="PREVIEW", message="Opened preview video")

    def close(self) -> None:
        window.destroy()


    def minimize(self) -> None:
        window.minimize()
        log(log_type="APP", message="Program minimized")



class ApiSelector:

    def __init__(self) -> None:
        self.screen = None
        self.selected = False

    def set_capture_area(self, area: dict, monitor_index: int) -> dict:
        global region
        monitors = self.screen["monitors"]
        if type(monitor_index) is not int or not 0 <= monitor_index < len(monitors):
            raise ValueError("Invalid monitor")
        region = normalize_region(area, monitors[monitor_index])
        self.selected = True
        return region

    def get_screen(self) -> dict:
        return self.screen

    def close_selector(self) -> None:
        webview.windows[-1].destroy()
        window.restore()
        if self.selected:
            emit(window, 'render-size-icon', {"screen": "selected", **region})
        os.remove(screenshot_dir)


def open_app_window() -> None:
    global window, api
    window = webview.create_window(
        "Screen Recorder",
        os.path.join(WEB_DIR, "index.html"),
        width=750,
        height=480,
        resizable=False,
        frameless=True,
        easy_drag=True,
        js_api=api
    )
    webview.start()


def open_selector() -> None:
    global api_selector
    webview.create_window(
        "Select Area",
        os.path.join(WEB_DIR, "selector.html"),
        fullscreen=True,
        on_top=True,
        easy_drag=False,
        js_api=api_selector
    )




@contextmanager
def physical_desktop():
    # Match the native DXGI thread without changing WebView's process DPI mode.
    previous = None
    if os.name == "nt":
        set_dpi = getattr(ctypes.windll.user32, "SetThreadDpiAwarenessContext", None)
        if set_dpi:
            set_dpi.argtypes = [ctypes.c_void_p]
            set_dpi.restype = ctypes.c_void_p
            previous = set_dpi(-4) or set_dpi(-3)
    try:
        with mss.mss() as sct:
            yield sct
    finally:
        if previous:
            set_dpi(previous)


def get_full_screen() -> tuple[int, int, int, int]:
    with physical_desktop() as sct:
        monitor = sct.monitors[0]
        return monitor["top"], monitor["left"], monitor["width"], monitor["height"]


def save_screen() -> dict:
    with physical_desktop() as sct:
        # Keep the screenshot and its physical bounds from the same enumeration.
        desktop, *monitors = [
            {key: m[key] for key in ("left", "top", "width", "height")}
            for m in sct.monitors
        ]
        img = sct.grab(desktop)
        image = Image.frombytes("RGB", img.size, img.rgb)
        os.makedirs(os.path.dirname(screenshot_dir), exist_ok=True)
        image.save(screenshot_dir)
        return {"desktop": desktop, "monitors": monitors}


def update_region(top=None, left=None, width=None, height=None) -> None:
    global region
    values = dict(top=top, left=left, width=width, height=height)
    region = normalize_region(region | {k: v for k, v in values.items() if v is not None})


def emit(window, event: str, data: dict) -> None:
    import json
    window.evaluate_js(
        f"window.dispatchEvent(new CustomEvent('{event}', {{detail:{json.dumps(data)}}}))"
    )
    log(log_type="EMIT", message=data, event=f'{event}')

def clean_up() -> None:
    clean_recording()



api_selector = ApiSelector()
api = Api()

if __name__ == "__main__":
    update_region(*get_full_screen())
    open_app_window()

