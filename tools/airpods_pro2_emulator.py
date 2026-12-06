#!/usr/bin/env python3
"""Permanent, CLI-driven AirPods Pro 2 Mock/Emulator for bsdbluezd E2E testing.

Uses BlueZ D-Bus + PipeWire 1.6.12 (`bluez5` with AAC, SBC, mSBC, CVSD codecs)
on Linux (`asrock`) to emulate an AirPods Pro 2 headset/sink+HFP unit against
FreeBSD `bsdbluezd` (`flowx13`), without ever altering desktop default sinks/sources.
"""

from __future__ import annotations

import argparse
from array import array
import atexit
import json
import math
import os
from pathlib import Path
import re
import signal
import statistics
import struct
import subprocess
import sys
import time
from typing import Any
import wave

# Optional runtime dependencies (not required for pure-Python analyze-pcm / unit tests)
try:
    import dbus
    import dbus.mainloop.glib
    import dbus.service
    from gi.repository import GLib

    try:
        from gi.repository import GLibUnix
    except ImportError:
        GLibUnix = None

    HAS_DBUS_GLIB = True
except ImportError:
    dbus = None  # type: ignore[assignment]
    GLib = None  # type: ignore[assignment]
    GLibUnix = None  # type: ignore[assignment]
    HAS_DBUS_GLIB = False


BLUEZ_SERVICE = "org.bluez"
ADAPTER_IFACE = "org.bluez.Adapter1"
DEVICE_IFACE = "org.bluez.Device1"
AGENT_MANAGER_IFACE = "org.bluez.AgentManager1"
AGENT_IFACE = "org.bluez.Agent1"
MEDIA_TRANSPORT_IFACE = "org.bluez.MediaTransport1"
OBJECT_MANAGER_IFACE = "org.freedesktop.DBus.ObjectManager"
PROPS_IFACE = "org.freedesktop.DBus.Properties"

DEFAULT_ADAPTER = "hci0"
DEFAULT_ALIAS = "AirPods Pro 2 (Mock)"
AGENT_PATH = "/org/airpods_emulator/agent"

A2DP_SINK_UUID = "0000110b-0000-1000-8000-00805f9b34fb"
A2DP_SOURCE_UUID = "0000110a-0000-1000-8000-00805f9b34fb"
HFP_HF_UUID = "0000111e-0000-1000-8000-00805f9b34fb"
HFP_AG_UUID = "0000111f-0000-1000-8000-00805f9b34fb"
HSP_HS_UUID = "00001108-0000-1000-8000-00805f9b34fb"

SAMPLE_FORMAT_SPECS: dict[str, tuple[str, int, float]] = {
    # fmt: (struct_code, bytes_per_sample, full_scale)
    "s16le": ("<h", 2, 32768.0),
    "s32le": ("<i", 4, 2147483648.0),
    "u8": ("B", 1, 128.0),
    "f32le": ("<f", 4, 1.0),
}


def normalize_mac(mac: str) -> str:
    """Normalize a Bluetooth MAC address to uppercase colon-separated form."""
    cleaned = re.sub(r"[^0-9a-fA-F]", "", mac)
    if len(cleaned) != 12:
        raise ValueError(f"Invalid Bluetooth MAC address: {mac!r}")
    return ":".join(cleaned[i : i + 2].upper() for i in range(0, 12, 2))


def mac_to_underscore(mac: str) -> str:
    """Convert MAC address to BlueZ/PipeWire underscore representation."""
    return normalize_mac(mac).replace(":", "_")


def adapter_object_path(adapter: str = DEFAULT_ADAPTER) -> str:
    """Return BlueZ D-Bus object path for the given adapter name."""
    if adapter.startswith("/org/bluez/"):
        return adapter
    return f"/org/bluez/{adapter}"


def device_object_path(mac: str, adapter: str = DEFAULT_ADAPTER) -> str:
    """Return BlueZ D-Bus object path for the given peer MAC address."""
    return f"{adapter_object_path(adapter)}/dev_{mac_to_underscore(mac)}"


def is_bluez_node_name(name: str) -> bool:
    """Verify that a PipeWire/PulseAudio node name is a BlueZ node."""
    return name.startswith(("bluez_input.", "bluez_output.", "bluez_source.", "bluez_sink."))


def ensure_bluez_node(name: str, allow_non_bluez: bool = False) -> None:
    """Safety guard: refuse non-BlueZ nodes unless explicitly overridden."""
    if not allow_non_bluez and not is_bluez_node_name(name):
        raise RuntimeError(
            f"Safety block: refusing non-BlueZ PipeWire node {name!r} "
            "(desktop default sink/source must never be touched; pass --allow-non-bluez only if intended)"
        )


def _run_cmd(cmd: list[str], timeout: float = 10.0) -> subprocess.CompletedProcess[str]:
    """Run a subprocess capturing stdout/stderr as UTF-8 text."""
    return subprocess.run(
        cmd,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        timeout=timeout,
        check=False,
    )


def pactl_json(args: list[str]) -> Any:
    """Invoke `pactl --format=json ...` and parse its JSON response."""
    res = _run_cmd(["pactl", "--format=json", *args], timeout=10.0)
    if res.returncode != 0:
        raise RuntimeError(f"pactl {' '.join(args)} failed ({res.returncode}): {res.stderr.strip()}")
    return json.loads(res.stdout or "[]")


def pw_dump_json() -> list[dict[str, Any]]:
    """Invoke `pw-dump` and return parsed PipeWire objects, or [] if unavailable."""
    try:
        res = _run_cmd(["pw-dump"], timeout=10.0)
    except OSError:
        return []
    if res.returncode != 0 or not res.stdout.strip():
        return []
    try:
        data = json.loads(res.stdout)
        return data if isinstance(data, list) else []
    except json.JSONDecodeError:
        return []


def get_default_sink_and_source() -> tuple[str, str]:
    """Return current PipeWire/PulseAudio default sink and source names."""
    sink_res = _run_cmd(["pactl", "get-default-sink"], timeout=5.0)
    source_res = _run_cmd(["pactl", "get-default-source"], timeout=5.0)
    return sink_res.stdout.strip(), source_res.stdout.strip()


def _verify_desktop_defaults(baseline: tuple[str, str]) -> bool:
    """Verify desktop default sink/source did not drift to a BlueZ node."""
    cur = get_default_sink_and_source()
    for label, name in (("sink", cur[0]), ("source", cur[1])):
        if is_bluez_node_name(name) and name not in baseline:
            raise RuntimeError(
                f"Safety violation: desktop default {label} changed to BlueZ node {name!r} "
                f"(baseline was {baseline!r})"
            )
    return cur == baseline


def _collect_pw_bluez_nodes_and_ports(
    pw_objects: list[dict[str, Any]],
) -> dict[str, dict[str, Any]]:
    """Index PipeWire BlueZ nodes and their input/output port names from `pw-dump`."""
    nodes_by_id: dict[int, dict[str, Any]] = {}
    ports_by_node_id: dict[int, dict[str, list[str]]] = {}

    for obj in pw_objects:
        if obj.get("type") == "PipeWire:Interface:Node":
            nid = obj.get("id")
            props = (obj.get("info") or {}).get("props") or {}
            nname = str(props.get("node.name", ""))
            if isinstance(nid, int) and nname.startswith(("bluez_input.", "bluez_output.", "bluez_source.", "bluez_sink.")):
                nodes_by_id[nid] = {
                    "node_id": nid,
                    "name": nname,
                    "media_class": str(props.get("media.class", "")),
                    "profile": props.get("api.bluez5.profile"),
                    "codec": props.get("api.bluez5.codec"),
                    "state": (obj.get("info") or {}).get("state"),
                }
        elif obj.get("type") == "PipeWire:Interface:Port":
            props = (obj.get("info") or {}).get("props") or {}
            nid = props.get("node.id")
            pname = props.get("port.name")
            direction = props.get("port.direction")
            if isinstance(nid, int) and pname and direction in ("in", "out"):
                bucket = ports_by_node_id.setdefault(nid, {"in": [], "out": []})
                bucket[direction].append(str(pname))

    by_name: dict[str, dict[str, Any]] = {}
    for nid, info in nodes_by_id.items():
        nname = info["name"]
        ports = ports_by_node_id.get(nid, {"in": [], "out": []})
        info["input_ports"] = [f"{nname}:{p}" for p in sorted(ports["in"])]
        info["output_ports"] = [f"{nname}:{p}" for p in sorted(ports["out"])]
        by_name[nname] = info
    return by_name


