#!/usr/bin/env python3
"""Unified 3-channel automation & verification CLI for the Windows 7 test VM.

All commands communicate strictly via local files under /tmp/vag-diag (Channel A),
/tmp/vag-relay (Channel B & C), and /tmp/vagfiles (file staging) so day-to-day
execution works inside a standard network-isolated sandbox.

Channels:
  A. Host App Diagnostics (/tmp/vag-diag)  -> screenshots, USB HID input, power
  B. Relay File IPC (/tmp/vag-relay)       -> heartbeat, exec, pkg install, upload, UIA
  C. Mirrored Logs (/tmp/vag-relay/logs)   -> com1.log & session.log deltas + collect
"""
from __future__ import annotations

import argparse
import base64
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import time
import uuid
import zlib


SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parents[3]
APP_CMD_SCRIPT = REPO_ROOT / "Source/scripts/app-guest-command.py"

DEFAULT_DIAG_DIR = Path("/tmp/vag-diag")
DEFAULT_RELAY_DIR = Path("/tmp/vag-relay")
DEFAULT_SHARE_DIR = Path("/tmp/vagfiles")


# QEMU QKeyCode mapping for ASCII typing and friendly shortcuts.
MODIFIER_ALIASES = {
    "ctrl": "ctrl",
    "lctrl": "ctrl",
    "rctrl": "ctrl_r",
    "alt": "alt",
    "lalt": "alt",
    "ralt": "alt_r",
    "shift": "shift",
    "lshift": "shift",
    "rshift": "shift_r",
    "win": "meta_l",
    "super": "meta_l",
    "cmd": "meta_l",
    "meta": "meta_l",
}

KEY_ALIASES = {
    "ret": "ret",
    "enter": "ret",
    "return": "ret",
    "esc": "esc",
    "escape": "esc",
    "tab": "tab",
    "space": "spc",
    "spc": "spc",
    "bs": "backspace",
    "backspace": "backspace",
    "del": "delete",
    "delete": "delete",
    "up": "up",
    "down": "down",
    "left": "left",
    "right": "right",
    "home": "home",
    "end": "end",
    "pgup": "pgup",
    "pgdn": "pgdn",
    "ins": "insert",
    "minus": "minus",
    "equal": "equal",
    "slash": "slash",
    "backslash": "backslash",
    "dot": "dot",
    "comma": "comma",
    "semicolon": "semicolon",
    "apostrophe": "apostrophe",
    "grave": "grave_accent",
}

ASCII_TO_QCODE = {
    " ": ("spc", False),
    "\n": ("ret", False),
    "\t": ("tab", False),
    "-": ("minus", False),
    "_": ("minus", True),
    "=": ("equal", False),
    "+": ("equal", True),
    "[": ("bracket_left", False),
    "{": ("bracket_left", True),
    "]": ("bracket_right", False),
    "}": ("bracket_right", True),
    "\\": ("backslash", False),
    "|": ("backslash", True),
    ";": ("semicolon", False),
    ":": ("semicolon", True),
    "'": ("apostrophe", False),
    '"': ("apostrophe", True),
    "`": ("grave_accent", False),
    "~": ("grave_accent", True),
    ",": ("comma", False),
    "<": ("comma", True),
    ".": ("dot", False),
    ">": ("dot", True),
    "/": ("slash", False),
    "?": ("slash", True),
    "!": ("1", True),
    "@": ("2", True),
    "#": ("3", True),
    "$": ("4", True),
    "%": ("5", True),
    "^": ("6", True),
    "&": ("7", True),
    "*": ("8", True),
    "(": ("9", True),
    ")": ("0", True),
}

# Minimal 5x7 pixel font for crisp ruler & coordinate labels on --grid PNGs.
FONT_5X7 = {
    "0": [0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E],
    "1": [0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E],
    "2": [0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F],
    "3": [0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E],
    "4": [0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02],
    "5": [0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E],
    "6": [0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E],
    "7": [0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08],
    "8": [0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E],
    "9": [0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C],
    ",": [0x00, 0x00, 0x00, 0x00, 0x0C, 0x04, 0x08],
    ":": [0x00, 0x0C, 0x0C, 0x00, 0x0C, 0x0C, 0x00],
    "-": [0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00],
    "(": [0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02],
    ")": [0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08],
    "x": [0x00, 0x00, 0x11, 0x0A, 0x04, 0x0A, 0x11],
    " ": [0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00],
}


def qkey_event(qcode: str, down: bool) -> dict:
    return {"type": "key", "data": {"down": down, "key": {"type": "qcode", "data": qcode}}}


def qabs_events(nx: int, ny: int) -> list[dict]:
    return [
        {"type": "abs", "data": {"axis": "x", "value": nx}},
        {"type": "abs", "data": {"axis": "y", "value": ny}},
    ]


def qbtn_event(button: str, down: bool) -> dict:
    return {"type": "btn", "data": {"button": button, "down": down}}


def send_diag_request(diag_dir: Path, command: dict, timeout: float = 30.0) -> dict:
    """Send a Channel A Request.json directly with fast 20ms polling (zero fork overhead)."""
    session_file = diag_dir / "Session.json"
    if not session_file.is_file():
        raise RuntimeError(
            f"Channel A unavailable: {session_file} not found. "
            "Launch Virtual Aero Glass.app with --open-vm <vm> --guest-diagnostics /tmp/vag-diag."
        )
    binding = json.loads(session_file.read_text(encoding="utf-8"))
    session = binding.get("Session")
    if not isinstance(session, str) or not session:
        raise RuntimeError("The app has not published a valid diagnostic session.")

    req_fp = diag_dir / "Request.json"
    run_fp = diag_dir / "Running.json"
    res_fp = diag_dir / "Result.json"

    wait_busy = time.monotonic() + min(5.0, timeout)
    while req_fp.exists() or run_fp.exists():
        if time.monotonic() >= wait_busy:
            raise RuntimeError("A diagnostic request is still pending in Request.json/Running.json.")
        time.sleep(0.02)

    rid = str(uuid.uuid4())
    payload = {**command, "Session": session, "RequestID": rid}
    res_fp.unlink(missing_ok=True)
    tmp_fp = diag_dir / f".Request-{os.getpid()}-{rid[:8]}.tmp"
    tmp_fp.write_text(json.dumps(payload), encoding="utf-8")
    os.replace(tmp_fp, req_fp)

    start = time.monotonic()
    deadline = start + timeout
    while time.monotonic() < deadline:
        if res_fp.is_file():
            try:
                response = json.loads(res_fp.read_text(encoding="utf-8"))
            except Exception:
                response = None
            if isinstance(response, dict) and response.get("RequestID") == rid:
                if response.get("Error"):
                    raise RuntimeError(str(response["Error"]))
                return response
        if session_file.is_file():
            cur_session = json.loads(session_file.read_text(encoding="utf-8")).get("Session")
            if cur_session != session:
                raise RuntimeError("The VM session changed before this diagnostic result was observed.")
        time.sleep(0.02 if (time.monotonic() - start) < 2.0 else 0.08)

    raise TimeoutError(f"Channel A action {command.get('Action')!r} timed out after {timeout}s.")


