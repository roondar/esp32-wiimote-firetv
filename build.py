#!/usr/bin/env python3
"""Build the pinned ESP32 firmware using Arduino CLI; no hardware is touched."""
import hashlib
import pathlib
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent
URL = "https://espressif.github.io/arduino-esp32/package_esp32_index.json"
COMMIT = "c32f008b961f73935c815f68fd2527eba95d6ed3"
FQBN = "esp32:esp32:esp32:PartitionScheme=huge_app,FlashSize=4M"


def run(*args):
    subprocess.run(args, check=True, cwd=ROOT)


def main():
    for tool in ("arduino-cli", "git"):
        if not shutil.which(tool):
            sys.exit(f"Install {tool} and add it to PATH first.")
    library = ROOT / ".deps" / "ESP32Wiimote"
    library.parent.mkdir(exist_ok=True)
    if not library.exists():
        run("git", "clone", "https://github.com/andremmfaria/ESP32Wiimote.git", str(library))
    run("git", "-C", str(library), "checkout", "--detach", COMMIT)
    if subprocess.check_output(["git", "-C", str(library), "status", "--porcelain"], text=True).strip():
        sys.exit("Dependency tree is not clean. Refusing to build.")
    run("arduino-cli", "core", "update-index", "--additional-urls", URL)
    run("arduino-cli", "core", "install", "esp32:esp32@3.3.7", "--additional-urls", URL)
    run("arduino-cli", "lib", "update-index")
    run("arduino-cli", "lib", "install", "PubSubClient@2.8")
    out = ROOT / "dist"
    if out.exists():
        shutil.rmtree(out)
    out.mkdir()
    run("arduino-cli", "compile", "--fqbn", FQBN, "--libraries", str(library.parent),
        "--output-dir", str(out), str(ROOT / "firmware" / "wiimote_firetv"))
    app = out / "wiimote_firetv.ino.bin"
    if not app.exists():
        sys.exit("Expected application binary missing.")
    if app.stat().st_size > 0x300000:
        sys.exit("Application exceeds huge_app partition.")
    shutil.copyfile(ROOT / "NOTICE.md", out / "NOTICE.md")
    shutil.copyfile(library / "LICENSE.md", out / "ESP32Wiimote-LICENSE.md")
    bins = sorted(out.glob("*.bin"))
    (out / "SHA256SUMS").write_text("".join(f"{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.name}\n" for p in bins), encoding="ascii")
    for p in bins:
        print(f"{p.name}: {p.stat().st_size} bytes")
    print("Build complete. Review README before flashing. No device was modified.")


if __name__ == "__main__":
    main()
