"""
WeActStudio STM32F405RGT6 3-Channel Simultaneous ADC Waveform Viewer
Reads 1KB-header + float32-Volt binary files (adc_XXXX.bin) from SD card.
"""
from __future__ import annotations

import csv
import os
import struct
import sys
import tkinter as tk
from dataclasses import dataclass
from pathlib import Path
from tkinter import filedialog, messagebox, ttk
from typing import Dict, Optional, Tuple

import matplotlib
import numpy as np

# Use TkAgg unless running in headless self-test mode
if os.environ.get("ADC_VIEWER_HEADLESS") == "1":
    matplotlib.use("Agg")
else:
    matplotlib.use("TkAgg")

import matplotlib.pyplot as plt
from matplotlib.backends.backend_tkagg import FigureCanvasTkAgg, NavigationToolbar2Tk
from matplotlib.figure import Figure

HEADER_SIZE = 1024
FRAME_BYTES = 12  # 3 channels x float32 (4 bytes)
MAX_PLOT_BUCKETS = 3000  # Min/max decimation buckets for fast rendering of huge files

# Dark oscilloscope color palette
BG_DARK = "#12161F"
BG_PANEL = "#1A202C"
BG_AXES = "#0D1117"
GRID_COLOR = "#263042"
TEXT_MAIN = "#E2E8F0"
TEXT_MUTED = "#94A3B8"
ACCENT = "#38BDF8"

CH_COLORS = ["#FFD166", "#38BDF8", "#F472B6"]
CH_NAMES = ["CH1 (PA0)", "CH2 (PA1)", "CH3 (PA2)"]

# Ensure Traditional Chinese renders cleanly on Windows
plt.rcParams["font.sans-serif"] = ["Microsoft JhengHei", "Segoe UI", "DejaVu Sans"]
plt.rcParams["axes.unicode_minus"] = False


@dataclass
class AdcRecording:
    path: Path
    header_raw: str
    meta: Dict[str, str]
    sample_rate_hz: float
    volts: np.ndarray  # shape (N, 3), dtype float32

    @property
    def num_frames(self) -> int:
        return int(self.volts.shape[0])

    @property
    def duration_s(self) -> float:
        if self.sample_rate_hz <= 0 or self.num_frames == 0:
            return 0.0
        return self.num_frames / self.sample_rate_hz