def run_app_diag(diag_dir: Path, *args: str) -> dict:
    """Backward-compatible wrapper routing Channel A flags directly through send_diag_request."""
    if not args:
        raise ValueError("run_app_diag requires at least one argument")
    flag = args[0]
    if flag == "--capture":
        return send_diag_request(diag_dir, {"Action": "capture"})
    if flag == "--display-state":
        return send_diag_request(diag_dir, {"Action": "display-state"})
    if flag == "--menu-state" and len(args) >= 2:
        return send_diag_request(diag_dir, {"Action": "menu-state", "Context": args[1]})
    if flag == "--input-json" and len(args) >= 2:
        return send_diag_request(diag_dir, {"Action": "input", "Events": json.loads(args[1])})
    if flag == "--input-sequence" and len(args) >= 2:
        return send_diag_request(diag_dir, {**json.loads(args[1]), "Action": "input-sequence"})
    if flag == "--shutdown":
        return send_diag_request(diag_dir, {"Action": "shutdown-vm"})
    if flag == "--force-stop":
        return send_diag_request(diag_dir, {"Action": "force-stop-vm"})
    if flag == "--insert-disc" and len(args) >= 2:
        return send_diag_request(diag_dir, {"Action": "insert-disc", "Path": args[1], "Slot": int(args[2]) if len(args) >= 3 else 0})
    if flag == "--eject-disc":
        return send_diag_request(diag_dir, {"Action": "insert-disc", "Path": "", "Slot": int(args[1]) if len(args) >= 2 else 0})
    if flag == "--inspect" and len(args) >= 2:
        return send_diag_request(diag_dir, {"Action": "inspect-hardware", "Component": args[1]})

    proc = subprocess.run([sys.executable, str(APP_CMD_SCRIPT), str(diag_dir), *args], capture_output=True, text=True)
    if proc.returncode != 0:
        raise RuntimeError((proc.stderr or proc.stdout or f"app-guest-command failed rc={proc.returncode}").strip())
    return json.loads(proc.stdout)


def focus_guest(diag_dir: Path) -> None:
    send_diag_request(diag_dir, {"Action": "menu-state", "Context": "guest"})


def _is_unsupported_action_error(exc: Exception) -> bool:
    msg = str(exc).lower()
    return "invalid command" in msg or "invalid diagnostic" in msg


def send_input_sequence(diag_dir: Path, steps: list[dict], focus: bool = False) -> bool:
    """Execute timed Steps via App input-sequence. Returns True if fallback to Action=input was needed."""
    try:
        send_diag_request(diag_dir, {"Action": "input-sequence", "Focus": focus, "Steps": steps})
        return False
    except RuntimeError as exc:
        if not _is_unsupported_action_error(exc):
            raise
        if focus:
            focus_guest(diag_dir)
        for st in steps:
            delay_s = float(st.get("DelayMs") or 0) / 1000.0
            if delay_s > 0:
                time.sleep(delay_s)
            send_diag_request(diag_dir, {"Action": "input", "Events": st["Events"]})
        return True


def png_dimensions(path: Path) -> tuple[int, int] | None:
    data = path.read_bytes()
    if len(data) >= 24 and data[:8] == b"\x89PNG\r\n\x1a\n":
        w, h = struct.unpack(">II", data[16:24])
        return w, h
    return None


def png_decode_rgba(path: Path) -> tuple[int, int, bytearray]:
    """Decode an 8-bit RGB/RGBA PNG into tightly packed RGBA rows."""
    data = path.read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"Not a PNG file: {path}")
    pos = 8
    idat = bytearray()
    w = h = bd = col = 0
    while pos < len(data):
        n = struct.unpack(">I", data[pos : pos + 4])[0]
        ctype = data[pos + 4 : pos + 8]
        chunk = data[pos + 8 : pos + 8 + n]
        if ctype == b"IHDR":
            w, h, bd, col, comp, filt, inter = struct.unpack(">IIBBBBB", chunk)
            if bd != 8 or col not in (2, 6) or comp != 0 or filt != 0 or inter != 0:
                raise ValueError(f"Unsupported PNG format (bd={bd}, col={col}, inter={inter})")
        elif ctype == b"IDAT":
            idat.extend(chunk)
        elif ctype == b"IEND":
            break
        pos += 12 + n
    raw = zlib.decompress(bytes(idat))
    bpp = 4 if col == 6 else 3
    stride = w * bpp
    src = bytearray(h * stride)

    def paeth(a: int, b: int, c: int) -> int:
        p = a + b - c
        pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
        return a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)

    i = 0
    for y in range(h):
        ft = raw[i]
        i += 1
        row = raw[i : i + stride]
        i += stride
        out = src[y * stride : (y + 1) * stride]
        prev = src[(y - 1) * stride : y * stride] if y > 0 else bytes(stride)
        if ft == 0:
            out[:] = row
        elif ft == 1:
            for x in range(stride):
                out[x] = (row[x] + (out[x - bpp] if x >= bpp else 0)) & 0xFF
        elif ft == 2:
            for x in range(stride):
                out[x] = (row[x] + prev[x]) & 0xFF
        elif ft == 3:
            for x in range(stride):
                a = out[x - bpp] if x >= bpp else 0
                out[x] = (row[x] + ((a + prev[x]) >> 1)) & 0xFF
        elif ft == 4:
            for x in range(stride):
                a = out[x - bpp] if x >= bpp else 0
                c = prev[x - bpp] if x >= bpp else 0
                out[x] = (row[x] + paeth(a, prev[x], c)) & 0xFF
        else:
            raise ValueError(f"Unsupported PNG filter {ft}")
        src[y * stride : (y + 1) * stride] = out

    if bpp == 4:
        return w, h, src
    rgba = bytearray(w * h * 4)
    rgba[0::4] = src[0::3]
    rgba[1::4] = src[1::3]
    rgba[2::4] = src[2::3]
    rgba[3::4] = b"\xff" * (w * h)
    return w, h, rgba


def png_encode_rgba(path: Path, w: int, h: int, rgba: bytes | bytearray) -> None:
    """Encode tightly packed RGBA rows as an 8-bit PNG."""
    stride = w * 4
    raw = bytearray((stride + 1) * h)
    for y in range(h):
        dst_off = y * (stride + 1)
        raw[dst_off] = 0
        raw[dst_off + 1 : dst_off + 1 + stride] = rgba[y * stride : (y + 1) * stride]

    def chunk(ctype: bytes, payload: bytes) -> bytes:
        crc = zlib.crc32(ctype)
        crc = zlib.crc32(payload, crc) & 0xFFFFFFFF
        return struct.pack(">I", len(payload)) + ctype + payload + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
    idat = zlib.compress(bytes(raw), level=6)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", idat) + chunk(b"IEND", b""))


def _blend_pixel(buf: bytearray, w: int, h: int, x: int, y: int, rgb: tuple[int, int, int], alpha: float) -> None:
    if x < 0 or y < 0 or x >= w or y >= h:
        return
    idx = (y * w + x) * 4
    inv = 1.0 - alpha
    buf[idx] = int(buf[idx] * inv + rgb[0] * alpha)
    buf[idx + 1] = int(buf[idx + 1] * inv + rgb[1] * alpha)
    buf[idx + 2] = int(buf[idx + 2] * inv + rgb[2] * alpha)
    buf[idx + 3] = 255


def _fill_rect(buf: bytearray, w: int, h: int, rx: int, ry: int, rw: int, rh: int, rgb: tuple[int, int, int], alpha: float) -> None:
    x0, x1 = max(0, rx), min(w, rx + rw)
    y0, y1 = max(0, ry), min(h, ry + rh)
    for py in range(y0, y1):
        for px in range(x0, x1):
            _blend_pixel(buf, w, h, px, py, rgb, alpha)


