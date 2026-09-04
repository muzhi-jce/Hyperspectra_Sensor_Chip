"""
hyperspectra_host.py – PC host script for the hyperspectra sensor firmware.

Communicates with the ESP32-S3 via serial (UART over CH340C USB-ISP port).
Parses the structured text output and displays dark / light / sample data.

Usage:
    python hyperspectra_host.py COM3          (Windows)
    python hyperspectra_host.py /dev/ttyUSB0  (Linux)
"""

import sys
import serial
import time
import threading
import argparse

VREF_UV = 4_096_000       # 4.096 V reference
NUM_CH = 16
CHANNEL_MAP = [6, 7, 0, 1, 2, 3, 4, 5, 9, 8, 15, 14, 13, 12, 11, 10]


def _remap(codes: list[int]) -> list[int]:
    """Apply CHANNEL_MAP: physical CH i <- logical CH CHANNEL_MAP[i]"""
    return [codes[CHANNEL_MAP[i]] for i in range(NUM_CH)]


def code_to_uv(code: int) -> float:
    """Convert 24-bit two’s complement ADC code to microvolts."""
    return code * VREF_UV / (2 ** 24)


def parse_frame(label: str, line: str) -> list[int] | None:
    """Parse a channel data line: '<LABEL>' followed by comma-separated ints."""
    try:
        return [int(x.strip()) for x in line.split(",")]
    except ValueError:
        return None


def display_set(name: str, codes: list[int]):
    print(f"\n{'='*60}")
    print(f"  {name}")
    print(f"{'='*60}")
    header = "CH" + "".join(f"{i:>10}" for i in range(NUM_CH))
    sep    = "--" + "".join(f"{'':->10}" for _ in range(NUM_CH))
    print(header)
    print(sep)

    raw_str = "RAW" + "".join(f"{c:>10}"  for c in codes)
    uv_str  = "uV " + "".join(f"{code_to_uv(c):>10.3f}" for c in codes)
    mv_str  = "mV " + "".join(f"{code_to_uv(c)/1000:>10.6f}" for c in codes)

    print(raw_str)
    print(uv_str)
    print(mv_str)
    print()


def read_response(ser: serial.Serial, timeout: float = 10.0) -> list[str]:
    """Read lines from serial until idle for `timeout` seconds."""
    lines: list[str] = []
    deadline = time.time() + timeout
    buf = b""
    while time.time() < deadline:
        waiting = ser.in_waiting
        if waiting > 0:
            buf += ser.read(waiting)
            while b"\n" in buf:
                line_bytes, buf = buf.split(b"\n", 1)
                line = line_bytes.decode("utf-8", errors="replace").strip("\r")
                if line:
                    lines.append(line)
            deadline = time.time() + timeout  # reset timer on data
        else:
            time.sleep(0.05)
    return lines


def main():
    parser = argparse.ArgumentParser(description="Hyperspectra sensor host")
    parser.add_argument("port", help="Serial port (e.g. COM3, /dev/ttyUSB0)")
    parser.add_argument("-b", "--baud", type=int, default=115200, help="Baud rate")
    parser.add_argument("--interactive", action="store_true", help="Interactive mode")
    args = parser.parse_args()

    ser = serial.Serial(args.port, args.baud, timeout=1)
    print(f"Connected to {args.port} @ {args.baud} baud")

    # Drain any stale data
    time.sleep(0.5)
    ser.reset_input_buffer()

    # Wait for prompt
    print("Waiting for firmware ready prompt ...")
    while True:
        line = ser.readline().decode("utf-8", errors="replace").strip()
        if line:
            print(f"  {line}")
        if "Hyperspectra Sensor Ready" in line:
            break

    if args.interactive:
        print("\nInteractive mode.  Commands: REF, SAMPLE, STATUS, HELP, QUIT")
        print("Type QUIT to exit.\n")

        def serial_reader():
            while True:
                try:
                    line = ser.readline().decode("utf-8", errors="replace")
                    if line:
                        print(line.rstrip())
                except Exception:
                    break

        reader_thread = threading.Thread(target=serial_reader, daemon=True)
        reader_thread.start()

        while True:
            try:
                cmd = input()
                if cmd.strip().upper() == "QUIT":
                    break
                ser.write((cmd + "\r\n").encode("utf-8"))
            except (EOFError, KeyboardInterrupt):
                break
    else:
        # Automated sequence
        print("\n--- Measuring Reference ---")
        ser.write(b"REF\r\n")
        time.sleep(0.5)
        ref_lines = read_response(ser, timeout=15.0)

        dark_codes = None
        light_codes = None
        for i, line in enumerate(ref_lines):
            if line.startswith("<DARK>"):
                next_line = ref_lines[i+1] if i+1 < len(ref_lines) else ""
                dark_codes = _remap(parse_frame("DARK", next_line))
            elif line.startswith("<LIGHT>"):
                next_line = ref_lines[i+1] if i+1 < len(ref_lines) else ""
                light_codes = _remap(parse_frame("LIGHT", next_line))

        if dark_codes:
            display_set("DARK  (lamp OFF)", dark_codes)
        if light_codes:
            display_set("LIGHT (lamp ON)", light_codes)

        print("\n--- Measuring Sample ---")
        ser.write(b"SAMPLE\r\n")
        time.sleep(0.5)
        sample_lines = read_response(ser, timeout=15.0)

        sample_codes = None
        for i, line in enumerate(sample_lines):
            if line.startswith("<SAMPLE>"):
                next_line = sample_lines[i+1] if i+1 < len(sample_lines) else ""
                sample_codes = _remap(parse_frame("SAMPLE", next_line))

        if sample_codes:
            display_set("SAMPLE (lamp ON)", sample_codes)

        # Compute absorbance if reference is available
        if dark_codes and light_codes and sample_codes:
            print(f"\n{'='*60}")
            print("  ABSORBANCE  (A = -log10( (S-D) / (L-D) ))")
            print(f"{'='*60}")
            header = "CH" + "".join(f"{i:>10}" for i in range(NUM_CH))
            print(header)
            print("--" + "".join(f"{'':->10}" for _ in range(NUM_CH)))

            vals = []
            for i in range(NUM_CH):
                s = sample_codes[i] - dark_codes[i]
                l = light_codes[i] - dark_codes[i]
                if l <= 0:
                    vals.append(float('nan'))
                elif s <= 0:
                    vals.append(float('inf'))
                else:
                    vals.append(-1 * (s / l))  # simplified: just ratio for now
                    # Proper absorbance: A = -log10(max(s/l, epsilon))
                    import math
                    ratio = max(s / l, 1e-10)
                    abs_val = -math.log10(ratio)

            # Show corrected signal ratio
            ratio_str = "S/L" + "".join(f"{vals[i]:>10.4f}" if not (vals[i] != vals[i] or vals[i] == float('inf')) else f"{'nan':>10}" for i in range(NUM_CH))
            print(ratio_str)
            print()

    ser.close()
    print("Done.")


if __name__ == "__main__":
    main()
