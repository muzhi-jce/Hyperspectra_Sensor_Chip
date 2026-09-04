"""
hyperspectra_gui.py – GUI host for the hyperspectra sensor firmware.

Provides tkinter + matplotlib interface for:
  - Serial connection management
  - REF / SAMPLE / STATUS / OSR commands
  - 16-channel bar chart (DARK / LIGHT / SAMPLE / Corrected / Absorbance)
  - CSV export with user-chosen path

Usage:
    python hyperspectra_gui.py
"""

import tkinter as tk
from tkinter import ttk, filedialog, messagebox
import serial
import serial.tools.list_ports
import threading
import queue
import time
import csv
import os
from datetime import datetime

import matplotlib
matplotlib.use("TkAgg")
from matplotlib.backends.backend_tkagg import FigureCanvasTkAgg
from matplotlib.figure import Figure

# ---------------------------------------------------------------------------
# Constants
# ---------------------------------------------------------------------------
VREF_UV = 4_096_000
NUM_CH = 16
CHANNEL_MAP = [6, 7, 0, 1, 2, 3, 4, 5, 9, 8, 15, 14, 13, 12, 11, 10]
OSR_VALUES = [64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768]
BAUD_RATES = [9600, 115200, 230400, 460800, 921600]

# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------

def code_to_uv(code: int) -> float:
    return code * VREF_UV / (2 ** 24)


def parse_channel_line(line: str) -> list[int] | None:
    """Parse comma-separated ADC codes, e.g. '411938,10943,8438,...'"""
    try:
        vals = [int(x.strip()) for x in line.split(",")]
        if len(vals) == NUM_CH:
            return vals
        return None
    except ValueError:
        return None


# ---------------------------------------------------------------------------
# Serial reader thread
# ---------------------------------------------------------------------------

class SerialReader(threading.Thread):
    """Background thread that reads lines from serial and puts parsed frames
    onto a queue for the main (GUI) thread."""

    def __init__(self, ser: serial.Serial, data_queue: queue.Queue,
                 log_queue: queue.Queue):
        super().__init__(daemon=True)
        self.ser = ser
        self.data_queue = data_queue
        self.log_queue = log_queue
        self._stop = threading.Event()

    def stop(self):
        self._stop.set()

    def run(self):
        buf = b""
        while not self._stop.is_set():
            try:
                waiting = self.ser.in_waiting
                if waiting > 0:
                    buf += self.ser.read(waiting)
                    while b"\n" in buf:
                        raw, buf = buf.split(b"\n", 1)
                        line = raw.decode("utf-8", errors="replace").strip("\r")
                        if line:
                            self._process(line)
                else:
                    time.sleep(0.05)
            except (serial.SerialException, OSError):
                self.log_queue.put(("error", "Serial port disconnected"))
                break
            except Exception as e:
                self.log_queue.put(("error", str(e)))
                time.sleep(0.1)

    def _process(self, line: str):
        """Parse known tagged frames and push to queue."""
        self.log_queue.put(("info", line))

        for tag in ("DARK", "LIGHT", "SAMPLE"):
            if line.startswith(f"<{tag}>"):
                self.log_queue.put(("frame_tag", tag))
                break
        else:
            # Might be a data line (comma-separated ints)
            codes = parse_channel_line(line)
            if codes is not None:
                # This data line belongs to the most recent frame tag
                self.data_queue.put(("channel_data", codes))


# ---------------------------------------------------------------------------
# Main application
# ---------------------------------------------------------------------------