def _draw_text(buf: bytearray, w: int, h: int, x: int, y: int, text: str, rgb: tuple[int, int, int], scale: int = 1) -> None:
    tw = len(text) * 6 * scale
    th = 7 * scale
    _fill_rect(buf, w, h, x - 2, y - 2, tw + 4, th + 4, (12, 16, 22), 0.78)
    cx = x
    for ch in text:
        glyph = FONT_5X7.get(ch, FONT_5X7[" "])
        for row_idx, bits in enumerate(glyph):
            for col_idx in range(5):
                if bits & (1 << (4 - col_idx)):
                    for sy in range(scale):
                        for sx in range(scale):
                            _blend_pixel(buf, w, h, cx + col_idx * scale + sx, y + row_idx * scale + sy, rgb, 0.98)
        cx += 6 * scale


def annotate_png_grid(src_png: Path, dst_png: Path, step: int = 100) -> tuple[int, int]:
    """Render a pixel coordinate grid + edge rulers + intersection markers onto dst_png."""
    w, h, rgba = png_decode_rgba(src_png)
    half = max(25, step // 2)
    minor_rgb = (255, 220, 60)
    major_rgb = (0, 240, 255)
    label_rgb = (255, 255, 255)

    for gx in range(half, w, step):
        for gy in range(0, h, 4):
            _blend_pixel(rgba, w, h, gx, gy, minor_rgb, 0.25)
    for gy in range(half, h, step):
        for gx in range(0, w, 4):
            _blend_pixel(rgba, w, h, gx, gy, minor_rgb, 0.25)

    for gx in range(step, w, step):
        for gy in range(h):
            _blend_pixel(rgba, w, h, gx, gy, major_rgb, 0.55)
        if gx + 30 < w:
            _draw_text(rgba, w, h, gx + 3, 4, str(gx), label_rgb)

    for gy in range(step, h, step):
        for gx in range(w):
            _blend_pixel(rgba, w, h, gx, gy, major_rgb, 0.55)
        if gy + 12 < h:
            _draw_text(rgba, w, h, 4, gy + 3, str(gy), label_rgb)

    for gy in range(step * 2, h - 30, step * 2):
        for gx in range(step * 2, w - 70, step * 2):
            _draw_text(rgba, w, h, gx + 3, gy + 3, f"{gx},{gy}", (255, 240, 120))

    png_encode_rgba(dst_png, w, h, rgba)
    return w, h


def png_diff_percent(png_a: Path, png_b: Path) -> float:
    w1, h1, a = png_decode_rgba(png_a)
    w2, h2, b = png_decode_rgba(png_b)
    if (w1, h1) != (w2, h2):
        return 100.0
    total = w1 * h1
    changed = 0
    for off in range(0, len(a), 4):
        if abs(a[off] - b[off]) + abs(a[off + 1] - b[off + 1]) + abs(a[off + 2] - b[off + 2]) > 18:
            changed += 1
    return round(100.0 * changed / max(1, total), 2)


def read_relay_status(relay_dir: Path) -> dict | None:
    fp = relay_dir / "status.json"
    if not fp.is_file():
        return None
    try:
        data = json.loads(fp.read_text(encoding="utf-8"))
    except Exception:
        return None
    now = time.time()
    last_poll = float(data.get("last_poll_ts") or 0.0)
    age = (now - last_poll) if last_poll > 0 else None
    data["age_s"] = round(age, 2) if age is not None else None
    data["online"] = bool(age is not None and age < 6.0)
    return data


def submit_relay_job(
    relay_dir: Path,
    kind: str,
    payload: str,
    timeout: float,
    force: bool = False,
) -> dict:
    st = read_relay_status(relay_dir)
    if not st:
        raise RuntimeError(
            f"Channel B unavailable: {relay_dir / 'status.json'} not found. "
            "Start relay-server.py daemon first."
        )
    if not force and not st.get("online"):
        raise RuntimeError(
            f"Guest agent is OFFLINE (last poll age={st.get('age_s')}s, boot_id={st.get('boot_id')}). "
            "Refusing to blind-poll; run `win7-ctl.py screenshot` to inspect the VM screen."
        )

    jid = uuid.uuid4().hex[:12]
    inbox = relay_dir / "inbox"
    outbox = relay_dir / "outbox"
    inbox.mkdir(parents=True, exist_ok=True)
    outbox.mkdir(parents=True, exist_ok=True)

    job_doc = {"id": jid, "kind": kind, "payload": payload, "queued_ts": time.time()}
    tmp = inbox / f".{jid}.tmp"
    tmp.write_text(json.dumps(job_doc), encoding="utf-8")
    os.replace(tmp, inbox / f"{jid}.json")

    out_fp = outbox / f"{jid}.json"
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if out_fp.is_file():
            return json.loads(out_fp.read_text(encoding="utf-8"))
        time.sleep(0.15)
    raise TimeoutError(
        f"Job {jid} ({kind}) timed out after {timeout}s without reply. "
        "Do NOT blindly re-issue; check `win7-ctl.py status` and `win7-ctl.py screenshot`."
    )


def parse_key_combo_split(combo: str) -> tuple[list[dict], list[dict]]:
    parts = [p.strip().lower() for p in combo.split("+") if p.strip()]
    if not parts:
        raise ValueError(f"Empty key combo: {combo!r}")
    qcodes = []
    for p in parts:
        if p in MODIFIER_ALIASES:
            qcodes.append(MODIFIER_ALIASES[p])
        elif p in KEY_ALIASES:
            qcodes.append(KEY_ALIASES[p])
        elif len(p) == 1 and p.isalnum():
            qcodes.append(p)
        elif p.startswith("f") and p[1:].isdigit() and 1 <= int(p[1:]) <= 12:
            qcodes.append(p)
        else:
            qcodes.append(p)
    downs = [qkey_event(q, True) for q in qcodes]
    ups = [qkey_event(q, False) for q in reversed(qcodes)]
    return downs, ups


def text_to_key_steps(text: str) -> list[tuple[list[dict], list[dict]]]:
    steps: list[tuple[list[dict], list[dict]]] = []
    for ch in text:
        if "a" <= ch <= "z" or "0" <= ch <= "9":
            qcode, shifted = ch, False
        elif "A" <= ch <= "Z":
            qcode, shifted = ch.lower(), True
        elif ch in ASCII_TO_QCODE:
            qcode, shifted = ASCII_TO_QCODE[ch]
        else:
            raise ValueError(f"Unsupported character for QMP typing: {ch!r}")
        if shifted:
            steps.append(([qkey_event("shift", True), qkey_event(qcode, True)],
                          [qkey_event(qcode, False), qkey_event("shift", False)]))
        else:
            steps.append(([qkey_event(qcode, True)], [qkey_event(qcode, False)]))
    return steps


def read_log_delta(relay_dir: Path, which: str, since_mark: bool, tail: int | None) -> str:
    log_fp = relay_dir / "logs" / f"{which}.log"
    if not log_fp.is_file():
        return f"<missing {log_fp}>"
    data = log_fp.read_bytes()
    if since_mark:
        marks_fp = relay_dir / "logs" / ".marks.json"
        if marks_fp.is_file():
            marks = json.loads(marks_fp.read_text(encoding="utf-8"))
            off = int(marks.get(which, 0))
            if 0 <= off <= len(data):
                data = data[off:]
    text = data.decode("utf-8", errors="replace")
    if tail is not None:
        lines = text.splitlines()
        text = "\n".join(lines[-tail:])
    return text


def detect_guest_res(diag_dir: Path, res_arg: str | None) -> tuple[int, int]:
    if res_arg:
        w_s, h_s = res_arg.lower().split("x", 1)
        return int(w_s), int(h_s)
    ds = send_diag_request(diag_dir, {"Action": "display-state"})
    frame = ds.get("Frame") or {}
    return int(frame.get("PixelWidth") or 1280), int(frame.get("PixelHeight") or 800)


def click_coords(
    diag_dir: Path,
    x: int,
    y: int,
    res_arg: str | None = None,
    button: str = "left",
    double: bool = False,
    focus: bool = False,
    verify: bool = False,
) -> dict:
    if focus:
        focus_guest(diag_dir)
    w, h = detect_guest_res(diag_dir, res_arg)
    nx = max(0, min(32767, round(x * 32767.0 / max(1, w - 1))))
    ny = max(0, min(32767, round(y * 32767.0 / max(1, h - 1))))

    before_png: Path | None = None
    if verify:
        res_cap = send_diag_request(diag_dir, {"Action": "capture"})
        if res_cap.get("Captured"):
            before_png = diag_dir / ".click_before.png"
            shutil.copyfile(diag_dir / "Frame.png", before_png)

    steps = [
        {"DelayMs": 0, "Events": qabs_events(nx, ny)},
        {"DelayMs": 25, "Events": [qbtn_event(button, True)]},
        {"DelayMs": 40, "Events": [qbtn_event(button, False)]},
    ]
    if double:
        steps.extend([
            {"DelayMs": 70, "Events": [qbtn_event(button, True)]},
            {"DelayMs": 40, "Events": [qbtn_event(button, False)]},
        ])
    fallback = send_input_sequence(diag_dir, steps, focus=False)

    out: dict = {
        "clicked": [x, y],
        "res": [w, h],
        "norm": [nx, ny],
        "button": button,
        "clicks": 2 if double else 1,
        "fallback": fallback,
    }
    if verify and before_png is not None:
        time.sleep(0.35)
        after_cap = send_diag_request(diag_dir, {"Action": "capture"})
        if after_cap.get("Captured"):
            pct = png_diff_percent(before_png, diag_dir / "Frame.png")
            out["frame_changed"] = pct > 0.05
            out["diff_pct"] = pct
        before_png.unlink(missing_ok=True)
    return out


# Embedded Win7-compatible PowerShell 2.0 / .NET 3.5+ UI Automation + Win32 probe.
# Emits clean JSON lines manually so PowerShell 2.0 (lacking ConvertTo-Json) works reliably.
PS_UI_TREE_SCRIPT = r"""
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
Add-Type -Language CSharp @"
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
using System.Windows;
using System.Windows.Automation;

public static class VAGUiInspector {
    [StructLayout(LayoutKind.Sequential)]
    public struct RECT { public int Left, Top, Right, Bottom; }

    public delegate bool EnumWindowsProc(IntPtr hWnd, IntPtr lParam);

    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumWindowsProc lpEnumFunc, IntPtr lParam);
    [DllImport("user32.dll")] public static extern bool EnumChildWindows(IntPtr hWndParent, EnumWindowsProc lpEnumFunc, IntPtr lParam);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr hWnd);
    [DllImport("user32.dll")] public static extern bool IsWindowEnabled(IntPtr hWnd);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr hWnd, out RECT lpRect);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetWindowText(IntPtr hWnd, StringBuilder lpString, int nMaxCount);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetClassName(IntPtr hWnd, StringBuilder lpClassName, int nMaxCount);

    static string Esc(string s) {
        if (s == null) return "";
        StringBuilder sb = new StringBuilder(s.Length + 8);
        foreach (char c in s) {
            if (c == '\\') sb.Append("\\\\");
            else if (c == '"') sb.Append("\\\"");
            else if (c == '\r') sb.Append("\\r");
            else if (c == '\n') sb.Append("\\n");
            else if (c == '\t') sb.Append("\\t");
            else if (c < 0x20) sb.AppendFormat("\\u{0:x4}", (int)c);
            else sb.Append(c);
        }
        return sb.ToString();
    }

    static bool Matches(string val, string pat) {
        if (string.IsNullOrEmpty(pat)) return true;
        if (string.IsNullOrEmpty(val)) return false;
        return val.IndexOf(pat, StringComparison.OrdinalIgnoreCase) >= 0;
    }

    static bool IsClickableType(ControlType ct) {
        return ct == ControlType.Button || ct == ControlType.TabItem || ct == ControlType.RadioButton ||
               ct == ControlType.CheckBox || ct == ControlType.MenuItem || ct == ControlType.Hyperlink ||
               ct == ControlType.ListItem || ct == ControlType.ComboBox || ct == ControlType.Edit ||
               ct == ControlType.TreeItem || ct == ControlType.SplitButton;
    }

    static void WalkUia(AutomationElement el, string winTitle, int depth, int maxDepth,
                        string namePat, string typePat, bool clickableOnly, List<string> rows, int limit) {
        if (rows.Count >= limit || el == null || depth > maxDepth) return;
        try {
            AutomationElement.AutomationElementInformation cur = el.Current;
            Rect r = cur.BoundingRectangle;
            bool okRect = !r.IsEmpty && !double.IsInfinity(r.Width) && !double.IsInfinity(r.Height) && r.Width >= 2 && r.Height >= 2;
            string ctName = cur.ControlType != null ? cur.ControlType.ProgrammaticName.Replace("ControlType.", "") : "";
            string name = cur.Name != null ? cur.Name : "";
            string aid = cur.AutomationId != null ? cur.AutomationId : "";
            if (okRect && !cur.IsOffscreen && Matches(name, namePat) && Matches(ctName, typePat) && (!clickableOnly || IsClickableType(cur.ControlType))) {
                int x = (int)Math.Round(r.Left), y = (int)Math.Round(r.Top);
                int w = (int)Math.Round(r.Width), h = (int)Math.Round(r.Height);
                int cx = x + w / 2, cy = y + h / 2;
                int handle = 0;
                try { handle = cur.NativeWindowHandle; } catch {}
                rows.Add(string.Format(
                    "{{\"source\":\"uia\",\"window\":\"{0}\",\"name\":\"{1}\",\"type\":\"{2}\",\"aid\":\"{3}\",\"enabled\":{4},\"hwnd\":{5},\"rect\":[{6},{7},{8},{9}],\"center\":[{10},{11}],\"depth\":{12}}}",
                    Esc(winTitle), Esc(name), Esc(ctName), Esc(aid), cur.IsEnabled ? "true" : "false", handle, x, y, w, h, cx, cy, depth));
            }
            if (depth >= maxDepth) return;
            AutomationElement child = TreeWalker.ControlViewWalker.GetFirstChild(el);
            int guard = 0;
            while (child != null && rows.Count < limit && guard++ < 200) {
                WalkUia(child, winTitle, depth + 1, maxDepth, namePat, typePat, clickableOnly, rows, limit);
                child = TreeWalker.ControlViewWalker.GetNextSibling(child);
            }
        } catch {}
    }

    public static string Dump(string winPat, string namePat, string typePat, bool clickableOnly, int maxDepth, int limit) {
        List<string> rows = new List<string>();
        AutomationElement root = AutomationElement.RootElement;
        AutomationElement win = TreeWalker.ControlViewWalker.GetFirstChild(root);
        int wguard = 0;
        while (win != null && rows.Count < limit && wguard++ < 120) {
            try {
                string wname = win.Current.Name != null ? win.Current.Name : "";
                if (Matches(wname, winPat)) {
                    WalkUia(win, wname, 0, maxDepth, namePat, typePat, clickableOnly, rows, limit);
                }
            } catch {}
            win = TreeWalker.ControlViewWalker.GetNextSibling(win);
        }
        if (rows.Count == 0 && !clickableOnly) {
            EnumWindows(delegate(IntPtr hWnd, IntPtr lp) {
                if (!IsWindowVisible(hWnd)) return true;
                StringBuilder sb = new StringBuilder(512);
                GetWindowText(hWnd, sb, 512);
                string title = sb.ToString();
                if (!Matches(title, winPat)) return true;
                RECT rc;
                if (GetWindowRect(hWnd, out rc) && rc.Right > rc.Left && rc.Bottom > rc.Top) {
                    int x = rc.Left, y = rc.Top, w = rc.Right - rc.Left, h = rc.Bottom - rc.Top;
                    if (Matches(title, namePat) && Matches("Window", typePat)) {
                        rows.Add(string.Format(
                            "{{\"source\":\"win32\",\"window\":\"{0}\",\"name\":\"{0}\",\"type\":\"Window\",\"aid\":\"\",\"enabled\":{1},\"hwnd\":{2},\"rect\":[{3},{4},{5},{6}],\"center\":[{7},{8}],\"depth\":0}}",
                            Esc(title), IsWindowEnabled(hWnd) ? "true" : "false", hWnd.ToInt64(), x, y, w, h, x + w / 2, y + h / 2));
                    }
                    EnumChildWindows(hWnd, delegate(IntPtr ch, IntPtr lp2) {
                        if (rows.Count >= limit || !IsWindowVisible(ch)) return true;
                        StringBuilder csb = new StringBuilder(512);
                        GetWindowText(ch, csb, 512);
                        string cname = csb.ToString();
                        StringBuilder clsb = new StringBuilder(128);
                        GetClassName(ch, clsb, 128);
                        RECT crc;
                        if (GetWindowRect(ch, out crc) && crc.Right > crc.Left && crc.Bottom > crc.Top) {
                            int cx0 = crc.Left, cy0 = crc.Top, cw = crc.Right - crc.Left, chh = crc.Bottom - crc.Top;
                            if (Matches(cname, namePat) && Matches(clsb.ToString(), typePat)) {
                                rows.Add(string.Format(
                                    "{{\"source\":\"win32\",\"window\":\"{0}\",\"name\":\"{1}\",\"type\":\"{2}\",\"aid\":\"\",\"enabled\":{3},\"hwnd\":{4},\"rect\":[{5},{6},{7},{8}],\"center\":[{9},{10}],\"depth\":1}}",
                                    Esc(title), Esc(cname), Esc(clsb.ToString()), IsWindowEnabled(ch) ? "true" : "false", ch.ToInt64(), cx0, cy0, cw, chh, cx0 + cw / 2, cy0 + chh / 2));
                            }
                        }
                        return true;
                    }, IntPtr.Zero);
                }
                return rows.Count < limit;
            }, IntPtr.Zero);
        }
        return "[" + string.Join(",", rows.ToArray()) + "]";
    }

    public static bool InvokeAt(int hwnd, string namePat, int rx, int ry, int rw, int rh) {
        AutomationElement target = null;
        if (hwnd != 0) {
            try { target = AutomationElement.FromHandle(new IntPtr(hwnd)); } catch {}
        }
        if (target == null) {
            try {
                System.Windows.Point pt = new System.Windows.Point(rx + rw / 2.0, ry + rh / 2.0);
                target = AutomationElement.FromPoint(pt);
            } catch {}
        }
        if (target == null) return false;
        object p;
        if (target.TryGetCurrentPattern(InvokePattern.Pattern, out p)) {
            ((InvokePattern)p).Invoke();
            return true;
        }
        if (target.TryGetCurrentPattern(SelectionItemPattern.Pattern, out p)) {
            ((SelectionItemPattern)p).Select();
            return true;
        }
        if (target.TryGetCurrentPattern(TogglePattern.Pattern, out p)) {
            ((TogglePattern)p).Toggle();
            return true;
        }
        return false;
    }
}
"@ -ReferencedAssemblies UIAutomationClient,UIAutomationTypes,WindowsBase
"""


def query_ui_tree(
    relay_dir: Path,
    window: str = "",
    name: str = "",
    ctrl_type: str = "",
    clickable: bool = False,
    depth: int = 6,
    limit: int = 250,
    timeout: float = 30.0,
) -> list[dict]:
    def ps_q(s: str) -> str:
        return "'" + s.replace("'", "''") + "'"

    ps_call = (
        PS_UI_TREE_SCRIPT
        + f"\n$out = [VAGUiInspector]::Dump({ps_q(window)}, {ps_q(name)}, {ps_q(ctrl_type)}, "
        + ("$true" if clickable else "$false")
        + f", {int(depth)}, {int(limit)})\n"
        + "$b64 = [Convert]::ToBase64String([System.Text.Encoding]::UTF8.GetBytes($out), [System.Base64FormattingOptions]::InsertLineBreaks)\n"
        + "Write-Output 'VAG_UI_B64_BEGIN'\n"
        + "Write-Output $b64\n"
        + "Write-Output 'VAG_UI_B64_END'\n"
    )
    res = submit_relay_job(relay_dir, "ps", ps_call, timeout=timeout)
    raw = (res.get("output") or "").strip()
    if int(res.get("exit_code") or 0) != 0:
        raise RuntimeError(f"ui-tree guest PowerShell failed rc={res.get('exit_code')}: {raw[:600]}")
    m = re.search(r"VAG_UI_B64_BEGIN\s*(.*?)\s*VAG_UI_B64_END", raw, re.DOTALL)
    if not m:
        raise RuntimeError(f"Unexpected ui-tree output: {raw[:600]!r}")
    b64_clean = re.sub(r"\s+", "", m.group(1))
    return json.loads(base64.b64decode(b64_clean).decode("utf-8"))


def cmd_status(args) -> int:
    session_fp = args.diag_dir / "Session.json"
    ch_a = {"available": session_fp.is_file()}
    if session_fp.is_file():
        try:
            ch_a["session"] = json.loads(session_fp.read_text(encoding="utf-8")).get("Session")
        except Exception:
            ch_a["session"] = None

    ch_b = read_relay_status(args.relay_dir) or {"available": False, "online": False}
    logs = {}
    for name in ("com1.log", "session.log"):
        fp = args.relay_dir / "logs" / name
        logs[name] = fp.stat().st_size if fp.is_file() else None

    out = {"channel_a": ch_a, "channel_b": ch_b, "channel_c_logs": logs}
    print(json.dumps(out, indent=2))
    return 0


def cmd_screenshot(args) -> int:
    if args.input_png:
        src = Path(args.input_png)
        dst = Path(args.out) if args.out else src.with_suffix(".grid.png")
        w, h = annotate_png_grid(src, dst, step=args.grid_step)
        print(json.dumps({"path": str(dst.resolve()), "width": w, "height": h, "grid_step": args.grid_step}, indent=2))
        return 0

    if args.focus and not args.no_focus:
        focus_guest(args.diag_dir)
    res = send_diag_request(args.diag_dir, {"Action": "capture"})
    if not res.get("Captured"):
        print(json.dumps(res, indent=2), file=sys.stderr)
        return 1
    src = args.diag_dir / "Frame.png"
    dst = Path(args.out) if args.out else src
    if dst.resolve() != src.resolve():
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, dst)
    dims = png_dimensions(dst)
    out = {
        "path": str(dst.resolve()),
        "bytes": dst.stat().st_size,
        "width": dims[0] if dims else None,
        "height": dims[1] if dims else None,
    }
    if args.grid or args.grid_only:
        grid_dst = dst if args.grid_only else dst.with_name(f"{dst.stem}.grid{dst.suffix}")
        annotate_png_grid(dst, grid_dst, step=args.grid_step)
        out["grid_path"] = str(grid_dst.resolve())
        out["grid_step"] = args.grid_step
    print(json.dumps(out, indent=2))
    return 0