def discover_pipewire_bluez_state(peer_mac: str | None = None) -> dict[str, Any]:
    """Inspect PipeWire BlueZ cards, profiles, codecs, sources, and sinks."""
    mac_under = mac_to_underscore(peer_mac) if peer_mac else None
    cards = pactl_json(["list", "cards"])
    sources = pactl_json(["list", "sources"])
    sinks = pactl_json(["list", "sinks"])
    try:
        sink_inputs = pactl_json(["list", "sink-inputs"])
    except Exception:
        sink_inputs = []
    try:
        source_outputs = pactl_json(["list", "source-outputs"])
    except Exception:
        source_outputs = []
    pw_bluez_nodes = _collect_pw_bluez_nodes_and_ports(pw_dump_json())

    matched_cards: list[dict[str, Any]] = []
    for card in cards:
        cname = str(card.get("name", ""))
        if not cname.startswith("bluez_card."):
            continue
        if mac_under and cname != f"bluez_card.{mac_under}":
            continue
        props = card.get("properties", {}) or {}
        profiles = card.get("profiles", {}) or {}
        avail_profiles = [
            pname for pname, pinfo in profiles.items() if isinstance(pinfo, dict) and pinfo.get("available", True)
        ]
        matched_cards.append(
            {
                "name": cname,
                "active_profile": card.get("active_profile"),
                "available_profiles": avail_profiles,
                "all_profiles": list(profiles.keys()),
                "address": props.get("api.bluez5.address") or props.get("device.string"),
                "codec": props.get("api.bluez5.codec") or _infer_codec_from_profile(card.get("active_profile")),
                "description": props.get("device.description"),
            }
        )

    bluez_sources: list[dict[str, Any]] = []
    for src in sources:
        sname = str(src.get("name", ""))
        if not sname.startswith(("bluez_input.", "bluez_source.")):
            continue
        if mac_under and mac_under not in sname:
            continue
        props = src.get("properties", {}) or {}
        pw_meta = pw_bluez_nodes.get(sname, {})
        bluez_sources.append(
            {
                "name": sname,
                "kind": "source",
                "state": src.get("state"),
                "sample_spec": src.get("sample_specification"),
                "channel_map": src.get("channel_map"),
                "profile": props.get("api.bluez5.profile") or pw_meta.get("profile"),
                "codec": props.get("api.bluez5.codec") or pw_meta.get("codec"),
                "output_ports": pw_meta.get("output_ports", []),
            }
        )

    # PipeWire 1.6.12 exposes A2DP Sink input streams (`bluez_input.<MAC>.<id>`)
    # as `Stream/Output/Audio` sink-inputs rather than `Audio/Source` devices.
    seen_source_names = {s["name"] for s in bluez_sources}
    for si in sink_inputs:
        props = si.get("properties", {}) or {}
        sname = str(props.get("node.name", ""))
        if not sname.startswith(("bluez_input.", "bluez_source.")):
            continue
        if mac_under and mac_under not in sname:
            continue
        if sname in seen_source_names:
            continue
        seen_source_names.add(sname)
        pw_meta = pw_bluez_nodes.get(sname, {})
        bluez_sources.append(
            {
                "name": sname,
                "kind": "sink-input",
                "sink_input_index": si.get("index"),
                "state": "RUNNING" if not si.get("corked", False) else "CORKED",
                "sample_spec": si.get("sample_specification"),
                "channel_map": si.get("channel_map"),
                "profile": props.get("api.bluez5.profile") or pw_meta.get("profile"),
                "codec": props.get("api.bluez5.codec") or pw_meta.get("codec"),
                "output_ports": pw_meta.get("output_ports", []),
            }
        )
    for sname, pw_meta in pw_bluez_nodes.items():
        if not sname.startswith(("bluez_input.", "bluez_source.")):
            continue
        if mac_under and mac_under not in sname:
            continue
        if sname in seen_source_names:
            continue
        seen_source_names.add(sname)
        bluez_sources.append(
            {
                "name": sname,
                "kind": "sink-input" if pw_meta.get("media_class", "").startswith("Stream/") else "source",
                "node_id": pw_meta.get("node_id"),
                "state": pw_meta.get("state"),
                "profile": pw_meta.get("profile"),
                "codec": pw_meta.get("codec"),
                "output_ports": pw_meta.get("output_ports", []),
            }
        )

    bluez_sinks: list[dict[str, Any]] = []
    for snk in sinks:
        sname = str(snk.get("name", ""))
        if not sname.startswith(("bluez_output.", "bluez_sink.")):
            continue
        if mac_under and mac_under not in sname:
            continue
        props = snk.get("properties", {}) or {}
        pw_meta = pw_bluez_nodes.get(sname, {})
        bluez_sinks.append(
            {
                "name": sname,
                "kind": "sink",
                "state": snk.get("state"),
                "sample_spec": snk.get("sample_specification"),
                "channel_map": snk.get("channel_map"),
                "profile": props.get("api.bluez5.profile") or pw_meta.get("profile"),
                "codec": props.get("api.bluez5.codec") or pw_meta.get("codec"),
                "input_ports": pw_meta.get("input_ports", []),
            }
        )

    # PipeWire 1.6.12 exposes HFP uplink (`bluez_output.<MAC>.<id>`) as a
    # `Stream/Input/Audio` node (`pw-dump` / `pactl list source-outputs`) rather
    # than an `Audio/Sink`. Prefer `Audio/Sink` above when both exist.
    seen_sink_names = {s["name"] for s in bluez_sinks}
    so_by_name: dict[str, dict[str, Any]] = {}
    for so in source_outputs:
        props = so.get("properties", {}) or {}
        sname = str(props.get("node.name", ""))
        if sname.startswith(("bluez_output.", "bluez_sink.")):
            so_by_name[sname] = so

    for sname, pw_meta in pw_bluez_nodes.items():
        if not sname.startswith(("bluez_output.", "bluez_sink.")):
            continue
        if mac_under and mac_under not in sname:
            continue
        if sname in seen_sink_names:
            continue
        seen_sink_names.add(sname)
        so = so_by_name.get(sname, {})
        bluez_sinks.append(
            {
                "name": sname,
                "kind": "stream-input",
                "node_id": pw_meta.get("node_id"),
                "source_output_index": so.get("index"),
                "media_class": pw_meta.get("media_class"),
                "state": pw_meta.get("state"),
                "sample_spec": so.get("sample_specification"),
                "channel_map": so.get("channel_map"),
                "profile": pw_meta.get("profile"),
                "codec": pw_meta.get("codec"),
                "input_ports": pw_meta.get("input_ports", []),
            }
        )

    for sname, so in so_by_name.items():
        if mac_under and mac_under not in sname:
            continue
        if sname in seen_sink_names:
            continue
        seen_sink_names.add(sname)
        props = so.get("properties", {}) or {}
        bluez_sinks.append(
            {
                "name": sname,
                "kind": "stream-input",
                "source_output_index": so.get("index"),
                "media_class": props.get("media.class", "Stream/Input/Audio"),
                "state": "RUNNING" if not so.get("corked", False) else "CORKED",
                "sample_spec": so.get("sample_specification"),
                "channel_map": so.get("channel_map"),
                "profile": props.get("api.bluez5.profile"),
                "codec": props.get("api.bluez5.codec"),
                "input_ports": [],
            }
        )

    return {
        "cards": matched_cards,
        "sources": bluez_sources,
        "sinks": bluez_sinks,
    }


def _infer_codec_from_profile(profile: str | None) -> str | None:
    """Infer codec label from PipeWire card profile name when available."""
    if not profile:
        return None
    for codec in ("aac", "sbc_xq", "sbc", "msbc", "cvsd", "ldac", "aptx_hd", "aptx", "lc3", "opus"):
        if codec in profile.lower():
            return codec
    return None


def resolve_bluez_node_info(
    kind: str,
    explicit_node: str | None = None,
    peer_mac: str | None = None,
    allow_non_bluez: bool = False,
) -> dict[str, Any]:
    """Resolve a BlueZ PipeWire source/sink node metadata dict safely."""
    pw_state = discover_pipewire_bluez_state(peer_mac=peer_mac)
    candidates = pw_state["sources"] if kind == "source" else pw_state["sinks"]
    if explicit_node:
        ensure_bluez_node(explicit_node, allow_non_bluez=allow_non_bluez)
        for item in candidates:
            if item["name"] == explicit_node:
                return dict(item)
        return {"name": explicit_node, "kind": kind}

    if not candidates:
        target = f"peer {normalize_mac(peer_mac)}" if peer_mac else "any BlueZ peer"
        raise RuntimeError(
            f"No PipeWire bluez_{'input' if kind == 'source' else 'output'} node found for {target}. "
            f"Available cards: {pw_state['cards']}"
        )
    # Prefer non-monitor nodes and active/running nodes
    for item in candidates:
        if not item["name"].endswith(".monitor"):
            return dict(item)
    return dict(candidates[0])


def resolve_bluez_node(
    kind: str,
    explicit_node: str | None = None,
    peer_mac: str | None = None,
    allow_non_bluez: bool = False,
) -> str:
    """Resolve a BlueZ PipeWire source or sink node name safely."""
    return str(
        resolve_bluez_node_info(
            kind=kind,
            explicit_node=explicit_node,
            peer_mac=peer_mac,
            allow_non_bluez=allow_non_bluez,
        )["name"]
    )


# ---------------------------------------------------------------------------
# Pure-Python Stdlib DSP & PCM Synthesis / Analysis
# ---------------------------------------------------------------------------


def generate_pcm_sine(
    freq_hz: float,
    sample_rate: int,
    duration_sec: float,
    amplitude: float = 0.5,
    channels: int = 1,
    sample_format: str = "s16le",
    right_freq_hz: float | None = None,
) -> bytes:
    """Synthesize interleaved raw PCM sine wave (mono or stereo with optional R freq)."""
    if sample_rate <= 0:
        raise ValueError("sample_rate must be positive")
    if duration_sec < 0:
        raise ValueError("duration_sec must be non-negative")
    if not (0.0 <= amplitude <= 1.0):
        raise ValueError("amplitude must be between 0.0 and 1.0")
    if channels < 1:
        raise ValueError("channels must be >= 1")
    if sample_format not in SAMPLE_FORMAT_SPECS:
        raise ValueError(f"Unsupported sample_format: {sample_format!r}")
    nyquist = sample_rate / 2.0
    if not (0.0 < freq_hz < nyquist):
        raise ValueError(f"freq_hz ({freq_hz}) must satisfy 0 < freq < sample_rate/2 ({nyquist})")
    if right_freq_hz is not None and not (0.0 < right_freq_hz < nyquist):
        raise ValueError(f"right_freq_hz ({right_freq_hz}) must satisfy 0 < freq < sample_rate/2 ({nyquist})")

    total_frames = int(round(sample_rate * duration_sec))
    if total_frames == 0:
        return b""

    fmt_code, _, full_scale = SAMPLE_FORMAT_SPECS[sample_format]
    two_pi_f_l = 2.0 * math.pi * freq_hz / float(sample_rate)
    two_pi_f_r = 2.0 * math.pi * (right_freq_hz if right_freq_hz is not None else freq_hz) / float(sample_rate)

    if sample_format == "s16le":
        buf = array("h")
        scale = amplitude * 32767.0
        if channels == 1:
            for n in range(total_frames):
                buf.append(int(round(scale * math.sin(two_pi_f_l * n))))
        elif channels == 2:
            for n in range(total_frames):
                buf.append(int(round(scale * math.sin(two_pi_f_l * n))))
                buf.append(int(round(scale * math.sin(two_pi_f_r * n))))
        else:
            for n in range(total_frames):
                val = int(round(scale * math.sin(two_pi_f_l * n)))
                for _ in range(channels):
                    buf.append(val)
        if sys.byteorder != "little":
            buf.byteswap()
        return buf.tobytes()

    out = bytearray()
    packer = struct.Struct(fmt_code)
    for n in range(total_frames):
        for ch in range(channels):
            omega = two_pi_f_r if (ch == 1 and right_freq_hz is not None) else two_pi_f_l
            sample = amplitude * math.sin(omega * n)
            if sample_format == "f32le":
                out.extend(packer.pack(sample))
            elif sample_format == "u8":
                val = max(0, min(255, int(round((sample * 127.0) + 128.0))))
                out.extend(packer.pack(val))
            elif sample_format == "s32le":
                val = max(-2147483648, min(2147483647, int(round(sample * 2147483647.0))))
                out.extend(packer.pack(val))
    return bytes(out)


def write_wav_file(
    path: str | Path,
    pcm_data: bytes,
    sample_rate: int,
    channels: int,
    sample_width: int = 2,
    sample_format: str = "s16le",
) -> None:
    """Write raw little-endian integer PCM bytes into a standard WAV container."""
    if sample_format == "f32le":
        raise ValueError("WAV output does not support IEEE float f32le; use s16le/s32le/u8 or --save-raw")
    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(channels)
        wf.setsampwidth(sample_width)
        wf.setframerate(sample_rate)
        wf.writeframes(pcm_data)


def load_pcm_input(
    path: str | Path,
    sample_rate: int = 48000,
    channels: int = 2,
    sample_format: str = "s16le",
) -> tuple[list[list[float]], int, int, str]:
    """Load WAV or raw PCM file and return (per_channel_floats, rate, channels, fmt)."""
    p = Path(path)
    raw_header = p.read_bytes()
    if len(raw_header) >= 12 and raw_header[:4] == b"RIFF" and raw_header[8:12] == b"WAVE":
        with wave.open(str(p), "rb") as wf:
            ch = wf.getnchannels()
            sw = wf.getsampwidth()
            sr = wf.getframerate()
            frames = wf.readframes(wf.getnframes())
        fmt_map = {1: "u8", 2: "s16le", 3: "s24le", 4: "s32le"}
        if sw not in fmt_map:
            raise ValueError(f"Unsupported WAV sample width: {sw} bytes")
        fmt = fmt_map[sw]
        return decode_pcm_bytes(frames, channels=ch, sample_format=fmt), sr, ch, fmt

    return decode_pcm_bytes(raw_header, channels=channels, sample_format=sample_format), sample_rate, channels, sample_format


