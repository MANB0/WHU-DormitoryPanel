import argparse
import time
from pathlib import Path

import serial


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="Capture an ESP32 serial log")
    parser.add_argument("--port", required=True, help="serial port, e.g. COM5")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--seconds", type=int, default=60)
    parser.add_argument(
        "--output",
        type=Path,
        default=Path(__file__).with_name("serial-monitor.log"),
    )
    return parser.parse_args()


def main() -> None:
    args = parse_args()
    port = serial.Serial(args.port, args.baud, timeout=0.1)
    port.dtr = False
    port.rts = False
    deadline = time.time() + args.seconds

    with args.output.open("wb") as log:
        try:
            while time.time() < deadline:
                chunk = port.read(port.in_waiting or 1)
                if chunk:
                    log.write(chunk)
                    log.flush()
        finally:
            port.close()


if __name__ == "__main__":
    main()
