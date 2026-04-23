import binascii
import queue
import socket
import struct
import threading
import time
import tkinter as tk
from contextlib import contextmanager
from dataclasses import dataclass, field
from enum import Enum
from pathlib import Path
from tkinter import filedialog, messagebox, scrolledtext, ttk
from typing import Any, Callable

import serial
from serial.tools import list_ports

# ================== 协议配置 ==================
CMD_QUERY_INFO = 0x0001
CMD_START_UPGRADE = 0x0002
CMD_SEND_DATA = 0x0003
CMD_END_UPGRADE = 0x0004
CMD_QUERY_STATUS = 0x0005
CMD_RESET_DEVICE = 0x0006

CHUNK_SIZE = 512
START_PAYLOAD_HAS_SLOT = False

VALID_FRAME_CMDS = {
    CMD_QUERY_INFO,
    CMD_START_UPGRADE,
    CMD_SEND_DATA,
    CMD_END_UPGRADE,
    CMD_QUERY_STATUS,
    CMD_RESET_DEVICE,
}
MAX_FRAME_PAYLOAD = 4096
TCP_RECONNECT_ATTEMPTS = 5
TCP_RECONNECT_DELAY_S = 1.0


class UpgradeStage(Enum):
    IDLE = "IDLE"
    WAIT_PREPARE_REBOOT = "WAIT_PREPARE_REBOOT"
    WAIT_APP_BACK_ONLINE = "WAIT_APP_BACK_ONLINE"
    WAIT_SECOND_START_ACK = "WAIT_SECOND_START_ACK"
    SENDING_DATA = "SENDING_DATA"
    WAIT_END_REBOOT = "WAIT_END_REBOOT"
    WAIT_COPY_FINISH = "WAIT_COPY_FINISH"
    DONE = "DONE"
    FAILED = "FAILED"


def crc16_modbus(buf: bytes) -> int:
    crc = 0xFFFF
    for byte in buf:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if (crc & 1) else (crc >> 1)
    return crc & 0xFFFF


def build_frame(cmd: int, payload: bytes = b"") -> bytes:
    head = struct.pack("<HH", cmd, len(payload))
    reserve = b"\x00\x00\x00\x00"
    crc = crc16_modbus(head + payload + reserve)
    return head + payload + reserve + struct.pack("<H", crc)


def decode_best_effort(data: bytes) -> str:
    for enc in ("utf-8", "gbk"):
        try:
            return data.decode(enc)
        except UnicodeDecodeError:
            continue

    text = data.decode("latin1", errors="replace")
    if any(ord(ch) < 32 and ch not in "\r\n\t" for ch in text):
        return data.hex(" ").upper()
    return text


@dataclass
class AckResult:
    result: int | None = None
    v0: int | None = None
    v1: int | None = None


@dataclass
class ChannelUI:
    channel: str
    frame: tk.Frame
    recv_text: scrolledtext.ScrolledText
    send_text: scrolledtext.ScrolledText
    status_var: tk.StringVar
    progress: ttk.Progressbar
    vars: dict[str, tk.Variable]
    widgets: dict[str, Any]
    protocol_lock: threading.Lock = field(default_factory=threading.Lock)


class IAPTransport:
    def open(self):
        raise NotImplementedError

    def close(self):
        raise NotImplementedError

    def write(self, data: bytes):
        raise NotImplementedError

    def send_frame(self, frame: bytes):
        self.write(frame)

    def read_frame(self, timeout_s: float = 2.0, expected_cmds: set[int] | None = None) -> tuple[int, bytes]:
        raise NotImplementedError

    def clear_protocol_backlog(self):
        raise NotImplementedError

    def set_protocol_mode(self, enabled: bool):
        raise NotImplementedError

    @property
    def is_open(self) -> bool:
        return False


class BufferedTransport(IAPTransport):
    def __init__(
        self,
        channel_name: str,
        on_bytes: Callable[[bytes], None] | None = None,
        on_event: Callable[[str, str], None] | None = None,
    ):
        self.channel_name = channel_name
        self._on_bytes = on_bytes
        self._on_event = on_event
        self._frame_queue: queue.Queue[tuple[int, bytes]] = queue.Queue()
        self._parser_buffer = bytearray()
        self._parser_lock = threading.Lock()
        self._write_lock = threading.Lock()
        self._reader_stop = threading.Event()
        self._reader_thread: threading.Thread | None = None
        self._last_error: Exception | None = None
        self._protocol_mode = False
        self._intentional_close = False

    def _start_reader(self):
        if self._reader_thread and self._reader_thread.is_alive():
            return

        self._reader_stop.clear()
        self._intentional_close = False
        self._last_error = None
        self.clear_protocol_backlog()
        self._reader_thread = threading.Thread(
            target=self._reader_loop,
            name=f"{self.channel_name}-reader",
            daemon=True,
        )
        self._reader_thread.start()

    def close(self):
        self._intentional_close = True
        self._reader_stop.set()
        self._close_handle()
        if (
            self._reader_thread
            and self._reader_thread.is_alive()
            and threading.current_thread() is not self._reader_thread
        ):
            self._reader_thread.join(timeout=0.2)
        self.clear_protocol_backlog()

    def write(self, data: bytes):
        if not self.is_open:
            raise RuntimeError(f"{self.channel_name} 未连接")
        with self._write_lock:
            self._write(data)

    def clear_protocol_backlog(self):
        with self._parser_lock:
            self._parser_buffer.clear()
            while True:
                try:
                    self._frame_queue.get_nowait()
                except queue.Empty:
                    break
        self._purge_input()

    def set_protocol_mode(self, enabled: bool):
        with self._parser_lock:
            self._protocol_mode = enabled
            if enabled:
                self._parser_buffer.clear()
                while True:
                    try:
                        self._frame_queue.get_nowait()
                    except queue.Empty:
                        break
            else:
                self._parser_buffer.clear()

    def read_frame(self, timeout_s: float = 2.0, expected_cmds: set[int] | None = None) -> tuple[int, bytes]:
        deadline = time.time() + timeout_s

        while True:
            if self._last_error and not self.is_open:
                raise self._last_error

            remaining = deadline - time.time()
            if remaining <= 0:
                raise TimeoutError(f"{self.channel_name} read_frame 超时 ({timeout_s:.1f}s)")

            try:
                cmd, payload = self._frame_queue.get(timeout=min(0.1, remaining))
            except queue.Empty:
                continue

            if expected_cmds and cmd not in expected_cmds:
                continue
            return cmd, payload

    def _reader_loop(self):
        while not self._reader_stop.is_set():
            try:
                chunk = self._read_chunk()
            except Exception as exc:
                if self._reader_stop.is_set() or self._intentional_close:
                    break
                self._mark_broken(exc)
                break

            if chunk is None:
                continue

            if chunk == b"":
                if self._reader_stop.is_set() or self._intentional_close:
                    break
                self._mark_broken(ConnectionError(f"{self.channel_name} 连接已断开"))
                break

            frames = self._feed_parser(chunk)
            for item in frames:
                self._frame_queue.put(item)

            with self._parser_lock:
                protocol_mode = self._protocol_mode

            if not protocol_mode and self._on_bytes:
                try:
                    self._on_bytes(chunk)
                except Exception:
                    pass

    def _feed_parser(self, chunk: bytes) -> list[tuple[int, bytes]]:
        frames: list[tuple[int, bytes]] = []
        with self._parser_lock:
            self._parser_buffer.extend(chunk)

            while len(self._parser_buffer) >= 4:
                cmd, length = struct.unpack("<HH", self._parser_buffer[:4])

                if cmd not in VALID_FRAME_CMDS or length > MAX_FRAME_PAYLOAD:
                    del self._parser_buffer[0]
                    continue

                total = 10 + length
                if len(self._parser_buffer) < total:
                    break

                frame = bytes(self._parser_buffer[:total])
                reserve = frame[4 + length : 8 + length]
                recv_crc = struct.unpack("<H", frame[-2:])[0]
                calc_crc = crc16_modbus(frame[:-2])

                if reserve != b"\x00\x00\x00\x00" or recv_crc != calc_crc:
                    del self._parser_buffer[0]
                    continue

                payload = frame[4 : 4 + length]
                frames.append((cmd, payload))
                del self._parser_buffer[:total]

        return frames

    def _mark_broken(self, exc: Exception):
        self._last_error = exc
        self._reader_stop.set()
        self._close_handle()
        if not self._intentional_close and self._on_event:
            try:
                self._on_event("disconnect", str(exc))
            except Exception:
                pass

    def _read_chunk(self) -> bytes | None:
        raise NotImplementedError

    def _write(self, data: bytes):
        raise NotImplementedError

    def _purge_input(self):
        pass

    def _close_handle(self):
        raise NotImplementedError


