"""Build an offline 480x480 LVGL panel emulator from the bundled LVGL and UI."""
import argparse
from pathlib import Path
import os
import subprocess
from concurrent.futures import ThreadPoolExecutor

root = Path(__file__).resolve().parents[1]
lv = root / "lib" / "lvgl"
host = root / "tests" / "simulator"
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--zig", type=Path, help="use zig cc and zig c++")
parser.add_argument("--build", type=Path, required=True, help="temporary build directory")
parser.add_argument("--lv-only", action="store_true")
args = parser.parse_args()
out = args.build.resolve()
out.mkdir(parents=True, exist_ok=True)
zig = str(args.zig.resolve()) if args.zig else None
cc = [zig, "cc"] if zig else [os.environ.get("CC", "cc")]
cxx = [zig, "c++"] if zig else [os.environ.get("CXX", "c++")]
config = (lv/"lv_conf.h").read_text(encoding="utf-8").replace("#define LV_USE_FS_FATFS 1", "#define LV_USE_FS_FATFS 0")
config = config.replace("LV_ASSERT_HANDLER_INCLUDE <stdint.h>", "LV_ASSERT_HANDLER_INCLUDE <stdlib.h>").replace("LV_ASSERT_HANDLER while(1);", "LV_ASSERT_HANDLER abort();")
header = out / "lv_conf.h"
if not header.exists() or header.read_text(encoding="utf-8") != config:
    header.write_text(config, encoding="utf-8")
flags = ["-O0", "-UNDEBUG", "-DLV_CONF_INCLUDE_SIMPLE", "-I", out, "-I", host, "-I", lv, "-I", lv/"src", "-I", root/"include"]
os.chdir(out)
sources = sorted((lv/"src").rglob("*.c")) + [root/"src/ui_font_cn_16.c"]


def compile_c(source):
    obj = out / ("_".join(source.relative_to(root).parts) + ".o")
    if not obj.exists() or obj.stat().st_mtime < max(p.stat().st_mtime for p in (source, header, host / "Arduino.h")):
        subprocess.run([*cc, *flags, "-std=gnu11", "-c", source, "-o", obj], check=True)
    return obj.name


with ThreadPoolExecutor(max_workers=5) as pool:
    objects = list(pool.map(compile_c, sources))
print("Compiled", len(objects), "LVGL and font sources", flush=True)
if args.lv_only:
    raise SystemExit(0)
exe = out / ("panel.exe" if os.name == "nt" else "panel")
ui = (root / "src" / "main.cpp").read_text(encoding="utf8")
parts = [
    ("LV_FONT_DECLARE(", "Arduino_ESP32RGBPanel *rgb_bus"),
    ("lv_obj_t *main_screen", "IRMideaAC midea_aircon("),
    ("String scanned_ssids", "uint8_t midea_mode("),
    ("void send_current_aircon_command()", "void initialize_aircon_ir()"),
    ("void set_electricity_refresh_text(", "void display_flush("),
    ("void touch_read(", "void initialize_display_and_touch()"),
]
with (out / "ui.inc").open("w", encoding="utf8") as f:
    for start, end in parts:
        i = ui.index(start)
        j = ui.index(end, i)
        line = ui.count("\n", 0, i) + 1
        f.write(f'\n#line {line} "main.cpp"\n' + ui[i:j])
        if start == "String scanned_ssids":
            f.write("void send_aircon_state(AirconProfile, AirconMode, uint8_t, bool) {}\n")
    f.write("\n}\n")
(out / "objects.rsp").write_text("\n".join(objects))
subprocess.run([*cxx, *flags, "-std=c++11", "-I", root / "src", "-I", out, host / "panel.cpp",
                "@objects.rsp", "-o", exe], check=True)
subprocess.run([exe], timeout=45, check=True)

# Encode the simulated display's native RGB rows directly as PNG screenshots.
import struct
import zlib


def chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))


for path in out.glob("*.rgb"):
    raw = path.read_bytes()
    assert len(raw) == 480 * 480 * 3
    rows = b"".join(b"\0" + raw[y:y + 1440] for y in range(0, len(raw), 1440))
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 480, 480, 8, 2, 0, 0, 0))
    path.with_suffix(".png").write_bytes(png + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))