def decode_pcm_bytes(data: bytes, channels: int, sample_format: str = "s16le") -> list[list[float]]:
    """Decode raw interleaved PCM bytes into per-channel float lists in [-1.0, 1.0]."""
    if channels < 1:
        raise ValueError("channels must be >= 1")

    if sample_format == "s24le":
        stride = 3 * channels
        usable = (len(data) // stride) * stride
        per_ch: list[list[float]] = [[] for _ in range(channels)]
        mv = memoryview(data[:usable])
        frame_idx = 0
        for i in range(0, usable, 3):
            b0, b1, b2 = mv[i], mv[i + 1], mv[i + 2]
            val = b0 | (b1 << 8) | (b2 << 16)
            if val & 0x800000:
                val -= 0x1000000
            per_ch[frame_idx % channels].append(val / 8388608.0)
            frame_idx += 1
        return per_ch

    if sample_format not in SAMPLE_FORMAT_SPECS:
        raise ValueError(f"Unsupported sample_format: {sample_format!r}")

    fmt_code, bps, full_scale = SAMPLE_FORMAT_SPECS[sample_format]
    frame_bytes = bps * channels
    usable = (len(data) // frame_bytes) * frame_bytes
    if usable == 0:
        return [[] for _ in range(channels)]

    if sample_format == "s16le":
        arr = array("h")
        arr.frombytes(data[:usable])
        if sys.byteorder != "little":
            arr.byteswap()
        if channels == 1:
            return [[s / 32768.0 for s in arr]]
        return [[arr[i] / 32768.0 for i in range(ch, len(arr), channels)] for ch in range(channels)]

    per_ch = [[] for _ in range(channels)]
    unpack_iter = struct.iter_unpack(fmt_code, data[:usable])
    for idx, (val,) in enumerate(unpack_iter):
        if sample_format == "u8":
            norm = (val - 128.0) / 128.0
        elif sample_format == "f32le":
            norm = float(val)
        else:
            norm = float(val) / full_scale
        per_ch[idx % channels].append(norm)
    return per_ch


def _hann_window(n: int) -> list[float]:
    """Generate a Hann window of length n."""
    if n <= 1:
        return [1.0] * n
    factor = 2.0 * math.pi / (n - 1)
    return [0.5 * (1.0 - math.cos(factor * i)) for i in range(n)]


def _blackman_harris_window(n: int) -> list[float]:
    """Generate a 4-term Blackman-Harris window (-92 dB sidelobes) of length n."""
    if n <= 1:
        return [1.0] * n
    a0, a1, a2, a3 = 0.35875, 0.48829, 0.14128, 0.01168
    factor = 2.0 * math.pi / (n - 1)
    return [
        a0 - a1 * math.cos(factor * i) + a2 * math.cos(2.0 * factor * i) - a3 * math.cos(3.0 * factor * i)
        for i in range(n)
    ]


def goertzel_power(
    samples: list[float],
    sample_rate: int,
    target_freq_hz: float,
    apply_hann: bool = True,
) -> float:
    """Compute normalized Goertzel tone power (amplitude^2 / 4 scale) at target_freq_hz."""
    n = len(samples)
    if n == 0 or sample_rate <= 0 or target_freq_hz <= 0.0 or target_freq_hz >= sample_rate * 0.5:
        return 0.0

    omega = 2.0 * math.pi * target_freq_hz / float(sample_rate)
    coeff = 2.0 * math.cos(omega)
    s_prev = 0.0
    s_prev2 = 0.0

    if apply_hann and n > 1:
        factor = 2.0 * math.pi / (n - 1)
        sum_w = 0.0
        for i, x in enumerate(samples):
            w = 0.5 * (1.0 - math.cos(factor * i))
            sum_w += w
            s = (x * w) + coeff * s_prev - s_prev2
            s_prev2 = s_prev
            s_prev = s
        norm = sum_w if sum_w > 0.0 else float(n)
    else:
        for x in samples:
            s = x + coeff * s_prev - s_prev2
            s_prev2 = s_prev
            s_prev = s
        norm = float(n)

    power = max(0.0, s_prev2 * s_prev2 + s_prev * s_prev - coeff * s_prev * s_prev2)
    # Return power normalized so a unit-amplitude sine yields ~0.25 (RMS^2 = 0.5, single-sided peak^2/4)
    return power / (norm * norm)


def _fft_radix2(real_in: list[float]) -> list[complex]:
    """Iterative radix-2 Cooley-Tukey FFT on a power-of-2 real sequence."""
    n = len(real_in)
    if n == 0 or (n & (n - 1)) != 0:
        raise ValueError(f"FFT length must be a power of 2, got {n}")

    # Bit-reversal permutation
    a = [complex(x, 0.0) for x in real_in]
    j = 0
    for i in range(1, n):
        bit = n >> 1
        while j & bit:
            j ^= bit
            bit >>= 1
        j ^= bit
        if i < j:
            a[i], a[j] = a[j], a[i]

    length = 2
    while length <= n:
        half = length >> 1
        angle = -2.0 * math.pi / length
        w_step = complex(math.cos(angle), math.sin(angle))
        for start in range(0, n, length):
            w = 1.0 + 0.0j
            for k in range(half):
                u = a[start + k]
                t = w * a[start + k + half]
                a[start + k] = u + t
                a[start + k + half] = u - t
                w *= w_step
        length <<= 1
    return a


def estimate_dominant_freq_and_snr(
    samples: list[float],
    sample_rate: int,
) -> tuple[float, float, float]:
    """Estimate (dominant_freq_hz, snr_db, noise_floor_db) for a sample buffer.

    Uses Hann-windowed radix-2 FFT for broadband peak + noise floor estimation,
    followed by fine Goertzel search around the peak for sub-Hz accuracy.
    """
    n = len(samples)
    if n < 16 or sample_rate <= 0:
        return 0.0, 0.0, -120.0

    # Remove DC offset before spectral analysis
    mean_dc = sum(samples) / float(n)
    centered = [x - mean_dc for x in samples]
    rms_sq = sum(x * x for x in centered) / float(n)
    if rms_sq < 1e-16:
        return 0.0, 0.0, -120.0

    # Choose power-of-2 FFT size (cap at 8192 for fast pure-Python runtime)
    seg_len = min(n, 8192)
    seg = centered[:seg_len]
    win = _blackman_harris_window(seg_len)
    win_energy = sum(w * w for w in win)
    windowed = [seg[i] * win[i] for i in range(seg_len)]

    n_fft = 1
    while n_fft < seg_len:
        n_fft <<= 1
    if n_fft < 2048:
        n_fft = 2048
    if len(windowed) < n_fft:
        windowed.extend([0.0] * (n_fft - len(windowed)))

    spectrum = _fft_radix2(windowed)
    half = n_fft // 2
    # Single-sided power normalized by window energy * n_fft/seg_len equivalent
    scale = 2.0 / max(win_energy, 1e-18)
    psd = [((spectrum[k].real * spectrum[k].real + spectrum[k].imag * spectrum[k].imag) * scale) for k in range(half)]

    if half <= 4:
        return 0.0, 0.0, -120.0

    # Find dominant bin excluding DC bins (k >= 2)
    k_peak = max(range(2, half - 1), key=lambda k: psd[k])
    bin_hz = float(sample_rate) / float(n_fft)

    # Parabolic interpolation on log-power for initial sub-bin estimate
    p_m1 = math.log(max(psd[k_peak - 1], 1e-24))
    p_0 = math.log(max(psd[k_peak], 1e-24))
    p_p1 = math.log(max(psd[k_peak + 1], 1e-24))
    denom = p_m1 - 2.0 * p_0 + p_p1
    delta = 0.5 * (p_m1 - p_p1) / denom if abs(denom) > 1e-12 else 0.0
    delta = max(-0.5, min(0.5, delta))
    coarse_freq = (k_peak + delta) * bin_hz

    # Fine Goertzel sweep around coarse_freq (+- 1.25 bins, then +- 1 Hz)
    search_span = max(bin_hz * 1.25, 4.0)
    low_f = max(20.0, coarse_freq - search_span)
    high_f = min(sample_rate * 0.49, coarse_freq + search_span)
    best_freq = coarse_freq
    best_gp = -1.0
    steps = 17
    for i in range(steps):
        f = low_f + (high_f - low_f) * (i / float(steps - 1))
        gp = goertzel_power(seg, sample_rate, f, apply_hann=True)
        if gp > best_gp:
            best_gp = gp
            best_freq = f
    # Ultra-fine 0.2 Hz step around best_freq
    fine_low = max(20.0, best_freq - 1.5)
    fine_high = min(sample_rate * 0.49, best_freq + 1.5)
    for i in range(16):
        f = fine_low + (fine_high - fine_low) * (i / 15.0)
        gp = goertzel_power(seg, sample_rate, f, apply_hann=True)
        if gp > best_gp:
            best_gp = gp
            best_freq = f

    # Compute signal power in Blackman-Harris main lobe vs broadband noise floor
    lobe_radius = max(4, int(math.ceil(4.0 * float(n_fft) / float(seg_len))))
    lobe_lo = max(1, k_peak - lobe_radius)
    lobe_hi = min(half - 1, k_peak + lobe_radius)
    guard_radius = lobe_radius + 2
    noise_bins = [psd[k] for k in range(2, half) if k < k_peak - guard_radius or k > k_peak + guard_radius]
    if not noise_bins:
        return best_freq, 60.0, -120.0

    median_noise_bin = statistics.median(noise_bins)
    lobe_width = lobe_hi - lobe_lo + 1
    p_lobe = sum(psd[k] for k in range(lobe_lo, lobe_hi + 1))
    # Subtract expected noise within the signal lobe
    p_sig = max(0.0, p_lobe - lobe_width * median_noise_bin)
    # Total noise power estimated robustly across all bins
    p_noise_total = sum(noise_bins) * (float(half - 2) / float(len(noise_bins)))

    if p_sig <= 1e-20:
        snr_db = 0.0
    else:
        snr_db = 10.0 * math.log10(p_sig / max(p_noise_total, 1e-24))

    # Noise floor RMS in dBFS (Parseval normalization by n_fft / seg_len)
    noise_rms_sq = p_noise_total / max(float(n_fft), 1.0)
    noise_floor_db = max(-120.0, 10.0 * math.log10(max(noise_rms_sq, 1e-12)))

    return best_freq, snr_db, noise_floor_db


def _rms_and_peak_db(samples: list[float]) -> tuple[float, float, float]:
    """Return (rms_db, peak_db, peak_linear) for a float sample list."""
    if not samples:
        return -120.0, -120.0, 0.0
    sum_sq = 0.0
    peak = 0.0
    for x in samples:
        ax = abs(x)
        if ax > peak:
            peak = ax
        sum_sq += x * x
    rms = math.sqrt(sum_sq / float(len(samples)))
    rms_db = max(-120.0, 20.0 * math.log10(max(rms, 1e-6)))
    peak_db = max(-120.0, 20.0 * math.log10(max(peak, 1e-6)))
    return rms_db, peak_db, peak


def analyze_channels(
    per_channel: list[list[float]],
    sample_rate: int,
    sample_format: str = "s16le",
    window_ms: float = 100.0,
    silence_threshold_db: float = -50.0,
    skip_ms: float = 0.0,
    expect_freq: float | None = None,
    expect_left_freq: float | None = None,
    expect_right_freq: float | None = None,
    freq_tolerance_hz: float = 25.0,
    min_rms_db: float | None = None,
    max_dropout_pct: float | None = None,
    min_snr_db: float | None = None,
) -> dict[str, Any]:
    """Analyze decoded per-channel PCM samples and produce a JSON-serializable verdict."""
    if sample_rate <= 0:
        raise ValueError("sample_rate must be positive")
    if window_ms <= 0.0:
        raise ValueError("window_ms must be positive")
    if skip_ms < 0.0:
        raise ValueError("skip_ms must be non-negative")
    if freq_tolerance_hz < 0.0:
        raise ValueError("freq_tolerance_hz must be non-negative")
    if max_dropout_pct is not None and not (0.0 <= max_dropout_pct <= 100.0):
        raise ValueError("max_dropout_pct must be between 0.0 and 100.0")

    channels = len(per_channel)
    if channels == 0 or not per_channel[0]:
        raise ValueError("No audio frames available to analyze")

    if skip_ms > 0.0:
        skip_frames = int(round(sample_rate * skip_ms / 1000.0))
        min_len = min(len(ch) for ch in per_channel)
        if skip_frames >= min_len:
            raise ValueError("skip_ms exceeds audio duration")
        per_channel = [ch[skip_frames:] for ch in per_channel]

    total_frames = min(len(ch) for ch in per_channel)
    per_channel = [ch[:total_frames] for ch in per_channel]
    duration_sec = total_frames / float(sample_rate)

    win_frames = max(1, int(round(sample_rate * window_ms / 1000.0)))
    windows: list[dict[str, Any]] = []
    combined_dropout_count = 0

    start = 0
    win_idx = 0
    while start < total_frames:
        end = min(total_frames, start + win_frames)
        # Skip tiny trailing sliver (< 25% of window) unless it's the only window
        if win_idx > 0 and (end - start) < max(1, win_frames // 4):
            break
        all_win_samples: list[float] = []
        ch_rms_dbs: list[float] = []
        for ch_idx in range(channels):
            seg = per_channel[ch_idx][start:end]
            all_win_samples.extend(seg)
            c_rms_db, _, _ = _rms_and_peak_db(seg)
            ch_rms_dbs.append(round(c_rms_db, 2))
        w_rms_db, w_peak_db, _ = _rms_and_peak_db(all_win_samples)
        is_silence = w_rms_db < silence_threshold_db
        if is_silence:
            combined_dropout_count += 1
        windows.append(
            {
                "index": win_idx,
                "start_sec": round(start / float(sample_rate), 4),
                "end_sec": round(end / float(sample_rate), 4),
                "rms_db": round(w_rms_db, 2),
                "peak_db": round(w_peak_db, 2),
                "channel_rms_db": ch_rms_dbs,
                "is_silence": is_silence,
            }
        )
        start += win_frames
        win_idx += 1

    total_windows = len(windows)
    dropout_pct = (100.0 * combined_dropout_count / float(total_windows)) if total_windows > 0 else 100.0

    # Overall RMS/peak across all channels
    all_samples_flat: list[float] = []
    for ch in per_channel:
        all_samples_flat.extend(ch)
    overall_rms_db, overall_peak_db, overall_peak_linear = _rms_and_peak_db(all_samples_flat)

    # Per-channel frequency, SNR, RMS, dropout
    channel_results: list[dict[str, Any]] = []
    for ch_idx, ch_samples in enumerate(per_channel):
        ch_rms_db, ch_peak_db, ch_peak_lin = _rms_and_peak_db(ch_samples)
        ch_dropouts = sum(1 for w in windows if w["channel_rms_db"][ch_idx] < silence_threshold_db)
        ch_dropout_pct = (100.0 * ch_dropouts / float(total_windows)) if total_windows > 0 else 100.0

        # Pick active windows for frequency estimation (so brief gaps don't distort median)
        active_win_indices = [
            w["index"] for w in windows if w["channel_rms_db"][ch_idx] >= silence_threshold_db
        ]
        if not active_win_indices:
            active_win_indices = [w["index"] for w in windows]

        # Sample up to 12 evenly spaced active windows for fast, accurate median freq/SNR
        if len(active_win_indices) > 12:
            step = len(active_win_indices) / 12.0
            picked = [active_win_indices[int(i * step)] for i in range(12)]
        else:
            picked = active_win_indices

        freqs: list[float] = []
        snrs: list[float] = []
        floors: list[float] = []
        for wi in picked:
            w = windows[wi]
            s_idx = int(round(w["start_sec"] * sample_rate))
            e_idx = int(round(w["end_sec"] * sample_rate))
            seg = ch_samples[s_idx:e_idx]
            f_hz, snr_db, floor_db = estimate_dominant_freq_and_snr(seg, sample_rate)
            if f_hz > 0.0:
                freqs.append(f_hz)
            snrs.append(snr_db)
            floors.append(floor_db)

        # Fallback to full channel slice if individual windows were too short (<16 samples)
        if not freqs and len(ch_samples) >= 16:
            f_hz, snr_db, floor_db = estimate_dominant_freq_and_snr(ch_samples[: min(len(ch_samples), 8192)], sample_rate)
            if f_hz > 0.0:
                freqs.append(f_hz)
            snrs = [snr_db]
            floors = [floor_db]

        dom_freq = statistics.median(freqs) if freqs else 0.0
        med_snr = statistics.median(snrs) if snrs else 0.0
        med_floor = statistics.median(floors) if floors else -120.0

        target_for_ch = expect_freq
        if ch_idx == 0 and expect_left_freq is not None:
            target_for_ch = expect_left_freq
        elif ch_idx == 1 and expect_right_freq is not None:
            target_for_ch = expect_right_freq

        ch_entry: dict[str, Any] = {
            "channel": ch_idx,
            "rms_db": round(ch_rms_db, 2),
            "peak_db": round(ch_peak_db, 2),
            "peak_linear": round(ch_peak_lin, 5),
            "dominant_freq_hz": round(dom_freq, 2),
            "snr_db": round(med_snr, 2),
            "noise_floor_db": round(med_floor, 2),
            "dropout_windows": ch_dropouts,
            "dropout_pct": round(ch_dropout_pct, 2),
        }
        if target_for_ch is not None:
            gp = goertzel_power(ch_samples[: min(len(ch_samples), sample_rate)], sample_rate, target_for_ch)
            ch_entry["expected_freq_hz"] = target_for_ch
            ch_entry["goertzel_expected_db"] = round(max(-120.0, 10.0 * math.log10(max(gp * 4.0, 1e-12))), 2)
        channel_results.append(ch_entry)

    # Evaluate pass/fail verdict
    failures: list[str] = []
    if min_rms_db is not None and overall_rms_db < min_rms_db:
        failures.append(f"overall_rms_db {overall_rms_db:.2f} < min_rms_db {min_rms_db:.2f}")

    if max_dropout_pct is not None and dropout_pct > max_dropout_pct:
        failures.append(f"dropout_pct {dropout_pct:.2f}% > max_dropout_pct {max_dropout_pct:.2f}%")

    if min_snr_db is not None:
        for ch_res in channel_results:
            if ch_res["snr_db"] < min_snr_db:
                failures.append(
                    f"ch{ch_res['channel']} snr_db {ch_res['snr_db']:.2f} < min_snr_db {min_snr_db:.2f}"
                )

    if expect_freq is not None:
        for ch_res in channel_results:
            diff = abs(ch_res["dominant_freq_hz"] - expect_freq)
            if diff > freq_tolerance_hz:
                failures.append(
                    f"ch{ch_res['channel']} dominant_freq_hz {ch_res['dominant_freq_hz']:.2f} "
                    f"!= {expect_freq:.2f} +/- {freq_tolerance_hz:.2f}"
                )

    if expect_left_freq is not None:
        diff = abs(channel_results[0]["dominant_freq_hz"] - expect_left_freq)
        if diff > freq_tolerance_hz:
            failures.append(
                f"left dominant_freq_hz {channel_results[0]['dominant_freq_hz']:.2f} "
                f"!= {expect_left_freq:.2f} +/- {freq_tolerance_hz:.2f}"
            )
        if min_rms_db is not None and channel_results[0]["rms_db"] < min_rms_db:
            failures.append(f"left rms_db {channel_results[0]['rms_db']:.2f} < min_rms_db {min_rms_db:.2f}")

    if expect_right_freq is not None:
        if channels < 2:
            failures.append(f"expect_right_freq={expect_right_freq} requested but audio has only {channels} channel(s)")
        else:
            diff = abs(channel_results[1]["dominant_freq_hz"] - expect_right_freq)
            if diff > freq_tolerance_hz:
                failures.append(
                    f"right dominant_freq_hz {channel_results[1]['dominant_freq_hz']:.2f} "
                    f"!= {expect_right_freq:.2f} +/- {freq_tolerance_hz:.2f}"
                )
            if min_rms_db is not None and channel_results[1]["rms_db"] < min_rms_db:
                failures.append(f"right rms_db {channel_results[1]['rms_db']:.2f} < min_rms_db {min_rms_db:.2f}")

    return {
        "passed": len(failures) == 0,
        "failures": failures,
        "sample_rate": sample_rate,
        "channels": channels,
        "format": sample_format,
        "total_frames": total_frames,
        "duration_sec": round(duration_sec, 4),
        "window_ms": window_ms,
        "silence_threshold_db": silence_threshold_db,
        "total_windows": total_windows,
        "dropout_windows": combined_dropout_count,
        "dropout_pct": round(dropout_pct, 2),
        "overall_rms_db": round(overall_rms_db, 2),
        "overall_peak_db": round(overall_peak_db, 2),
        "overall_peak_linear": round(overall_peak_linear, 5),
        "channel_results": channel_results,
        "windows": windows,
    }


# ---------------------------------------------------------------------------
# BlueZ D-Bus Agent & Emulator Service (`serve`)
# ---------------------------------------------------------------------------


def _require_dbus_glib() -> None:
    if not HAS_DBUS_GLIB:
        raise RuntimeError("Python `dbus` and `gi.repository.GLib` packages are required for D-Bus operations")


if HAS_DBUS_GLIB:

    class JustWorksAgent(dbus.service.Object):  # type: ignore[misc]
        """NoInputNoOutput BlueZ Agent1 implementing automatic Just Works SSP pairing."""

        def __init__(
            self,
            bus: dbus.SystemBus,
            path: str,
            on_event: Any,
            auto_trust: bool = True,
            target_peer: str | None = None,
        ) -> None:
            super().__init__(bus, path)
            self._bus = bus
            self._on_event = on_event
            self._auto_trust = auto_trust
            self._target_peer = mac_to_underscore(target_peer) if target_peer else None

        def _maybe_trust(self, device_path: str) -> None:
            if not self._auto_trust:
                return
            if self._target_peer and f"dev_{self._target_peer}" not in str(device_path):
                return
            try:
                proxy = self._bus.get_object(BLUEZ_SERVICE, device_path)
                props = dbus.Interface(proxy, PROPS_IFACE)
                props.Set(DEVICE_IFACE, "Trusted", dbus.Boolean(True))
                self._on_event("agent_trusted", {"device": str(device_path)})
            except Exception as exc:
                self._on_event("agent_trust_error", {"device": str(device_path), "error": str(exc)})

        @dbus.service.method(AGENT_IFACE, in_signature="", out_signature="")
        def Release(self) -> None:
            self._on_event("agent_release", {})

        @dbus.service.method(AGENT_IFACE, in_signature="o", out_signature="s")
        def RequestPinCode(self, device: str) -> str:
            self._on_event("agent_request_pincode", {"device": str(device)})
            self._maybe_trust(str(device))
            return "0000"

        @dbus.service.method(AGENT_IFACE, in_signature="os", out_signature="")
        def DisplayPinCode(self, device: str, pincode: str) -> None:
            self._on_event("agent_display_pincode", {"device": str(device), "pincode": str(pincode)})

        @dbus.service.method(AGENT_IFACE, in_signature="o", out_signature="u")
        def RequestPasskey(self, device: str) -> Any:
            self._on_event("agent_request_passkey", {"device": str(device)})
            self._maybe_trust(str(device))
            return dbus.UInt32(0)

        @dbus.service.method(AGENT_IFACE, in_signature="ouq", out_signature="")
        def DisplayPasskey(self, device: str, passkey: int, entered: int) -> None:
            self._on_event(
                "agent_display_passkey",
                {"device": str(device), "passkey": int(passkey), "entered": int(entered)},
            )

        @dbus.service.method(AGENT_IFACE, in_signature="ou", out_signature="")
        def RequestConfirmation(self, device: str, passkey: int) -> None:
            self._on_event("agent_request_confirmation", {"device": str(device), "passkey": int(passkey)})
            self._maybe_trust(str(device))

        @dbus.service.method(AGENT_IFACE, in_signature="o", out_signature="")
        def RequestAuthorization(self, device: str) -> None:
            self._on_event("agent_request_authorization", {"device": str(device)})
            self._maybe_trust(str(device))

        @dbus.service.method(AGENT_IFACE, in_signature="os", out_signature="")
        def AuthorizeService(self, device: str, uuid: str) -> None:
            self._on_event("agent_authorize_service", {"device": str(device), "uuid": str(uuid)})
            self._maybe_trust(str(device))

        @dbus.service.method(AGENT_IFACE, in_signature="", out_signature="")
        def Cancel(self) -> None:
            self._on_event("agent_cancel", {})


class AirPodsEmulatorServer:
    """Manages BlueZ adapter state, Just Works agent, and PipeWire/BlueZ telemetry."""

    def __init__(
        self,
        adapter: str = DEFAULT_ADAPTER,
        alias: str = DEFAULT_ALIAS,
        peer: str | None = None,
        status_file: str | None = None,
        poll_interval: float = 1.0,
        auto_trust: bool = True,
    ) -> None:
        _require_dbus_glib()
        dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
        self.bus = dbus.SystemBus()
        self.adapter = adapter
        self.adapter_path = adapter_object_path(adapter)
        self.alias = alias
        self.peer = normalize_mac(peer) if peer else None
        self.status_file = Path(status_file) if status_file else None
        self.poll_interval = poll_interval
        self.auto_trust = auto_trust

        self.adapter_proxy = self.bus.get_object(BLUEZ_SERVICE, self.adapter_path)
        self.adapter_props = dbus.Interface(self.adapter_proxy, PROPS_IFACE)
        self.saved_state: dict[str, Any] = {}
        self.events: list[dict[str, Any]] = []
        self.last_pw_snapshot: str = ""
        self.agent: JustWorksAgent | None = None
        self.loop = GLib.MainLoop()
        self.desktop_baseline = get_default_sink_and_source()
        self._restored = False

    def record_event(self, kind: str, data: dict[str, Any]) -> None:
        entry = {
            "ts": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
            "epoch": round(time.time(), 3),
            "event": kind,
            "data": data,
        }
        self.events.append(entry)
        if len(self.events) > 200:
            self.events = self.events[-200:]
        print(json.dumps(entry), flush=True)
        self.write_status()

    def save_and_configure_adapter(self) -> None:
        all_props = self.adapter_props.GetAll(ADAPTER_IFACE)
        self.saved_state = {
            "Powered": bool(all_props.get("Powered", True)),
            "Alias": str(all_props.get("Alias", "")),
            "Discoverable": bool(all_props.get("Discoverable", False)),
            "DiscoverableTimeout": int(all_props.get("DiscoverableTimeout", 180)),
            "Pairable": bool(all_props.get("Pairable", True)),
        }
        self.record_event("adapter_saved", dict(self.saved_state))

        self.adapter_props.Set(ADAPTER_IFACE, "Powered", dbus.Boolean(True))
        self.adapter_props.Set(ADAPTER_IFACE, "Alias", dbus.String(self.alias))
        self.adapter_props.Set(ADAPTER_IFACE, "DiscoverableTimeout", dbus.UInt32(0))
        self.adapter_props.Set(ADAPTER_IFACE, "Discoverable", dbus.Boolean(True))
        self.adapter_props.Set(ADAPTER_IFACE, "Pairable", dbus.Boolean(True))
        self.record_event(
            "adapter_configured",
            {
                "adapter": self.adapter,
                "address": str(all_props.get("Address", "")),
                "alias": self.alias,
                "discoverable": True,
                "discoverable_timeout": 0,
                "pairable": True,
            },
        )

    def restore_adapter(self) -> None:
        if self._restored:
            return
        self._restored = True
        if self.agent is not None:
            try:
                mgr = dbus.Interface(self.bus.get_object(BLUEZ_SERVICE, "/org/bluez"), AGENT_MANAGER_IFACE)
                mgr.UnregisterAgent(AGENT_PATH)
            except Exception:
                pass
            try:
                self.agent.remove_from_connection()
            except Exception:
                pass
            self.agent = None

        if self.saved_state:
            saved_powered = bool(self.saved_state.get("Powered", True))
            restore_order: list[tuple[str, Any]] = [
                ("Alias", dbus.String(self.saved_state["Alias"])),
                ("DiscoverableTimeout", dbus.UInt32(self.saved_state["DiscoverableTimeout"])),
                ("Discoverable", dbus.Boolean(self.saved_state["Discoverable"])),
                ("Pairable", dbus.Boolean(self.saved_state["Pairable"])),
            ]
            if saved_powered:
                restore_order.insert(0, ("Powered", dbus.Boolean(True)))
            else:
                restore_order.append(("Powered", dbus.Boolean(False)))
            errors: dict[str, str] = {}
            for prop_name, prop_val in restore_order:
                try:
                    self.adapter_props.Set(ADAPTER_IFACE, prop_name, prop_val)
                except Exception as exc:
                    errors[prop_name] = str(exc)
            if errors:
                self.record_event("adapter_restore_error", {"errors": errors, "saved_state": dict(self.saved_state)})
            else:
                self.record_event("adapter_restored", dict(self.saved_state))

    def register_agent(self) -> None:
        self.agent = JustWorksAgent(
            self.bus,
            AGENT_PATH,
            on_event=self.record_event,
            auto_trust=self.auto_trust,
            target_peer=self.peer,
        )
        mgr = dbus.Interface(self.bus.get_object(BLUEZ_SERVICE, "/org/bluez"), AGENT_MANAGER_IFACE)
        mgr.RegisterAgent(AGENT_PATH, "NoInputNoOutput")
        try:
            mgr.RequestDefaultAgent(AGENT_PATH)
        except Exception as exc:
            self.record_event("agent_default_warning", {"error": str(exc)})
        self.record_event("agent_registered", {"path": AGENT_PATH, "capability": "NoInputNoOutput"})

    def _collect_bluez_devices(self) -> list[dict[str, Any]]:
        om = dbus.Interface(self.bus.get_object(BLUEZ_SERVICE, "/"), OBJECT_MANAGER_IFACE)
        objs = om.GetManagedObjects()
        devices: list[dict[str, Any]] = []
        transports: list[dict[str, Any]] = []
        for path, ifaces in objs.items():
            path_s = str(path)
            if not path_s.startswith(self.adapter_path + "/"):
                continue
            if DEVICE_IFACE in ifaces:
                props = ifaces[DEVICE_IFACE]
                addr = str(props.get("Address", ""))
                if self.peer and addr.upper() != self.peer:
                    continue
                devices.append(
                    {
                        "path": path_s,
                        "address": addr,
                        "alias": str(props.get("Alias", "")),
                        "connected": bool(props.get("Connected", False)),
                        "paired": bool(props.get("Paired", False)),
                        "trusted": bool(props.get("Trusted", False)),
                        "services_resolved": bool(props.get("ServicesResolved", False)),
                    }
                )
            if MEDIA_TRANSPORT_IFACE in ifaces:
                tp = ifaces[MEDIA_TRANSPORT_IFACE]
                transports.append(
                    {
                        "path": path_s,
                        "device": str(tp.get("Device", "")),
                        "uuid": str(tp.get("UUID", "")),
                        "codec": int(tp.get("Codec", 0)) if "Codec" in tp else None,
                        "state": str(tp.get("State", "")),
                    }
                )
        for dev in devices:
            dev["transports"] = [t for t in transports if t["device"] == dev["path"]]
        return devices

    def write_status(self) -> None:
        if not self.status_file:
            return
        self.status_file.parent.mkdir(parents=True, exist_ok=True)
        try:
            pw_state = discover_pipewire_bluez_state(peer_mac=self.peer)
        except Exception as exc:
            pw_state = {"error": str(exc), "cards": [], "sources": [], "sinks": []}
        try:
            cur_sink, cur_source = get_default_sink_and_source()
        except Exception:
            cur_sink, cur_source = "", ""
        try:
            devices = self._collect_bluez_devices()
        except Exception as exc:
            devices = [{"error": str(exc)}]

        payload = {
            "ts": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
            "adapter": self.adapter,
            "alias": self.alias,
            "peer_filter": self.peer,
            "desktop_defaults": {
                "baseline_sink": self.desktop_baseline[0],
                "baseline_source": self.desktop_baseline[1],
                "current_sink": cur_sink,
                "current_source": cur_source,
                "untouched": (cur_sink, cur_source) == self.desktop_baseline,
            },
            "bluez_devices": devices,
            "pipewire": pw_state,
            "events": self.events[-50:],
        }
        tmp = self.status_file.with_suffix(".tmp")
        tmp.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")
        tmp.replace(self.status_file)

    def _on_properties_changed(self, interface: str, changed: dict[str, Any], invalidated: list[str], path: str) -> None:
        if interface not in (DEVICE_IFACE, MEDIA_TRANSPORT_IFACE):
            return
        if self.peer and f"dev_{mac_to_underscore(self.peer)}" not in str(path):
            return
        simple_changed = {str(k): _dbus_to_py(v) for k, v in changed.items()}
        self.record_event(
            "dbus_properties_changed",
            {"path": str(path), "interface": str(interface), "changed": simple_changed},
        )

    def _on_interfaces_added(self, path: str, interfaces: dict[str, Any]) -> None:
        if self.peer and f"dev_{mac_to_underscore(self.peer)}" not in str(path):
            return
        if DEVICE_IFACE in interfaces or MEDIA_TRANSPORT_IFACE in interfaces:
            self.record_event(
                "dbus_interfaces_added",
                {"path": str(path), "interfaces": [str(k) for k in interfaces.keys()]},
            )

    def _on_poll_tick(self) -> bool:
        try:
            pw_state = discover_pipewire_bluez_state(peer_mac=self.peer)
            snap = json.dumps(pw_state, sort_keys=True)
            if snap != self.last_pw_snapshot:
                self.last_pw_snapshot = snap
                self.record_event("pipewire_state_changed", pw_state)
            else:
                self.write_status()
        except Exception as exc:
            self.record_event("pipewire_poll_error", {"error": str(exc)})
        return True

    def _on_bluez_owner_changed(self, name: str, old_owner: str, new_owner: str) -> None:
        if str(name) != BLUEZ_SERVICE:
            return
        if new_owner:
            self.record_event("bluez_daemon_restarted", {"old_owner": str(old_owner), "new_owner": str(new_owner)})
            try:
                self.adapter_proxy = self.bus.get_object(BLUEZ_SERVICE, self.adapter_path)
                self.adapter_props = dbus.Interface(self.adapter_proxy, PROPS_IFACE)
                self.adapter_props.Set(ADAPTER_IFACE, "Powered", dbus.Boolean(True))
                self.adapter_props.Set(ADAPTER_IFACE, "Alias", dbus.String(self.alias))
                self.adapter_props.Set(ADAPTER_IFACE, "DiscoverableTimeout", dbus.UInt32(0))
                self.adapter_props.Set(ADAPTER_IFACE, "Discoverable", dbus.Boolean(True))
                self.adapter_props.Set(ADAPTER_IFACE, "Pairable", dbus.Boolean(True))
                if self.agent is not None:
                    try:
                        self.agent.remove_from_connection()
                    except Exception:
                        pass
                    self.agent = None
                self.register_agent()
            except Exception as exc:
                self.record_event("bluez_reconfigure_error", {"error": str(exc)})

    def run(self) -> int:
        if self.poll_interval <= 0.0:
            raise ValueError("poll_interval must be positive")

        def _stop(*_args: Any) -> bool:
            if self.loop.is_running():
                self.loop.quit()
            return False

        unix_signal_add = getattr(GLibUnix, "signal_add", None) if GLibUnix is not None else None
        if unix_signal_add is None:
            unix_signal_add = getattr(GLib, "unix_signal_add", None)

        handled_signals = [signal.SIGINT, signal.SIGTERM]
        if hasattr(signal, "SIGHUP"):
            handled_signals.append(signal.SIGHUP)

        if unix_signal_add is not None:
            for sig in handled_signals:
                unix_signal_add(GLib.PRIORITY_HIGH, sig, _stop)
        else:
            for sig in handled_signals:
                signal.signal(sig, lambda *_: self.loop.quit())

        atexit.register(self.restore_adapter)
        try:
            self.save_and_configure_adapter()
            self.register_agent()
            self.bus.add_signal_receiver(
                self._on_bluez_owner_changed,
                dbus_interface="org.freedesktop.DBus",
                signal_name="NameOwnerChanged",
                bus_name="org.freedesktop.DBus",
                arg0=BLUEZ_SERVICE,
            )
            self.bus.add_signal_receiver(
                self._on_properties_changed,
                dbus_interface=PROPS_IFACE,
                signal_name="PropertiesChanged",
                bus_name=BLUEZ_SERVICE,
                path_keyword="path",
            )
            self.bus.add_signal_receiver(
                self._on_interfaces_added,
                dbus_interface=OBJECT_MANAGER_IFACE,
                signal_name="InterfacesAdded",
                bus_name=BLUEZ_SERVICE,
            )
            GLib.timeout_add(max(200, int(self.poll_interval * 1000)), self._on_poll_tick)
            self.write_status()
            self.loop.run()
        finally:
            self.restore_adapter()
        return 0


def _dbus_to_py(val: Any) -> Any:
    """Convert dbus-python types recursively to JSON-serializable Python types."""
    if HAS_DBUS_GLIB:
        if isinstance(val, dbus.Boolean):
            return bool(val)
        if isinstance(val, (dbus.Int16, dbus.Int32, dbus.Int64, dbus.UInt16, dbus.UInt32, dbus.UInt64, dbus.Byte)):
            return int(val)
        if isinstance(val, dbus.Double):
            return float(val)
        if isinstance(val, (dbus.String, dbus.ObjectPath)):
            return str(val)
        if isinstance(val, dbus.Array):
            return [_dbus_to_py(x) for x in val]
        if isinstance(val, dbus.Dictionary):
            return {str(k): _dbus_to_py(v) for k, v in val.items()}
    return val


# ---------------------------------------------------------------------------
# Subcommand Handlers
# ---------------------------------------------------------------------------


def _validate_positive(name: str, value: float | int) -> None:
    if value <= 0:
        raise ValueError(f"{name} must be positive (got {value})")


def _validate_non_negative(name: str, value: float | int) -> None:
    if value < 0:
        raise ValueError(f"{name} must be non-negative (got {value})")


def _validate_analysis_args(args: argparse.Namespace) -> None:
    _validate_positive("rate", args.rate)
    _validate_positive("channels", args.channels)
    _validate_positive("window_ms", args.window_ms)
    _validate_non_negative("skip_ms", args.skip_ms)
    _validate_non_negative("freq_tolerance_hz", args.freq_tolerance_hz)
    if args.max_dropout_pct is not None and not (0.0 <= args.max_dropout_pct <= 100.0):
        raise ValueError("max_dropout_pct must be between 0.0 and 100.0")


def cmd_serve(args: argparse.Namespace) -> int:
    _validate_positive("poll_interval", args.poll_interval)
    if not str(args.alias).strip():
        raise ValueError("alias must not be empty or whitespace")
    srv = AirPodsEmulatorServer(
        adapter=args.adapter,
        alias=args.alias,
        peer=args.peer,
        status_file=args.status_file,
        poll_interval=args.poll_interval,
        auto_trust=args.auto_trust,
    )
    return srv.run()


def _pw_format_name(sample_format: str) -> str:
    return {"s16le": "s16", "s32le": "s32", "u8": "u8", "f32le": "f32"}.get(sample_format, sample_format)


def _build_capture_cmd(
    source_info: dict[str, Any] | str,
    sample_format: str,
    rate: int,
    channels: int,
) -> tuple[list[str], str]:
    """Build capture command for either an Audio/Source or a PipeWire Stream/Output/Audio node."""
    info = {"name": source_info, "kind": "source"} if isinstance(source_info, str) else source_info
    source_name = str(info["name"])
    if info.get("kind") == "sink-input" and info.get("sink_input_index") is not None:
        cmd = [
            "parecord",
            "--raw",
            f"--format={sample_format}",
            f"--rate={rate}",
            f"--channels={channels}",
            f"--monitor-stream={info['sink_input_index']}",
        ]
    elif info.get("kind") == "sink-input":
        cmd = [
            "pw-cat",
            "--record",
            "--raw",
            f"--format={_pw_format_name(sample_format)}",
            f"--rate={rate}",
            f"--channels={channels}",
            "--target",
            source_name,
            "-",
        ]
    else:
        cmd = [
            "parecord",
            "--raw",
            f"--format={sample_format}",
            f"--rate={rate}",
            f"--channels={channels}",
            "-d",
            source_name,
        ]
    return cmd, source_name


def _capture_raw_from_source(
    source_info: dict[str, Any] | str,
    sample_format: str,
    rate: int,
    channels: int,
    duration_sec: float,
) -> bytes:
    """Capture raw PCM from a PipeWire/PulseAudio source or stream node."""
    bps = 3 if sample_format == "s24le" else SAMPLE_FORMAT_SPECS[sample_format][1]
    target_bytes = int(round(rate * duration_sec)) * channels * bps
    cmd, source_name = _build_capture_cmd(source_info, sample_format, rate, channels)

    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    chunks: list[bytes] = []
    collected = 0
    deadline = time.monotonic() + duration_sec + 5.0
    try:
        assert proc.stdout is not None
        while collected < target_bytes and time.monotonic() < deadline:
            remaining = target_bytes - collected
            block = proc.stdout.read(min(8192, remaining))
            if not block:
                break
            chunks.append(block)
            collected += len(block)
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=2.0)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
    if collected == 0:
        err = proc.stderr.read().decode("utf-8", errors="replace") if proc.stderr else ""
        raise RuntimeError(f"Capture command {cmd[0]} captured 0 bytes from {source_name!r}: {err.strip()}")
    return b"".join(chunks)[:target_bytes]


def _discover_target_input_ports(
    sink_info: dict[str, Any],
    allow_non_bluez: bool = False,
) -> list[str]:
    """Return validated PipeWire input port names (`node:input_*`) for a stream-input BlueZ node."""
    sink_name = str(sink_info["name"])
    ensure_bluez_node(sink_name, allow_non_bluez=allow_non_bluez)

    ports = [str(p) for p in sink_info.get("input_ports") or []]
    if not ports:
        res = _run_cmd(["pw-link", "-i", sink_name], timeout=5.0)
        if res.returncode == 0:
            ports = [line.strip() for line in res.stdout.splitlines() if line.strip()]
    if not ports:
        raise RuntimeError(f"No PipeWire input ports found for BlueZ stream-input node {sink_name!r}")

    for port in ports:
        port_node = port.split(":", 1)[0]
        ensure_bluez_node(port_node, allow_non_bluez=allow_non_bluez)
    return ports


def _link_pw_ports_to_sink(
    emu_node_name: str,
    target_input_ports: list[str],
    timeout_sec: float = 2.0,
) -> list[tuple[str, str]]:
    """Wait for `pw-cat` playback node output ports and link them to BlueZ target input ports."""
    deadline = time.monotonic() + timeout_sec
    out_ports: list[str] = []
    while time.monotonic() < deadline:
        res = _run_cmd(["pw-link", "-o", emu_node_name], timeout=2.0)
        if res.returncode == 0:
            found = [line.strip() for line in res.stdout.splitlines() if line.strip()]
            if found:
                out_ports = found
                break
        time.sleep(0.05)
    if not out_ports:
        raise RuntimeError(f"Timed out waiting for PipeWire output ports on {emu_node_name!r}")

    links: list[tuple[str, str]] = []
    for idx, out_port in enumerate(out_ports):
        in_port = target_input_ports[idx] if idx < len(target_input_ports) else target_input_ports[0]
        link_res = _run_cmd(["pw-link", out_port, in_port], timeout=5.0)
        if link_res.returncode != 0:
            raise RuntimeError(f"pw-link {out_port} -> {in_port} failed: {link_res.stderr.strip()}")
        links.append((out_port, in_port))
    return links


def _open_bluez_sink_playback(
    sink_info: dict[str, Any],
    sample_format: str,
    rate: int,
    channels: int,
    allow_non_bluez: bool = False,
) -> tuple[subprocess.Popen[bytes], dict[str, Any]]:
    """Start a PipeWire/PulseAudio playback subprocess routed strictly to a BlueZ sink/stream."""
    sink_name = str(sink_info["name"])
    ensure_bluez_node(sink_name, allow_non_bluez=allow_non_bluez)

    if sink_info.get("kind") == "stream-input":
        target_ports = _discover_target_input_ports(sink_info, allow_non_bluez=allow_non_bluez)
        emu_node_name = f"airpods_emu_mic_{os.getpid()}"
        node_props = json.dumps({"node.name": emu_node_name, "node.autoconnect": False})
        cmd = [
            "pw-cat",
            "--playback",
            "--raw",
            "--target",
            "0",
            "-P",
            node_props,
            f"--format={_pw_format_name(sample_format)}",
            f"--rate={rate}",
            f"--channels={channels}",
            "-",
        ]
        proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            links = _link_pw_ports_to_sink(emu_node_name, target_ports)
        except Exception:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=2.0)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
            raise
        return proc, {"backend": "pw-cat+pw-link", "emu_node": emu_node_name, "links": links}

    cmd = [
        "paplay",
        "--raw",
        f"--format={sample_format}",
        f"--rate={rate}",
        f"--channels={channels}",
        "-d",
        sink_name,
    ]
    proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    return proc, {"backend": "paplay", "links": []}


def cmd_capture_analyze(args: argparse.Namespace) -> int:
    _validate_analysis_args(args)
    if args.input:
        per_ch, rate, channels, fmt = load_pcm_input(
            args.input, sample_rate=args.rate, channels=args.channels, sample_format=args.format
        )
        source_used = str(args.input)
        defaults_untouched: bool | None = None
    else:
        _validate_positive("duration", args.duration)
        if args.save_wav and args.format == "f32le":
            raise ValueError("WAV output does not support IEEE float f32le; use s16le/s32le/u8 or --save-raw")
        baseline = get_default_sink_and_source()
        source_info = resolve_bluez_node_info(
            "source",
            explicit_node=args.source,
            peer_mac=args.peer,
            allow_non_bluez=args.allow_non_bluez,
        )
        source_used = str(source_info["name"])
        raw_bytes = _capture_raw_from_source(
            source_info,
            sample_format=args.format,
            rate=args.rate,
            channels=args.channels,
            duration_sec=args.duration,
        )
        defaults_untouched = _verify_desktop_defaults(baseline)
        if args.save_raw:
            Path(args.save_raw).write_bytes(raw_bytes)
        if args.save_wav:
            sw = 2 if args.format == "s16le" else SAMPLE_FORMAT_SPECS[args.format][1]
            write_wav_file(
                args.save_wav, raw_bytes, args.rate, args.channels, sample_width=sw, sample_format=args.format
            )
        per_ch = decode_pcm_bytes(raw_bytes, channels=args.channels, sample_format=args.format)
        rate = args.rate
        channels = args.channels
        fmt = args.format

    verdict = analyze_channels(
        per_ch,
        sample_rate=rate,
        sample_format=fmt,
        window_ms=args.window_ms,
        silence_threshold_db=args.silence_threshold_db,
        skip_ms=args.skip_ms,
        expect_freq=args.expect_freq,
        expect_left_freq=args.expect_left_freq,
        expect_right_freq=args.expect_right_freq,
        freq_tolerance_hz=args.freq_tolerance_hz,
        min_rms_db=args.min_rms_db,
        max_dropout_pct=args.max_dropout_pct,
        min_snr_db=args.min_snr_db,
    )
    verdict["source"] = source_used
    if defaults_untouched is not None:
        verdict["desktop_defaults_untouched"] = defaults_untouched
    print(json.dumps(verdict, indent=2))
    return 0 if verdict["passed"] else 1


def cmd_analyze_pcm(args: argparse.Namespace) -> int:
    _validate_analysis_args(args)
    per_ch, rate, channels, fmt = load_pcm_input(
        args.input_file, sample_rate=args.rate, channels=args.channels, sample_format=args.format
    )
    verdict = analyze_channels(
        per_ch,
        sample_rate=rate,
        sample_format=fmt,
        window_ms=args.window_ms,
        silence_threshold_db=args.silence_threshold_db,
        skip_ms=args.skip_ms,
        expect_freq=args.expect_freq,
        expect_left_freq=args.expect_left_freq,
        expect_right_freq=args.expect_right_freq,
        freq_tolerance_hz=args.freq_tolerance_hz,
        min_rms_db=args.min_rms_db,
        max_dropout_pct=args.max_dropout_pct,
        min_snr_db=args.min_snr_db,
    )
    verdict["input"] = str(args.input_file)
    print(json.dumps(verdict, indent=2))
    return 0 if verdict["passed"] else 1


def cmd_inject_mic(args: argparse.Namespace) -> int:
    _validate_positive("rate", args.rate)
    _validate_positive("channels", args.channels)
    _validate_positive("duration", args.duration)
    if args.save_wav and args.format == "f32le":
        raise ValueError("WAV output does not support IEEE float f32le; use s16le/s32le/u8 or --save-raw")

    baseline = get_default_sink_and_source()
    sink_info = resolve_bluez_node_info(
        "sink",
        explicit_node=args.sink,
        peer_mac=args.peer,
        allow_non_bluez=args.allow_non_bluez,
    )
    sink_name = str(sink_info["name"])
    pcm = generate_pcm_sine(
        freq_hz=args.freq,
        sample_rate=args.rate,
        duration_sec=args.duration,
        amplitude=args.amplitude,
        channels=args.channels,
        sample_format=args.format,
    )
    if args.save_raw:
        Path(args.save_raw).write_bytes(pcm)
    if args.save_wav:
        sw = SAMPLE_FORMAT_SPECS[args.format][1]
        write_wav_file(args.save_wav, pcm, args.rate, args.channels, sample_width=sw, sample_format=args.format)

    proc, route_meta = _open_bluez_sink_playback(
        sink_info,
        sample_format=args.format,
        rate=args.rate,
        channels=args.channels,
        allow_non_bluez=args.allow_non_bluez,
    )
    try:
        _stdout, stderr_b = proc.communicate(input=pcm, timeout=args.duration + 10.0)
    except Exception:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=2.0)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
        raise

    defaults_untouched = _verify_desktop_defaults(baseline)
    out = {
        "sink": sink_name,
        "sink_kind": sink_info.get("kind", "sink"),
        "backend": route_meta["backend"],
        "links": route_meta["links"],
        "freq_hz": args.freq,
        "rate": args.rate,
        "channels": args.channels,
        "format": args.format,
        "amplitude": args.amplitude,
        "duration_sec": args.duration,
        "bytes_written": len(pcm),
        "returncode": proc.returncode,
        "stderr": stderr_b.decode("utf-8", errors="replace").strip(),
        "desktop_defaults_untouched": defaults_untouched,
    }
    print(json.dumps(out, indent=2))
    return 0 if proc.returncode == 0 else 1