class SerialTransport(BufferedTransport):
    def __init__(
        self,
        port: str,
        baudrate: int,
        bytesize: int,
        stopbits: float,
        parity: str,
        timeout_s: float = 0.05,
        on_bytes: Callable[[bytes], None] | None = None,
        on_event: Callable[[str, str], None] | None = None,
    ):
        super().__init__("UART", on_bytes=on_bytes, on_event=on_event)
        self.port = port
        self.baudrate = baudrate
        self.bytesize = bytesize
        self.stopbits = stopbits
        self.parity = parity
        self.timeout_s = timeout_s
        self.ser: serial.Serial | None = None

    @property
    def is_open(self) -> bool:
        return self.ser is not None and self.ser.is_open

    def open(self):
        if self.is_open:
            return

        ser = serial.Serial(
            port=self.port,
            baudrate=self.baudrate,
            bytesize=self.bytesize,
            stopbits=self.stopbits,
            parity=self.parity,
            timeout=self.timeout_s,
            write_timeout=1,
            rtscts=False,
            dsrdtr=False,
            xonxoff=False,
        )
        ser.setRTS(False)
        ser.setDTR(False)
        time.sleep(0.05)
        ser.reset_input_buffer()
        ser.reset_output_buffer()
        self.ser = ser
        self._start_reader()

    def _read_chunk(self) -> bytes | None:
        ser = self.ser
        if not ser or not ser.is_open:
            raise RuntimeError("UART 未连接")

        waiting = 0
        try:
            waiting = ser.in_waiting
        except (serial.SerialException, OSError):
            waiting = 0

        size = min(max(waiting, 1), 4096)
        data = ser.read(size)
        return data or None

    def _write(self, data: bytes):
        ser = self.ser
        if not ser or not ser.is_open:
            raise RuntimeError("UART 未连接")
        ser.write(data)
        ser.flush()

    def _purge_input(self):
        ser = self.ser
        if ser and ser.is_open:
            try:
                ser.reset_input_buffer()
            except (serial.SerialException, OSError):
                pass

    def _close_handle(self):
        ser = self.ser
        self.ser = None
        if ser:
            try:
                ser.close()
            except Exception:
                pass


class TcpTransport(BufferedTransport):
    def __init__(
        self,
        host: str,
        port: int,
        local_bind_ip: str = "",
        connect_timeout_s: float = 3.0,
        io_timeout_s: float = 0.1,
        on_bytes: Callable[[bytes], None] | None = None,
        on_event: Callable[[str, str], None] | None = None,
    ):
        super().__init__("TCP", on_bytes=on_bytes, on_event=on_event)
        self.host = host
        self.port = port
        self.local_bind_ip = local_bind_ip.strip()
        self.connect_timeout_s = connect_timeout_s
        self.io_timeout_s = io_timeout_s
        self.sock: socket.socket | None = None

    @property
    def is_open(self) -> bool:
        return self.sock is not None

    def open(self):
        if self.is_open:
            return

        sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_KEEPALIVE, 1)
        try:
            sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        except OSError:
            pass

        sock.settimeout(self.connect_timeout_s)
        try:
            if self.local_bind_ip:
                sock.bind((self.local_bind_ip, 0))
            sock.connect((self.host, self.port))
            sock.settimeout(self.io_timeout_s)
        except Exception:
            sock.close()
            raise

        self.sock = sock
        self._start_reader()

    def _read_chunk(self) -> bytes | None:
        sock = self.sock
        if not sock:
            raise RuntimeError("TCP 未连接")
        try:
            return sock.recv(4096)
        except socket.timeout:
            return None

    def _write(self, data: bytes):
        sock = self.sock
        if not sock:
            raise RuntimeError("TCP 未连接")
        sock.sendall(data)

    def _close_handle(self):
        sock = self.sock
        self.sock = None
        if sock:
            try:
                sock.shutdown(socket.SHUT_RDWR)
            except Exception:
                pass
            try:
                sock.close()
            except Exception:
                pass


