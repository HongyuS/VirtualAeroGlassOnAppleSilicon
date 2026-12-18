#!/usr/bin/env python3
"""Multi-VM control CLI wrapping Virtual Aero Glass --guest-diagnostics-root.

Communicates exclusively through the host app's file-based Channel A diagnostics
protocol (ROOT/<MACHINE_IDENTIFIER>/{Session,Request,Running,Result}.json and
Frame.png). Never opens a competing QMP or guest-agent socket.

Background policy:
  - Always launch Virtual Aero Glass with `--background --development-no-power-confirmation`
    (or `open -g -j -n ... --args ... --background`) during automated testing so the VM
    never steals macOS foreground focus.
  - QMP input-sequence and occluded Metal framebuffer capture work completely in the
    background; NEVER pass `--focus` in automated runs.

Examples:
  vag-ctl.py --diag-root /tmp/vag-diag-root list
  vag-ctl.py --diag-root /tmp/vag-diag-root --vm win10-x64 status
  vag-ctl.py --diag-root /tmp/vag-diag-root --vm winxp capture /tmp/xp.png
  vag-ctl.py --diag-root /tmp/vag-diag-root --vm win7 insert-disc /path/to/bench.iso --slot 1
  vag-ctl.py --diag-root /tmp/vag-diag-root --vm win7 exec C:\\Windows\\System32\\cmd.exe /c ver
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import hashlib
import importlib.util
import json
import math
import os
from pathlib import Path
import shutil
import sys
import tempfile
import time
import uuid


DEFAULT_DIAG_ROOT = Path(os.environ.get("VAG_DIAG_ROOT", "/tmp/vag-diag-root"))

INSPECT_COMPONENTS = (
    "cpu",
    "pci",
    "devices",
    "memory-map",
    "media",
    "network",
    "interrupts",
    "phy",
    "link-history",
    "registers",
    "serial",
)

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
    **{f"f{i}": f"f{i}" for i in range(1, 13)},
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


class VagCtlError(RuntimeError):
    """Structured error raised for diagnostic discovery or protocol failures."""


@dataclass
class DiscoveredVM:
    identifier: str
    diag_dir: Path
    session_id: str
    name: str
    guest: str
    guest_arch: str
    guest_build: str
    bundle_path: str
    pending: bool
    session_mtime: float

    def to_dict(self) -> dict:
        return {
            "identifier": self.identifier,
            "diagDir": str(self.diag_dir),
            "session": self.session_id,
            "name": self.name,
            "guest": self.guest,
            "guestArch": self.guest_arch,
            "guestBuild": self.guest_build,
            "bundlePath": self.bundle_path,
            "pending": self.pending,
            "sessionMtime": self.session_mtime,
        }


def _read_session_metadata(diag_dir: Path) -> dict | None:
    session_file = diag_dir / "Session.json"
    if not session_file.is_file():
        return None
    try:
        data = json.loads(session_file.read_text(encoding="utf-8"))
    except Exception:
        return None
    if not isinstance(data, dict):
        return None
    return data


def discover_vms(diag_root: Path) -> list[DiscoveredVM]:
    """Scan a --guest-diagnostics-root directory for active VM sessions."""
    if not diag_root.is_dir():
        return []
    found: list[DiscoveredVM] = []

    # Support the case where someone points --diag-root at a single-VM diag dir directly.
    direct = _read_session_metadata(diag_root)
    if direct and isinstance(direct.get("Session"), str) and direct["Session"]:
        stat = (diag_root / "Session.json").stat()
        found.append(
            DiscoveredVM(
                identifier=str(direct.get("MachineIdentifier") or diag_root.name),
                diag_dir=diag_root.resolve(),
                session_id=direct["Session"],
                name=str(direct.get("Name") or diag_root.name),
                guest=str(direct.get("Guest") or ""),
                guest_arch=str(direct.get("GuestArch") or ""),
                guest_build=str(direct.get("GuestBuild") or ""),
                bundle_path=str(direct.get("BundlePath") or ""),
                pending=(diag_root / "Request.json").exists() or (diag_root / "Running.json").exists(),
                session_mtime=stat.st_mtime,
            )
        )
        return found

    for child in sorted(diag_root.iterdir()):
        if not child.is_dir():
            continue
        data = _read_session_metadata(child)
        if not data:
            continue
        session_id = data.get("Session")
        if not isinstance(session_id, str) or not session_id:
            continue
        stat = (child / "Session.json").stat()
        bundle_path = str(data.get("BundlePath") or data.get("VMPath") or "")
        name = str(data.get("Name") or (Path(bundle_path).stem if bundle_path else child.name))
        found.append(
            DiscoveredVM(
                identifier=str(data.get("MachineIdentifier") or child.name),
                diag_dir=child.resolve(),
                session_id=session_id,
                name=name,
                guest=str(data.get("Guest") or ""),
                guest_arch=str(data.get("GuestArch") or ""),
                guest_build=str(data.get("GuestBuild") or ""),
                bundle_path=bundle_path,
                pending=(child / "Request.json").exists() or (child / "Running.json").exists(),
                session_mtime=stat.st_mtime,
            )
        )
    return found


def resolve_vm_diag_dir(
    diag_dir: Path | None,
    diag_root: Path,
    vm_selector: str | None,
) -> Path:
    """Resolve the target VM diagnostics directory from explicit --diag-dir or --diag-root + --vm."""
    if diag_dir is not None:
        return diag_dir.resolve()

    vms = discover_vms(diag_root)
    if not vms:
        raise VagCtlError(
            f"No active VM sessions found under {diag_root}. "
            "Launch Virtual Aero Glass.app with --guest-diagnostics-root <DIR>."
        )

    if not vm_selector:
        if len(vms) == 1:
            return vms[0].diag_dir
        ids = ", ".join(f"{v.identifier} ({v.name})" for v in vms)
        raise VagCtlError(
            f"Multiple VM sessions active under {diag_root}; specify --vm <id|name>. "
            f"Candidates: {ids}"
        )

    sel = vm_selector.strip().lower()
    # 1. Exact match on identifier, directory name, or VM name
    exact = [
        v for v in vms
        if v.identifier.lower() == sel
        or v.diag_dir.name.lower() == sel
        or v.name.lower() == sel
    ]
    if len(exact) == 1:
        return exact[0].diag_dir
    if len(exact) > 1:
        ids = ", ".join(v.identifier for v in exact)
        raise VagCtlError(f"Ambiguous --vm '{vm_selector}'; matched: {ids}")

    # 2. Prefix / substring match on identifier, dir name, name, or guest family
    partial = [
        v for v in vms
        if v.identifier.lower().startswith(sel)
        or v.diag_dir.name.lower().startswith(sel)
        or sel in v.name.lower()
        or (v.guest and v.guest.lower() == sel)
    ]
    if len(partial) == 1:
        return partial[0].diag_dir
    if len(partial) > 1:
        ids = ", ".join(f"{v.identifier} ({v.name})" for v in partial)
        raise VagCtlError(f"Ambiguous --vm '{vm_selector}'; matched multiple VMs: {ids}")

    ids = ", ".join(f"{v.identifier} ({v.name})" for v in vms)
    raise VagCtlError(f"VM '{vm_selector}' not found under {diag_root}. Active: {ids}")


def send_diag_request(
    diag_dir: Path,
    command: dict,
    timeout: float = 30.0,
    private_stdin_bytes: bytes | None = None,
) -> dict:
    """Send a bounded Channel A Request.json atomically and await matching RequestID result."""
    session_file = diag_dir / "Session.json"
    if not session_file.is_file():
        raise VagCtlError(f"Session.json not found in {diag_dir}")

    try:
        binding = json.loads(session_file.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise VagCtlError(f"Failed to read Session.json in {diag_dir}: {exc}") from exc
    if not isinstance(binding, dict):
        raise VagCtlError(f"Invalid Session.json in {diag_dir}: expected JSON object")
    session = binding.get("Session")
    if not isinstance(session, str) or not session:
        raise VagCtlError(f"Invalid Session.json in {diag_dir}: missing Session")

    req_fp = diag_dir / "Request.json"
    run_fp = diag_dir / "Running.json"
    res_fp = diag_dir / "Result.json"

    wait_busy = time.monotonic() + min(5.0, timeout)
    while req_fp.exists() or run_fp.exists():
        if time.monotonic() >= wait_busy:
            raise VagCtlError(
                f"A diagnostic request is already pending in {diag_dir}; inspect Running.json before retrying."
            )
        time.sleep(0.02)

    rid = str(uuid.uuid4())
    payload = {**command, "Session": session, "RequestID": rid}

    staged_input: Path | None = None
    if private_stdin_bytes is not None:
        if "Executable" not in payload:
            raise VagCtlError("Private stdin is only supported for guest Executable requests.")
        in_fp = diag_dir / "Input.bin"
        tmp_in = diag_dir / f".Input-{os.getpid()}-{rid[:8]}.tmp"
        try:
            fd = os.open(tmp_in, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        except OSError as exc:
            raise VagCtlError(f"Failed to stage private stdin in {diag_dir}: {exc}") from exc
        try:
            view = memoryview(private_stdin_bytes)
            written = 0
            while written < len(view):
                written += os.write(fd, view[written:])
        except Exception as exc:
            os.close(fd)
            tmp_in.unlink(missing_ok=True)
            raise VagCtlError(f"Failed to write private stdin in {diag_dir}: {exc}") from exc
        os.close(fd)
        try:
            os.replace(tmp_in, in_fp)
        except OSError as exc:
            tmp_in.unlink(missing_ok=True)
            raise VagCtlError(f"Failed to install private stdin Input.bin in {diag_dir}: {exc}") from exc
        staged_input = in_fp
        payload["PrivateInput"] = "Input.bin"

    try:
        res_fp.unlink(missing_ok=True)
    except OSError:
        pass
    tmp_fp = diag_dir / f".Request-{os.getpid()}-{rid[:8]}.tmp"
    try:
        tmp_fp.write_text(json.dumps(payload), encoding="utf-8")
        os.replace(tmp_fp, req_fp)
    except OSError as exc:
        tmp_fp.unlink(missing_ok=True)
        if staged_input is not None:
            staged_input.unlink(missing_ok=True)
        raise VagCtlError(f"Failed to submit Request.json in {diag_dir}: {exc}") from exc
    except Exception:
        tmp_fp.unlink(missing_ok=True)
        if staged_input is not None:
            staged_input.unlink(missing_ok=True)
        raise

    start = time.monotonic()
    deadline = start + timeout
    while time.monotonic() < deadline:
        if res_fp.is_file():
            try:
                response = json.loads(res_fp.read_text(encoding="utf-8"))
            except Exception:
                response = None
            if isinstance(response, dict) and response.get("RequestID") == rid:
                return response
        if session_file.is_file():
            try:
                cur_session = json.loads(session_file.read_text(encoding="utf-8")).get("Session")
            except Exception:
                cur_session = session
            if cur_session != session:
                raise VagCtlError(
                    "The VM session changed before a result was observed. "
                    "No request was replayed; inspect the new session before retrying."
                )
        time.sleep(0.02 if (time.monotonic() - start) < 2.0 else 0.1)

    raise VagCtlError(
        f"Timed out after {timeout:.1f}s waiting for Result.json (RequestID={rid}). "
        "The guest command may still be running; do not blindly retry."
    )


def qkey_event(qcode: str, down: bool) -> dict:
    return {"type": "key", "data": {"down": down, "key": {"type": "qcode", "data": qcode}}}


def qabs_events(nx: int, ny: int) -> list[dict]:
    nx = max(0, min(32767, int(nx)))
    ny = max(0, min(32767, int(ny)))
    return [
        {"type": "abs", "data": {"axis": "x", "value": nx}},
        {"type": "abs", "data": {"axis": "y", "value": ny}},
    ]


def qbtn_event(button: str, down: bool) -> dict:
    return {"type": "btn", "data": {"button": button, "down": down}}


def build_key_events(combo: str) -> list[dict]:
    parts = [p.strip().lower() for p in combo.split("+") if p.strip()]
    if not parts:
        raise VagCtlError("Empty key combo")
    qcodes: list[str] = []
    for p in parts:
        if p in MODIFIER_ALIASES:
            qcodes.append(MODIFIER_ALIASES[p])
        elif p in KEY_ALIASES:
            qcodes.append(KEY_ALIASES[p])
        elif len(p) == 1 and (p.isascii() and p.isalnum()):
            qcodes.append(p)
        else:
            raise VagCtlError(f"Unsupported key token: '{p}'")
    events = [qkey_event(c, True) for c in qcodes]
    events.extend(qkey_event(c, False) for c in reversed(qcodes))
    return events


def build_type_events(text: str) -> list[dict]:
    events: list[dict] = []
    for ch in text:
        if ch in ASCII_TO_QCODE:
            qcode, need_shift = ASCII_TO_QCODE[ch]
        elif ch.isascii() and ch.isalpha():
            qcode, need_shift = ch.lower(), ch.isupper()
        elif ch.isascii() and ch.isdigit():
            qcode, need_shift = ch, False
        else:
            raise VagCtlError(f"Unsupported non-ASCII/unmapped character in type: {ch!r}")
        if need_shift:
            events.append(qkey_event("shift", True))
        events.append(qkey_event(qcode, True))
        events.append(qkey_event(qcode, False))
        if need_shift:
            events.append(qkey_event("shift", False))
    return events


def normalize_coord(val: float | str, max_px: int | None) -> int:
    raw_str = val if isinstance(val, str) else None
    try:
        fval = float(val)
    except (TypeError, ValueError) as exc:
        raise VagCtlError(f"Invalid coordinate value: {val!r}") from exc
    if not math.isfinite(fval):
        raise VagCtlError(f"Coordinate must be finite, got: {val!r}")
    if max_px is not None:
        if max_px <= 1:
            return 0
        return max(0, min(32767, int(round((fval / float(max_px - 1)) * 32767.0))))
    is_normalized_fraction = (
        (0.0 < fval < 1.0)
        or (raw_str is not None and "." in raw_str and 0.0 <= fval <= 1.0)
        or (raw_str is None and isinstance(val, float) and 0.0 <= fval <= 1.0)
    )
    if is_normalized_fraction:
        return int(round(fval * 32767.0))
    return max(0, min(32767, int(round(fval))))


def build_click_events(
    x: float | str,
    y: float | str,
    button: str = "left",
    double: bool = False,
    pixels: str | None = None,
) -> list[dict]:
    w = h = None
    if pixels:
        if "x" not in pixels.lower():
            raise VagCtlError(f"Invalid --pixels format '{pixels}', expected WxH (e.g. 1280x800)")
        ws, hs = pixels.lower().split("x", 1)
        try:
            w, h = int(ws), int(hs)
        except ValueError as exc:
            raise VagCtlError(f"Invalid --pixels dimensions '{pixels}', expected positive integers WxH") from exc
        if w <= 0 or h <= 0:
            raise VagCtlError(f"Invalid --pixels dimensions '{pixels}', width and height must be > 0")
    nx = normalize_coord(x, w)
    ny = normalize_coord(y, h)
    events = qabs_events(nx, ny)
    clicks = 2 if double else 1
    for _ in range(clicks):
        events.append(qbtn_event(button, True))
        events.append(qbtn_event(button, False))
    return events


def _emit(data: object, as_json: bool) -> None:
    if as_json or isinstance(data, (dict, list)):
        print(json.dumps(data, indent=2, ensure_ascii=False))
    else:
        print(data)


def _exit_code_from_response(resp: dict) -> int:
    if resp.get("TimedOut"):
        ec = resp.get("ExitCode", 124)
        return int(ec) if isinstance(ec, int) and ec != 0 else 124
    if resp.get("Error"):
        return 1
    if resp.get("OK") is False:
        ec = resp.get("ExitCode", 1)
        return int(ec) if isinstance(ec, int) and ec != 0 else 1
    ec = resp.get("ExitCode", 0)
    return int(ec) if isinstance(ec, int) else 0


def _read_json_optional(path: Path) -> dict | None:
    if not path.is_file():
        return None
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
        return data if isinstance(data, dict) else None
    except (OSError, json.JSONDecodeError):
        return None


_WINDOWS_GUEST_CACHE: dict[tuple[str, str], bool] = {}


def _is_windows_guest_session(diag_dir: Path, *, probe_if_unknown: bool = True) -> bool:
    info = _read_json_optional(diag_dir / "Session.json") or {}
    guest = str(info.get("Guest") or "").strip().lower()
    if guest:
        return guest.startswith(("win", "vista", "longhorn"))
    if not probe_if_unknown:
        return False
    sess = str(info.get("Session") or "")
    key = (str(diag_dir.resolve()), sess)
    if key in _WINDOWS_GUEST_CACHE:
        return _WINDOWS_GUEST_CACHE[key]
    try:
        resp = send_diag_request(diag_dir, {"Action": "windows-agent-state"}, timeout=5.0)
        is_win = ("Connected" in resp) or (str(resp.get("Error") or "") != "Not a Windows guest.")
        if sess:
            _WINDOWS_GUEST_CACHE[key] = is_win
        return is_win
    except VagCtlError:
        return False


def _windows_quote_arg(arg: str) -> str:
    """Quote a single argument using Windows CommandLineToArgvW rules."""
    if arg == "":
        return '""'
    if not any(ch in arg for ch in (' ', '\t', '"', '\n', '\v')):
        return arg
    out = ['"']
    backslashes = 0
    for ch in arg:
        if ch == '\\':
            backslashes += 1
        elif ch == '"':
            out.append('\\' * (backslashes * 2 + 1))
            out.append('"')
            backslashes = 0
        else:
            if backslashes:
                out.append('\\' * backslashes)
                backslashes = 0
            out.append(ch)
    if backslashes:
        out.append('\\' * (backslashes * 2))
    out.append('"')
    return "".join(out)


def _load_depot_module():
    depot_path = Path(__file__).resolve().parent / "vag-depot-sync.py"
    if not depot_path.is_file():
        raise VagCtlError(f"Depot module not found: {depot_path}")
    mod_name = "vag_depot_sync_embedded"
    if mod_name in sys.modules:
        return sys.modules[mod_name]
    spec = importlib.util.spec_from_file_location(mod_name, depot_path)
    if not spec or not spec.loader:
        raise VagCtlError(f"Unable to load depot module from {depot_path}")
    mod = importlib.util.module_from_spec(spec)
    sys.modules[mod_name] = mod
    spec.loader.exec_module(mod)
    return mod


def cmd_list(args: argparse.Namespace) -> int:
    vms = discover_vms(args.diag_root)
    if args.json:
        _emit([v.to_dict() for v in vms], True)
        return 0
    if not vms:
        print(f"No active VM sessions under {args.diag_root}")
        return 0
    for v in vms:
        state = "PENDING" if v.pending else "READY"
        guest_str = f" guest={v.guest}" if v.guest else ""
        print(f"{v.identifier}\t{state}\tname={v.name}{guest_str}\tsession={v.session_id[:8]}...\tdir={v.diag_dir}")
    return 0


def cmd_simple_action(args: argparse.Namespace, action_payload: dict) -> int:
    diag_dir = resolve_vm_diag_dir(args.diag_dir, args.diag_root, args.vm)
    resp = send_diag_request(diag_dir, action_payload, timeout=args.timeout)
    _emit(resp, True)
    return _exit_code_from_response(resp)


def cmd_capture(args: argparse.Namespace) -> int:
    diag_dir = resolve_vm_diag_dir(args.diag_dir, args.diag_root, args.vm)
    frame_fp = diag_dir / "Frame.png"
    resp = send_diag_request(diag_dir, {"Action": "capture"}, timeout=args.timeout)
    if resp.get("Error"):
        _emit(resp, True)
        return 1
    if not frame_fp.is_file():
        raise VagCtlError(f"Capture succeeded but {frame_fp} was not found")
    out_fp = Path(args.output).resolve()
    try:
        out_fp.parent.mkdir(parents=True, exist_ok=True)
    except OSError as exc:
        raise VagCtlError(f"Failed to create output directory for {out_fp}: {exc}") from exc
    tmp_out = out_fp.parent / f".{out_fp.name}.{os.getpid()}.tmp"
    try:
        shutil.copy2(frame_fp, tmp_out)
        os.replace(tmp_out, out_fp)
    except OSError as exc:
        raise VagCtlError(f"Failed to write captured PNG to {out_fp}: {exc}") from exc
    finally:
        tmp_out.unlink(missing_ok=True)
    out_info = {**resp, "SavedTo": str(out_fp), "Bytes": out_fp.stat().st_size}
    _emit(out_info, True)
    return 0


def _send_input_steps(
    diag_dir: Path,
    steps: list[dict],
    raw_fallback_events: list[dict],
    timeout: float = 30.0,
    focus: bool = False,
) -> dict:
    """Send timed input-sequence chunks (safe for USB HID xHCI), falling back to chunked raw input."""
    total_exec = 0
    last_resp: dict = {}
    for i in range(0, len(steps), 100):
        chunk = steps[i : i + 100]
        resp = send_diag_request(
            diag_dir,
            {"Action": "input-sequence", "Focus": bool(focus and i == 0), "Steps": chunk},
            timeout=timeout,
        )
        err = str(resp.get("Error") or "")
        if err and i == 0:
            # Older app builds / unit-test mocks may only implement Action="input" (max 64 events/batch).
            total_cnt = 0
            for j in range(0, len(raw_fallback_events), 48):
                fb = send_diag_request(
                    diag_dir,
                    {"Action": "input", "Events": raw_fallback_events[j : j + 48]},
                    timeout=timeout,
                )
                if fb.get("Error"):
                    return fb
                total_cnt += int(fb.get("Count", len(raw_fallback_events[j : j + 48])))
                last_resp = fb
            if isinstance(last_resp, dict) and "Count" in last_resp:
                last_resp = {**last_resp, "Count": total_cnt}
            return last_resp
        if err:
            return resp
        total_exec += int(resp.get("Executed", len(chunk)))
        last_resp = resp
    return {**last_resp, "Executed": total_exec}


def cmd_click(args: argparse.Namespace) -> int:
    diag_dir = resolve_vm_diag_dir(args.diag_dir, args.diag_root, args.vm)
    events = build_click_events(args.x, args.y, button=args.button, double=args.double, pixels=args.pixels)
    steps: list[dict] = [{"Events": events[:2], "DelayMs": 35}]
    for ev in events[2:]:
        steps.append({"Events": [ev], "DelayMs": 40})
    resp = _send_input_steps(diag_dir, steps, events, timeout=args.timeout, focus=bool(getattr(args, "focus", False)))
    _emit(resp, True)
    return _exit_code_from_response(resp)


def cmd_key(args: argparse.Namespace) -> int:
    diag_dir = resolve_vm_diag_dir(args.diag_dir, args.diag_root, args.vm)
    events = build_key_events(args.combo)
    steps = [{"Events": [ev], "DelayMs": 35} for ev in events]
    resp = _send_input_steps(diag_dir, steps, events, timeout=args.timeout, focus=bool(getattr(args, "focus", False)))
    _emit(resp, True)
    return _exit_code_from_response(resp)


def cmd_type(args: argparse.Namespace) -> int:
    diag_dir = resolve_vm_diag_dir(args.diag_dir, args.diag_root, args.vm)
    events = build_type_events(args.text)
    if getattr(args, "enter", False):
        events.extend([qkey_event("ret", True), qkey_event("ret", False)])
    steps = [{"Events": [ev], "DelayMs": 20} for ev in events]
    resp = _send_input_steps(diag_dir, steps, events, timeout=args.timeout, focus=bool(getattr(args, "focus", False)))
    _emit(resp, True)
    return _exit_code_from_response(resp)


def cmd_input_json(args: argparse.Namespace) -> int:
    try:
        events = json.loads(args.events_json)
    except json.JSONDecodeError as exc:
        raise VagCtlError(f"Invalid events_json: {exc}") from exc
    if not isinstance(events, list):
        raise VagCtlError("events_json must decode to a JSON array")
    return cmd_simple_action(args, {"Action": "input", "Events": events})


def cmd_insert_disc(args: argparse.Namespace) -> int:
    iso_path = str(Path(args.path).resolve())
    return cmd_simple_action(args, {"Action": "insert-disc", "Path": iso_path, "Slot": args.slot})


def cmd_eject_disc(args: argparse.Namespace) -> int:
    return cmd_simple_action(args, {"Action": "insert-disc", "Path": "", "Slot": args.slot})


def cmd_exec(args: argparse.Namespace) -> int:
    diag_dir = resolve_vm_diag_dir(args.diag_dir, args.diag_root, args.vm)
    stdin_bytes = None
    if args.private_stdin_file:
        try:
            stdin_bytes = Path(args.private_stdin_file).read_bytes()
        except OSError as exc:
            raise VagCtlError(f"Failed to read --private-stdin-file '{args.private_stdin_file}': {exc}") from exc
        payload = {"Executable": args.program, "Arguments": args.program_args}
        resp = send_diag_request(diag_dir, payload, timeout=args.timeout, private_stdin_bytes=stdin_bytes)
        _emit(resp, True)
        return _exit_code_from_response(resp)

    use_windows = bool(
        args.windows
        or args.elevated
        or args.cwd
        or args.no_shell
        or args.shell
        or _is_windows_guest_session(diag_dir)
    )
    if use_windows:
        shell = not bool(args.no_shell)
        if shell:
            command = " ".join([args.program, *args.program_args]) if args.program_args else args.program
        else:
            command = " ".join(_windows_quote_arg(tok) for tok in [args.program, *args.program_args])
        timeout_ms = int(max(1000, min(600000, round(args.timeout * 1000.0))))
        payload: dict = {
            "Action": "windows-exec",
            "Command": command,
            "Shell": shell,
            "Elevated": bool(args.elevated),
            "TimeoutMs": timeout_ms,
        }
        if args.cwd:
            payload["Cwd"] = args.cwd
        obs_timeout = max(args.timeout, timeout_ms / 1000.0) + 20.0
        resp = send_diag_request(diag_dir, payload, timeout=obs_timeout)
        if args.raw:
            out_txt = str(resp.get("Stdout") or "")
            err_txt = str(resp.get("Stderr") or "")
            if out_txt:
                sys.stdout.write(out_txt)
                if not out_txt.endswith("\n"):
                    sys.stdout.write("\n")
            if err_txt:
                sys.stderr.write(err_txt)
                if not err_txt.endswith("\n"):
                    sys.stderr.write("\n")
            if resp.get("Error"):
                sys.stderr.write(f"ERROR: {resp['Error']}\n")
        else:
            _emit(resp, True)
        return _exit_code_from_response(resp)

    payload = {"Executable": args.program, "Arguments": args.program_args}
    resp = send_diag_request(diag_dir, payload, timeout=args.timeout)
    _emit(resp, True)
    return _exit_code_from_response(resp)


def cmd_stage_http(args: argparse.Namespace) -> int:
    diag_dir = resolve_vm_diag_dir(args.diag_dir, args.diag_root, args.vm)
    timeout_ms = int(max(1000, min(600000, round(args.timeout * 1000.0))))
    payload: dict = {
        "Action": "windows-stage-http",
        "URL": args.url,
        "Dest": args.dest,
        "TimeoutMs": timeout_ms,
    }
    if args.sha256:
        payload["Sha256"] = args.sha256.strip().lower()
    resp = send_diag_request(diag_dir, payload, timeout=max(args.timeout, timeout_ms / 1000.0) + 20.0)
    _emit(resp, True)
    return _exit_code_from_response(resp)


def cmd_events(args: argparse.Namespace) -> int:
    diag_dir = resolve_vm_diag_dir(args.diag_dir, args.diag_root, args.vm)
    timeout_ms = int(max(1000, min(120000, round(args.timeout * 1000.0))))
    payload = {
        "Action": "windows-query-events",
        "Log": args.log,
        "MaxCount": max(1, min(100, int(args.max_count))),
        "TimeoutMs": timeout_ms,
    }
    resp = send_diag_request(diag_dir, payload, timeout=max(args.timeout, timeout_ms / 1000.0) + 15.0)
    _emit(resp, True)
    return _exit_code_from_response(resp)


def cmd_install_driver(args: argparse.Namespace) -> int:
    diag_dir = resolve_vm_diag_dir(args.diag_dir, args.diag_root, args.vm)
    timeout_ms = int(max(5000, min(600000, round(args.timeout * 1000.0))))
    payload: dict = {
        "Action": "windows-install-driver",
        "Inf": args.inf,
        "Elevated": not bool(args.no_elevated),
        "TimeoutMs": timeout_ms,
    }
    if args.cert:
        payload["Cert"] = args.cert
    resp = send_diag_request(diag_dir, payload, timeout=max(args.timeout, timeout_ms / 1000.0) + 20.0)
    _emit(resp, True)
    return _exit_code_from_response(resp)


def _win_exec(
    diag_dir: Path,
    command: str,
    *,
    elevated: bool = True,
    shell: bool = True,
    timeout_s: float = 180.0,
) -> dict:
    timeout_ms = int(max(1000, min(600000, round(timeout_s * 1000.0))))
    return send_diag_request(
        diag_dir,
        {
            "Action": "windows-exec",
            "Command": command,
            "Shell": shell,
            "Elevated": elevated,
            "TimeoutMs": timeout_ms,
        },
        timeout=max(timeout_s, timeout_ms / 1000.0) + 20.0,
    )


def _win_stage_http(
    diag_dir: Path,
    url: str,
    dest: str,
    sha256: str = "",
    timeout_s: float = 180.0,
) -> dict:
    timeout_ms = int(max(1000, min(600000, round(timeout_s * 1000.0))))
    payload: dict = {
        "Action": "windows-stage-http",
        "URL": url,
        "Dest": dest,
        "TimeoutMs": timeout_ms,
    }
    if sha256:
        payload["Sha256"] = sha256.strip().lower()
    return send_diag_request(diag_dir, payload, timeout=max(timeout_s, timeout_ms / 1000.0) + 20.0)


def _build_guest_zip_extract_cmd(zip_path: str, dest_dir: str) -> str:
    """Cross-era ZIP extraction (7z -> PowerShell Expand-Archive -> VBScript Shell.Application)."""
    return (
        f'if not exist "{dest_dir}" mkdir "{dest_dir}" && '
        f'if exist "C:\\vag\\apps\\7-Zip\\7z.exe" ("C:\\vag\\apps\\7-Zip\\7z.exe" x -y "-o{dest_dir}" "{zip_path}" >nul) '
        f'else (powershell -NonInteractive -InputFormat None -NoProfile -ExecutionPolicy Bypass -Command '
        f'"Expand-Archive -LiteralPath \'{zip_path}\' -DestinationPath \'{dest_dir}\' -Force" < nul >nul 2>&1 '
        f'|| (set "_V=%TEMP%\\vag_unzip_%RANDOM%.vbs" & '
        f'(echo Set sh=CreateObject^("Shell.Application"^)&echo sh.NameSpace^("{dest_dir}"^).CopyHere sh.NameSpace^("{zip_path}"^).Items,16)>"%_V%" & '
        f'cscript //nologo "%_V%" & del /f /q "%_V%"))'
    )


def cmd_provision(args: argparse.Namespace) -> int:
    depot = _load_depot_module()
    kb_matrix = depot.load_kb_matrix()
    pkg_catalog = depot.load_pkg_catalog()
    depot.validate_manifests(kb_matrix, pkg_catalog)

    diag_dir = resolve_vm_diag_dir(args.diag_dir, args.diag_root, args.vm)
    session_info = _read_json_optional(diag_dir / "Session.json") or {}
    state = send_diag_request(diag_dir, {"Action": "windows-agent-state"}, timeout=min(30.0, args.timeout))
    if state.get("Error"):
        raise VagCtlError(f"Failed to query windows-agent-state: {state['Error']}")
    if not state.get("Connected"):
        raise VagCtlError("Windows Guest Agent is not connected on COM2.")
    if not args.dry_run:
        if state.get("DevRpcAllowed") is False:
            raise VagCtlError("Host app DevRpcAllowed is false; launch with --guest-diagnostics.")
        if state.get("DevRpcEnabled") is False:
            raise VagCtlError("Guest DevRpcEnabled is false; install Guest Tools with /enable-dev-harness.")

    guest_build = args.build or int(state.get("GuestOSBuild") or 0) or (
        int(session_info["GuestBuild"]) if str(session_info.get("GuestBuild") or "").isdigit() else None
    )
    guest_arch = (
        args.arch
        or str(state.get("GuestOSArch") or "").strip().lower()
        or str(session_info.get("GuestArch") or "").strip().lower()
        or ("x86" if (guest_build is not None and guest_build < 6000) else "x64")
    )
    os_profile_id = depot.resolve_os_profile(kb_matrix, os_profile=args.os, build=guest_build)

    profiles = [x.strip() for x in (args.profile or "").split(",") if x.strip()]
    kb_stages = [x.strip() for x in (args.kb_stages or "").split(",") if x.strip()]
    extra_kbs = [x.strip() for x in (args.kbs or "").split(",") if x.strip()]
    extra_pkgs = [x.strip() for x in (args.pkgs or "").split(",") if x.strip()]
    if not (profiles or kb_stages or extra_kbs or extra_pkgs):
        raise VagCtlError("Specify at least one of --profile, --kb-stages, --kbs, or --pkgs.")

    plan = depot.build_provision_plan(
        kb_matrix=kb_matrix,
        pkg_catalog=pkg_catalog,
        os_profile_id=os_profile_id,
        arch=guest_arch,
        lang=args.lang,
        profiles=profiles,
        kb_stages=kb_stages,
        extra_kbs=extra_kbs,
        extra_pkgs=extra_pkgs,
        build_override=guest_build,
    )

    artifacts = list(plan["kbs"]) + list(plan["packages"])
    needs_depot_files = len(artifacts) > 0
    depot_root = depot.resolve_depot_root(args.depot_root, required=needs_depot_files)
    temp_depot_dir: Path | None = None
    if depot_root is None:
        temp_depot_dir = Path(tempfile.mkdtemp(prefix="vag-depot-ephemeral-", dir="/tmp"))
        depot_root = temp_depot_dir

    try:
        lock = depot.load_lockfile(depot_root)
        lock_files = lock.get("files", {})
        checked_artifacts = [
            depot.check_artifact_status(depot_root, art, lock_files, rehash=True)
            for art in artifacts
        ]
        missing_or_bad = [a for a in checked_artifacts if a["status"] != "CACHED"]

        if args.dry_run:
            _emit({
                "dry_run": True,
                "plan": plan,
                "artifacts": checked_artifacts,
                "ready": len(missing_or_bad) == 0,
            }, True)
            return 0 if not missing_or_bad else 1

        if missing_or_bad:
            names = ", ".join(f"{a['relpath']} ({a['status']})" for a in missing_or_bad)
            raise VagCtlError(
                f"Depot missing or mismatched required artifacts: {names}. "
                f"Run: python3 Source/tools/vag-depot-sync.py --root \"{depot_root}\" sync "
                f"--os {os_profile_id} --arch {guest_arch}"
            )

        httpd, _srv_thread = depot.start_depot_server(
            depot_root,
            bind=args.bind,
            port=args.port,
            kb_matrix=kb_matrix,
            pkg_catalog=pkg_catalog,
            quiet=True,
        )
        guest_base_url = f"http://10.0.2.2:{httpd.server_address[1]}"
        steps_report: list[dict] = []
        needs_reboot = False
        overall_ok = True
        cache_dir = "C:\\ProgramData\\VirtualAeroGlass\\cache"
        receipts_dir = "C:\\ProgramData\\VirtualAeroGlass\\receipts"
        if guest_build is not None and guest_build < 6000:
            cache_dir = "C:\\vag\\cache"
            receipts_dir = "C:\\vag\\receipts"

        try:
            # Ensure cache and receipts directories exist
            mk_ex = _win_exec(
                diag_dir,
                f'(if not exist "{cache_dir}" mkdir "{cache_dir}") && (if not exist "{receipts_dir}" mkdir "{receipts_dir}")',
                elevated=True,
                timeout_s=30.0,
            )
            mk_ec = int(mk_ex.get("ExitCode", -1)) if isinstance(mk_ex.get("ExitCode"), int) else -1
            if not mk_ex.get("OK") or mk_ex.get("Error") or mk_ec != 0:
                steps_report.append({
                    "step": "prepare-dirs",
                    "ok": False,
                    "exitCode": mk_ec,
                    "error": mk_ex.get("Error", "") or str(mk_ex.get("Stderr") or "").strip() or "mkdir failed",
                })
                overall_ok = False

            # 1. Optional Lab Freeze script
            if overall_ok and plan["apply_lab_freeze"]:
                script_bytes = depot.render_lab_freeze_cmd(kb_matrix, os_profile_id)
                script_sha = hashlib.sha256(script_bytes).hexdigest()
                dest_script = f"{cache_dir}\\lab-freeze-{os_profile_id}.cmd"
                st = _win_stage_http(
                    diag_dir,
                    f"{guest_base_url}{plan['lab_freeze_script_url_path']}",
                    dest_script,
                    sha256=script_sha,
                    timeout_s=60.0,
                )
                if not st.get("OK") or st.get("Error"):
                    steps_report.append({"step": "lab-freeze", "phase": "stage", "ok": False, "resp": st})
                    overall_ok = False
                else:
                    ex = _win_exec(diag_dir, f'call "{dest_script}"', elevated=True, timeout_s=120.0)
                    ok = bool(ex.get("OK")) and not ex.get("Error") and int(ex.get("ExitCode", 1)) == 0
                    steps_report.append({
                        "step": "lab-freeze",
                        "ok": ok,
                        "exitCode": ex.get("ExitCode"),
                        "error": ex.get("Error", ""),
                    })
                    if not ok:
                        overall_ok = False

            # 2. KBs in topological order
            for kb_item in [a for a in checked_artifacts if a["kind"] == "kb"]:
                if not overall_ok:
                    break
                receipt = f"{receipts_dir}\\kb-{kb_item['id']}.ok"
                if not args.force:
                    chk = _win_exec(diag_dir, f'if exist "{receipt}" (exit /b 0) else (exit /b 1)', elevated=False, timeout_s=15.0)
                    if chk.get("OK") and chk.get("ExitCode") == 0:
                        steps_report.append({"step": f"kb:{kb_item['id']}", "ok": True, "skipped": "receipt_exists"})
                        continue
                dest = f"{cache_dir}\\{kb_item['filename']}"
                st = _win_stage_http(
                    diag_dir,
                    f"{guest_base_url}/{kb_item['relpath']}",
                    dest,
                    sha256=kb_item["actual_sha256"],
                    timeout_s=300.0,
                )
                if not st.get("OK") or st.get("Error"):
                    steps_report.append({"step": f"kb:{kb_item['id']}", "phase": "stage", "ok": False, "resp": st})
                    overall_ok = False
                    break

                mode = kb_item["install_mode"]
                kb_err = ""
                ec = -1
                ok = False
                if mode == "dism_cab":
                    work = f"{cache_dir}\\exp_{kb_item['id']}"
                    exp_cmd = (
                        f'(if exist "{work}" rmdir /s /q "{work}") && mkdir "{work}" && '
                        f'expand -F:* "{dest}" "{work}" >nul && dir /b "{work}\\*KB*.cab"'
                    )
                    exp_ex = _win_exec(diag_dir, exp_cmd, elevated=True, timeout_s=300.0)
                    exp_ec = int(exp_ex.get("ExitCode", -1)) if isinstance(exp_ex.get("ExitCode"), int) else -1
                    cabs = [
                        line.strip()
                        for line in str(exp_ex.get("Stdout") or "").splitlines()
                        if line.strip().lower().endswith(".cab")
                    ]
                    if not exp_ex.get("OK") or exp_ex.get("Error") or exp_ec != 0 or not cabs:
                        ec = exp_ec
                        kb_err = exp_ex.get("Error", "") or (
                            "No *KB*.cab found inside MSU" if not cabs else f"expand failed ({exp_ec})"
                        )
                    else:
                        ok = True
                        ec = 0
                        for cab in cabs:
                            cab_ex = _win_exec(
                                diag_dir,
                                f'dism.exe /Online /Add-Package /PackagePath:"{work}\\{cab}" /NoRestart',
                                elevated=True,
                                timeout_s=600.0,
                            )
                            cab_ec = int(cab_ex.get("ExitCode", -1)) if isinstance(cab_ex.get("ExitCode"), int) else -1
                            ec = cab_ec
                            if cab_ec in (3010, 1641):
                                needs_reboot = True
                            if not cab_ex.get("OK") or cab_ex.get("Error") or cab_ec not in kb_item["success_codes"]:
                                ok = False
                                kb_err = f"dism failed on {cab} ({cab_ec}): {cab_ex.get('Error', '')}"
                                break
                else:
                    if mode == "wusa":
                        cmd = f'sc start wuauserv >nul 2>&1 & wusa.exe "{dest}" {kb_item.get("install_args") or "/quiet /norestart"}'
                    else:
                        cmd = f'"{dest}" {kb_item.get("install_args") or "/quiet /norestart /nobackup"}'
                    ex = _win_exec(diag_dir, cmd, elevated=True, timeout_s=600.0)
                    ec = int(ex.get("ExitCode", -1)) if isinstance(ex.get("ExitCode"), int) else -1
                    ok = bool(ex.get("OK")) and not ex.get("Error") and ec in kb_item["success_codes"]
                    kb_err = ex.get("Error", "")
                    if ec in (3010, 1641):
                        needs_reboot = True

                if ok and kb_item.get("reboot"):
                    needs_reboot = True
                if ok:
                    rex = _win_exec(diag_dir, f'echo {kb_item["actual_sha256"]} > "{receipt}"', elevated=True, timeout_s=15.0)
                    rec = int(rex.get("ExitCode", -1)) if isinstance(rex.get("ExitCode"), int) else -1
                    if not rex.get("OK") or rex.get("Error") or rec != 0:
                        ok = False
                        ec = rec
                        kb_err = f"receipt write failed ({rec}): {rex.get('Error', '')}"
                if not ok:
                    overall_ok = False
                steps_report.append({"step": f"kb:{kb_item['id']}", "ok": ok, "exitCode": ec, "error": kb_err})

            # 3. Software packages in topological order
            for pkg_item in [a for a in checked_artifacts if a["kind"] == "pkg"]:
                if not overall_ok:
                    break
                step_id = f"pkg:{pkg_item['id']}:{pkg_item['variant']}"
                receipt = f"{receipts_dir}\\pkg-{pkg_item['id']}-{pkg_item['variant']}.ok"
                if not args.force:
                    chk = _win_exec(diag_dir, f'if exist "{receipt}" (exit /b 0) else (exit /b 1)', elevated=False, timeout_s=15.0)
                    if chk.get("OK") and chk.get("ExitCode") == 0:
                        steps_report.append({"step": step_id, "ok": True, "skipped": "receipt_exists"})
                        continue
                dest = f"{cache_dir}\\{pkg_item['filename']}"
                st = _win_stage_http(
                    diag_dir,
                    f"{guest_base_url}/{pkg_item['relpath']}",
                    dest,
                    sha256=pkg_item["actual_sha256"],
                    timeout_s=300.0,
                )
                if not st.get("OK") or st.get("Error"):
                    steps_report.append({"step": step_id, "phase": "stage", "ok": False, "resp": st})
                    overall_ok = False
                    break

                itype = pkg_item["install_type"]
                workdir = f"{cache_dir}\\work_{pkg_item['id']}_{pkg_item['variant']}"
                if itype == "portable_zip":
                    target_dir = pkg_item["install_dir"] or f"C:\\vag\\apps\\{pkg_item['id']}"
                    cmd = _build_guest_zip_extract_cmd(dest, target_dir)
                elif itype == "zip_installer":
                    inner = f"{workdir}\\{pkg_item['inner_exe']}"
                    cmd = (
                        f'(if exist "{workdir}" rmdir /s /q "{workdir}") && '
                        + _build_guest_zip_extract_cmd(dest, workdir)
                        + " && "
                        + pkg_item["install_cmd"].format(file=dest, workdir=workdir, extracted_exe=inner)
                    )
                elif itype == "dx_redist_sfx":
                    cmd = (
                        f'(if exist "{workdir}" rmdir /s /q "{workdir}") && mkdir "{workdir}" && '
                        + pkg_item["install_cmd"].format(file=dest, workdir=workdir)
                    )
                else:
                    cmd = pkg_item["install_cmd"].format(file=dest, workdir=workdir)

                ex = _win_exec(diag_dir, cmd, elevated=True, timeout_s=600.0)
                ec = int(ex.get("ExitCode", -1)) if isinstance(ex.get("ExitCode"), int) else -1
                ok = bool(ex.get("OK")) and not ex.get("Error") and ec in pkg_item["success_codes"]
                pkg_err = ex.get("Error", "")
                if ec in (3010, 1641):
                    needs_reboot = True
                if ok and pkg_item.get("post_cmds"):
                    for pcmd in pkg_item["post_cmds"]:
                        pex = _win_exec(diag_dir, pcmd, elevated=False, timeout_s=30.0)
                        pec = int(pex.get("ExitCode", -1)) if isinstance(pex.get("ExitCode"), int) else -1
                        if not pex.get("OK") or pex.get("Error") or pec != 0:
                            ok = False
                            ec = pec
                            pkg_err = f"post_cmd failed ({pec}): {pex.get('Error', '') or pcmd}"
                            break
                if ok:
                    rex = _win_exec(diag_dir, f'echo {pkg_item["actual_sha256"]} > "{receipt}"', elevated=True, timeout_s=15.0)
                    rec = int(rex.get("ExitCode", -1)) if isinstance(rex.get("ExitCode"), int) else -1
                    if not rex.get("OK") or rex.get("Error") or rec != 0:
                        ok = False
                        ec = rec
                        pkg_err = f"receipt write failed ({rec}): {rex.get('Error', '')}"
                if not ok:
                    overall_ok = False
                steps_report.append({"step": step_id, "ok": ok, "exitCode": ec, "error": pkg_err})
        finally:
            httpd.shutdown()
            httpd.server_close()

        _emit({
            "ok": overall_ok,
            "os_profile": os_profile_id,
            "arch": guest_arch,
            "needs_reboot": needs_reboot,
            "steps": steps_report,
        }, True)
        return 0 if overall_ok else 1
    finally:
        if temp_depot_dir is not None:
            shutil.rmtree(temp_depot_dir, ignore_errors=True)


def cmd_wait_ready(args: argparse.Namespace) -> int:
    deadline = time.monotonic() + args.timeout
    last_err = "No VM session yet"
    while time.monotonic() < deadline:
        try:
            diag_dir = resolve_vm_diag_dir(args.diag_dir, args.diag_root, args.vm)
            remaining = max(1.0, deadline - time.monotonic())
            if _is_windows_guest_session(diag_dir):
                resp = send_diag_request(diag_dir, {"Action": "windows-agent-state"}, timeout=min(10.0, remaining))
                if not resp.get("Error") and resp.get("Connected"):
                    _emit({"ready": True, "diagDir": str(diag_dir), "status": resp}, True)
                    return 0
                last_err = str(resp.get("Error") or "Windows Guest Agent not connected")
            else:
                resp = send_diag_request(diag_dir, {"Action": "status-probe"}, timeout=min(10.0, remaining))
                if not resp.get("Error"):
                    _emit({"ready": True, "diagDir": str(diag_dir), "status": resp}, True)
                    return 0
                last_err = str(resp.get("Error"))
        except VagCtlError as exc:
            last_err = str(exc)
        time.sleep(args.poll_interval)
    raise VagCtlError(f"VM did not become ready within {args.timeout:.1f}s (last error: {last_err})")


def cmd_logs(args: argparse.Namespace) -> int:
    bundle = Path(args.vm_bundle).resolve()
    leaf = "com1.log" if args.which == "com1" else "session.log"
    log_fp = bundle / "State" / leaf
    if not log_fp.is_file():
        raise VagCtlError(f"Log file not found: {log_fp}")
    try:
        text = log_fp.read_text(encoding="utf-8", errors="replace")
    except OSError as exc:
        raise VagCtlError(f"Failed to read log file {log_fp}: {exc}") from exc
    if args.tail and args.tail > 0:
        lines = text.splitlines()
        text = "\n".join(lines[-args.tail:]) + ("\n" if lines else "")
    sys.stdout.write(text)
    return 0


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        prog="vag-ctl.py",
        description="Multi-VM Channel A diagnostics & control CLI for Virtual Aero Glass.",
    )
    p.add_argument(
        "--diag-root",
        type=Path,
        default=DEFAULT_DIAG_ROOT,
        help=f"Host app --guest-diagnostics-root directory (default: {DEFAULT_DIAG_ROOT})",
    )
    p.add_argument(
        "--diag-dir",
        type=Path,
        default=None,
        help="Explicit single-VM diagnostics directory override (takes precedence over --diag-root/--vm)",
    )
    p.add_argument(
        "--vm",
        default=os.environ.get("VAG_VM"),
        help="Target VM identifier, directory prefix, or name under --diag-root",
    )
    p.add_argument(
        "--timeout",
        type=float,
        default=30.0,
        help="Request observation timeout in seconds (default: 30)",
    )
    p.add_argument("--json", action="store_true", help="Emit JSON output where applicable")

    sub = p.add_subparsers(dest="command", required=True)

    sp = sub.add_parser("list", help="List active VM sessions under --diag-root")
    sp.set_defaults(func=cmd_list)

    sp = sub.add_parser("status", help="Run read-only status-probe")
    sp.set_defaults(func=lambda a: cmd_simple_action(a, {"Action": "status-probe"}))

    sp = sub.add_parser("agent-state", help="Query Windows COM2 guest agent diagnostic state")
    sp.set_defaults(func=lambda a: cmd_simple_action(a, {"Action": "windows-agent-state"}))

    sp = sub.add_parser("capture", help="Capture Metal framebuffer PNG")
    sp.add_argument("output", help="Destination PNG file path")
    sp.set_defaults(func=cmd_capture)

    sp = sub.add_parser("click", help="Move absolute pointer and click")
    sp.add_argument("x", help="X coordinate (0.0..1.0 decimal fraction, 0..32767 raw int, or pixel with --pixels)")
    sp.add_argument("y", help="Y coordinate")
    sp.add_argument("--button", choices=("left", "right", "middle"), default="left")
    sp.add_argument("--double", action="store_true")
    sp.add_argument("--pixels", help="Screen resolution WxH to convert pixel coords (e.g. 1280x800)")
    sp.add_argument("--focus", action="store_true", help="Bring VM window to foreground (AVOID in automation; ignored under --background)")
    sp.set_defaults(func=cmd_click)

    sp = sub.add_parser("key", help="Send QKeyCode key combo (e.g. alt+f4, win+r, ret)")
    sp.add_argument("combo")
    sp.add_argument("--focus", action="store_true", help="Bring VM window to foreground (AVOID in automation; ignored under --background)")
    sp.set_defaults(func=cmd_key)

    sp = sub.add_parser("type", help="Type ASCII text via timed USB HID keyboard events")
    sp.add_argument("text")
    sp.add_argument("--enter", action="store_true", help="Press Enter after typing text")
    sp.add_argument("--focus", action="store_true", help="Bring VM window to foreground (AVOID in automation; ignored under --background)")
    sp.set_defaults(func=cmd_type)

    sp = sub.add_parser("input-json", help="Send raw QEMU input events JSON array")
    sp.add_argument("events_json")
    sp.set_defaults(func=cmd_input_json)

    sp = sub.add_parser("insert-disc", help="Hot-mount ISO into media slot 0..3")
    sp.add_argument("path")
    sp.add_argument("--slot", type=int, choices=(0, 1, 2, 3), default=0)
    sp.set_defaults(func=cmd_insert_disc)

    sp = sub.add_parser("eject-disc", help="Eject ISO from media slot 0..3")
    sp.add_argument("--slot", type=int, choices=(0, 1, 2, 3), default=0)
    sp.set_defaults(func=cmd_eject_disc)

    sp = sub.add_parser("inspect", help="Read-only emulator hardware inspection")
    sp.add_argument("component", choices=INSPECT_COMPONENTS)
    sp.set_defaults(func=lambda a: cmd_simple_action(a, {"Action": "inspect-hardware", "Component": a.component}))

    sp = sub.add_parser("display-mode", help="Switch host view display mode")
    sp.add_argument("mode", choices=("space", "retina", "scaled"))
    sp.set_defaults(func=lambda a: cmd_simple_action(a, {"Action": "display-mode", "Mode": a.mode}))

    sp = sub.add_parser("display-state", help="Query display checkmarks/geometry")
    sp.set_defaults(func=lambda a: cmd_simple_action(a, {"Action": "display-state"}))

    sp = sub.add_parser("cursor-state", help="Query native cursor snapshot")
    sp.set_defaults(func=lambda a: cmd_simple_action(a, {"Action": "cursor-state"}))

    sp = sub.add_parser("guest-processes", help="List guest processes (read-only)")
    sp.set_defaults(func=lambda a: cmd_simple_action(a, {"Action": "guest-processes"}))

    sp = sub.add_parser("exec", help="Execute a guest program or Windows COM2 command via Channel A")
    sp.add_argument("--private-stdin-file", help="Path to file staged as 0600 Input.bin (POSIX QGA only)")
    sp.add_argument("--windows", action="store_true", help="Force Windows COM2 windows-exec action")
    sp.add_argument("--elevated", action="store_true", help="Run elevated via VAGGuestAgentService (Windows Dev Harness)")
    sp.add_argument("--cwd", default=None, help="Working directory inside Windows guest")
    sp.add_argument("--shell", action="store_true", help="Run Windows command via cmd.exe /c (default on Windows)")
    sp.add_argument("--no-shell", action="store_true", help="Run Windows executable directly without cmd.exe /c")
    sp.add_argument("--raw", action="store_true", help="Write guest Stdout/Stderr raw instead of JSON envelope")
    sp.add_argument("program", help="Guest executable path or Windows shell command")
    sp.add_argument("program_args", nargs=argparse.REMAINDER, help="Program arguments")
    sp.set_defaults(func=cmd_exec)

    sp = sub.add_parser("stage-http", help="Download a file inside Windows guest via COM2 WinHTTP + SHA-256")
    sp.add_argument("url", help="HTTP/HTTPS URL reachable from guest (e.g. http://10.0.2.2:18765/...)")
    sp.add_argument("dest", help="Absolute destination file path inside Windows guest")
    sp.add_argument("--sha256", default=None, help="Optional expected lowercase SHA-256 hex digest")
    sp.set_defaults(func=cmd_stage_http)

    sp = sub.add_parser("events", help="Query Windows Event Log entries over COM2 Dev Harness")
    sp.add_argument("--log", default="System", help="Event log name (default: System)")
    sp.add_argument("--max-count", type=int, default=20, help="Max events to return (1..100, default: 20)")
    sp.set_defaults(func=cmd_events)

    sp = sub.add_parser("install-driver", help="Install a Windows driver INF (+ optional cert) over COM2 Dev Harness")
    sp.add_argument("inf", help="Absolute path to driver .inf inside Windows guest")
    sp.add_argument("--cert", default=None, help="Optional .cer certificate path inside Windows guest")
    sp.add_argument("--no-elevated", action="store_true", help="Do not elevate via VAGGuestAgentService")
    sp.set_defaults(func=cmd_install_driver)

    sp = sub.add_parser("provision", help="Provision Windows guest from local Offline Depot over COM2 + local HTTP")
    sp.add_argument("--depot-root", type=Path, default=None, help="Local depot root directory (or set VAG_DEPOT_ROOT)")
    sp.add_argument("--profile", default="", help="Comma-separated depot profiles (e.g. lab-freeze,tier1-win10)")
    sp.add_argument("--kb-stages", default="", help="Comma-separated KB stages (kb-core,kb-pu,kb-rollup)")
    sp.add_argument("--kbs", default="", help="Comma-separated explicit KB ids")
    sp.add_argument("--pkgs", default="", help="Comma-separated explicit package ids")
    sp.add_argument("--os", default=None, help="Override OS profile id (auto-detected from GuestOSBuild)")
    sp.add_argument("--arch", choices=("x86", "x64"), default=None, help="Override guest arch (auto-detected)")
    sp.add_argument("--build", type=int, default=None, help="Override guest NT build (auto-detected)")
    sp.add_argument("--lang", default="chs", help="Language code for XP hotfixes (default: chs)")
    sp.add_argument("--bind", default="127.0.0.1", help="Ephemeral depot HTTP bind address (default: 127.0.0.1)")
    sp.add_argument("--port", type=int, default=0, help="Ephemeral depot HTTP port (0 = auto, default: 0)")
    sp.add_argument("--dry-run", action="store_true", help="Print resolved plan and depot readiness without modifying guest")
    sp.add_argument("--force", action="store_true", help="Ignore existing guest receipts and reinstall")
    sp.set_defaults(func=cmd_provision)

    sp = sub.add_parser("shutdown", help="Invoke clean app guest shutdown")
    sp.set_defaults(func=lambda a: cmd_simple_action(a, {"Action": "shutdown-vm"}))

    sp = sub.add_parser("force-stop", help="Force-stop VM (requires app dev flag)")
    sp.set_defaults(func=lambda a: cmd_simple_action(a, {"Action": "force-stop-vm"}))

    sp = sub.add_parser("wait-ready", help="Wait for Session.json and healthy status-probe")
    sp.add_argument("--poll-interval", type=float, default=0.5)
    sp.set_defaults(func=cmd_wait_ready)

    sp = sub.add_parser("logs", help="Read VM bundle State/{com1,session}.log")
    sp.add_argument("--vm-bundle", required=True, help="Path to *.vintelmac / VM bundle")
    sp.add_argument("--which", choices=("com1", "session"), default="com1")
    sp.add_argument("--tail", type=int, default=0)
    sp.set_defaults(func=cmd_logs)

    return p


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return int(args.func(args))
    except VagCtlError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