def _scale_pcm(chunk: bytes, sample_format: str, gain: float) -> bytes:
    """Scale raw PCM samples across all supported formats by `gain` with clamping."""
    if gain == 1.0 or not chunk:
        return chunk
    if gain < 0.0:
        raise ValueError("gain must be non-negative")
    if sample_format not in SAMPLE_FORMAT_SPECS:
        raise ValueError(f"Unsupported sample_format for gain scaling: {sample_format!r}")

    fmt_code, bps, _ = SAMPLE_FORMAT_SPECS[sample_format]
    usable = len(chunk) - (len(chunk) % bps)
    if usable == 0:
        return b""

    if sample_format == "s16le":
        arr = array("h")
        arr.frombytes(chunk[:usable])
        if sys.byteorder != "little":
            arr.byteswap()
        for i, sample in enumerate(arr):
            arr[i] = max(-32768, min(32767, int(round(sample * gain))))
        if sys.byteorder != "little":
            arr.byteswap()
        return arr.tobytes()

    out = bytearray()
    packer = struct.Struct(fmt_code)
    for (val,) in struct.iter_unpack(fmt_code, chunk[:usable]):
        if sample_format == "u8":
            scaled = max(0, min(255, int(round(((val - 128.0) * gain) + 128.0))))
        elif sample_format == "s32le":
            scaled = max(-2147483648, min(2147483647, int(round(val * gain))))
        else:  # f32le
            scaled = max(-1.0, min(1.0, float(val) * gain))
        out.extend(packer.pack(scaled))
    return bytes(out)