def cmd_display_state(args) -> int:
    print(json.dumps(send_diag_request(args.diag_dir, {"Action": "display-state"}), indent=2))
    return 0


def cmd_click(args) -> int:
    out = click_coords(
        args.diag_dir,
        args.x,
        args.y,
        res_arg=args.res,
        button=args.button,
        double=args.double,
        focus=bool(args.focus and not args.no_focus),
        verify=args.verify,
    )
    print(json.dumps(out, indent=2))
    return 0


def cmd_key(args) -> int:
    if args.focus and not args.no_focus:
        focus_guest(args.diag_dir)
    steps = []
    for combo in args.combos:
        downs, ups = parse_key_combo_split(combo)
        steps.append({"DelayMs": 0, "Events": downs})
        steps.append({"DelayMs": 40, "Events": ups})
    fallback = send_input_sequence(args.diag_dir, steps, focus=False)
    print(json.dumps({"sent_keys": args.combos, "fallback": fallback}, indent=2))
    return 0


def _paste_text_via_relay(diag_dir: Path, relay_dir: Path, text: str, enter: bool, focus: bool) -> dict:
    b64 = base64.b64encode(text.encode("utf-8")).decode("ascii")
    ps = (
        "Add-Type -AssemblyName System.Windows.Forms\n"
        f"$txt = [System.Text.Encoding]::UTF8.GetString([System.Convert]::FromBase64String('{b64}'))\n"
        "$t = New-Object System.Threading.Thread([System.Threading.ThreadStart]{ "
        "[System.Windows.Forms.Clipboard]::SetText($txt) })\n"
        "$t.SetApartmentState('STA')\n"
        "$t.Start()\n"
        "$t.Join()\n"
    )
    res = submit_relay_job(relay_dir, "ps", ps, timeout=20.0)
    if int(res.get("exit_code") or 0) != 0:
        raise RuntimeError(f"Failed setting guest clipboard: {res.get('output', '')}")
    if focus:
        focus_guest(diag_dir)
    steps = [
        {"DelayMs": 0, "Events": [qkey_event("ctrl", True), qkey_event("v", True)]},
        {"DelayMs": 40, "Events": [qkey_event("v", False), qkey_event("ctrl", False)]},
    ]
    if enter:
        steps.extend([
            {"DelayMs": 50, "Events": [qkey_event("ret", True)]},
            {"DelayMs": 40, "Events": [qkey_event("ret", False)]},
        ])
    fallback = send_input_sequence(diag_dir, steps, focus=False)
    return {"method": "paste", "chars": len(text), "enter": enter, "fallback": fallback}