class SerialIAPAssistant:
    def __init__(self):
        self.root = tk.Tk()
        self.root.title("串口 / 网络调试助手")
        self.root.geometry("1380x860")
        self.root.minsize(1200, 760)

        self.stop_event = threading.Event()
        self.start_upgrade_timeout = 60
        self.ui_queue: queue.Queue[tuple[Any, ...]] = queue.Queue()
        self.serial_transport: SerialTransport | None = None
        self.tcp_transport: TcpTransport | None = None
        self.channels: dict[str, ChannelUI] = {}
        self.auto_threads: dict[str, threading.Thread | None] = {"UART": None, "TCP": None}
        self.tcp_reconnect_lock = threading.Lock()
        self.tcp_reconnect_state_lock = threading.Lock()
        self.tcp_reconnect_thread: threading.Thread | None = None
        self.tcp_reconnect_abort = threading.Event()
        self.tcp_manual_disconnect = False
        # 升级链路所有权：同一时刻仅允许一个通道执行 IAP 协议流程
        self.iap_owner_lock = threading.Lock()
        self.current_iap_owner: str | None = None
        # 升级状态机：分别记录 UART/TCP 当前升级阶段，便于日志与排障
        self.upgrade_stage_lock = threading.Lock()
        self.upgrade_stage: dict[str, UpgradeStage] = {
            "UART": UpgradeStage.IDLE,
            "TCP": UpgradeStage.IDLE,
        }
        # 预期断线标记：设备复位阶段的 TCP 断开不应直接判失败
        self.tcp_expected_disconnect_lock = threading.Lock()
        self.tcp_expected_disconnect = False

        self._configure_style()
        self._build_ui()
        self.root.protocol("WM_DELETE_WINDOW", self.on_close)
        self.root.after(60, self._flush_ui_queue)
        self.refresh_ports()
        self.root.mainloop()

    # ================== UI ==================
    def _configure_style(self):
        style = ttk.Style(self.root)
        try:
            style.theme_use("clam")
        except tk.TclError:
            pass
        style.configure("TNotebook.Tab", padding=(22, 10), font=("Microsoft YaHei UI", 10, "bold"))
        style.configure("TProgressbar", thickness=18)

    def _build_ui(self):
        self.notebook = ttk.Notebook(self.root)
        self.notebook.pack(fill="both", expand=True, padx=10, pady=10)

        self.channels["UART"] = self._build_channel_tab("UART", "串口调试助手")
        self.channels["TCP"] = self._build_channel_tab("TCP", "网络调试助手")

    def _build_channel_tab(self, channel: str, title: str) -> ChannelUI:
        tab = tk.Frame(self.notebook, bg="#EEF2F5")
        self.notebook.add(tab, text=title)
        tab.grid_columnconfigure(1, weight=1)
        tab.grid_rowconfigure(0, weight=1)

        left = tk.Frame(tab, bg="#EEF2F5", width=320)
        left.grid(row=0, column=0, sticky="nsw", padx=(0, 10), pady=0)
        left.grid_propagate(False)

        right = tk.Frame(tab, bg="#EEF2F5")
        right.grid(row=0, column=1, sticky="nsew")
        right.grid_columnconfigure(0, weight=1)
        right.grid_rowconfigure(0, weight=1)

        common_vars = {
            "rx_mode": tk.StringVar(value="ASCII"),
            "stop_display": tk.BooleanVar(value=False),
            "log_mode": tk.BooleanVar(value=True),
            "show_timestamp": tk.BooleanVar(value=True),
            "auto_scroll": tk.BooleanVar(value=True),
            "tx_mode": tk.StringVar(value="ASCII"),
            "newline": tk.BooleanVar(value=False),
            "auto_send": tk.BooleanVar(value=False),
            "auto_send_ms": tk.StringVar(value="1000"),
            "send_file_path": tk.StringVar(value=""),
            "bin_path": tk.StringVar(value=""),
            "slot": tk.StringVar(value="A"),
            "status": tk.StringVar(value="就绪"),
        }
        widgets: dict[str, Any] = {}

        if channel == "UART":
            self._build_uart_config(left, common_vars, widgets)
        else:
            self._build_tcp_config(left, common_vars, widgets)

        recv_text = self._build_receive_area(channel, right, common_vars)
        send_text = self._build_send_area(channel, right, common_vars, widgets)
        progress, status_var = self._build_iap_area(channel, right, common_vars, widgets)

        panel = ChannelUI(
            channel=channel,
            frame=tab,
            recv_text=recv_text,
            send_text=send_text,
            status_var=status_var,
            progress=progress,
            vars=common_vars,
            widgets=widgets,
        )
        return panel

    def _build_uart_config(self, parent: tk.Frame, vars_map: dict[str, tk.Variable], widgets: dict[str, Any]):
        vars_map["port"] = tk.StringVar()
        vars_map["baud"] = tk.StringVar(value="115200")
        vars_map["databits"] = tk.StringVar(value="8")
        vars_map["stopbits"] = tk.StringVar(value="1")
        vars_map["parity"] = tk.StringVar(value="N")

        frame = tk.LabelFrame(parent, text="端口配置区", padx=10, pady=10, bg="white")
        frame.pack(fill="x", pady=(0, 10))
        frame.grid_columnconfigure(1, weight=1)

        tk.Label(frame, text="串口端口", bg="white").grid(row=0, column=0, sticky="w", pady=5)
        port_box = ttk.Combobox(frame, textvariable=vars_map["port"], state="readonly")
        port_box.grid(row=0, column=1, sticky="ew", pady=5)
        refresh_btn = tk.Button(frame, text="刷新", command=self.refresh_ports)
        refresh_btn.grid(row=0, column=2, padx=(6, 0), pady=5)

        tk.Label(frame, text="波特率", bg="white").grid(row=1, column=0, sticky="w", pady=5)
        ttk.Combobox(
            frame,
            textvariable=vars_map["baud"],
            values=["9600", "19200", "38400", "57600", "115200", "230400", "460800", "921600"],
        ).grid(row=1, column=1, columnspan=2, sticky="ew", pady=5)

        tk.Label(frame, text="数据位", bg="white").grid(row=2, column=0, sticky="w", pady=5)
        ttk.Combobox(frame, textvariable=vars_map["databits"], values=["5", "6", "7", "8"]).grid(
            row=2, column=1, columnspan=2, sticky="ew", pady=5
        )

        tk.Label(frame, text="停止位", bg="white").grid(row=3, column=0, sticky="w", pady=5)
        ttk.Combobox(frame, textvariable=vars_map["stopbits"], values=["1", "1.5", "2"]).grid(
            row=3, column=1, columnspan=2, sticky="ew", pady=5
        )

        tk.Label(frame, text="校验位", bg="white").grid(row=4, column=0, sticky="w", pady=5)
        ttk.Combobox(frame, textvariable=vars_map["parity"], values=["N", "E", "O"]).grid(
            row=4, column=1, columnspan=2, sticky="ew", pady=5
        )

        connect_btn = tk.Button(
            frame,
            text="打开串口",
            bg="#2E8B57",
            fg="white",
            command=self.toggle_uart_connection,
            height=2,
        )
        connect_btn.grid(row=5, column=0, columnspan=3, sticky="ew", pady=(10, 0))

        widgets["port_box"] = port_box
        widgets["connect_button"] = connect_btn
        widgets["refresh_ports_button"] = refresh_btn

    def _build_tcp_config(self, parent: tk.Frame, vars_map: dict[str, tk.Variable], widgets: dict[str, Any]):
        vars_map["protocol_type"] = tk.StringVar(value="TCP Client")
        vars_map["server_ip"] = tk.StringVar(value="192.168.0.115")
        vars_map["server_port"] = tk.StringVar(value="6000")
        vars_map["local_ip"] = tk.StringVar(value="")
        vars_map["tcp_timeout"] = tk.StringVar(value="5.0")

        frame = tk.LabelFrame(parent, text="网络配置区", padx=10, pady=10, bg="white")
        frame.pack(fill="x", pady=(0, 10))
        frame.grid_columnconfigure(1, weight=1)

        tk.Label(frame, text="协议类型", bg="white").grid(row=0, column=0, sticky="w", pady=5)
        ttk.Combobox(frame, textvariable=vars_map["protocol_type"], values=["TCP Client"], state="readonly").grid(
            row=0, column=1, sticky="ew", pady=5
        )

        tk.Label(frame, text="服务器 IP", bg="white").grid(row=1, column=0, sticky="w", pady=5)
        tk.Entry(frame, textvariable=vars_map["server_ip"]).grid(row=1, column=1, sticky="ew", pady=5)

        tk.Label(frame, text="服务器端口", bg="white").grid(row=2, column=0, sticky="w", pady=5)
        tk.Entry(frame, textvariable=vars_map["server_port"]).grid(row=2, column=1, sticky="ew", pady=5)

        tk.Label(frame, text="本机 IP(可选)", bg="white").grid(row=3, column=0, sticky="w", pady=5)
        tk.Entry(frame, textvariable=vars_map["local_ip"]).grid(row=3, column=1, sticky="ew", pady=5)

        tk.Label(frame, text="连接超时(s)", bg="white").grid(row=4, column=0, sticky="w", pady=5)
        tk.Entry(frame, textvariable=vars_map["tcp_timeout"]).grid(row=4, column=1, sticky="ew", pady=5)

        # ================== 按钮区域（关键修复）==================
        btn_row = tk.Frame(frame, bg="white")
        btn_row.grid(row=5, column=0, columnspan=2, sticky="ew", pady=(10, 0))
        btn_row.grid_columnconfigure(0, weight=1)
        btn_row.grid_columnconfigure(1, weight=1)

        connect_btn = tk.Button(
            btn_row,                                      # ← 关键：parent 改为 btn_row
            text="建立连接",
            bg="#2E8B57",
            fg="white",
            command=self.toggle_tcp_connection,
            height=2,
        )
        connect_btn.grid(row=0, column=0, sticky="ew", padx=(0, 4))

        reconnect_btn = tk.Button(
            btn_row,
            text="重连",
            bg="#455A64",
            fg="white",
            command=self.manual_reconnect_tcp,
            height=2,
        )
        reconnect_btn.grid(row=0, column=1, sticky="ew")

        widgets["connect_button"] = connect_btn
        widgets["reconnect_button"] = reconnect_btn
        widgets["reconnect_button_container"] = btn_row

    def _build_receive_area(self, channel: str, parent: tk.Frame, vars_map: dict[str, tk.Variable]):
        frame = tk.LabelFrame(parent, text="数据接收区显示", padx=8, pady=8, bg="white")
        frame.grid(row=0, column=0, sticky="nsew")
        frame.grid_columnconfigure(0, weight=1)
        frame.grid_rowconfigure(1, weight=1)

        toolbar = tk.Frame(frame, bg="white")
        toolbar.grid(row=0, column=0, sticky="ew", pady=(0, 6))

        tk.Label(toolbar, text="显示格式", bg="white").pack(side="left")
        tk.Radiobutton(toolbar, text="ASCII", variable=vars_map["rx_mode"], value="ASCII", bg="white").pack(
            side="left", padx=(8, 0)
        )
        tk.Radiobutton(toolbar, text="HEX", variable=vars_map["rx_mode"], value="HEX", bg="white").pack(side="left")
        tk.Checkbutton(toolbar, text="停止显示", variable=vars_map["stop_display"], bg="white").pack(
            side="left", padx=(14, 0)
        )
        tk.Checkbutton(toolbar, text="日志模式", variable=vars_map["log_mode"], bg="white").pack(side="left")
        tk.Checkbutton(toolbar, text="时间戳", variable=vars_map["show_timestamp"], bg="white").pack(side="left")
        tk.Checkbutton(toolbar, text="自动滚动", variable=vars_map["auto_scroll"], bg="white").pack(side="left")
        tk.Button(toolbar, text="清空接收区", command=lambda ch=channel: self.clear_recv(ch)).pack(
            side="right", padx=(6, 0)
        )
        tk.Button(toolbar, text="保存到文件", command=lambda ch=channel: self.save_log(ch)).pack(side="right")

        recv_text = scrolledtext.ScrolledText(frame, wrap="word", font=("Consolas", 10))
        recv_text.grid(row=1, column=0, sticky="nsew")

        tag_colors = {
            "INFO": "#355C7D",
            "WARN": "#C06C00",
            "ERROR": "#B71C1C",
            "RX": "#1B4965",
            "TX": "#005F73",
            "RXF": "#6A1B9A",
            "TXF": "#1565C0",
        }
        for tag, color in tag_colors.items():
            recv_text.tag_config(tag, foreground=color)

        return recv_text

    def _build_send_area(
        self,
        channel: str,
        parent: tk.Frame,
        vars_map: dict[str, tk.Variable],
        widgets: dict[str, Any],
    ) -> scrolledtext.ScrolledText:
        bottom = tk.Frame(parent, bg="#EEF2F5")
        bottom.grid(row=1, column=0, sticky="ew", pady=(10, 0))

        send_frame = tk.LabelFrame(bottom, text="发送区", padx=8, pady=8, bg="white")
        send_frame.pack(fill="x")

        option_row = tk.Frame(send_frame, bg="white")
        option_row.pack(fill="x", pady=(0, 6))
        tk.Label(option_row, text="发送格式", bg="white").pack(side="left")
        tk.Radiobutton(option_row, text="ASCII", variable=vars_map["tx_mode"], value="ASCII", bg="white").pack(
            side="left", padx=(8, 0)
        )
        tk.Radiobutton(option_row, text="HEX", variable=vars_map["tx_mode"], value="HEX", bg="white").pack(side="left")
        tk.Checkbutton(option_row, text="发送换行", variable=vars_map["newline"], bg="white").pack(
            side="left", padx=(14, 0)
        )
        auto_btn = tk.Checkbutton(
            option_row,
            text="自动发送",
            variable=vars_map["auto_send"],
            bg="white",
            command=lambda ch=channel: self.toggle_auto_send(ch),
        )
        auto_btn.pack(side="left", padx=(14, 0))
        tk.Label(option_row, text="周期(ms)", bg="white").pack(side="left", padx=(8, 0))
        tk.Entry(option_row, textvariable=vars_map["auto_send_ms"], width=8).pack(side="left")

        file_row = tk.Frame(send_frame, bg="white")
        file_row.pack(fill="x", pady=(0, 6))
        tk.Label(file_row, text="已加载文件", bg="white").pack(side="left")
        tk.Label(
            file_row,
            textvariable=vars_map["send_file_path"],
            bg="white",
            fg="#1E5A7A",
            anchor="w",
        ).pack(side="left", fill="x", expand=True, padx=(8, 0))

        send_text = scrolledtext.ScrolledText(send_frame, height=6, wrap="word", font=("Consolas", 10))
        send_text.pack(fill="x", expand=False)

        btn_row = tk.Frame(send_frame, bg="white")
        btn_row.pack(fill="x", pady=(8, 0))
        load_btn = tk.Button(btn_row, text="加载文件", command=lambda ch=channel: self.load_send_file(ch))
        load_btn.pack(side="left")
        send_btn = tk.Button(
            btn_row,
            text="发送数据",
            command=lambda ch=channel: self.manual_send(ch),
            bg="#1976D2",
            fg="white",
            width=14,
        )
        send_btn.pack(side="left", padx=(8, 0))
        clear_btn = tk.Button(btn_row, text="删除记录", command=lambda ch=channel: self.clear_send_record(ch))
        clear_btn.pack(side="left", padx=(8, 0))

        widgets["auto_send_button"] = auto_btn
        widgets["load_send_button"] = load_btn
        widgets["manual_send_button"] = send_btn
        widgets["clear_send_button"] = clear_btn

        return send_text

    def _build_iap_area(
        self,
        channel: str,
        parent: tk.Frame,
        vars_map: dict[str, tk.Variable],
        widgets: dict[str, Any],
    ) -> tuple[ttk.Progressbar, tk.StringVar]:
        iap_frame = tk.LabelFrame(parent, text="IAP 升级功能区", padx=8, pady=8, bg="white")
        iap_frame.grid(row=2, column=0, sticky="ew", pady=(10, 0))

        top_row = tk.Frame(iap_frame, bg="white")
        top_row.pack(fill="x")
        tk.Button(top_row, text="选择 BIN 文件", command=lambda ch=channel: self.choose_bin(ch)).pack(side="left")
        tk.Label(
            top_row,
            textvariable=vars_map["bin_path"],
            bg="white",
            fg="#1E5A7A",
            anchor="w",
        ).pack(side="left", fill="x", expand=True, padx=(8, 0))

        middle_row = tk.Frame(iap_frame, bg="white")
        middle_row.pack(fill="x", pady=8)
        tk.Label(middle_row, text="目标槽位", bg="white").pack(side="left")
        tk.Radiobutton(middle_row, text="A", variable=vars_map["slot"], value="A", bg="white").pack(
            side="left", padx=(8, 12)
        )
        tk.Radiobutton(middle_row, text="B", variable=vars_map["slot"], value="B", bg="white").pack(side="left")

        query_info_btn = tk.Button(middle_row, text="查询设备信息", command=lambda ch=channel: self.query_info(ch))
        query_info_btn.pack(side="left", padx=(18, 6))
        query_status_btn = tk.Button(
            middle_row, text="查询升级状态", command=lambda ch=channel: self.query_status(ch)
        )
        query_status_btn.pack(side="left", padx=6)
        reset_btn = tk.Button(middle_row, text="复位设备", command=lambda ch=channel: self.reset_device(ch))
        reset_btn.pack(side="left", padx=6)

        action_row = tk.Frame(iap_frame, bg="white")
        action_row.pack(fill="x", pady=(0, 6))
        raw_send_btn = tk.Button(
            action_row,
            text="原始发送 BIN",
            command=lambda ch=channel: self.send_bin_raw(ch),
            bg="#546E7A",
            fg="white",
            height=2,
        )
        raw_send_btn.pack(side="left", fill="x", expand=True, padx=(0, 4))
        upgrade_btn = tk.Button(
            action_row,
            text="开始升级",
            command=lambda ch=channel: self.start_upgrade(ch),
            bg="#F4511E",
            fg="white",
            height=2,
        )
        upgrade_btn.pack(side="left", fill="x", expand=True, padx=(4, 0))

        progress = ttk.Progressbar(iap_frame, mode="determinate", maximum=100)
        progress.pack(fill="x", pady=(4, 6))

        status_var = vars_map["status"]
        tk.Label(iap_frame, textvariable=status_var, bg="white", fg="#2E7D32", anchor="w").pack(fill="x")

        widgets["query_info_button"] = query_info_btn
        widgets["query_status_button"] = query_status_btn
        widgets["reset_button"] = reset_btn
        widgets["raw_send_button"] = raw_send_btn
        widgets["upgrade_button"] = upgrade_btn
        widgets["busy_widgets"] = [
            widgets.get("connect_button"),
            widgets.get("manual_send_button"),
            widgets.get("load_send_button"),
            widgets.get("clear_send_button"),
            widgets.get("auto_send_button"),
            query_info_btn,
            query_status_btn,
            reset_btn,
            raw_send_btn,
            upgrade_btn,
        ]

        return progress, status_var

    # ================== UI 队列 ==================
    def log(self, channel: str, level: str, msg: str):
        self.ui_queue.put(("log", channel, level, msg))

    def log_bytes(self, channel: str, direction: str, data: bytes):
        self.ui_queue.put(("raw", channel, direction, data))

    def set_status(self, channel: str, text: str):
        self.ui_queue.put(("status", channel, text))

    def set_progress(self, channel: str, value: float):
        self.ui_queue.put(("progress", channel, value))

    def set_connection_state(self, channel: str, opened: bool):
        self.ui_queue.put(("connection", channel, opened))

    def set_busy_state(self, channel: str, busy: bool):
        self.ui_queue.put(("busy", channel, busy))

    def set_reconnect_button_state(self, channel: str, visible: bool, enabled: bool = True, text: str = "重连"):
        self.ui_queue.put(("reconnect_button", channel, visible, enabled, text))

    def _flush_ui_queue(self):
        while not self.ui_queue.empty():
            item = self.ui_queue.get_nowait()
            kind = item[0]

            if kind == "log":
                _, channel, level, msg = item
                self._append_log_line(self.channels[channel], level, msg)
            elif kind == "raw":
                _, channel, direction, data = item
                self._append_raw_line(self.channels[channel], direction, data)
            elif kind == "status":
                _, channel, text = item
                self.channels[channel].status_var.set(text)
            elif kind == "progress":
                _, channel, value = item
                self.channels[channel].progress.configure(value=value)
            elif kind == "connection":
                _, channel, opened = item
                self._apply_connection_state(channel, opened)
            elif kind == "busy":
                _, channel, busy = item
                self._apply_busy_state(channel, busy)
            elif kind == "reconnect_button":
                _, channel, visible, enabled, text = item
                self._apply_reconnect_button_state(channel, visible, enabled, text)

        if not self.stop_event.is_set():
            self.root.after(60, self._flush_ui_queue)

    def _append_log_line(self, panel: ChannelUI, level: str, msg: str):
        prefix = self._time_prefix(panel)
        line = f"{prefix}{level}: {msg}\n"
        panel.recv_text.insert("end", line, level if level in panel.recv_text.tag_names() else ())
        if panel.vars["auto_scroll"].get():
            panel.recv_text.see("end")

    def _append_raw_line(self, panel: ChannelUI, direction: str, data: bytes):
        if direction == "RX" and panel.vars["stop_display"].get():
            return

        if direction == "RX":
            text = self._format_bytes(data, panel.vars["rx_mode"].get())
        else:
            text = self._format_bytes(data, panel.vars["tx_mode"].get())

        prefix = self._time_prefix(panel)
        if panel.vars["log_mode"].get():
            line = f"{prefix}{direction}: {text}\n"
        else:
            line = f"{prefix}{text}\n"

        panel.recv_text.insert("end", line, direction if direction in panel.recv_text.tag_names() else ())
        if panel.vars["auto_scroll"].get():
            panel.recv_text.see("end")

    def _time_prefix(self, panel: ChannelUI) -> str:
        return time.strftime("[%H:%M:%S] ") if panel.vars["show_timestamp"].get() else ""

    def _apply_connection_state(self, channel: str, opened: bool):
        panel = self.channels[channel]
        button: tk.Button = panel.widgets["connect_button"]
        if channel == "UART":
            text = "关闭串口" if opened else "打开串口"
        else:
            text = "断开连接" if opened else "建立连接"
        button.config(text=text, bg="#C62828" if opened else "#2E8B57")
        if channel == "TCP" and opened:
            self._apply_reconnect_button_state(channel, False, True, "重连")

    def _apply_reconnect_button_state(self, channel: str, visible: bool, enabled: bool, text: str):
        if channel != "TCP":
            return

        panel = self.channels[channel]
        button: tk.Button | None = panel.widgets.get("reconnect_button")
        if button is None:
            return

        button.config(text=text, state="normal" if enabled else "disabled")

        managed = button.winfo_manager()
        if visible:
            if managed != "grid":
                button.grid(row=0, column=1, sticky="ew")
            else:
                button.grid()
        else:
            if managed == "grid":
                button.grid_remove()

    def _apply_busy_state(self, channel: str, busy: bool):
        panel = self.channels[channel]
        state = "disabled" if busy else "normal"
        for widget in panel.widgets.get("busy_widgets", []):
            if widget is not None:
                widget.config(state=state)

    # ================== 文本/文件辅助 ==================
    def _format_bytes(self, data: bytes, mode: str) -> str:
        if mode == "HEX":
            return data.hex(" ").upper()
        return decode_best_effort(data)

    def clear_recv(self, channel: str):
        self.channels[channel].recv_text.delete("1.0", "end")

    def save_log(self, channel: str):
        path = filedialog.asksaveasfilename(
            title=f"保存 {channel} 日志",
            defaultextension=".txt",
            filetypes=[("Text", "*.txt"), ("All Files", "*.*")],
        )
        if not path:
            return
        content = self.channels[channel].recv_text.get("1.0", "end")
        Path(path).write_text(content, encoding="utf-8")
        self._show_info("保存成功", f"{channel} 日志已保存到:\n{path}")

    def load_send_file(self, channel: str):
        path = filedialog.askopenfilename(title="选择要发送的文件")
        if not path:
            return
        self.channels[channel].vars["send_file_path"].set(path)
        self.log(channel, "INFO", f"已加载发送文件: {path}")

    def clear_send_record(self, channel: str):
        panel = self.channels[channel]
        panel.send_text.delete("1.0", "end")
        panel.vars["send_file_path"].set("")
        self.log(channel, "INFO", "已清空发送记录")

    def choose_bin(self, channel: str):
        path = filedialog.askopenfilename(
            title="选择 BIN 文件",
            filetypes=[("BIN 文件", "*.bin"), ("All Files", "*.*")],
        )
        if not path:
            return
        self.channels[channel].vars["bin_path"].set(path)
        self.log(channel, "INFO", f"已选择 BIN 文件: {path}")

    def refresh_ports(self):
        ports = [p.device for p in list_ports.comports()]
        uart_panel = self.channels.get("UART")
        if not uart_panel:
            return
        port_box = uart_panel.widgets["port_box"]
        port_box["values"] = ports
        if ports and uart_panel.vars["port"].get() not in ports:
            uart_panel.vars["port"].set(ports[0])
        self.log("UART", "INFO", f"已刷新串口列表: {ports}")

    # ================== 传输层事件 ==================
    def _handle_transport_bytes(self, channel: str, data: bytes):
        self.log_bytes(channel, "RX", data)

    def _handle_transport_event(
        self,
        channel: str,
        kind: str,
        message: str,
        source_transport: IAPTransport | None = None,
    ):
        if kind != "disconnect":
            return

        if channel == "UART":
            self.serial_transport = None
            self.set_connection_state(channel, False)
            self.set_status(channel, f"{channel} 已断开")
            self.log(channel, "WARN", message)
            return

        current = self.tcp_transport
        if source_transport is not None and current is not None and current is not source_transport:
            return

        if source_transport is None or current is source_transport:
            self.tcp_transport = None

        if self.stop_event.is_set() or self.tcp_manual_disconnect:
            self.set_connection_state("TCP", False)
            self.set_reconnect_button_state("TCP", True, enabled=True, text="重连")
            self.set_status("TCP", "TCP 已断开")
            self.log("TCP", "WARN", message)
            return

        self.set_connection_state("TCP", False)
        self.set_reconnect_button_state("TCP", True, enabled=False, text="重连中...")
        self.set_status("TCP", "TCP 已断开，正在尝试自动重连...")
        self.log("TCP", "WARN", message)

        # 断线是在 TcpTransport 的 reader thread 中发现的，但 transport 本身无法替换
        # assistant 持有的 self.tcp_transport 和 UI 状态，因此在这里拉起统一的重连流程。
        if not self.stop_event.is_set() and not self.tcp_manual_disconnect:
            self._start_tcp_reconnect(reason=f"检测到断线: {message}")

    def _get_transport(self, channel: str) -> IAPTransport | None:
        return self.serial_transport if channel == "UART" else self.tcp_transport

    def _set_transport(self, channel: str, transport: IAPTransport | None):
        if channel == "UART":
            self.serial_transport = transport  # type: ignore[assignment]
        else:
            self.tcp_transport = transport  # type: ignore[assignment]

    def _is_tcp_reconnect_running(self) -> bool:
        with self.tcp_reconnect_state_lock:
            return self.tcp_reconnect_thread is not None and self.tcp_reconnect_thread.is_alive()

    def _start_tcp_reconnect(
        self,
        reason: str = "",
        attempts: int = TCP_RECONNECT_ATTEMPTS,
        delay_s: float = TCP_RECONNECT_DELAY_S,
    ):
        if self.stop_event.is_set() or self.tcp_manual_disconnect:
            return

        with self.tcp_reconnect_state_lock:
            if self.tcp_reconnect_thread and self.tcp_reconnect_thread.is_alive():
                return
            self.tcp_reconnect_abort.clear()
            thread = threading.Thread(
                target=self._tcp_reconnect_worker,
                args=(reason, attempts, delay_s),
                daemon=True,
                name="tcp-reconnect-worker",
            )
            self.tcp_reconnect_thread = thread
            thread.start()

    def _tcp_reconnect_worker(self, reason: str, attempts: int, delay_s: float):
        try:
            self._reconnect_tcp(
                attempts=attempts,
                delay_s=delay_s,
                reason=reason,
                from_background=True,
            )
        except Exception:
            pass
        finally:
            with self.tcp_reconnect_state_lock:
                self.tcp_reconnect_thread = None

    def _drop_tcp_transport(self):
        transport = self.tcp_transport
        self.tcp_transport = None
        if transport:
            transport.close()

    def _install_tcp_transport(self, transport: TcpTransport, reopened: bool = False):
        old = self.tcp_transport
        self.tcp_transport = transport
        if old and old is not transport:
            old.close()

        self.tcp_manual_disconnect = False
        self.tcp_reconnect_abort.clear()
        if self._protocol_busy("TCP"):
            transport.set_protocol_mode(True)

        panel = self.channels["TCP"]
        self.set_connection_state("TCP", True)
        self.set_reconnect_button_state("TCP", False, enabled=True, text="重连")
        status_text = (
            f"TCP 已重连: {panel.vars['server_ip'].get()}:{panel.vars['server_port'].get()}"
            if reopened
            else f"TCP 已连接: {panel.vars['server_ip'].get()}:{panel.vars['server_port'].get()}"
        )
        log_text = "TCP 重连成功" if reopened else "TCP 连接成功"
        self.set_status("TCP", status_text)
        self.log("TCP", "INFO", log_text)

    def _require_transport(self, channel: str) -> IAPTransport:
        transport = self._get_transport(channel)
        if not transport or not transport.is_open:
            raise RuntimeError(f"{channel} 未连接")
        return transport

    def _ensure_transport(self, channel: str, show_message: bool = True) -> IAPTransport | None:
        try:
            return self._require_transport(channel)
        except Exception as exc:
            if show_message:
                self._show_warning("提示", str(exc))
            return None

    def _protocol_busy(self, channel: str) -> bool:
        return self.channels[channel].protocol_lock.locked()

    @contextmanager
    def _protocol_session(self, channel: str):
        panel = self.channels[channel]
        if not panel.protocol_lock.acquire(blocking=False):
            raise RuntimeError(f"{channel} 当前已有协议任务正在进行")

        transport = self._require_transport(channel)
        self.set_busy_state(channel, True)
        transport.set_protocol_mode(True)
        transport.clear_protocol_backlog()
        try:
            yield transport
        finally:
            current = self._get_transport(channel)
            if current:
                current.set_protocol_mode(False)
            self.set_busy_state(channel, False)
            panel.protocol_lock.release()

    # ================== 串口 / TCP 连接 ==================
    def _create_uart_transport(self) -> SerialTransport:
        panel = self.channels["UART"]
        port = panel.vars["port"].get().strip()
        if not port:
            raise ValueError("请先选择串口端口")

        data_bits_map = {"5": serial.FIVEBITS, "6": serial.SIXBITS, "7": serial.SEVENBITS, "8": serial.EIGHTBITS}
        stop_bits_map = {"1": serial.STOPBITS_ONE, "1.5": serial.STOPBITS_ONE_POINT_FIVE, "2": serial.STOPBITS_TWO}
        parity_map = {"N": serial.PARITY_NONE, "E": serial.PARITY_EVEN, "O": serial.PARITY_ODD}

        return SerialTransport(
            port=port,
            baudrate=int(panel.vars["baud"].get()),
            bytesize=data_bits_map[panel.vars["databits"].get()],
            stopbits=stop_bits_map[panel.vars["stopbits"].get()],
            parity=parity_map[panel.vars["parity"].get()],
            on_bytes=lambda data: self._handle_transport_bytes("UART", data),
            on_event=lambda kind, msg: self._handle_transport_event("UART", kind, msg),
        )

    def _create_tcp_transport(self) -> TcpTransport:
        panel = self.channels["TCP"]
        host = panel.vars["server_ip"].get().strip()
        port_text = panel.vars["server_port"].get().strip()
        timeout_text = panel.vars["tcp_timeout"].get().strip() or "5.0"
        local_bind_ip = panel.vars["local_ip"].get().strip()

        if not host:
            raise ValueError("服务器 IP 不能为空")

        port = int(port_text)
        if port < 1 or port > 65535:
            raise ValueError("服务器端口必须在 1~65535 之间")

        timeout_s = float(timeout_text)
        if timeout_s <= 0:
            raise ValueError("连接超时必须大于 0")

        transport_ref: dict[str, TcpTransport | None] = {"value": None}

        def on_event(kind: str, msg: str):
            self._handle_transport_event("TCP", kind, msg, source_transport=transport_ref["value"])

        transport = TcpTransport(
            host=host,
            port=port,
            local_bind_ip=local_bind_ip,
            connect_timeout_s=timeout_s,
            on_bytes=lambda data: self._handle_transport_bytes("TCP", data),
            on_event=on_event,
        )
        transport_ref["value"] = transport
        return transport

    def toggle_uart_connection(self):
        if self.serial_transport and self.serial_transport.is_open:
            self.close_uart_connection()
            return

        try:
            transport = self._create_uart_transport()
            transport.open()
            old = self.serial_transport
            self.serial_transport = transport
            if old and old is not transport:
                old.close()
            panel = self.channels["UART"]
            self.set_connection_state("UART", True)
            self.set_status("UART", f"串口已打开: {panel.vars['port'].get()} @ {panel.vars['baud'].get()}")
            self.log("UART", "INFO", "UART 打开成功")
        except Exception as exc:
            self.log("UART", "ERROR", f"打开 UART 失败: {exc}")
            self._show_error("UART 打开失败", str(exc))

    def close_uart_connection(self, silent: bool = False):
        transport = self.serial_transport
        self.serial_transport = None
        if transport:
            transport.close()
        self.set_connection_state("UART", False)
        if not silent:
            self.set_status("UART", "UART 已断开")
            self.log("UART", "INFO", "UART 已断开")

    def toggle_tcp_connection(self):
        if self.tcp_transport and self.tcp_transport.is_open:
            self.close_tcp_connection()
            return

        if self._is_tcp_reconnect_running():
            self.log("TCP", "WARN", "TCP 正在自动重连，请稍候")
            return

        try:
            self.tcp_manual_disconnect = False
            self.tcp_reconnect_abort.clear()
            transport = self._create_tcp_transport()
            transport.open()
            self._install_tcp_transport(transport, reopened=False)
        except Exception as exc:
            self.log("TCP", "ERROR", f"打开 TCP 失败: {exc}")
            self.set_reconnect_button_state("TCP", True, enabled=True, text="重连")
            self._show_error("TCP 连接失败", str(exc))

    def manual_reconnect_tcp(self):
        if self.tcp_transport and self.tcp_transport.is_open:
            self.log("TCP", "INFO", "TCP 当前已连接，无需重连")
            return
        if self._is_tcp_reconnect_running():
            self.log("TCP", "INFO", "TCP 已在重连中，请稍候")
            return
        self.tcp_manual_disconnect = False
        self.tcp_reconnect_abort.clear()
        self.set_reconnect_button_state("TCP", True, enabled=False, text="重连中...")
        self.set_status("TCP", "TCP 正在手动重连...")
        self.log("TCP", "INFO", "开始手动重连 TCP")
        self._start_tcp_reconnect(reason="用户手动触发重连")

    def close_tcp_connection(self, silent: bool = False, manual: bool = True):
        if manual:
            self.tcp_manual_disconnect = True
            self.tcp_reconnect_abort.set()
        self._drop_tcp_transport()
        self.set_connection_state("TCP", False)
        self.set_reconnect_button_state("TCP", True, enabled=True, text="重连")
        if not silent:
            self.set_status("TCP", "TCP 已断开")
            self.log("TCP", "INFO", "TCP 已断开")

    def close_connection(self):
        self.close_tcp_connection(silent=True, manual=True)
        self.close_uart_connection(silent=True)

    # ================== 手动发送 / 自动发送 ==================
    def _build_send_payload(self, channel: str) -> bytes:
        panel = self.channels[channel]
        text = panel.send_text.get("1.0", "end-1c")
        file_path = panel.vars["send_file_path"].get().strip()

        if text.strip():
            if panel.vars["tx_mode"].get() == "HEX":
                clean = "".join(text.split())
                if len(clean) % 2 != 0:
                    raise ValueError("HEX 文本长度必须为偶数")
                return bytes.fromhex(clean)

            data = text.encode("utf-8")
            if panel.vars["newline"].get():
                data += b"\r\n"
            return data

        if file_path:
            path = Path(file_path)
            if not path.exists():
                raise FileNotFoundError(f"发送文件不存在: {file_path}")
            return path.read_bytes()

        return b""

    def manual_send(self, channel: str, show_message: bool = True):
        transport = self._ensure_transport(channel, show_message=show_message)
        if not transport:
            return

        if self._protocol_busy(channel):
            msg = f"{channel} 当前正在执行协议任务，请稍后再发送"
            self.log(channel, "WARN", msg)
            if show_message:
                self._show_warning("提示", msg)
            return

        try:
            data = self._build_send_payload(channel)
            if not data:
                return
            transport.write(data)
            self.log_bytes(channel, "TX", data)
        except Exception as exc:
            self.log(channel, "ERROR", f"发送失败: {exc}")
            if show_message:
                self._show_error("发送失败", str(exc))

    def toggle_auto_send(self, channel: str):
        panel = self.channels[channel]
        if panel.vars["auto_send"].get():
            thread = self.auto_threads.get(channel)
            if thread and thread.is_alive():
                return
            thread = threading.Thread(target=self.auto_send_loop, args=(channel,), daemon=True)
            self.auto_threads[channel] = thread
            thread.start()
            self.log(channel, "INFO", "自动发送已启动")
        else:
            self.log(channel, "INFO", "自动发送已停止")

    def auto_send_loop(self, channel: str):
        panel = self.channels[channel]
        while not self.stop_event.is_set() and panel.vars["auto_send"].get():
            try:
                interval_ms = max(10, int(panel.vars["auto_send_ms"].get()))
            except ValueError:
                interval_ms = 1000

            if self._get_transport(channel) and not self._protocol_busy(channel):
                self.manual_send(channel, show_message=False)

            time.sleep(interval_ms / 1000.0)

    # ================== 协议读写 ==================
    def read_frame(
        self,
        channel: str,
        timeout_s: float = 2.0,
        expected_cmds: set[int] | None = None,
        log_result: bool = True,
    ) -> tuple[int, bytes]:
        transport = self._require_transport(channel)
        rsp_cmd, rsp_payload = transport.read_frame(timeout_s, expected_cmds=expected_cmds)
        if log_result:
            self.log(channel, "RXF", f"CMD=0x{rsp_cmd:04X}, PAYLOAD={rsp_payload.hex(' ').upper()}")
        return rsp_cmd, rsp_payload

    def send_frame(self, channel: str, cmd: int, payload: bytes = b"") -> bytes:
        transport = self._require_transport(channel)
        frame = build_frame(cmd, payload)
        transport.clear_protocol_backlog()
        transport.send_frame(frame)
        self.log(channel, "TXF", frame.hex(" ").upper())
        return frame

    def parse_ack(self, payload: bytes) -> AckResult:
        if len(payload) >= 12:
            result, v0, v1 = struct.unpack("<III", payload[:12])
            return AckResult(result=result, v0=v0, v1=v1)
        if len(payload) >= 4:
            (result,) = struct.unpack("<I", payload[:4])
            return AckResult(result=result)
        return AckResult()

    def transact(self, channel: str, cmd: int, payload: bytes = b"", rx_timeout: float = 2.0) -> tuple[int, bytes]:
        frame = build_frame(cmd, payload)

        def do_once(active_transport: IAPTransport) -> tuple[int, bytes]:
            active_transport.clear_protocol_backlog()
            active_transport.send_frame(frame)
            self.log(channel, "TXF", frame.hex(" ").upper())
            rsp_cmd, rsp_payload = active_transport.read_frame(rx_timeout, expected_cmds={cmd})
            self.log(channel, "RXF", f"CMD=0x{rsp_cmd:04X}, PAYLOAD={rsp_payload.hex(' ').upper()}")
            return rsp_cmd, rsp_payload

        try:
            transport = self._require_transport(channel)
            return do_once(transport)
        except Exception as exc:
            if channel != "TCP" or not self._is_tcp_disconnect_error(exc):
                raise
            self.log("TCP", "WARN", f"TCP 协议链路断开，准备重连后重试: {exc}")
            transport = self._reconnect_tcp(reason=f"协议链路断开: {exc}")
            return do_once(transport)

    def _is_tcp_disconnect_error(self, err: Exception) -> bool:
        if isinstance(err, RuntimeError) and "TCP 未连接" in str(err):
            return True
        return isinstance(
            err,
            (
                ConnectionError,
                BrokenPipeError,
                ConnectionResetError,
                ConnectionAbortedError,
                TimeoutError,
                OSError,
            ),
        )

    def _reconnect_tcp(
        self,
        attempts: int = TCP_RECONNECT_ATTEMPTS,
        delay_s: float = TCP_RECONNECT_DELAY_S,
        reason: str = "",
        from_background: bool = False,
    ) -> TcpTransport:
        with self.tcp_reconnect_lock:
            if self.tcp_transport and self.tcp_transport.is_open:
                self.set_connection_state("TCP", True)
                self.set_reconnect_button_state("TCP", False, enabled=True, text="重连")
                return self.tcp_transport

            if self.stop_event.is_set():
                raise RuntimeError("程序正在退出，停止 TCP 重连")

            # 统一从 assistant 层做重连：这里既能替换 self.tcp_transport，
            # 也能在 reader thread 发现断线后安全地刷新 UI 状态。
            self.tcp_manual_disconnect = False
            self.tcp_reconnect_abort.clear()
            self._drop_tcp_transport()

            if reason:
                self.log("TCP", "WARN", reason)

            last_error: Exception | None = None
            self.set_reconnect_button_state("TCP", True, enabled=False, text="重连中...")
            self.set_status("TCP", "TCP 正在尝试重连...")

            for index in range(1, attempts + 1):
                if self.stop_event.is_set() or self.tcp_reconnect_abort.is_set():
                    raise RuntimeError("TCP 重连已取消")

                try:
                    self.log("TCP", "INFO", f"TCP 重连尝试 ({index}/{attempts})")
                    transport = self._create_tcp_transport()
                    transport.open()
                    if self.stop_event.is_set() or self.tcp_reconnect_abort.is_set():
                        transport.close()
                        raise RuntimeError("TCP 重连已取消")
                    self._install_tcp_transport(transport, reopened=True)
                    self.log("TCP", "INFO", f"TCP 重连成功 ({index}/{attempts})")
                    return transport
                except Exception as exc:
                    last_error = exc
                    self.set_connection_state("TCP", False)
                    self.log("TCP", "WARN", f"TCP 重连失败 ({index}/{attempts}): {exc}")
                    if index < attempts:
                        self.set_status("TCP", f"TCP 重连中 ({index}/{attempts})...")
                        time.sleep(delay_s)

            self.set_connection_state("TCP", False)
            self.set_reconnect_button_state("TCP", True, enabled=True, text="重连")
            message = f"TCP 自动重连失败: {last_error}" if from_background else f"TCP 重连失败: {last_error}"
            self.set_status("TCP", "TCP 断开，等待手动重连")
            self.log("TCP", "ERROR", message)
            raise RuntimeError(message)

    # ================== 常用命令 ==================
    def query_info(self, channel: str):
        threading.Thread(target=self._query_info_worker, args=(channel,), daemon=True).start()

    def _query_info_worker(self, channel: str):
        try:
            with self._protocol_session(channel):
                self.set_status(channel, "正在查询设备信息...")
                rsp_cmd, payload = self.transact(channel, CMD_QUERY_INFO)
                ack = self.parse_ack(payload)
                self.log(
                    channel,
                    "INFO",
                    f"QUERY_INFO 回复: rsp_cmd=0x{rsp_cmd:04X}, result={ack.result}, v0={ack.v0}, v1={ack.v1}",
                )
                self.set_status(channel, "设备信息查询完成")
        except Exception as exc:
            self.log(channel, "ERROR", f"QUERY_INFO 失败: {exc}")
            self.set_status(channel, f"查询失败: {exc}")

    def query_status(self, channel: str):
        threading.Thread(target=self._query_status_worker, args=(channel,), daemon=True).start()

    def _query_status_worker(self, channel: str):
        try:
            with self._protocol_session(channel):
                self.set_status(channel, "正在查询升级状态...")
                rsp_cmd, payload = self.transact(channel, CMD_QUERY_STATUS)
                ack = self.parse_ack(payload)
                self.log(
                    channel,
                    "INFO",
                    f"QUERY_STATUS 回复: rsp_cmd=0x{rsp_cmd:04X}, result={ack.result}, v0={ack.v0}, v1={ack.v1}",
                )
                self.set_status(channel, "升级状态查询完成")
        except Exception as exc:
            self.log(channel, "ERROR", f"QUERY_STATUS 失败: {exc}")
            self.set_status(channel, f"查询失败: {exc}")

    def reset_device(self, channel: str):
        threading.Thread(target=self._reset_device_worker, args=(channel,), daemon=True).start()

    def _reset_device_worker(self, channel: str):
        try:
            with self._protocol_session(channel):
                self.set_status(channel, "正在发送复位命令...")
                frame = build_frame(CMD_RESET_DEVICE)
                transport = self._require_transport(channel)
                transport.clear_protocol_backlog()
                transport.send_frame(frame)
                self.log(channel, "TXF", frame.hex(" ").upper())
                time.sleep(0.2)
                self.log(channel, "INFO", "复位命令已发送，不等待 ACK")
                self.set_status(channel, "复位命令已发送")
        except Exception as exc:
            self.log(channel, "ERROR", f"RESET 失败: {exc}")
            self.set_status(channel, f"复位失败: {exc}")

    # ================== BIN 发送 / IAP ==================
    def send_bin_raw(self, channel: str):
        path = self.channels[channel].vars["bin_path"].get().strip()
        if not path:
            self._show_warning("提示", "请先选择 BIN 文件")
            return
        if not self._ensure_transport(channel, show_message=True):
            return
        threading.Thread(target=self._send_bin_raw_worker, args=(channel,), daemon=True).start()

    def _send_bin_raw_worker(self, channel: str):
        try:
            with self._protocol_session(channel):
                path = Path(self.channels[channel].vars["bin_path"].get())
                image = path.read_bytes()
                total = len(image)
                if total == 0:
                    raise ValueError("BIN 文件为空")

                self.set_progress(channel, 0)
                self.set_status(channel, "正在原始发送 BIN...")
                self.log(channel, "INFO", f"开始原始发送 BIN, 大小={total} 字节")

                transport = self._require_transport(channel)
                sent = 0
                for offset in range(0, total, CHUNK_SIZE):
                    chunk = image[offset : offset + CHUNK_SIZE]
                    transport.write(chunk)
                    sent += len(chunk)
                    progress = sent * 100.0 / total
                    self.set_progress(channel, progress)
                    self.set_status(channel, f"正在原始发送 BIN... {progress:.1f}%")
                    time.sleep(0.005)

                self.log(channel, "INFO", "原始 BIN 发送完成")
                self.set_status(channel, "原始 BIN 发送完成")
                self._show_info("发送完成", f"{channel} 原始 BIN 已发送完成")
        except Exception as exc:
            self.log(channel, "ERROR", f"原始发送 BIN 失败: {exc}")
            self.set_status(channel, f"原始发送失败: {exc}")
            self._show_error("原始发送失败", str(exc))
        finally:
            self.set_progress(channel, 0)

    def start_upgrade(self, channel: str):
        path = self.channels[channel].vars["bin_path"].get().strip()
        if not path:
            self._show_warning("提示", "请先选择 BIN 文件")
            return
        if not self._ensure_transport(channel, show_message=True):
            return
        threading.Thread(target=self._do_full_upgrade, args=(channel,), daemon=True).start()

    def _do_full_upgrade(self, channel: str):
        try:
            with self._protocol_session(channel):
                panel = self.channels[channel]
                image = Path(panel.vars["bin_path"].get()).read_bytes()
                size = len(image)
                if size == 0:
                    raise ValueError("BIN 文件为空")

                crc32 = binascii.crc32(image) & 0xFFFFFFFF
                version = 0x00010002
                target_slot = 0 if panel.vars["slot"].get() == "A" else 1

                self.set_progress(channel, 0)
                self.set_status(channel, "正在升级...")
                self.log(
                    channel,
                    "INFO",
                    f"开始升级, 文件大小={size} 字节, CRC32=0x{crc32:08X}, 槽位={panel.vars['slot'].get()}",
                )

                if START_PAYLOAD_HAS_SLOT:
                    start_payload = struct.pack("<IIII", version, size, crc32, target_slot)
                else:
                    start_payload = struct.pack("<III", version, size, crc32)
                    self.log(channel, "WARN", "当前 START_UPGRADE 未携带槽位，如设备协议要求槽位请将 START_PAYLOAD_HAS_SLOT 改为 True")

                rsp_cmd, rsp_payload = self.transact(
                    channel,
                    CMD_START_UPGRADE,
                    start_payload,
                    rx_timeout=self.start_upgrade_timeout,
                )
                ack = self.parse_ack(rsp_payload)
                self.log(
                    channel,
                    "INFO",
                    f"START_ACK#1: rsp_cmd=0x{rsp_cmd:04X}, result={ack.result}, v0={ack.v0}, v1={ack.v1}",
                )

                if ack.result == 100:
                    self.log(channel, "INFO", "设备正在重启并切换升级状态，等待重新进入升级流程...")
                    self.set_status(channel, "等待设备重启...")
                    time.sleep(3.0)

                    if channel == "TCP":
                        self.log("TCP", "INFO", "设备已重启，开始恢复 TCP 连接...")
                        self._reconnect_tcp(
                            attempts=TCP_RECONNECT_ATTEMPTS,
                            delay_s=TCP_RECONNECT_DELAY_S,
                            reason="设备重启后尝试恢复 TCP 连接",
                        )

                    last_error: Exception | None = None
                    ack = None
                    for retry in range(1, 11):
                        try:
                            rsp_cmd, rsp_payload = self.transact(
                                channel,
                                CMD_START_UPGRADE,
                                start_payload,
                                rx_timeout=3.0,
                            )
                            ack = self.parse_ack(rsp_payload)
                            self.log(
                                channel,
                                "INFO",
                                f"START_ACK#2[{retry}]: rsp_cmd=0x{rsp_cmd:04X}, result={ack.result}, v0={ack.v0}, v1={ack.v1}",
                            )
                            if ack.result == 0:
                                break
                            if ack.result == 100:
                                time.sleep(1.0)
                                continue
                            raise RuntimeError(f"二次 START_UPGRADE 失败, result={ack.result}")
                        except Exception as exc:
                            last_error = exc
                            if channel == "TCP":
                                try:
                                    self._reconnect_tcp(
                                        attempts=TCP_RECONNECT_ATTEMPTS,
                                        delay_s=TCP_RECONNECT_DELAY_S,
                                        reason=f"二次 START_UPGRADE 前恢复 TCP 连接: {exc}",
                                    )
                                except Exception as reconnect_exc:
                                    last_error = reconnect_exc
                            time.sleep(1.0)
                    else:
                        raise RuntimeError(f"设备重启后未进入可升级状态, 最后错误: {last_error}")

                if ack is None or ack.result not in (0, None):
                    raise RuntimeError(f"START_UPGRADE 失败, result={None if ack is None else ack.result}")

                offset = 0
                total = len(image)
                while offset < total:
                    chunk = image[offset : offset + CHUNK_SIZE]
                    data_payload = struct.pack("<I", offset) + chunk
                    _, rsp_payload = self.transact(channel, CMD_SEND_DATA, data_payload, rx_timeout=5.0)
                    ack = self.parse_ack(rsp_payload)
                    if ack.result not in (0, None):
                        raise RuntimeError(f"SEND_DATA 失败, offset={offset}, result={ack.result}")
                    offset += len(chunk)
                    progress = offset * 100.0 / total
                    self.set_progress(channel, progress)
                    self.set_status(channel, f"正在升级... {progress:.1f}%")

                rsp_cmd, rsp_payload = self.transact(channel, CMD_END_UPGRADE, b"", rx_timeout=10.0)
                ack = self.parse_ack(rsp_payload)
                self.log(
                    channel,
                    "INFO",
                    f"END_ACK: rsp_cmd=0x{rsp_cmd:04X}, result={ack.result}, v0={ack.v0}, v1={ack.v1}",
                )
                if ack.result not in (0, None):
                    raise RuntimeError(f"END_UPGRADE 失败, result={ack.result}")

                self.set_status(channel, "升级成功")
                self.log(channel, "INFO", "升级完成")
                self._show_info("升级完成", f"{channel} BIN 升级已完成，请观察设备是否正常重启")
        except Exception as exc:
            self.log(channel, "ERROR", f"升级失败: {exc}")
            self.set_status(channel, f"升级失败: {exc}")
            self._show_error("升级失败", str(exc))
        finally:
            self.set_progress(channel, 0)

    # ================== 消息框辅助 ==================
    def _show_info(self, title: str, message: str):
        self.root.after(0, lambda: messagebox.showinfo(title, message))

    def _show_warning(self, title: str, message: str):
        self.root.after(0, lambda: messagebox.showwarning(title, message))

    def _show_error(self, title: str, message: str):
        self.root.after(0, lambda: messagebox.showerror(title, message))

    # ================== 退出 ==================
    def on_close(self):
        self.stop_event.set()
        for panel in self.channels.values():
            panel.vars["auto_send"].set(False)
        try:
            self.close_connection()
        except Exception:
            pass
        self.root.destroy()


if __name__ == "__main__":
    SerialIAPAssistant()
