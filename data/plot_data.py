    #!/usr/bin/env python3
"""
Hyperspectra Sensor Data Capture & Plot Tool

Modes:
  python data/plot_data.py --port COM4          # live capture + plot
  python data/plot_data.py --load <file>         # plot from saved log
"""

import argparse, re, time, sys
import matplotlib.pyplot as plt
import numpy as np

NUM_CHANNELS = 16
VREF_UV = 4_096_000

def code_to_uv(code: int) -> float:
    return code * VREF_UV / 2**24

# ---------------------------------------------------------------------------

def capture(port: str, baud: int = 115200, timeout: int = 120):
    import serial
    ser = serial.Serial(port, baud, timeout=2)
    time.sleep(2)
    ser.reset_input_buffer()

    data: dict[str, list[float]] = {}
    section_re = re.compile(r"<(\w+)>")

    def drain_until_prompt(t_o: float):
        t0 = time.monotonic()
        while time.monotonic() - t0 < t_o:
            try:
                line = ser.readline().decode(errors="replace").strip()
                if line == "> " or line == ">":
                    return
            except:
                return

    def send_cmd(cmd: str):
        ser.write((cmd + "\n").encode())
        ser.flush()

    def read_csv_line(t_o: float) -> list[int] | None:
        t0 = time.monotonic()
        while time.monotonic() - t0 < t_o:
            try:
                line = ser.readline().decode(errors="replace").strip()
            except:
                continue
            if not line:
                continue
            parts = line.split(",")
            if len(parts) == NUM_CHANNELS:
                try:
                    return [int(p) for p in parts]
                except ValueError:
                    continue
            if section_re.match(line) or line.startswith(">>>"):
                continue        # skip markers
        return None

    def wait_for_section(label: str) -> list[float] | None:
        marker = f"<{label}>"
        t0 = time.monotonic()
        while time.monotonic() - t0 < timeout:
            try:
                line = ser.readline().decode(errors="replace").strip()
            except:
                continue
            if line == marker:
                raw = read_csv_line(timeout)
                if raw:
                    return [code_to_uv(c) for c in raw]
        return None

    print(f"Connecting to {port} ...")
    drain_until_prompt(10)

    print("Sending REF ...")
    send_cmd("REF")
    dark = wait_for_section("DARK")
    if dark:
        data["DARK"] = dark
        print(f"  DARK   {len(dark)} channels")
    light = wait_for_section("LIGHT")
    if light:
        data["LIGHT"] = light
        print(f"  LIGHT  {len(light)} channels")

    drain_until_prompt(5)

    print("Sending SAMPLE ...")
    send_cmd("SAMPLE")
    sample = wait_for_section("SAMPLE")
    if sample:
        data["SAMPLE"] = sample
        print(f"  SAMPLE {len(sample)} channels")

    ser.close()
    return data

# ---------------------------------------------------------------------------

def load_from_file(path: str):
    data: dict[str, list[float]] = {}
    current_label = None
    section_re = re.compile(r"<(\w+)>")
    with open(path) as f:
        for line in f:
            line = line.strip()
            m = section_re.match(line)
            if m:
                current_label = m.group(1)
                continue
            if current_label:
                parts = line.split(",")
                if len(parts) == NUM_CHANNELS:
                    try:
                        raw = [int(p) for p in parts]
                        data[current_label] = [code_to_uv(c) for c in raw]
                    except ValueError:
                        pass
                    current_label = None
    return data

# ---------------------------------------------------------------------------

def plot(data: dict, save: str | None = None):
    ch = np.arange(NUM_CHANNELS)
    fig, (ax1, ax2) = plt.subplots(2, 1, figsize=(10, 8), sharex=True)

    colors = {"DARK": "#555555", "LIGHT": "#ff8800", "SAMPLE": "#2266cc"}
    labels = {"DARK": "Dark (lamp off)", "LIGHT": "Light (lamp on, ref)", "SAMPLE": "Sample"}

    for key in ("DARK", "LIGHT", "SAMPLE"):
        if key in data:
            uv = np.array(data[key])
            ax1.plot(ch, uv, "o-", label=labels.get(key, key),
                     color=colors.get(key), markersize=4)

    ax1.set_ylabel("Voltage (µV)")
    ax1.legend()
    ax1.grid(True, alpha=0.3)
    ax1.set_title("LTC2448 16-Channel Measurement")

    if "DARK" in data and "LIGHT" in data:
        dark = np.array(data["DARK"])
        light = np.array(data["LIGHT"])

        if "SAMPLE" in data:
            sample = np.array(data["SAMPLE"])
            trans = (sample - dark) / (light - dark + 1e-12) * 100
            ax2.plot(ch, trans, "s-", color="#22aa44", markersize=4)
            ax2.set_ylabel("Transmittance (%)")
            ax2.set_ylim(bottom=-5, top=105)
        else:
            ax2.plot(ch, light - dark, "s-", color="#22aa44", markersize=4)
            ax2.set_ylabel("Light - Dark (µV)")

    ax2.set_xlabel("Channel")
    ax2.set_xticks(ch)
    ax2.set_xticklabels([str(i) for i in ch])
    ax2.grid(True, alpha=0.3)

    plt.tight_layout()
    if save:
        plt.savefig(save, dpi=150)
        print(f"Saved: {save}")
    else:
        plt.show()

# ---------------------------------------------------------------------------

if __name__ == "__main__":
    p = argparse.ArgumentParser(description="Hyperspectra data capture & plot")
    p.add_argument("--port", "-p", help="Serial port (e.g. COM4)")
    p.add_argument("--baud", type=int, default=115200)
    p.add_argument("--load", "-l", help="Load from log file instead of live capture")
    p.add_argument("--save", "-s", help="Save plot to file instead of showing")
    args = p.parse_args()

    if args.load:
        d = load_from_file(args.load)
    elif args.port:
        d = capture(args.port, args.baud)
    else:
        print("Provide --port COM4 for live capture or --load <file> for offline plot")
        sys.exit(1)

    if not d:
        print("No data captured")
        sys.exit(1)

    plot(d, args.save)