def cmd_type(args) -> int:
    focus = bool(args.focus and not args.no_focus)
    if args.method == "paste":
        print(json.dumps(_paste_text_via_relay(args.diag_dir, args.relay_dir, args.text, args.enter, focus), indent=2))
        return 0

    key_steps = text_to_key_steps(args.text)
    if args.enter:
        key_steps.append(parse_key_combo_split("ret"))

    seq_steps: list[dict] = []
    for downs, ups in key_steps:
        seq_steps.append({"DelayMs": 20 if seq_steps else 0, "Events": downs})
        seq_steps.append({"DelayMs": args.delay_ms, "Events": ups})

    if focus:
        focus_guest(args.diag_dir)

    if len(seq_steps) <= 256:
        try:
            send_diag_request(args.diag_dir, {"Action": "input-sequence", "Focus": False, "Steps": seq_steps})
            print(json.dumps({"method": "hid-sequence", "typed_chars": len(args.text), "steps": len(key_steps), "enter": args.enter}, indent=2))
            return 0
        except RuntimeError as exc:
            if not _is_unsupported_action_error(exc):
                raise
            # Older App build (1s statusTimer) causes severe typematic key-repeat on multi-char HID typing!
            if args.method == "auto":
                st = read_relay_status(args.relay_dir)
                if st and st.get("online"):
                    print(json.dumps(_paste_text_via_relay(args.diag_dir, args.relay_dir, args.text, args.enter, focus=False), indent=2))
                    return 0
            if not args.allow_slow_hid:
                raise RuntimeError(
                    "Running App does not support atomic Action='input-sequence' (its 1s poll timer triggers Windows key-repeat on HID typing). "
                    "Use --method paste (when agent online), rebuild the App (Iteration 13), or pass --allow-slow-hid to force."
                )

    for downs, ups in key_steps:
        send_diag_request(args.diag_dir, {"Action": "input", "Events": downs})
        send_diag_request(args.diag_dir, {"Action": "input", "Events": ups})
    print(json.dumps({"method": "hid-slow-fallback", "typed_chars": len(args.text), "steps": len(key_steps), "enter": args.enter}, indent=2))
    return 0


