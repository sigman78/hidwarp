"""Collects the license texts of third-party code in the released files.

    python tools/licenses.py windows OUT    crates used by cli/ and tray/
    python tools/licenses.py firmware OUT   ESP-IDF parts linked into the firmware (needs IDF_PATH)

Fails when a text is missing, so that a dependency without one is noticed.
"""
import json
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# ESP-IDF itself, and the parts of it with their own terms that the firmware links.
IDF_FILES = {
    "ESP-IDF": ["LICENSE"],
    "Apache NimBLE": ["components/bt/host/nimble/nimble/LICENSE", "components/bt/host/nimble/nimble/NOTICE"],
    "TinyCrypt": ["components/bt/common/tinycrypt/LICENSE"],
    "ESP32-C6 Bluetooth controller library": ["components/bt/controller/lib_esp32c6/esp32c6-bt-lib/NOTICE"],
    "ESP coexistence library": ["components/esp_coex/lib/LICENSE"],
    "ESP PHY library": ["components/esp_phy/lib/LICENSE"],
    "FreeRTOS kernel": ["components/freertos/FreeRTOS-Kernel/LICENSE.md"],
    "Mbed TLS": ["components/mbedtls/mbedtls/LICENSE"],
    "TF-PSA-Crypto": ["components/mbedtls/mbedtls/tf-psa-crypto/LICENSE"],
    "Newlib": ["components/esp_libc/COPYING.NEWLIB"],
    "picolibc": ["components/esp_libc/COPYING.picolibc"],
}


def crates():
    """{"name version (license), url": [license files]}"""
    found = {}
    for part in ("cli", "tray"):
        meta = json.loads(subprocess.check_output(
            ["cargo", "metadata", "--format-version", "1", "--locked",
             "--filter-platform", "x86_64-pc-windows-msvc"], cwd=ROOT / part))
        for p in meta["packages"]:
            if not p["source"]:
                continue  # our own
            files = [f for f in Path(p["manifest_path"]).parent.iterdir()
                     if f.is_file() and f.name.upper().startswith(("LICENSE", "COPYING", "NOTICE"))]
            url = f"https://crates.io/crates/{p['name']}/{p['version']}"
            found[f"{p['name']} {p['version']} ({p['license']}), {url}"] = sorted(files)
    # A few crates ship no text. Where Apache-2.0 is among their licenses, its text is always the same.
    apache = next(f for n, files in found.items() if n.startswith("anyhow ")
                  for f in files if f.name == "LICENSE-APACHE")
    return {n: files or ([apache] if "Apache-2.0" in n else []) for n, files in found.items()}


def main():
    kind, out = sys.argv[1:]
    if kind == "windows":
        parts = crates()
        intro = ("The Rust standard library (MIT OR Apache-2.0, https://www.rust-lang.org) and the "
                 "source of every crate below are available at the given addresses.")
    else:
        idf = Path(os.environ["IDF_PATH"])
        parts = {name: [idf / f for f in files] for name, files in IDF_FILES.items()}
        intro = "Built with ESP-IDF, https://github.com/espressif/esp-idf."

    missing = [n for n, files in parts.items() if not files or not all(f.is_file() for f in files)]
    if missing:
        sys.exit("no license text found for: " + "; ".join(missing))

    by_text = {}  # many crates share the same text
    for name, files in parts.items():
        for f in files:
            text = f.read_text(encoding="utf-8", errors="replace").strip()
            by_text.setdefault(text, []).append(name)
    rule = "=" * 80
    doc = ["HIDWarp contains the third-party software listed here, under these licenses.", intro]
    doc += [f"{rule}\n" + "\n".join(dict.fromkeys(names)) + f"\n{rule}\n\n{text}"
            for text, names in by_text.items()]
    Path(out).write_text("\n\n".join(doc) + "\n", encoding="utf-8", newline="\n")
    print(f"{out}: {len(parts)} parts, {len(by_text)} texts")


main()