def parse_adc_bin(file_path: str | Path) -> AdcRecording:
    path = Path(file_path)
    raw = path.read_bytes()
    if len(raw) < HEADER_SIZE:
        raise ValueError(f"檔案長度不足 ({len(raw)} bytes < {HEADER_SIZE} bytes 檔頭)")

    header_raw = raw[:HEADER_SIZE].split(b"\x00", 1)[0].decode("ascii", errors="replace").strip()
    meta: Dict[str, str] = {}
    for line in header_raw.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            meta[k.strip()] = v.strip()

    if "MAGIC" in meta and not meta["MAGIC"].startswith("STM32F405_ADC3CH"):
        raise ValueError(f"非預期檔案格式 MAGIC={meta['MAGIC']}")

    sample_rate = float(meta.get("SAMPLE_RATE_HZ", "100"))
    data_fmt = meta.get("DATA_FORMAT", "FLOAT32_LE").upper()
    payload = raw[HEADER_SIZE:]

    if data_fmt == "UINT16_LE":
        frame_bytes = 6  # 3 channels x uint16 (2 bytes)
        valid_bytes = (len(payload) // frame_bytes) * frame_bytes
        if valid_bytes == 0:
            volts = np.empty((0, 3), dtype=np.float32)
        else:
            if "SCALE_V_PER_LSB" in meta:
                scale = np.float32(float(meta["SCALE_V_PER_LSB"]))
            else:
                vref = float(meta.get("VREF_V", "3.3"))
                max_code = float(meta.get("ADC_MAX_CODE", "4095"))
                scale = np.float32(vref / max_code)
            raw_u16 = np.frombuffer(payload[:valid_bytes], dtype="<u2").reshape(-1, 3)
            volts = (raw_u16 & np.uint16(0x0FFF)).astype(np.float32) * scale
    else:
        valid_bytes = (len(payload) // FRAME_BYTES) * FRAME_BYTES
        if valid_bytes == 0:
            volts = np.empty((0, 3), dtype=np.float32)
        else:
            volts = np.frombuffer(payload[:valid_bytes], dtype="<f4").reshape(-1, 3).copy()

    return AdcRecording(
        path=path,
        header_raw=header_raw,
        meta=meta,
        sample_rate_hz=sample_rate,
        volts=volts,
    )


def format_rate(hz: float) -> str:
    if hz >= 1e6:
        return f"{hz / 1e6:.3g} MHz"
    if hz >= 1e3:
        return f"{hz / 1e3:.3g} kHz"
    return f"{hz:.3g} Hz"


def select_time_unit(span_s: float) -> Tuple[float, str]:
    if span_s < 1e-3:
        return 1e6, "µs"
    if span_s < 1.0:
        return 1e3, "ms"
    return 1.0, "s"


def decimate_minmax(
    start_idx: int, end_idx: int, sample_rate_hz: float, y: np.ndarray, max_buckets: int = MAX_PLOT_BUCKETS
) -> Tuple[np.ndarray, np.ndarray]:
    """Min-max decimation preserves peaks/glitches while keeping matplotlib fast on 1M+ samples."""
    seg = y[start_idx:end_idx]
    n = seg.shape[0]
    if n == 0:
        return np.empty(0, dtype=np.float64), np.empty(0, dtype=np.float32)

    if n <= max_buckets * 2:
        t = (np.arange(start_idx, end_idx, dtype=np.float64)) / sample_rate_hz
        return t, seg

    step = n // max_buckets
    usable = step * max_buckets
    blocks = seg[:usable].reshape(max_buckets, step)
    y_min = blocks.min(axis=1)
    y_max = blocks.max(axis=1)

    out_y = np.empty(max_buckets * 2, dtype=np.float32)
    out_y[0::2] = y_min
    out_y[1::2] = y_max

    idx_base = start_idx + np.arange(max_buckets, dtype=np.float64) * step
    out_t = np.empty(max_buckets * 2, dtype=np.float64)
    out_t[0::2] = idx_base / sample_rate_hz
    out_t[1::2] = (idx_base + step * 0.5) / sample_rate_hz
    return out_t, out_y


def compute_fft_dbv(y: np.ndarray, fs: float) -> Tuple[np.ndarray, np.ndarray]:
    n = len(y)
    if n < 8:
        return np.empty(0), np.empty(0)
    # Limit FFT size to 262144 for instant interactive updates
    if n > 262144:
        y = y[:262144]
        n = len(y)
    y_ac = y.astype(np.float64) - np.mean(y, dtype=np.float64)
    win = np.hanning(n)
    spec = np.fft.rfft(y_ac * win)
    mag = (2.0 / np.sum(win)) * np.abs(spec)
    dbv = 20.0 * np.log10(np.maximum(mag, 1e-7))
    freqs = np.fft.rfftfreq(n, d=1.0 / fs)
    return freqs, dbv


def build_demo_bin(target_path: Path, sample_rate_hz: int = 10000, num_frames: int = 2000) -> Path:
    """Create a valid V2 (UINT16_LE) demo .bin file matching the STM32F405 firmware format."""
    t = np.arange(num_frames, dtype=np.float64) / sample_rate_hz
    ch1 = 1.65 + 1.20 * np.sin(2.0 * np.pi * 120.0 * t)
    ch2 = 1.65 + 0.90 * np.sin(2.0 * np.pi * 120.0 * t - 2.0 * np.pi / 3.0)
    ch3 = 1.65 + 0.60 * np.sign(np.sin(2.0 * np.pi * 60.0 * t)) * 0.8 + 0.05 * np.sin(2.0 * np.pi * 1000.0 * t)
    volts = np.clip(np.column_stack([ch1, ch2, ch3]), 0.0, 3.3)
    raw_u16 = np.round(volts * (4095.0 / 3.3)).astype("<u2")

    hdr = (
        "MAGIC=STM32F405_ADC3CH_V2\n"
        "STATUS=COMPLETE\n"
        "BOARD=WeActStudio_STM32F405RGT6\n"
        "MODE=TRIPLE_REGULAR_SIMULTANEOUS\n"
        "CHANNELS=3\n"
        "CH1_PIN=PA0 (ADC1_IN0)\n"
        "CH2_PIN=PA1 (ADC2_IN1)\n"
        "CH3_PIN=PA2 (ADC3_IN2)\n"
        f"SAMPLE_RATE_HZ={sample_rate_hz}\n"
        "ADC_RESOLUTION_BITS=12\n"
        "ADC_MAX_CODE=4095\n"
        "VREF_V=3.300000\n"
        "SCALE_V_PER_LSB=0.0008058608\n"
        "DATA_FORMAT=UINT16_LE\n"
        "DATA_UNIT=V\n"
        "BYTES_PER_FRAME=6\n"
        "HEADER_SIZE_BYTES=1024\n"
        f"TOTAL_FRAMES={num_frames}\n"
        "DROPPED_FRAMES=0\n"
        "OVERFLOW_EVENTS=0\n"
        f"DURATION_MS={int(num_frames * 1000 / sample_rate_hz)}\n"
        "PAYLOAD_OFFSET_BYTES=1024\n"
        "END_HEADER\n"
    ).encode("ascii")
    hdr_padded = hdr + b"\x00" * (HEADER_SIZE - len(hdr))
    target_path.write_bytes(hdr_padded + raw_u16.tobytes())
    return target_path


class AdcWaveformViewerApp:
    def __init__(self, root: tk.Tk, initial_file: Optional[str] = None) -> None:
        self.root = root
        self.root.title("STM32F405 3-Channel ADC 波形檢視器")
        self.root.geometry("1320x820")
        self.root.minsize(980, 640)
        self.root.configure(bg=BG_DARK)

        self.recording: Optional[AdcRecording] = None
        self.view_range_s: Optional[Tuple[float, float]] = None
        self.time_scale: float = 1.0
        self.time_unit: str = "s"
        self.axes_list = []
        self._updating_xlim = False

        # UI state variables
        self.ch_vars = [tk.BooleanVar(value=True) for _ in range(3)]
        self.layout_var = tk.StringVar(value="stacked")  # stacked | overlay
        self.domain_var = tk.StringVar(value="time")     # time | fft
        self.yrange_var = tk.StringVar(value="auto")     # auto | fixed_3v3

        self._setup_styles()
        self._build_ui()
        self._bind_shortcuts()

        if initial_file and Path(initial_file).is_file():
            self.load_file(initial_file)
        else:
            self._draw_empty_state()

    def _setup_styles(self) -> None:
        style = ttk.Style()
        try:
            style.theme_use("clam")
        except tk.TclError:
            pass

        style.configure("Dark.TFrame", background=BG_DARK)
        style.configure("Panel.TFrame", background=BG_PANEL)
        style.configure("Title.TLabel", background=BG_PANEL, foreground=TEXT_MAIN, font=("Microsoft JhengHei", 11, "bold"))
        style.configure("Info.TLabel", background=BG_PANEL, foreground=TEXT_MUTED, font=("Microsoft JhengHei", 9))
        style.configure("Value.TLabel", background=BG_PANEL, foreground=TEXT_MAIN, font=("Consolas", 10, "bold"))
        style.configure("Status.TLabel", background=BG_PANEL, foreground=ACCENT, font=("Consolas", 10))
        style.configure(
            "Accent.TButton",
            background="#2563EB",
            foreground="#FFFFFF",
            font=("Microsoft JhengHei", 9, "bold"),
            padding=(12, 6),
        )
        style.map("Accent.TButton", background=[("active", "#1D4ED8")])

        style.configure(
            "Dark.TButton",
            background="#2D3748",
            foreground=TEXT_MAIN,
            font=("Microsoft JhengHei", 9),
            padding=(10, 6),
        )
        style.map("Dark.TButton", background=[("active", "#3B475C")])

        style.configure("Dark.TCheckbutton", background=BG_PANEL, foreground=TEXT_MAIN, font=("Microsoft JhengHei", 9, "bold"))
        style.map("Dark.TCheckbutton", background=[("active", BG_PANEL)])
        style.configure("Dark.TRadiobutton", background=BG_PANEL, foreground=TEXT_MAIN, font=("Microsoft JhengHei", 9))
        style.map("Dark.TRadiobutton", background=[("active", BG_PANEL)])

        style.configure(
            "Treeview",
            background=BG_AXES,
            foreground=TEXT_MAIN,
            fieldbackground=BG_AXES,
            rowheight=26,
            font=("Consolas", 9),
        )
        style.configure(
            "Treeview.Heading",
            background="#252F42",
            foreground=TEXT_MAIN,
            font=("Microsoft JhengHei", 9, "bold"),
        )

    def _build_ui(self) -> None:
        # ── Top Toolbar ────────────────────────────────────────────────────────
        top = ttk.Frame(self.root, style="Panel.TFrame", padding=(12, 8))
        top.pack(side=tk.TOP, fill=tk.X)

        ttk.Button(top, text="📂 開啟採樣檔 (.bin)", style="Accent.TButton", command=self.open_file_dialog).pack(side=tk.LEFT, padx=(0, 8))
        ttk.Button(top, text="🔄 重設縮放", style="Dark.TButton", command=self.reset_zoom).pack(side=tk.LEFT, padx=4)
        ttk.Button(top, text="💾 匯出 CSV", style="Dark.TButton", command=self.export_csv).pack(side=tk.LEFT, padx=4)
        ttk.Button(top, text="🧪 產生測試檔", style="Dark.TButton", command=self.generate_and_load_demo).pack(side=tk.LEFT, padx=4)

        self.file_label = ttk.Label(top, text="尚未開啟檔案（請按「開啟採樣檔」選擇 SD 卡上的 adc_XXXX.bin）", style="Info.TLabel")
        self.file_label.pack(side=tk.LEFT, padx=(14, 0))

        # ── Main Split: Left Plot Area + Right Control/Info Panel ──────────────
        body = ttk.Frame(self.root, style="Dark.TFrame")
        body.pack(side=tk.TOP, fill=tk.BOTH, expand=True, padx=8, pady=(8, 4))

        # Left Plot Container
        plot_frame = ttk.Frame(body, style="Panel.TFrame", padding=6)
        plot_frame.pack(side=tk.LEFT, fill=tk.BOTH, expand=True, padx=(0, 8))

        self.fig = Figure(figsize=(9.2, 6.2), dpi=100, facecolor=BG_PANEL)
        self.canvas = FigureCanvasTkAgg(self.fig, master=plot_frame)
        self.canvas.get_tk_widget().pack(side=tk.TOP, fill=tk.BOTH, expand=True)

        toolbar_frame = ttk.Frame(plot_frame, style="Panel.TFrame")
        toolbar_frame.pack(side=tk.BOTTOM, fill=tk.X)
        self.toolbar = NavigationToolbar2Tk(self.canvas, toolbar_frame)
        self.toolbar.update()

        self.canvas.mpl_connect("motion_notify_event", self._on_mouse_move)
        self.canvas.mpl_connect("scroll_event", self._on_mouse_scroll)

        # Right Sidebar
        side = ttk.Frame(body, style="Panel.TFrame", width=330, padding=12)
        side.pack(side=tk.RIGHT, fill=tk.Y)
        side.pack_propagate(False)

        # Section 1: Channels
        ttk.Label(side, text="顯示通道", style="Title.TLabel").pack(anchor=tk.W, pady=(0, 6))
        ch_box = ttk.Frame(side, style="Panel.TFrame")
        ch_box.pack(fill=tk.X, pady=(0, 12))
        for i in range(3):
            row = ttk.Frame(ch_box, style="Panel.TFrame")
            row.pack(fill=tk.X, pady=2)
            swatch = tk.Canvas(row, width=14, height=14, bg=CH_COLORS[i], highlightthickness=0)
            swatch.pack(side=tk.LEFT, padx=(0, 6))
            ttk.Checkbutton(
                row,
                text=CH_NAMES[i],
                variable=self.ch_vars[i],
                style="Dark.TCheckbutton",
                command=self.redraw_plot,
            ).pack(side=tk.LEFT)

        # Section 2: Display Options
        ttk.Label(side, text="顯示模式", style="Title.TLabel").pack(anchor=tk.W, pady=(4, 6))
        opt_grid = ttk.Frame(side, style="Panel.TFrame")
        opt_grid.pack(fill=tk.X, pady=(0, 12))

        ttk.Radiobutton(opt_grid, text="三軌分離", variable=self.layout_var, value="stacked", style="Dark.TRadiobutton", command=self.redraw_plot).grid(row=0, column=0, sticky=tk.W, padx=(0, 12), pady=2)
        ttk.Radiobutton(opt_grid, text="單圖疊加", variable=self.layout_var, value="overlay", style="Dark.TRadiobutton", command=self.redraw_plot).grid(row=0, column=1, sticky=tk.W, pady=2)

        ttk.Radiobutton(opt_grid, text="時域波形 (V)", variable=self.domain_var, value="time", style="Dark.TRadiobutton", command=self.redraw_plot).grid(row=1, column=0, sticky=tk.W, padx=(0, 12), pady=2)
        ttk.Radiobutton(opt_grid, text="FFT 頻譜 (dBV)", variable=self.domain_var, value="fft", style="Dark.TRadiobutton", command=self.redraw_plot).grid(row=1, column=1, sticky=tk.W, pady=2)

        ttk.Radiobutton(opt_grid, text="Y軸自動縮放", variable=self.yrange_var, value="auto", style="Dark.TRadiobutton", command=self.redraw_plot).grid(row=2, column=0, sticky=tk.W, padx=(0, 12), pady=2)
        ttk.Radiobutton(opt_grid, text="固定 0~3.3V", variable=self.yrange_var, value="fixed_3v3", style="Dark.TRadiobutton", command=self.redraw_plot).grid(row=2, column=1, sticky=tk.W, pady=2)

        # Section 3: Visible Window Statistics Table
        ttk.Label(side, text="視窗區間統計 (單位: V)", style="Title.TLabel").pack(anchor=tk.W, pady=(4, 6))
        cols = ("ch", "min", "max", "vpp", "mean", "rms")
        self.stats_tree = ttk.Treeview(side, columns=cols, show="headings", height=3)
        headers = [("ch", "通道", 46), ("min", "Min", 52), ("max", "Max", 52), ("vpp", "Vpp", 52), ("mean", "Avg", 52), ("rms", "RMS", 52)]
        for key, text, width in headers:
            self.stats_tree.heading(key, text=text)
            self.stats_tree.column(key, width=width, anchor=tk.CENTER, stretch=True)
        self.stats_tree.pack(fill=tk.X, pady=(0, 12))
        for i in range(3):
            self.stats_tree.insert("", tk.END, iid=f"ch{i}", values=(f"CH{i+1}", "-", "-", "-", "-", "-"))

        # Section 4: 1KB Header Metadata
        ttk.Label(side, text="1KB 檔頭資訊 (Header)", style="Title.TLabel").pack(anchor=tk.W, pady=(4, 6))
        self.header_text = tk.Text(
            side,
            bg=BG_AXES,
            fg=TEXT_MAIN,
            font=("Consolas", 9),
            relief=tk.FLAT,
            wrap=tk.WORD,
            height=14,
            padx=8,
            pady=6,
        )
        self.header_text.pack(fill=tk.BOTH, expand=True)
        self.header_text.configure(state=tk.DISABLED)

        # ── Bottom Status / Live Cursor Readout Bar ────────────────────────────
        bottom = ttk.Frame(self.root, style="Panel.TFrame", padding=(12, 6))
        bottom.pack(side=tk.BOTTOM, fill=tk.X)

        self.cursor_label = ttk.Label(bottom, text="游標讀值：移動滑鼠至波形上檢視即時電壓 | 滾輪可縮放時間軸", style="Status.TLabel")
        self.cursor_label.pack(side=tk.LEFT)

    def _bind_shortcuts(self) -> None:
        self.root.bind("<Control-o>", lambda _e: self.open_file_dialog())
        self.root.bind("<Control-r>", lambda _e: self.reset_zoom())

    def open_file_dialog(self) -> None:
        initial_dir = os.getcwd()
        path = filedialog.askopenfilename(
            title="選擇 STM32F405 ADC 採樣檔",
            initialdir=initial_dir,
            filetypes=[("ADC Binary Files", "*.bin"), ("All Files", "*.*")],
        )
        if path:
            self.load_file(path)

    def generate_and_load_demo(self) -> None:
        demo_path = Path(os.getcwd()) / "demo_adc_3ch.bin"
        build_demo_bin(demo_path, sample_rate_hz=10000, num_frames=2000)
        self.load_file(str(demo_path))

    def load_file(self, file_path: str) -> None:
        try:
            rec = parse_adc_bin(file_path)
        except Exception as exc:
            messagebox.showerror("讀取失敗", f"無法解析檔案：\n{file_path}\n\n錯誤：{exc}")
            return

        self.recording = rec
        self.view_range_s = (0.0, max(rec.duration_s, 1.0 / max(rec.sample_rate_hz, 1.0)))

        rate_str = format_rate(rec.sample_rate_hz)
        dropped = rec.meta.get("DROPPED_FRAMES", "0")
        self.file_label.configure(
            text=f"{rec.path.name}  |  採樣率: {rate_str}  |  筆數: {rec.num_frames:,}  |  長度: {rec.duration_s:.3f} s  |  掉幀: {dropped}"
        )

        self.header_text.configure(state=tk.NORMAL)
        self.header_text.delete("1.0", tk.END)
        self.header_text.insert("1.0", rec.header_raw)
        self.header_text.configure(state=tk.DISABLED)

        self.redraw_plot()

    def reset_zoom(self) -> None:
        if self.recording is None:
            return
        self.view_range_s = (0.0, max(self.recording.duration_s, 1.0 / max(self.recording.sample_rate_hz, 1.0)))
        self.redraw_plot()

    def _draw_empty_state(self) -> None:
        self.fig.clear()
        ax = self.fig.add_subplot(111, facecolor=BG_AXES)
        ax.set_xticks([])
        ax.set_yticks([])
        for spine in ax.spines.values():
            spine.set_color(GRID_COLOR)
        ax.text(
            0.5,
            0.55,
            "STM32F405 3 通道同步 ADC 波形檢視器",
            color=TEXT_MAIN,
            fontsize=16,
            fontweight="bold",
            ha="center",
            va="center",
            transform=ax.transAxes,
        )
        ax.text(
            0.5,
            0.44,
            "請按左上角「開啟採樣檔 (.bin)」載入 SD 卡上的 adc_XXXX.bin\n或按「產生測試檔」預覽三通道波形與 FFT 頻譜功能",
            color=TEXT_MUTED,
            fontsize=10.5,
            ha="center",
            va="center",
            transform=ax.transAxes,
        )
        self.axes_list = [ax]
        self.canvas.draw_idle()

    def _visible_index_bounds(self) -> Tuple[int, int]:
        assert self.recording is not None
        n = self.recording.num_frames
        if n == 0:
            return 0, 0
        if self.view_range_s is None:
            return 0, n
        fs = self.recording.sample_rate_hz
        i0 = max(0, int(np.floor(self.view_range_s[0] * fs)))
        i1 = min(n, int(np.ceil(self.view_range_s[1] * fs)) + 1)
        if i1 <= i0:
            i1 = min(n, i0 + 1)
        return i0, i1

    def _update_stats(self, i0: int, i1: int) -> None:
        if self.recording is None or i1 <= i0:
            for i in range(3):
                self.stats_tree.item(f"ch{i}", values=(f"CH{i+1}", "-", "-", "-", "-", "-"))
            return
        seg = self.recording.volts[i0:i1]
        for i in range(3):
            col = seg[:, i].astype(np.float64)
            vmin = float(np.min(col))
            vmax = float(np.max(col))
            vpp = vmax - vmin
            vmean = float(np.mean(col))
            vrms = float(np.sqrt(np.mean(col * col)))
            self.stats_tree.item(
                f"ch{i}",
                values=(f"CH{i+1}", f"{vmin:.3f}", f"{vmax:.3f}", f"{vpp:.3f}", f"{vmean:.3f}", f"{vrms:.3f}"),
            )

    def _style_axis(self, ax) -> None:
        ax.set_facecolor(BG_AXES)
        ax.grid(True, color=GRID_COLOR, linestyle="--", linewidth=0.6, alpha=0.8)
        ax.tick_params(colors=TEXT_MUTED, labelsize=9)
        for spine in ax.spines.values():
            spine.set_color(GRID_COLOR)

    def redraw_plot(self) -> None:
        if self.recording is None:
            self._draw_empty_state()
            return

        rec = self.recording
        active_chs = [i for i in range(3) if self.ch_vars[i].get()]
        self.fig.clear()
        self.axes_list = []

        if not active_chs or rec.num_frames == 0:
            ax = self.fig.add_subplot(111, facecolor=BG_AXES)
            self._style_axis(ax)
            msg = "檔案內無採樣資料" if rec.num_frames == 0 else "請至少勾選一個通道"
            ax.text(0.5, 0.5, msg, color=TEXT_MUTED, fontsize=12, ha="center", va="center", transform=ax.transAxes)
            self.axes_list = [ax]
            self.canvas.draw_idle()
            return

        i0, i1 = self._visible_index_bounds()
        self._update_stats(i0, i1)

        if self.domain_var.get() == "fft":
            self._draw_fft(rec, active_chs, i0, i1)
        else:
            self._draw_time(rec, active_chs, i0, i1)

        self.fig.tight_layout(pad=1.4)
        self.canvas.draw_idle()

    def _draw_time(self, rec: AdcRecording, active_chs: list[int], i0: int, i1: int) -> None:
        t0 = self.view_range_s[0] if self.view_range_s else 0.0
        t1 = self.view_range_s[1] if self.view_range_s else rec.duration_s
        span = max(t1 - t0, 1e-6)
        self.time_scale, self.time_unit = select_time_unit(span)

        stacked = self.layout_var.get() == "stacked"
        fixed_y = self.yrange_var.get() == "fixed_3v3"

        if stacked:
            n_sub = len(active_chs)
            share_ax = None
            for idx, ch in enumerate(active_chs):
                ax = self.fig.add_subplot(n_sub, 1, idx + 1, sharex=share_ax)
                if share_ax is None:
                    share_ax = ax
                self._style_axis(ax)
                t_s, y = decimate_minmax(i0, i1, rec.sample_rate_hz, rec.volts[:, ch])
                ax.plot(t_s * self.time_scale, y, color=CH_COLORS[ch], linewidth=1.15, label=CH_NAMES[ch])
                ax.set_ylabel(f"{CH_NAMES[ch]}\n電壓 (V)", color=CH_COLORS[ch], fontsize=9.5, fontweight="bold")
                if fixed_y:
                    ax.set_ylim(-0.1, 3.4)
                ax.set_xlim(t0 * self.time_scale, t1 * self.time_scale)
                if idx < n_sub - 1:
                    plt.setp(ax.get_xticklabels(), visible=False)
                else:
                    ax.set_xlabel(f"時間 ({self.time_unit})", color=TEXT_MAIN, fontsize=10)
                if idx == 0:
                    ax.set_title(
                        f"{rec.path.name} — 3 通道同步時域波形 ({format_rate(rec.sample_rate_hz)})",
                        color=TEXT_MAIN,
                        fontsize=11,
                        fontweight="bold",
                        pad=8,
                    )
                self.axes_list.append(ax)
        else:
            ax = self.fig.add_subplot(111)
            self._style_axis(ax)
            for ch in active_chs:
                t_s, y = decimate_minmax(i0, i1, rec.sample_rate_hz, rec.volts[:, ch])
                ax.plot(t_s * self.time_scale, y, color=CH_COLORS[ch], linewidth=1.2, label=CH_NAMES[ch], alpha=0.92)
            ax.set_ylabel("電壓 (V)", color=TEXT_MAIN, fontsize=10)
            ax.set_xlabel(f"時間 ({self.time_unit})", color=TEXT_MAIN, fontsize=10)
            ax.set_title(
                f"{rec.path.name} — 3 通道同步時域波形疊加 ({format_rate(rec.sample_rate_hz)})",
                color=TEXT_MAIN,
                fontsize=11,
                fontweight="bold",
                pad=8,
            )
            if fixed_y:
                ax.set_ylim(-0.1, 3.4)
            ax.set_xlim(t0 * self.time_scale, t1 * self.time_scale)
            leg = ax.legend(loc="upper right", facecolor=BG_PANEL, edgecolor=GRID_COLOR, labelcolor=TEXT_MAIN)
            for line in leg.get_lines():
                line.set_linewidth(2.0)
            self.axes_list.append(ax)

        # Hook xlim changes from Matplotlib toolbar zoom/pan to re-decimate at full resolution
        self.axes_list[0].callbacks.connect("xlim_changed", self._on_xlim_changed)

    def _draw_fft(self, rec: AdcRecording, active_chs: list[int], i0: int, i1: int) -> None:
        stacked = self.layout_var.get() == "stacked"
        f_unit = "kHz" if rec.sample_rate_hz >= 4000 else "Hz"
        f_div = 1000.0 if f_unit == "kHz" else 1.0

        if stacked:
            n_sub = len(active_chs)
            share_ax = None
            for idx, ch in enumerate(active_chs):
                ax = self.fig.add_subplot(n_sub, 1, idx + 1, sharex=share_ax)
                if share_ax is None:
                    share_ax = ax
                self._style_axis(ax)
                freqs, dbv = compute_fft_dbv(rec.volts[i0:i1, ch], rec.sample_rate_hz)
                if len(freqs) > 0:
                    ax.plot(freqs / f_div, dbv, color=CH_COLORS[ch], linewidth=1.1)
                ax.set_ylabel(f"{CH_NAMES[ch]}\n(dBV)", color=CH_COLORS[ch], fontsize=9.5, fontweight="bold")
                if idx < n_sub - 1:
                    plt.setp(ax.get_xticklabels(), visible=False)
                else:
                    ax.set_xlabel(f"頻率 ({f_unit})", color=TEXT_MAIN, fontsize=10)
                if idx == 0:
                    ax.set_title(
                        f"{rec.path.name} — 視窗區間 FFT 頻譜分析 (fs = {format_rate(rec.sample_rate_hz)})",
                        color=TEXT_MAIN,
                        fontsize=11,
                        fontweight="bold",
                        pad=8,
                    )
                self.axes_list.append(ax)
        else:
            ax = self.fig.add_subplot(111)
            self._style_axis(ax)
            for ch in active_chs:
                freqs, dbv = compute_fft_dbv(rec.volts[i0:i1, ch], rec.sample_rate_hz)
                if len(freqs) > 0:
                    ax.plot(freqs / f_div, dbv, color=CH_COLORS[ch], linewidth=1.15, label=CH_NAMES[ch], alpha=0.9)
            ax.set_ylabel("振幅 (dBV)", color=TEXT_MAIN, fontsize=10)
            ax.set_xlabel(f"頻率 ({f_unit})", color=TEXT_MAIN, fontsize=10)
            ax.set_title(
                f"{rec.path.name} — 視窗區間 FFT 頻譜分析 (fs = {format_rate(rec.sample_rate_hz)})",
                color=TEXT_MAIN,
                fontsize=11,
                fontweight="bold",
                pad=8,
            )
            ax.legend(loc="upper right", facecolor=BG_PANEL, edgecolor=GRID_COLOR, labelcolor=TEXT_MAIN)
            self.axes_list.append(ax)

    def _on_xlim_changed(self, ax) -> None:
        if self._updating_xlim or self.recording is None or self.domain_var.get() != "time":
            return
        x0, x1 = ax.get_xlim()
        new_t0 = max(0.0, x0 / self.time_scale)
        new_t1 = min(self.recording.duration_s, x1 / self.time_scale)
        if new_t1 <= new_t0:
            return
        self.view_range_s = (new_t0, new_t1)
        self._updating_xlim = True
        try:
            self.root.after_idle(self.redraw_plot)
        finally:
            self._updating_xlim = False

    def _on_mouse_scroll(self, event) -> None:
        if self.recording is None or self.domain_var.get() != "time" or event.inaxes not in self.axes_list:
            return
        if event.xdata is None or self.view_range_s is None:
            return

        t0, t1 = self.view_range_s
        cursor_t = event.xdata / self.time_scale
        factor = 0.75 if event.button == "up" else 1.33
        new_span = (t1 - t0) * factor
        min_span = max(10.0 / self.recording.sample_rate_hz, 1e-6)
        max_span = max(self.recording.duration_s, min_span)
        new_span = min(max(new_span, min_span), max_span)

        ratio = (cursor_t - t0) / max(t1 - t0, 1e-12)
        new_t0 = cursor_t - ratio * new_span
        new_t1 = new_t0 + new_span
        if new_t0 < 0.0:
            new_t0 = 0.0
            new_t1 = min(max_span, new_span)
        if new_t1 > max_span:
            new_t1 = max_span
            new_t0 = max(0.0, max_span - new_span)

        self.view_range_s = (new_t0, new_t1)
        self.redraw_plot()

    def _on_mouse_move(self, event) -> None:
        if self.recording is None or event.inaxes not in self.axes_list or event.xdata is None:
            return

        if self.domain_var.get() == "fft":
            f_unit = "kHz" if self.recording.sample_rate_hz >= 4000 else "Hz"
            self.cursor_label.configure(text=f"頻譜游標：Freq = {event.xdata:.3f} {f_unit}  |  Amp = {event.ydata:.2f} dBV")
            return

        t_s = event.xdata / self.time_scale
        idx = int(round(t_s * self.recording.sample_rate_hz))
        if 0 <= idx < self.recording.num_frames:
            v0, v1, v2 = self.recording.volts[idx]
            self.cursor_label.configure(
                text=f"Frame #{idx:,}  |  t = {event.xdata:.4f} {self.time_unit}  |  CH1(PA0)={v0:.4f} V   CH2(PA1)={v1:.4f} V   CH3(PA2)={v2:.4f} V"
            )

    def export_csv(self) -> None:
        if self.recording is None or self.recording.num_frames == 0:
            messagebox.showinfo("匯出 CSV", "請先開啟含有資料的 ADC 採樣檔。")
            return

        default_name = self.recording.path.stem + ".csv"
        out_path = filedialog.asksaveasfilename(
            title="匯出波形資料為 CSV",
            initialfile=default_name,
            defaultextension=".csv",
            filetypes=[("CSV Files", "*.csv")],
        )
        if not out_path:
            return

        i0, i1 = self._visible_index_bounds()
        fs = self.recording.sample_rate_hz
        seg = self.recording.volts[i0:i1]
        with open(out_path, "w", newline="", encoding="utf-8") as f:
            writer = csv.writer(f)
            writer.writerow(["frame_index", "time_s", "ch1_pa0_v", "ch2_pa1_v", "ch3_pa2_v"])
            for offset, row in enumerate(seg):
                idx = i0 + offset
                writer.writerow([idx, f"{idx / fs:.9f}", f"{row[0]:.6f}", f"{row[1]:.6f}", f"{row[2]:.6f}"])

        messagebox.showinfo("匯出完成", f"已匯出目前檢視區間共 {len(seg):,} 筆資料至：\n{out_path}")


def main() -> None:
    initial = sys.argv[1] if len(sys.argv) > 1 else None
    root = tk.Tk()
    AdcWaveformViewerApp(root, initial_file=initial)
    root.mainloop()


if __name__ == "__main__":
    main()