def cmd_ui_tree(args) -> int:
    items = query_ui_tree(
        args.relay_dir,
        window=args.window or "",
        name=args.name or "",
        ctrl_type=args.type or "",
        clickable=args.clickable,
        depth=args.depth,
        limit=args.limit,
        timeout=args.timeout,
    )
    print(json.dumps({"count": len(items), "elements": items}, indent=2, ensure_ascii=False))
    return 0


def cmd_ui_click(args) -> int:
    items = query_ui_tree(
        args.relay_dir,
        window=args.window or "",
        name=args.name or "",
        ctrl_type=args.type or "",
        clickable=False,
        depth=args.depth,
        limit=250,
        timeout=args.timeout,
    )
    w_res, h_res = detect_guest_res(args.diag_dir, None)
    valid = []
    for item in items:
        rect = item.get("rect") or [0, 0, 0, 0]
        cx, cy = item.get("center") or [0, 0]
        if rect[2] >= 2 and rect[3] >= 2 and 0 <= cx < w_res and 0 <= cy < h_res:
            valid.append(item)
    if not valid:
        raise RuntimeError(f"No on-screen UI control matched (window={args.window!r}, name={args.name!r}, type={args.type!r}).")
    if args.index >= len(valid):
        raise IndexError(f"Matched {len(valid)} controls, index {args.index} out of range.")
    chosen = valid[args.index]
    if args.invoke:
        def ps_q(s: str) -> str:
            return "'" + s.replace("'", "''") + "'"
        rx, ry, rw, rh = chosen["rect"]
        ps_call = (
            PS_UI_TREE_SCRIPT
            + f"\n$ok = [VAGUiInspector]::InvokeAt({int(chosen.get('hwnd') or 0)}, {ps_q(chosen.get('name', ''))}, {rx}, {ry}, {rw}, {rh})\n"
            + "if ($ok) { Write-Output 'INVOKED' } else { exit 2 }\n"
        )
        res = submit_relay_job(args.relay_dir, "ps", ps_call, timeout=args.timeout)
        if int(res.get("exit_code") or 0) == 0:
            print(json.dumps({"invoked": chosen, "method": "uia-invoke"}, indent=2, ensure_ascii=False))
            return 0
    cx, cy = chosen["center"]
    click_res = click_coords(
        args.diag_dir,
        cx,
        cy,
        button=args.button,
        double=args.double,
        focus=bool(args.focus and not args.no_focus),
        verify=args.verify,
    )
    print(json.dumps({"matched": chosen, "match_count": len(valid), **click_res}, indent=2, ensure_ascii=False))
    return 0


