"""Read an ESP32 serial log for a bounded time, optionally resetting via RTS."""

import argparse
import time

import serial


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", required=True)
    parser.add_argument("--seconds", type=float, default=45)
    parser.add_argument("--reset", action="store_true")
    args = parser.parse_args()

    with serial.Serial(args.port, 115200, timeout=0.25) as port:
        if args.reset:
            port.dtr = False
            port.rts = True
            time.sleep(0.12)
            port.rts = False
        deadline = time.monotonic() + args.seconds
        while time.monotonic() < deadline:
            data = port.read(1024)
            if data:
                print(data.decode("utf-8", "replace"), end="", flush=True)


if __name__ == "__main__":
    main()
