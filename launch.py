"""Verify data and launch the Python GUI with the native C++ backend."""

import ctypes
import platform
import sys
from tkinter import Tk, filedialog

import parcer
from logic.native import require_native


if platform.system() == "Windows":
    alloyappid = "NShpNov.AlloyCompositionCalculator.1.0."
    ctypes.windll.shell32.SetCurrentProcessExplicitAppUserModelID(alloyappid)


def ask_instance_path():
    root = Tk()
    root.withdraw()
    path = filedialog.askdirectory(
        title="Select your Minecraft instance (where is your mods folder is located):"
    )
    root.destroy()
    if not path:
        raise SystemExit("Minecraft instance was not selected.")
    return path


def main():
    require_native()
    from gui import AlloyApp, load_data

    try:
        alloys, colors = load_data()
    except Exception:
        instance = ask_instance_path()
        sys.argv = ["parcer.py", instance]
        exit_code = parcer.main()
        if exit_code:
            raise SystemExit(exit_code)
        alloys, colors = load_data()

    app = AlloyApp(alloys, colors)
    app.mainloop()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