def cmd_exec(args) -> int:
    kind = "ps" if args.ps else "cmd"
    res = submit_relay_job(args.relay_dir, kind, args.command, args.timeout, force=args.force)
    if args.json:
        print(json.dumps(res, indent=2))
    else:
        out = res.get("output", "")
        if out:
            sys.stdout.write(out)
            if not out.endswith("\n"):
                sys.stdout.write("\n")
        print(
            f"[win7-ctl] job={res['id']} rc={res.get('exit_code')} ms={res.get('duration_ms')}",
            file=sys.stderr,
        )
    return int(res.get("exit_code") or 0)


def cmd_push_file(args) -> int:
    src = Path(args.local_path)
    if not src.is_file():
        raise FileNotFoundError(src)
    name = args.name or src.name
    dst = args.share_dir / name
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(src, dst)
    print(json.dumps({"staged": str(dst), "url_path": f"/f/{name}", "bytes": dst.stat().st_size}, indent=2))
    return 0


def cmd_stage_pkg(args) -> int:
    src_dir = Path(args.pkg_dir)
    if not src_dir.is_dir():
        raise FileNotFoundError(src_dir)
    pkg_name = args.name or src_dir.name
    dst_dir = args.share_dir / "pkg" / pkg_name
    if dst_dir.exists():
        shutil.rmtree(dst_dir)
    dst_dir.mkdir(parents=True, exist_ok=True)
    files = []
    for item in sorted(src_dir.iterdir()):
        if item.is_file() and not item.name.startswith("."):
            shutil.copyfile(item, dst_dir / item.name)
            files.append(item.name)
    (dst_dir / "manifest.txt").write_text("\n".join(files) + "\n", encoding="utf-8")
    print(json.dumps({"pkg": pkg_name, "dir": str(dst_dir), "files": files}, indent=2))
    return 0


def cmd_install_pkg(args) -> int:
    res = submit_relay_job(args.relay_dir, "install_pkg", args.pkg_name, args.timeout, force=args.force)
    sys.stdout.write(res.get("output", ""))
    if not res.get("output", "").endswith("\n"):
        sys.stdout.write("\n")
    return int(res.get("exit_code") or 0)


def cmd_pull_file(args) -> int:
    dst_path = None
    if args.name and (os.sep in args.name or "/" in args.name):
        dst_path = Path(args.name)
        rname = dst_path.name
    else:
        rname = args.name or os.path.basename(args.guest_path.replace("\\", "/"))
    payload = f"{args.guest_path}|{rname}"
    res = submit_relay_job(args.relay_dir, "upload", payload, args.timeout, force=args.force)
    local_fp = args.share_dir / "up" / rname
    out_fp = local_fp
    if dst_path is not None and local_fp.is_file():
        dst_path.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(local_fp, dst_path)
        out_fp = dst_path
    print(
        json.dumps(
            {
                "exit_code": res.get("exit_code"),
                "output": res.get("output", "").strip(),
                "local_path": str(out_fp),
                "exists": out_fp.is_file(),
                "bytes": out_fp.stat().st_size if out_fp.is_file() else 0,
            },
            indent=2,
        )
    )
    return int(res.get("exit_code") or 0)


def cmd_wait_agent(args) -> int:
    deadline = time.monotonic() + args.timeout
    while time.monotonic() < deadline:
        st = read_relay_status(args.relay_dir)
        if st and st.get("online"):
            if not args.after_boot_id or st.get("boot_id") != args.after_boot_id:
                print(json.dumps(st, indent=2))
                return 0
        time.sleep(1.0)
    print(json.dumps({"error": "timeout waiting for guest agent", "status": read_relay_status(args.relay_dir)}, indent=2), file=sys.stderr)
    return 1


def cmd_mark_logs(args) -> int:
    logs_dir = args.relay_dir / "logs"
    logs_dir.mkdir(parents=True, exist_ok=True)
    marks = {}
    for which in ("com1", "session"):
        fp = logs_dir / f"{which}.log"
        marks[which] = fp.stat().st_size if fp.is_file() else 0
    (logs_dir / ".marks.json").write_text(json.dumps(marks, indent=2), encoding="utf-8")
    print(json.dumps({"marked": marks}, indent=2))
    return 0


def cmd_logs(args) -> int:
    print(read_log_delta(args.relay_dir, args.which, args.since_mark, args.tail))
    return 0