class HyperspectraGUI:
    def __init__(self, root: tk.Tk):
        self.root = root
        self.root.title("Hyperspectra Sensor Control")
        self.root.protocol("WM_DELETE_WINDOW", self._on_close)

        # Serial state
        self.ser: serial.Serial | None = None
        self.reader: SerialReader | None = None
        self.data_queue = queue.Queue()
        self.log_queue = queue.Queue()

        # Measurement data
        self.dark_codes: list[int] | None = None
        self.light_codes: list[int] | None = None
        self.sample_codes: list[int] | None = None
        self.pending_frame: str | None = None

        # Save directory
        self.save_dir = tk.StringVar(value=os.getcwd())

        # OSR state
        self.osr_val = tk.IntVar(value=256)
        self.osr_speed = tk.StringVar(value="1X")

        # Build UI
        self._build_connection_bar()
        self._build_control_bar()
        self._build_chart()
        self._build_table()
        self._build_status_bar()

        # Poll queues
        self._poll()

    # ---- UI construction ---------------------------------------------------

    def _build_connection_bar(self):
        frame = ttk.Frame(self.root, padding=4)
        frame.pack(fill=tk.X, padx=4, pady=(4, 0))

        ttk.Label(frame, text="Port:").pack(side=tk.LEFT)
        self.port_var = tk.StringVar(value="COM4")
        self.port_combo = ttk.Combobox(frame, textvariable=self.port_var,
                                       width=10, state="readonly")
        ports = [p.device for p in serial.tools.list_ports.comports()]
        if not ports:
            ports = ["COM4"]
        self.port_combo["values"] = ports
        self.port_combo.pack(side=tk.LEFT, padx=2)

        ttk.Label(frame, text="Baud:").pack(side=tk.LEFT, padx=(8, 0))
        self.baud_var = tk.StringVar(value="115200")
        self.baud_combo = ttk.Combobox(frame, textvariable=self.baud_var,
                                       values=[str(b) for b in BAUD_RATES],
                                       width=8, state="readonly")
        self.baud_combo.pack(side=tk.LEFT, padx=2)

        self.connect_btn = ttk.Button(frame, text="Connect",
                                      command=self._connect)
        self.connect_btn.pack(side=tk.LEFT, padx=2)

        self.disconnect_btn = ttk.Button(frame, text="Disconnect",
                                         command=self._disconnect,
                                         state=tk.DISABLED)
        self.disconnect_btn.pack(side=tk.LEFT, padx=2)

    def _build_control_bar(self):
        frame = ttk.Frame(self.root, padding=4)
        frame.pack(fill=tk.X, padx=4, pady=2)

        self.ref_btn = ttk.Button(frame, text="REF",
                                  command=lambda: self._send_cmd("REF"),
                                  state=tk.DISABLED)
        self.ref_btn.pack(side=tk.LEFT, padx=2)

        self.sample_btn = ttk.Button(frame, text="SAMPLE",
                                     command=lambda: self._send_cmd("SAMPLE"),
                                     state=tk.DISABLED)
        self.sample_btn.pack(side=tk.LEFT, padx=2)

        self.status_btn = ttk.Button(frame, text="STATUS",
                                     command=lambda: self._send_cmd("STATUS"),
                                     state=tk.DISABLED)
        self.status_btn.pack(side=tk.LEFT, padx=2)

        ttk.Separator(frame, orient=tk.VERTICAL).pack(side=tk.LEFT,
                                                       fill=tk.Y, padx=8)

        ttk.Label(frame, text="OSR:").pack(side=tk.LEFT, padx=(0, 2))
        self.osr_combo = ttk.Combobox(frame, textvariable=self.osr_val,
                                      values=OSR_VALUES, width=7,
                                      state="readonly")
        self.osr_combo.pack(side=tk.LEFT, padx=2)

        self.speed_combo = ttk.Combobox(frame, textvariable=self.osr_speed,
                                        values=["1X", "2X"], width=4,
                                        state="readonly")
        self.speed_combo.pack(side=tk.LEFT, padx=2)

        self.osr_btn = ttk.Button(frame, text="Set OSR",
                                  command=self._set_osr,
                                  state=tk.DISABLED)
        self.osr_btn.pack(side=tk.LEFT, padx=2)

        ttk.Separator(frame, orient=tk.VERTICAL).pack(side=tk.LEFT,
                                                       fill=tk.Y, padx=8)

        self.view_var = tk.StringVar(value="LIGHT")
        for label, value in [("DARK", "DARK"), ("LIGHT", "LIGHT"),
                              ("SAMPLE", "SAMPLE"), ("Normalized", "NORM")]:
            rb = ttk.Radiobutton(frame, text=label, variable=self.view_var,
                                 value=value, command=self._refresh_chart)
            rb.pack(side=tk.LEFT, padx=2)

    def _build_chart(self):
        frame = ttk.Frame(self.root, padding=4)
        frame.pack(fill=tk.BOTH, expand=True, padx=4)

        self.fig = Figure(figsize=(8, 3.5), dpi=100)
        self.ax = self.fig.add_subplot(111)
        self.fig.tight_layout(pad=2.0)
        self.fig.subplots_adjust(bottom=0.15, left=0.08, right=0.98, top=0.95)

        self.canvas = FigureCanvasTkAgg(self.fig, master=frame)
        self.canvas.get_tk_widget().pack(fill=tk.BOTH, expand=True)
        self.canvas.draw()

        frame2 = ttk.Frame(self.root, padding=(4, 0, 4, 2))
        frame2.pack(fill=tk.X, padx=4)
        self.save_btn = ttk.Button(frame2, text="Save CSV...",
                                   command=self._save_csv)
        self.save_btn.pack(side=tk.LEFT)

    def _build_table(self):
        container = ttk.Frame(self.root, padding=4)
        container.pack(fill=tk.X, padx=4, pady=(0, 2))

        columns = ("ch", "dark_uv", "light_uv", "sample_uv", "abs")
        self.tree = ttk.Treeview(container, columns=columns, show="headings",
                                 height=8)
        self.tree.heading("ch", text="CH")
        self.tree.heading("dark_uv", text="DARK (μV)")
        self.tree.heading("light_uv", text="LIGHT (μV)")
        self.tree.heading("sample_uv", text="SAMPLE (μV)")
        self.tree.heading("abs", text="(S-D)/(L-D)")

        self.tree.column("ch", width=35, anchor=tk.CENTER)
        self.tree.column("dark_uv", width=110, anchor=tk.E)
        self.tree.column("light_uv", width=110, anchor=tk.E)
        self.tree.column("sample_uv", width=110, anchor=tk.E)
        self.tree.column("abs", width=110, anchor=tk.E)

        scrollbar = ttk.Scrollbar(container, orient=tk.VERTICAL,
                                  command=self.tree.yview)
        self.tree.configure(yscrollcommand=scrollbar.set)
        self.tree.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)
        scrollbar.pack(side=tk.RIGHT, fill=tk.Y)

    def _build_status_bar(self):
        frame = ttk.Frame(self.root, padding=(4, 1, 4, 2))
        frame.pack(fill=tk.X, side=tk.BOTTOM, padx=4)

        self.status_var = tk.StringVar(value="Status: Disconnected")
        ttk.Label(frame, textvariable=self.status_var).pack(side=tk.LEFT)

        self.data_valid_var = tk.StringVar(value="")
        ttk.Label(frame, textvariable=self.data_valid_var).pack(side=tk.RIGHT)

    # ---- Serial management ------------------------------------------------

    def _connect(self):
        port = self.port_var.get()
        baud = int(self.baud_var.get())
        try:
            self.ser = serial.Serial(port, baud, timeout=1)
            time.sleep(0.5)
            self.ser.reset_input_buffer()
        except serial.SerialException as e:
            messagebox.showerror("Connection Error", str(e))
            return

        self.reader = SerialReader(self.ser, self.data_queue, self.log_queue)
        self.reader.start()

        self.connect_btn.config(state=tk.DISABLED)
        self.disconnect_btn.config(state=tk.NORMAL)
        self._set_cmd_buttons(state=tk.NORMAL)
        self.status_var.set(f"Status: Connected to {port} @ {baud} baud")

    def _disconnect(self):
        if self.reader:
            self.reader.stop()
            self.reader = None
        if self.ser:
            try:
                self.ser.close()
            except Exception:
                pass
            self.ser = None

        self.connect_btn.config(state=tk.NORMAL)
        self.disconnect_btn.config(state=tk.DISABLED)
        self._set_cmd_buttons(state=tk.DISABLED)
        self.status_var.set("Status: Disconnected")

    def _set_cmd_buttons(self, state: str):
        for btn in (self.ref_btn, self.sample_btn, self.status_btn,
                     self.osr_btn):
            btn.config(state=state)

    def _send_cmd(self, cmd: str):
        if not self.ser:
            return
        try:
            self.ser.write((cmd + "\r\n").encode("utf-8"))
        except serial.SerialException as e:
            self.log_queue.put(("error", f"Write failed: {e}"))
            self._disconnect()

    def _set_osr(self):
        if not self.ser:
            return
        val = self.osr_val.get()
        speed = self.osr_speed.get()
        self._send_cmd(f"OSR {val} {speed}")

    # ---- Queue polling -----------------------------------------------------

    def _poll(self):
        try:
            while True:
                entry = self.log_queue.get_nowait()
                self._handle_log(entry)
        except queue.Empty:
            pass

        try:
            while True:
                entry = self.data_queue.get_nowait()
                self._handle_data(entry)
        except queue.Empty:
            pass

        self.root.after(100, self._poll)

    def _handle_log(self, entry: tuple):
        kind, msg = entry
        if kind == "frame_tag":
            self.pending_frame = msg

    def _remap(self, codes: list[int]) -> list[int]:
        """Apply CHANNEL_MAP: physical CH i <- logical CH CHANNEL_MAP[i]"""
        return [codes[CHANNEL_MAP[i]] for i in range(NUM_CH)]

    def _handle_data(self, entry: tuple):
        kind, codes = entry
        if kind != "channel_data" or codes is None:
            return

        tag = self.pending_frame
        self.pending_frame = None

        remapped = self._remap(codes)

        if tag == "DARK":
            self.dark_codes = remapped
        elif tag == "LIGHT":
            self.light_codes = remapped
        elif tag == "SAMPLE":
            self.sample_codes = remapped
        else:
            return

        self._refresh_chart()
        self._refresh_table()
        self._refresh_status()

    # ---- Chart -------------------------------------------------------------

    def _get_view_data(self) -> tuple[list[float] | None, str, str]:
        view = self.view_var.get()
        ch = list(range(NUM_CH))

        if view == "DARK":
            if not self.dark_codes:
                return None, "DARK (raw)", "raw code"
            return ([code_to_uv(c) for c in self.dark_codes],
                    "DARK (lamp OFF)", "μV")

        elif view == "LIGHT":
            if not self.light_codes:
                return None, "LIGHT (lamp ON)", "raw code"
            return ([code_to_uv(c) for c in self.light_codes],
                    "LIGHT (lamp ON)", "μV")

        elif view == "SAMPLE":
            if not self.sample_codes:
                return None, "SAMPLE (lamp ON)", "raw code"
            return ([code_to_uv(c) for c in self.sample_codes],
                    "SAMPLE (lamp ON)", "μV")

        elif view == "NORM":
            if not self.dark_codes or not self.light_codes or not self.sample_codes:
                return None, "Normalized", ""
            vals = []
            for i in range(NUM_CH):
                s = self.sample_codes[i] - self.dark_codes[i]
                l = self.light_codes[i] - self.dark_codes[i]
                if l == 0:
                    vals.append(float('nan'))
                else:
                    vals.append(s / l)
            return (vals, "Normalized  (Sample – Dark) / (Light – Dark)", "(S–D)/(L–D)")

        return None, "", ""

    def _refresh_chart(self):
        data, title, ylabel = self._get_view_data()
        self.ax.clear()

        if data is None:
            self.ax.text(0.5, 0.5, "No data — click REF or SAMPLE",
                         ha="center", va="center", transform=self.ax.transAxes,
                         fontsize=12, color="gray")
            self.canvas.draw()
            return

        colors = []
        for v in data:
            if v != v:  # NaN
                colors.append("#cccccc")
            elif v < 0:
                colors.append("#e74c3c")
            else:
                colors.append("#2e86c1")

        x = list(range(NUM_CH))
        bars = self.ax.bar(x, data, color=colors, edgecolor="white", linewidth=0.5)

        self.ax.set_xticks(x)
        self.ax.set_xticklabels([f"CH{i}" for i in x], fontsize=7,
                                rotation=45, ha="right")
        self.ax.set_ylabel(ylabel, fontsize=9)
        self.ax.set_title(title, fontsize=10, fontweight="bold")
        self.ax.tick_params(axis="y", labelsize=8)
        self.ax.grid(axis="y", alpha=0.3, linestyle="--")

        # Auto-scale: add 5% padding
        _min = min(v for v in data if v == v)
        _max = max(v for v in data if v == v)
        pad = max((_max - _min) * 0.05, 1)
        self.ax.set_ylim(_min - pad, _max + pad)

        self.fig.tight_layout(pad=1.5)
        self.fig.subplots_adjust(bottom=0.18, left=0.10, right=0.98, top=0.93)
        self.canvas.draw()

    # ---- Table -------------------------------------------------------------

    def _to_uv(self, codes: list[int] | None, idx: int) -> str:
        if codes is None:
            return ""
        return f"{code_to_uv(codes[idx]):.1f}"

    def _compute_norm(self, idx: int) -> str:
        if not self.dark_codes or not self.light_codes or not self.sample_codes:
            return ""
        s = self.sample_codes[idx] - self.dark_codes[idx]
        l = self.light_codes[idx] - self.dark_codes[idx]
        if l == 0:
            return "N/A"
        return f"{s / l:.4f}"

    def _refresh_table(self):
        for row in self.tree.get_children():
            self.tree.delete(row)
        for i in range(NUM_CH):
            self.tree.insert("", tk.END, values=(
                i,
                self._to_uv(self.dark_codes, i),
                self._to_uv(self.light_codes, i),
                self._to_uv(self.sample_codes, i),
                self._compute_norm(i),
            ))

    # ---- Status ------------------------------------------------------------

    def _refresh_status(self):
        parts = []
        if self.dark_codes is not None:
            parts.append("Dark")
        if self.light_codes is not None:
            parts.append("Light")
        if self.sample_codes is not None:
            parts.append("Sample")
        self.data_valid_var.set(", ".join(parts) if parts else "")

    # ---- Save CSV ----------------------------------------------------------

    def _save_csv(self):
        if not self.dark_codes and not self.light_codes and not self.sample_codes:
            messagebox.showwarning("No Data",
                                   "Run REF or SAMPLE first before saving.")
            return

        path = filedialog.askdirectory(title="Select save directory",
                                       initialdir=self.save_dir.get())
        if not path:
            return
        self.save_dir.set(path)

        ts = datetime.now().strftime("%Y%m%d_%H%M%S")
        filename = f"hyperspectra_{ts}.csv"
        full = os.path.join(path, filename)

        with open(full, "w", newline="") as f:
            writer = csv.writer(f)
            writer.writerow(["CH", "DARK_raw", "DARK_uV", "LIGHT_raw",
                             "LIGHT_uV", "SAMPLE_raw", "SAMPLE_uV",
                             "(S-D)_over_(L-D)"])
            for i in range(NUM_CH):
                d_r = self.dark_codes[i] if self.dark_codes else ""
                d_u = self._to_uv(self.dark_codes, i) if self.dark_codes else ""
                l_r = self.light_codes[i] if self.light_codes else ""
                l_u = self._to_uv(self.light_codes, i) if self.light_codes else ""
                s_r = self.sample_codes[i] if self.sample_codes else ""
                s_u = self._to_uv(self.sample_codes, i) if self.sample_codes else ""
                a = self._compute_norm(i)
                writer.writerow([i, d_r, d_u, l_r, l_u, s_r, s_u, a])

        messagebox.showinfo("Saved", f"Data saved to:\n{full}")

    # ---- Cleanup -----------------------------------------------------------

    def _on_close(self):
        self._disconnect()
        self.root.destroy()


# ---------------------------------------------------------------------------
# Entry point
# ---------------------------------------------------------------------------

def main():
    root = tk.Tk()
    root.geometry("900x700")
    root.minsize(800, 600)
    app = HyperspectraGUI(root)
    root.mainloop()


if __name__ == "__main__":
    main()
