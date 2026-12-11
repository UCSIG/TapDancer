"""
Build the firmware and bundle it into the app (app/assets/firmware/).

Usage:
    python firmware/tools/bundle_firmware.py [--version X.Y.Z]

--version sets SOFTWARE_VERSION in src/main.h first. The app only offers the
update when major.minor.patch is newer than the installed one.
"""

import argparse
import json
import re
import shutil
import subprocess
import sys
from pathlib import Path

PIO_ENV = "xiaoble_adafruit"
FIRMWARE_DIR = Path(__file__).resolve().parent.parent
APP_ASSETS = FIRMWARE_DIR.parent / "app" / "assets" / "firmware"
BUILD_DIR = FIRMWARE_DIR / ".pio" / "build" / PIO_ENV
FILES = ["firmware_tapdancer.zip", "version.json"]
VERSION_RE = re.compile(r'(#define SOFTWARE_VERSION\s+")([\d.]+?)(\.")')


def set_version(version: str) -> None:
    if not re.fullmatch(r"\d+\.\d+\.\d+", version):
        sys.exit(f"Invalid version '{version}', expected X.Y.Z")
    main_h = FIRMWARE_DIR / "src" / "main.h"
    content = main_h.read_text(encoding="utf-8")
    new, count = VERSION_RE.subn(rf"\g<1>{version}\g<3>", content)
    if count != 1:
        sys.exit("SOFTWARE_VERSION not found in src/main.h")
    main_h.write_text(new, encoding="utf-8")
    print(f"Set SOFTWARE_VERSION to {version}")


def bundled_version() -> str:
    try:
        return json.loads((APP_ASSETS / "version.json").read_text())["version"]
    except (FileNotFoundError, KeyError, json.JSONDecodeError):
        return "none"


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--version", help="set SOFTWARE_VERSION (X.Y.Z) before building")
    args = parser.parse_args()

    if args.version:
        set_version(args.version)

    old = bundled_version()
    pio = shutil.which("pio") or shutil.which("platformio")
    if not pio:
        sys.exit("PlatformIO (pio) not found on PATH")
    if subprocess.run([pio, "run", "-d", str(FIRMWARE_DIR), "-e", PIO_ENV]).returncode != 0:
        sys.exit("Firmware build failed")

    APP_ASSETS.mkdir(parents=True, exist_ok=True)
    for name in FILES:
        shutil.copy2(BUILD_DIR / name, APP_ASSETS / name)

    print(f"\nBundled firmware {old} -> {bundled_version()} into {APP_ASSETS}")
    print("Rebuild the app (hot reload doesn't pick up assets).")


if __name__ == "__main__":
    main()