def cmd_collect(args) -> int:
    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    summary: dict = {"dir": str(out_dir.resolve()), "timestamp": time.strftime("%Y-%m-%dT%H:%M:%S%z")}

    try:
        cap = send_diag_request(args.diag_dir, {"Action": "capture"})
        if cap.get("Captured"):
            shutil.copyfile(args.diag_dir / "Frame.png", out_dir / "Frame.png")
            dims = png_dimensions(out_dir / "Frame.png")
            summary["screenshot"] = {"path": str((out_dir / "Frame.png").resolve()), "dims": dims}
        ds = send_diag_request(args.diag_dir, {"Action": "display-state"})
        (out_dir / "display-state.json").write_text(json.dumps(ds, indent=2), encoding="utf-8")
        summary["display_state"] = True
    except Exception as exc:
        summary["channel_a_error"] = str(exc)

    for which in ("com1", "session"):
        txt = read_log_delta(args.relay_dir, which, since_mark=args.since_mark, tail=None)
        (out_dir / f"{which}.log").write_text(txt, encoding="utf-8")
        summary[f"{which}_bytes"] = len(txt.encode("utf-8"))

    st = read_relay_status(args.relay_dir)
    summary["relay_status"] = st
    if st and st.get("online"):
        guest_probes = [
            ("sysinfo.txt", "sysinfo", ""),
            (
                "dwm-events.txt",
                "ps",
                "Get-EventLog -LogName Application -Newest 30 | Where-Object { $_.Source -match 'Desktop Window Manager|Application Error|WinSAT' } | Format-List TimeGenerated,Source,EventID,Message | Out-String",
            ),
            (
                "winsat-reg.txt",
                "ps",
                "Get-ItemProperty 'HKLM:\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\WinSAT' -ErrorAction SilentlyContinue | Format-List | Out-String; Get-WmiObject Win32_WinSAT -ErrorAction SilentlyContinue | Format-List | Out-String",
            ),
        ]
        for fname, kind, payload in guest_probes:
            try:
                res = submit_relay_job(args.relay_dir, kind, payload, timeout=30)
                (out_dir / fname).write_text(res.get("output", ""), encoding="utf-8")
                summary[fname] = {"rc": res.get("exit_code"), "bytes": res.get("bytes")}
            except Exception as exc:
                summary[fname] = {"error": str(exc)}

        if args.with_d3dprobe:
            try:
                res = submit_relay_job(args.relay_dir, "cmd", r"if exist C:\vag\d3dprobe.exe C:\vag\d3dprobe.exe all", timeout=60)
                (out_dir / "d3dprobe.txt").write_text(res.get("output", ""), encoding="utf-8")
                summary["d3dprobe.txt"] = {"rc": res.get("exit_code"), "bytes": res.get("bytes")}
            except Exception as exc:
                summary["d3dprobe.txt"] = {"error": str(exc)}

    (out_dir / "summary.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
    print(json.dumps(summary, indent=2))
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--diag-dir", type=Path, default=DEFAULT_DIAG_DIR)
    parser.add_argument("--relay-dir", type=Path, default=DEFAULT_RELAY_DIR)
    parser.add_argument("--share-dir", type=Path, default=DEFAULT_SHARE_DIR)

    sub = parser.add_subparsers(dest="cmd", required=True)

    sub.add_parser("status").set_defaults(func=cmd_status)

    p = sub.add_parser("screenshot")
    p.add_argument("--out", help="Optional output PNG path")
    p.add_argument("--grid", action="store_true", help="Write companion <stem>.grid.png coordinate overlay")
    p.add_argument("--grid-only", action="store_true", help="Write grid directly into output path")
    p.add_argument("--grid-step", type=int, default=100)
    p.add_argument("--input-png", help="Render grid onto an existing PNG file instead of capturing")
    p.add_argument("--focus", action="store_true", help="Explicitly activate and focus the VM window before acting")
    p.add_argument("--no-focus", action="store_true", help="Deprecated no-op; commands never focus by default")
    p.set_defaults(func=cmd_screenshot)

    sub.add_parser("display-state").set_defaults(func=cmd_display_state)

    p = sub.add_parser("click")
    p.add_argument("x", type=int)
    p.add_argument("y", type=int)
    p.add_argument("--res", help="Guest resolution WxH (auto-detected via display-state if omitted)")
    p.add_argument("--button", choices=("left", "right", "middle"), default="left")
    p.add_argument("--double", action="store_true")
    p.add_argument("--verify", action="store_true", help="Capture before/after frames and report pixel diff")
    p.add_argument("--focus", action="store_true", help="Explicitly activate and focus the VM window before acting")
    p.add_argument("--no-focus", action="store_true", help="Deprecated no-op; commands never focus by default")
    p.set_defaults(func=cmd_click)

    p = sub.add_parser("key")
    p.add_argument("combos", nargs="+")
    p.add_argument("--focus", action="store_true", help="Explicitly activate and focus the VM window before acting")
    p.add_argument("--no-focus", action="store_true", help="Deprecated no-op; commands never focus by default")
    p.set_defaults(func=cmd_key)

    p = sub.add_parser("type")
    p.add_argument("text")
    p.add_argument("--enter", action="store_true")
    p.add_argument("--method", choices=("auto", "hid", "paste"), default="auto")
    p.add_argument("--delay-ms", type=int, default=35)
    p.add_argument("--allow-slow-hid", action="store_true")
    p.add_argument("--focus", action="store_true", help="Explicitly activate and focus the VM window before acting")
    p.add_argument("--no-focus", action="store_true", help="Deprecated no-op; commands never focus by default")
    p.set_defaults(func=cmd_type)

    p = sub.add_parser("ui-tree")
    p.add_argument("--window", default="")
    p.add_argument("--name", default="")
    p.add_argument("--type", default="")
    p.add_argument("--clickable", action="store_true")
    p.add_argument("--depth", type=int, default=6)
    p.add_argument("--limit", type=int, default=250)
    p.add_argument("--timeout", type=float, default=30.0)
    p.set_defaults(func=cmd_ui_tree)

    p = sub.add_parser("ui-click")
    p.add_argument("--window", default="")
    p.add_argument("--name", required=True)
    p.add_argument("--type", default="")
    p.add_argument("--index", type=int, default=0)
    p.add_argument("--depth", type=int, default=6)
    p.add_argument("--timeout", type=float, default=30.0)
    p.add_argument("--button", choices=("left", "right", "middle"), default="left")
    p.add_argument("--double", action="store_true")
    p.add_argument("--invoke", action="store_true", help="Try UIA InvokePattern before mouse fallback")
    p.add_argument("--verify", action="store_true")
    p.add_argument("--focus", action="store_true", help="Explicitly activate and focus the VM window before acting")
    p.add_argument("--no-focus", action="store_true", help="Deprecated no-op; commands never focus by default")
    p.set_defaults(func=cmd_ui_click)

    sub.add_parser("shutdown").set_defaults(func=lambda a: (print(json.dumps(run_app_diag(a.diag_dir, "--shutdown"), indent=2)) or 0))
    sub.add_parser("force-stop").set_defaults(func=lambda a: (print(json.dumps(run_app_diag(a.diag_dir, "--force-stop"), indent=2)) or 0))

    p = sub.add_parser("insert-disc")
    p.add_argument("path")
    p.add_argument("--slot", type=int, default=0)
    p.set_defaults(func=lambda a: (print(json.dumps(run_app_diag(a.diag_dir, "--insert-disc", a.path, str(a.slot)), indent=2)) or 0))

    p = sub.add_parser("eject-disc")
    p.add_argument("--slot", type=int, default=0)
    p.set_defaults(func=lambda a: (print(json.dumps(run_app_diag(a.diag_dir, "--eject-disc", str(a.slot)), indent=2)) or 0))

    p = sub.add_parser("inspect")
    p.add_argument("component")
    p.set_defaults(func=lambda a: (print(json.dumps(run_app_diag(a.diag_dir, "--inspect", a.component), indent=2)) or 0))

    p = sub.add_parser("exec")
    p.add_argument("command")
    p.add_argument("--ps", action="store_true", help="Run payload as PowerShell script instead of cmd /c")
    p.add_argument("--timeout", type=float, default=30.0)
    p.add_argument("--force", action="store_true", help="Queue even if heartbeat appears stale")
    p.add_argument("--json", action="store_true")
    p.set_defaults(func=cmd_exec)

    p = sub.add_parser("ping")
    p.add_argument("--timeout", type=float, default=15.0)
    p.set_defaults(func=lambda a: (print(json.dumps(submit_relay_job(a.relay_dir, "ping", "", a.timeout), indent=2)) or 0))

    p = sub.add_parser("sysinfo")
    p.add_argument("--timeout", type=float, default=20.0)
    p.set_defaults(func=lambda a: (sys.stdout.write(submit_relay_job(a.relay_dir, "sysinfo", "", a.timeout).get("output", "")) or 0))

    p = sub.add_parser("push-file")
    p.add_argument("local_path")
    p.add_argument("name", nargs="?")
    p.set_defaults(func=cmd_push_file)

    p = sub.add_parser("stage-pkg")
    p.add_argument("pkg_dir")
    p.add_argument("name", nargs="?")
    p.set_defaults(func=cmd_stage_pkg)

    p = sub.add_parser("install-pkg")
    p.add_argument("pkg_name")
    p.add_argument("--timeout", type=float, default=90.0)
    p.add_argument("--force", action="store_true")
    p.set_defaults(func=cmd_install_pkg)

    p = sub.add_parser("pull-file")
    p.add_argument("guest_path")
    p.add_argument("name", nargs="?")
    p.add_argument("--timeout", type=float, default=30.0)
    p.add_argument("--force", action="store_true")
    p.set_defaults(func=cmd_pull_file)

    p = sub.add_parser("wait-agent")
    p.add_argument("--after-boot-id")
    p.add_argument("--timeout", type=float, default=120.0)
    p.set_defaults(func=cmd_wait_agent)

    sub.add_parser("mark-logs").set_defaults(func=cmd_mark_logs)

    p = sub.add_parser("logs")
    p.add_argument("--which", choices=("com1", "session"), default="com1")
    p.add_argument("--since-mark", action="store_true")
    p.add_argument("--tail", type=int)
    p.set_defaults(func=cmd_logs)

    p = sub.add_parser("collect")
    p.add_argument("out_dir")
    p.add_argument("--since-mark", action="store_true")
    p.add_argument("--with-d3dprobe", action="store_true")
    p.set_defaults(func=cmd_collect)

    args = parser.parse_args()
    try:
        return int(args.func(args))
    except Exception as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
