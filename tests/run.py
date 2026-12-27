"""Build isolated host tests. No network calls or serial access."""
from argparse import ArgumentParser
from pathlib import Path
from tempfile import TemporaryDirectory
import os
import subprocess

TESTS = Path(__file__).resolve().parent
ROOT = TESTS.parent

# Compile the production handlers with test doubles in place of LVGL, FreeRTOS,
# sockets and the device. Missing/renamed source anchors fail the build loudly.
UI = [
    ("String scanned_ssids", "bool touch_was_pressed"),
    ("RefreshPlan electricity_refresh;", "uint32_t cached_payment_amount_cents"),
    ("struct ElectricityRoomConfig", "enum class LocalPaymentStage"),
    ("void load_screen(lv_obj_t", "void show_main_event"),
    ("void set_electricity_refresh_text(", "void show_electricity_data("),
    ("void queue_refresh_after_wifi(", "void set_label_font("),
    ("void refresh_wifi_controls(", "bool keyboard_is_visible("),
    ("int find_scanned_ssid(", "void display_flush("),
    ("void set_room_status(", "void scan_event("),
]
AIRCON = [
    ("enum class AirconProfile", "IRMideaAC midea_aircon"),
    ("void load_aircon_settings(", "template <class T>"),
    ("uint8_t midea_mode(", "void initialize_aircon_ir("),
    ("void show_aircon_model_event(", "void show_electricity_event("),
    ("void aircon_pair_test_event(", "void set_room_status("),
]
# This block lives inside loop(), so include it inside the fixture's tick().
AIRCON_TICK = [("if (temperature_pending && millis()", "if (keyboard_dismiss_requested)")]
CLIENT = [
    ("struct ReadSession {", "void release_location_result"),
    ("struct LocationRequest {", "int random_bytes("),
    ("String json_text(", "String md5_hex("),
    ("double read_number(", "int month_number("),
    ("bool login(", "bool payment_details_match("),
]
PAYMENT = [
    ("struct PaymentRequest {", "struct LocationRequest {"),
    ("String json_text(", "String md5_hex("),
    ("double read_number(", "bool read_online("),
    ("bool payment_details_match(", "void run_fetch("),
    ("void run_payment(", "}  // namespace"),
    ("bool electricity_can_change_room(", "bool electricity_set_room_id("),
    ("uint32_t electricity_payment_cooldown_seconds()", None),
]


def extract(name, sections, path):
    source = (ROOT / "src" / name).read_text(encoding="utf-8")
    with path.open("w", encoding="utf-8") as fp:
        for start, stop in sections:
            i = source.index(start)
            j = source.index(stop, i) if stop else len(source)
            line = source.count("\n", 0, i) + 1
            fp.write(f'\n#line {line} "{name}"\n')
            fp.write(source[i:j])


def main():
    args = ArgumentParser(description=__doc__)
    args.add_argument("--zig", metavar="FILE", help="use zig cc / zig c++")
    args.add_argument("--cjson", type=Path, metavar="DIR",
                      help="also run API fixtures using local cJSON.c and cJSON.h")
    opts = args.parse_args()
    cc = [opts.zig, "cc"] if opts.zig else [os.getenv("CC", "cc")]
    cxx = [opts.zig, "c++"] if opts.zig else [os.getenv("CXX", "c++")]
    with TemporaryDirectory(prefix="panel-tests-") as tmp:
        output = Path(tmp)
        flags = ["-std=c++11", "-O0", "-UNDEBUG", "-I", ROOT / "include", "-I", output]

        def run(src, *extra):
            exe = output / (src.stem + (".exe" if os.name == "nt" else ""))
            subprocess.run([*cxx, *flags, src, *extra, "-o", exe], check=True)
            subprocess.run([exe], check=True)

        for test in sorted(TESTS.glob("*_test.cpp")):
            run(test, "-Wall", "-Wextra", "-Werror")
        extract("main.cpp", UI, output / "actual.inc")
        run(TESTS / "fixtures" / "panel_ui.cpp")
        extract("main.cpp", AIRCON, output / "aircon.inc")
        extract("main.cpp", AIRCON_TICK, output / "aircon_tick.inc")
        run(TESTS / "fixtures" / "aircon.cpp", "-Wall", "-Wextra", "-Werror")
        if opts.cjson:
            extract("electricity_client.cpp", CLIENT, output / "core.inc")
            extract("electricity_client.cpp", PAYMENT, output / "payment.inc")
            obj = output / "cjson.o"
            subprocess.run([*cc, "-c", opts.cjson / "cJSON.c", "-o", obj], check=True)
            run(TESTS / "fixtures" / "school_api.cpp", "-I", opts.cjson, obj)
            run(TESTS / "fixtures" / "usage_api.cpp", "-I", opts.cjson, obj)
            run(TESTS / "fixtures" / "payment_client.cpp", "-I", opts.cjson, obj)
        else:
            print("SKIP HTTP fixtures. Use --cjson with a local cJSON 1.7.17 source tree.")


if __name__ == "__main__":
    main()