def _scale_s16le_pcm(chunk: bytes, gain: float) -> bytes:
    """Backward-compatible helper scaling signed 16-bit LE PCM samples."""
    return _scale_pcm(chunk, "s16le", gain)


def cmd_loopback(args: argparse.Namespace) -> int:
    _validate_positive("rate", args.rate)
    _validate_positive("channels", args.channels)
    _validate_non_negative("gain", args.gain)
    if args.duration is not None:
        _validate_positive("duration", args.duration)

    baseline = get_default_sink_and_source()
    source_info = resolve_bluez_node_info(
        "source", explicit_node=args.source, peer_mac=args.peer, allow_non_bluez=args.allow_non_bluez
    )
    sink_info = resolve_bluez_node_info(
        "sink", explicit_node=args.sink, peer_mac=args.peer, allow_non_bluez=args.allow_non_bluez
    )
    source_name = str(source_info["name"])
    sink_name = str(sink_info["name"])

    rec_cmd, _ = _build_capture_cmd(source_info, args.format, args.rate, args.channels)

    stop_flag = False

    def _sig_handler(*_a: Any) -> None:
        nonlocal stop_flag
        stop_flag = True

    signal.signal(signal.SIGINT, _sig_handler)
    signal.signal(signal.SIGTERM, _sig_handler)

    rec_proc = subprocess.Popen(rec_cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        play_proc, route_meta = _open_bluez_sink_playback(
            sink_info,
            sample_format=args.format,
            rate=args.rate,
            channels=args.channels,
            allow_non_bluez=args.allow_non_bluez,
        )
    except Exception:
        if rec_proc.poll() is None:
            rec_proc.terminate()
            try:
                rec_proc.wait(timeout=2.0)
            except subprocess.TimeoutExpired:
                rec_proc.kill()
                rec_proc.wait()
        raise

    bps = SAMPLE_FORMAT_SPECS[args.format][1]
    chunk_bytes = max(64, int(round(args.rate * 0.02)) * args.channels * bps)
    total_bytes = 0
    deadline = (time.monotonic() + args.duration) if args.duration else None

    try:
        assert rec_proc.stdout is not None and play_proc.stdin is not None
        while not stop_flag:
            if deadline is not None and time.monotonic() >= deadline:
                break
            data = rec_proc.stdout.read(chunk_bytes)
            if not data:
                break
            if args.gain != 1.0:
                data = _scale_pcm(data, args.format, args.gain)
            try:
                play_proc.stdin.write(data)
                play_proc.stdin.flush()
            except BrokenPipeError:
                break
            total_bytes += len(data)
    finally:
        for p in (play_proc, rec_proc):
            if p.poll() is None:
                p.terminate()
                try:
                    p.wait(timeout=2.0)
                except subprocess.TimeoutExpired:
                    p.kill()
                    p.wait()

    defaults_untouched = _verify_desktop_defaults(baseline)
    print(
        json.dumps(
            {
                "source": source_name,
                "source_kind": source_info.get("kind", "source"),
                "sink": sink_name,
                "sink_kind": sink_info.get("kind", "sink"),
                "backend": route_meta["backend"],
                "links": route_meta["links"],
                "rate": args.rate,
                "channels": args.channels,
                "format": args.format,
                "gain": args.gain,
                "bytes_forwarded": total_bytes,
                "desktop_defaults_untouched": defaults_untouched,
            },
            indent=2,
        )
    )
    return 0


def cmd_fault(args: argparse.Namespace) -> int:
    peer_mac = normalize_mac(args.peer)
    mac_under = mac_to_underscore(peer_mac)
    action = args.fault_action

    if action in ("disconnect", "reconnect"):
        if action == "reconnect":
            _validate_non_negative("delay", args.delay)
        _require_dbus_glib()
        bus = dbus.SystemBus()
        dev_path = device_object_path(peer_mac, adapter=args.adapter)
        dev_proxy = bus.get_object(BLUEZ_SERVICE, dev_path)
        dev_iface = dbus.Interface(dev_proxy, DEVICE_IFACE)
        dev_iface.Disconnect()
        result: dict[str, Any] = {"action": action, "peer": peer_mac, "device_path": dev_path, "disconnected": True}
        if action == "reconnect":
            time.sleep(args.delay)
            if args.profile:
                dev_iface.ConnectProfile(args.profile)
                result["connected_profile"] = args.profile
            else:
                dev_iface.Connect()
            result["reconnected"] = True
        print(json.dumps(result, indent=2))
        return 0

    if action == "card-profile":
        baseline = get_default_sink_and_source()
        card_name = f"bluez_card.{mac_under}"
        res = _run_cmd(["pactl", "set-card-profile", card_name, args.profile], timeout=10.0)
        if res.returncode != 0:
            raise RuntimeError(f"Failed to set profile {args.profile!r} on {card_name}: {res.stderr.strip()}")
        pw_state = discover_pipewire_bluez_state(peer_mac=peer_mac)
        defaults_untouched = _verify_desktop_defaults(baseline)
        print(
            json.dumps(
                {
                    "action": action,
                    "card": card_name,
                    "profile": args.profile,
                    "pipewire": pw_state,
                    "desktop_defaults_untouched": defaults_untouched,
                },
                indent=2,
            )
        )
        return 0

    if action == "codec-switch":
        baseline = get_default_sink_and_source()
        card_name = f"bluez_card.{mac_under}"
        pw_state = discover_pipewire_bluez_state(peer_mac=peer_mac)
        if not pw_state["cards"]:
            raise RuntimeError(f"Card {card_name} not found in PipeWire")
        card = pw_state["cards"][0]
        avail = card["available_profiles"]
        codec_lc = args.codec.lower()
        matches = [
            p
            for p in avail
            if codec_lc in p.lower() and (not args.profile or p.lower().startswith(args.profile.lower()))
        ]
        if not matches:
            raise RuntimeError(
                f"No available profile matching codec={args.codec!r} (filter={args.profile!r}) on {card_name}. "
                f"Available profiles: {avail}"
            )
        target_profile = matches[0]
        res = _run_cmd(["pactl", "set-card-profile", card_name, target_profile], timeout=10.0)
        if res.returncode != 0:
            raise RuntimeError(f"Failed to switch codec via profile {target_profile!r}: {res.stderr.strip()}")
        time.sleep(0.3)
        after = discover_pipewire_bluez_state(peer_mac=peer_mac)
        defaults_untouched = _verify_desktop_defaults(baseline)
        print(
            json.dumps(
                {
                    "action": action,
                    "card": card_name,
                    "requested_codec": args.codec,
                    "selected_profile": target_profile,
                    "pipewire": after,
                    "desktop_defaults_untouched": defaults_untouched,
                },
                indent=2,
            )
        )
        return 0

    raise ValueError(f"Unknown fault action: {action!r}")


# ---------------------------------------------------------------------------
# Argument Parser
# ---------------------------------------------------------------------------


def _add_analysis_flags(parser: argparse.ArgumentParser, default_skip_ms: float) -> None:
    parser.add_argument("--window-ms", type=float, default=100.0, help="Analysis window duration in ms (default: 100)")
    parser.add_argument(
        "--silence-threshold-db",
        type=float,
        default=-50.0,
        help="RMS dBFS below which a window counts as silence/dropout (default: -50.0)",
    )
    parser.add_argument(
        "--skip-ms",
        type=float,
        default=default_skip_ms,
        help=f"Leading audio to skip in ms (default: {default_skip_ms})",
    )
    parser.add_argument(
        "--freq-tolerance-hz",
        type=float,
        default=25.0,
        help="Allowed frequency error in Hz for --expect-* assertions (default: 25.0)",
    )
    parser.add_argument("--expect-freq", type=float, default=None, help="Expected dominant frequency in Hz (all ch)")
    parser.add_argument("--expect-left-freq", type=float, default=None, help="Expected Left channel frequency in Hz")
    parser.add_argument("--expect-right-freq", type=float, default=None, help="Expected Right channel frequency in Hz")
    parser.add_argument("--min-rms-db", type=float, default=None, help="Minimum required overall RMS dBFS")
    parser.add_argument("--max-dropout-pct", type=float, default=None, help="Maximum allowed silence/dropout %%")
    parser.add_argument("--min-snr-db", type=float, default=None, help="Minimum required SNR in dB")


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="airpods_pro2_emulator.py",
        description="AirPods Pro 2 Mock/Emulator over BlueZ D-Bus + PipeWire 1.6.12 for FreeBSD bsdbluezd testing",
    )
    sub = parser.add_subparsers(dest="command", required=True)

    # serve
    p_serve = sub.add_parser("serve", help="Configure BlueZ adapter + Just Works agent and monitor peer/PipeWire")
    p_serve.add_argument("--adapter", default=DEFAULT_ADAPTER, help="BlueZ adapter name (default: hci0)")
    p_serve.add_argument("--alias", default=DEFAULT_ALIAS, help=f"Adapter Alias (default: {DEFAULT_ALIAS!r})")
    p_serve.add_argument("--peer", default=None, help="Optional peer MAC address to focus monitoring on")
    p_serve.add_argument("--status-file", default=None, help="Optional JSON telemetry output file path")
    p_serve.add_argument("--poll-interval", type=float, default=1.0, help="PipeWire poll interval in seconds")
    p_serve.add_argument(
        "--no-auto-trust",
        dest="auto_trust",
        action="store_false",
        default=True,
        help="Do not automatically mark pairing peer Trusted=True",
    )
    p_serve.set_defaults(func=cmd_serve)

    # capture-analyze
    p_cap = sub.add_parser("capture-analyze", help="Capture PCM from BlueZ source (or read file) and analyze DSP")
    p_cap.add_argument("--peer", default=None, help="Peer MAC address to locate bluez_input.<MAC>.*")
    p_cap.add_argument("--source", default=None, help="Explicit PipeWire bluez_input.* node name")
    p_cap.add_argument("--input", default=None, help="Analyze an existing WAV or raw PCM file instead of capturing")
    p_cap.add_argument("--rate", type=int, default=48000, help="Sample rate in Hz (default: 48000)")
    p_cap.add_argument("--channels", type=int, default=2, help="Channel count (default: 2)")
    p_cap.add_argument("--format", default="s16le", choices=sorted(SAMPLE_FORMAT_SPECS.keys()), help="Raw PCM format")
    p_cap.add_argument("--duration", type=float, default=3.0, help="Live capture duration in seconds (default: 3.0)")
    p_cap.add_argument("--save-raw", default=None, help="Optional path to save captured raw PCM")
    p_cap.add_argument("--save-wav", default=None, help="Optional path to save captured WAV")
    p_cap.add_argument("--allow-non-bluez", action="store_true", help="Unsafe override for non-BlueZ source names")
    _add_analysis_flags(p_cap, default_skip_ms=200.0)
    p_cap.set_defaults(func=cmd_capture_analyze)

    # analyze-pcm
    p_ana = sub.add_parser("analyze-pcm", help="Analyze any WAV or raw PCM file (pure-Python stdlib DSP)")
    p_ana.add_argument("input_file", help="Path to WAV or raw PCM file")
    p_ana.add_argument("--rate", type=int, default=16000, help="Sample rate for raw PCM (default: 16000)")
    p_ana.add_argument("--channels", type=int, default=1, help="Channels for raw PCM (default: 1)")
    p_ana.add_argument(
        "--format",
        default="s16le",
        choices=[*sorted(SAMPLE_FORMAT_SPECS.keys()), "s24le"],
        help="Format for raw PCM (default: s16le)",
    )
    _add_analysis_flags(p_ana, default_skip_ms=0.0)
    p_ana.set_defaults(func=cmd_analyze_pcm)

    # inject-mic
    p_inj = sub.add_parser("inject-mic", help="Synthesize sine tone into BlueZ HFP uplink sink")
    p_inj.add_argument("--peer", default=None, help="Peer MAC address to locate bluez_output.<MAC>.*")
    p_inj.add_argument("--sink", default=None, help="Explicit PipeWire bluez_output.* node name")
    p_inj.add_argument("--freq", type=float, default=1000.0, help="Tone frequency in Hz (default: 1000.0)")
    p_inj.add_argument("--rate", type=int, default=16000, help="Sample rate in Hz (default: 16000)")
    p_inj.add_argument("--channels", type=int, default=1, help="Channel count (default: 1)")
    p_inj.add_argument("--format", default="s16le", choices=sorted(SAMPLE_FORMAT_SPECS.keys()), help="PCM format")
    p_inj.add_argument("--amplitude", type=float, default=0.5, help="Sine amplitude 0.0..1.0 (default: 0.5)")
    p_inj.add_argument("--duration", type=float, default=5.0, help="Duration in seconds (default: 5.0)")
    p_inj.add_argument("--save-raw", default=None, help="Optional path to save generated raw PCM")
    p_inj.add_argument("--save-wav", default=None, help="Optional path to save generated WAV")
    p_inj.add_argument("--allow-non-bluez", action="store_true", help="Unsafe override for non-BlueZ sink names")
    p_inj.set_defaults(func=cmd_inject_mic)

    # loopback
    p_loop = sub.add_parser("loopback", help="Forward received HFP speaker PCM back into HFP mic")
    p_loop.add_argument("--peer", default=None, help="Peer MAC address to locate BlueZ source/sink")
    p_loop.add_argument("--source", default=None, help="Explicit PipeWire bluez_input.* source")
    p_loop.add_argument("--sink", default=None, help="Explicit PipeWire bluez_output.* sink")
    p_loop.add_argument("--rate", type=int, default=16000, help="Sample rate in Hz (default: 16000)")
    p_loop.add_argument("--channels", type=int, default=1, help="Channel count (default: 1)")
    p_loop.add_argument("--format", default="s16le", choices=sorted(SAMPLE_FORMAT_SPECS.keys()), help="PCM format")
    p_loop.add_argument("--gain", type=float, default=1.0, help="Loopback linear gain (default: 1.0)")
    p_loop.add_argument("--duration", type=float, default=None, help="Optional duration in seconds")
    p_loop.add_argument("--allow-non-bluez", action="store_true", help="Unsafe override for non-BlueZ nodes")
    p_loop.set_defaults(func=cmd_loopback)

    # fault
    p_fault = sub.add_parser("fault", help="Trigger controlled BlueZ/PipeWire fault & switching events")
    f_sub = p_fault.add_subparsers(dest="fault_action", required=True)

    p_f_disc = f_sub.add_parser("disconnect", help="Disconnect BlueZ peer")
    p_f_disc.add_argument("--peer", required=True, help="Peer MAC address")
    p_f_disc.add_argument("--adapter", default=DEFAULT_ADAPTER, help="Adapter name (default: hci0)")
    p_f_disc.set_defaults(func=cmd_fault)

    p_f_reconn = f_sub.add_parser("reconnect", help="Disconnect and reconnect BlueZ peer")
    p_f_reconn.add_argument("--peer", required=True, help="Peer MAC address")
    p_f_reconn.add_argument("--adapter", default=DEFAULT_ADAPTER, help="Adapter name (default: hci0)")
    p_f_reconn.add_argument("--delay", type=float, default=1.0, help="Seconds between disconnect and connect")
    p_f_reconn.add_argument("--profile", default=None, help="Optional UUID to connect via ConnectProfile")
    p_f_reconn.set_defaults(func=cmd_fault)

    p_f_prof = f_sub.add_parser("card-profile", help="Switch PipeWire bluez_card.<MAC> profile")
    p_f_prof.add_argument("--peer", required=True, help="Peer MAC address")
    p_f_prof.add_argument("--profile", required=True, help="Target PipeWire card profile name")
    p_f_prof.set_defaults(func=cmd_fault)

    p_f_codec = f_sub.add_parser("codec-switch", help="Switch PipeWire Bluetooth codec (e.g. aac, sbc, msbc, cvsd)")
    p_f_codec.add_argument("--peer", required=True, help="Peer MAC address")
    p_f_codec.add_argument("--codec", required=True, help="Target codec substring (aac, sbc, msbc, cvsd)")
    p_f_codec.add_argument("--profile", default=None, help="Optional profile prefix filter (e.g. a2dp-source)")
    p_f_codec.set_defaults(func=cmd_fault)

    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return int(args.func(args))
    except Exception as exc:
        print(json.dumps({"error": str(exc)}), file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
