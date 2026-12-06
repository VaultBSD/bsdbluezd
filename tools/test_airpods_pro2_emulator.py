#!/usr/bin/env python3
"""Pure-Python unittest suite for airpods_pro2_emulator DSP, synthesis, and safety logic."""

from __future__ import annotations

import argparse
import io
import json
import math
from pathlib import Path
import random
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

TOOLS_DIR = Path(__file__).resolve().parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import airpods_pro2_emulator as emu  # noqa: E402


class TestAirPodsPro2Emulator(unittest.TestCase):
    def test_mac_normalization_and_bluez_node_guard(self) -> None:
        self.assertEqual(emu.normalize_mac("b0:60:88:ae:1b:c1"), "B0:60:88:AE:1B:C1")
        self.assertEqual(emu.normalize_mac("B0_60_88_AE_1B_C1"), "B0:60:88:AE:1B:C1")
        self.assertEqual(emu.mac_to_underscore("b0:60:88:ae:1b:c1"), "B0_60_88_AE_1B_C1")
        self.assertEqual(
            emu.device_object_path("b0:60:88:ae:1b:c1"),
            "/org/bluez/hci0/dev_B0_60_88_AE_1B_C1",
        )
        with self.assertRaises(ValueError):
            emu.normalize_mac("invalid-mac")

        emu.ensure_bluez_node("bluez_input.B0_60_88_AE_1B_C1.2")
        emu.ensure_bluez_node("bluez_output.B0_60_88_AE_1B_C1.1")
        with self.assertRaises(RuntimeError):
            emu.ensure_bluez_node("alsa_output.usb-Razer_Razer_Leviathan_V2_X-01.iec958-stereo")
        with self.assertRaises(RuntimeError):
            emu.ensure_bluez_node("alsa_input.usb-R__DE_Microphones-00.mono-fallback")

    def test_pcm_synthesis_and_rms_dbfs(self) -> None:
        amp = 0.5
        pcm = emu.generate_pcm_sine(
            freq_hz=1000.0,
            sample_rate=16000,
            duration_sec=1.0,
            amplitude=amp,
            channels=1,
            sample_format="s16le",
        )
        self.assertEqual(len(pcm), 16000 * 2)
        per_ch = emu.decode_pcm_bytes(pcm, channels=1, sample_format="s16le")
        self.assertEqual(len(per_ch[0]), 16000)

        verdict = emu.analyze_channels(
            per_ch,
            sample_rate=16000,
            sample_format="s16le",
            window_ms=100.0,
            expect_freq=1000.0,
            min_rms_db=-12.0,
            max_dropout_pct=0.0,
            min_snr_db=40.0,
        )
        self.assertTrue(verdict["passed"], verdict["failures"])
        expected_rms_db = 20.0 * math.log10(amp / math.sqrt(2.0))  # ~ -9.03 dBFS
        self.assertAlmostEqual(verdict["overall_rms_db"], expected_rms_db, delta=0.2)
        self.assertAlmostEqual(verdict["channel_results"][0]["dominant_freq_hz"], 1000.0, delta=1.5)
        self.assertEqual(verdict["dropout_windows"], 0)
        self.assertEqual(verdict["dropout_pct"], 0.0)
        self.assertGreater(verdict["channel_results"][0]["snr_db"], 50.0)

    def test_goertzel_frequency_detection_and_rejection(self) -> None:
        pcm = emu.generate_pcm_sine(
            freq_hz=777.0,
            sample_rate=16000,
            duration_sec=0.5,
            amplitude=0.4,
            channels=1,
            sample_format="s16le",
        )
        samples = emu.decode_pcm_bytes(pcm, channels=1, sample_format="s16le")[0]
        p_target = emu.goertzel_power(samples, 16000, 777.0)
        p_off = emu.goertzel_power(samples, 16000, 1200.0)
        self.assertGreater(p_target, p_off * 1000.0)

        freq, snr_db, noise_floor_db = emu.estimate_dominant_freq_and_snr(samples, 16000)
        self.assertAlmostEqual(freq, 777.0, delta=1.5)
        self.assertGreater(snr_db, 45.0)
        self.assertLess(noise_floor_db, -60.0)

    def test_stereo_lr_separation_and_wav_roundtrip(self) -> None:
        pcm = emu.generate_pcm_sine(
            freq_hz=440.0,
            right_freq_hz=880.0,
            sample_rate=48000,
            duration_sec=0.8,
            amplitude=0.6,
            channels=2,
            sample_format="s16le",
        )
        with tempfile.TemporaryDirectory() as td:
            wav_path = Path(td) / "stereo_test.wav"
            emu.write_wav_file(wav_path, pcm, sample_rate=48000, channels=2, sample_width=2)
            per_ch, rate, channels, fmt = emu.load_pcm_input(wav_path)

        self.assertEqual(rate, 48000)
        self.assertEqual(channels, 2)
        self.assertEqual(fmt, "s16le")

        verdict = emu.analyze_channels(
            per_ch,
            sample_rate=rate,
            sample_format=fmt,
            window_ms=100.0,
            expect_left_freq=440.0,
            expect_right_freq=880.0,
            min_rms_db=-10.0,
            max_dropout_pct=0.0,
        )
        self.assertTrue(verdict["passed"], verdict["failures"])
        self.assertAlmostEqual(verdict["channel_results"][0]["dominant_freq_hz"], 440.0, delta=1.5)
        self.assertAlmostEqual(verdict["channel_results"][1]["dominant_freq_hz"], 880.0, delta=1.5)

        # Cross-channel isolation via Goertzel
        l_at_440 = emu.goertzel_power(per_ch[0][:4800], 48000, 440.0)
        l_at_880 = emu.goertzel_power(per_ch[0][:4800], 48000, 880.0)
        self.assertGreater(l_at_440, l_at_880 * 1000.0)

        # Swapped expectations must FAIL
        bad_verdict = emu.analyze_channels(
            per_ch,
            sample_rate=rate,
            sample_format=fmt,
            expect_left_freq=880.0,
            expect_right_freq=440.0,
        )
        self.assertFalse(bad_verdict["passed"])
        self.assertEqual(len(bad_verdict["failures"]), 2)

    def test_silence_dropout_detection_and_thresholds(self) -> None:
        # 600 ms tone + 200 ms silence + 200 ms tone => 2 out of 10 windows (20%) silent
        tone1 = emu.generate_pcm_sine(1000.0, 16000, 0.6, amplitude=0.5, channels=1)
        gap = b"\x00" * (int(16000 * 0.2) * 2)
        tone2 = emu.generate_pcm_sine(1000.0, 16000, 0.2, amplitude=0.5, channels=1)
        per_ch = emu.decode_pcm_bytes(tone1 + gap + tone2, channels=1, sample_format="s16le")

        pass_v = emu.analyze_channels(
            per_ch,
            sample_rate=16000,
            window_ms=100.0,
            silence_threshold_db=-50.0,
            expect_freq=1000.0,
            max_dropout_pct=25.0,
        )
        self.assertTrue(pass_v["passed"], pass_v["failures"])
        self.assertEqual(pass_v["total_windows"], 10)
        self.assertEqual(pass_v["dropout_windows"], 2)
        self.assertAlmostEqual(pass_v["dropout_pct"], 20.0, delta=0.1)

        fail_v = emu.analyze_channels(
            per_ch,
            sample_rate=16000,
            window_ms=100.0,
            silence_threshold_db=-50.0,
            expect_freq=1000.0,
            max_dropout_pct=10.0,
            min_rms_db=-5.0,
        )
        self.assertFalse(fail_v["passed"])
        self.assertTrue(any("dropout_pct" in f for f in fail_v["failures"]))
        self.assertTrue(any("overall_rms_db" in f for f in fail_v["failures"]))

    def test_noise_signal_fails_snr_check(self) -> None:
        rng = random.Random(42)
        noise = [rng.uniform(-0.1, 0.1) for _ in range(8000)]
        verdict = emu.analyze_channels(
            [noise],
            sample_rate=16000,
            window_ms=100.0,
            min_snr_db=15.0,
        )
        self.assertFalse(verdict["passed"])
        self.assertTrue(any("snr_db" in f for f in verdict["failures"]))

    def test_cli_analyze_pcm_and_capture_analyze_file(self) -> None:
        script = TOOLS_DIR / "airpods_pro2_emulator.py"
        pcm = emu.generate_pcm_sine(1200.0, 8000, 0.5, amplitude=0.4, channels=1)
        with tempfile.TemporaryDirectory() as td:
            raw_path = Path(td) / "cvsd_8k.raw"
            raw_path.write_bytes(pcm)

            res = subprocess.run(
                [
                    sys.executable,
                    str(script),
                    "analyze-pcm",
                    str(raw_path),
                    "--rate",
                    "8000",
                    "--channels",
                    "1",
                    "--expect-freq",
                    "1200",
                    "--min-rms-db",
                    "-15",
                    "--max-dropout-pct",
                    "0",
                ],
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                check=False,
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            data = json.loads(res.stdout)
            self.assertTrue(data["passed"])
            self.assertAlmostEqual(data["channel_results"][0]["dominant_freq_hz"], 1200.0, delta=2.0)

            res_fail = subprocess.run(
                [
                    sys.executable,
                    str(script),
                    "capture-analyze",
                    "--input",
                    str(raw_path),
                    "--rate",
                    "8000",
                    "--channels",
                    "1",
                    "--skip-ms",
                    "0",
                    "--expect-freq",
                    "440",
                ],
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                check=False,
            )
            self.assertEqual(res_fail.returncode, 1)
            fail_data = json.loads(res_fail.stdout)
            self.assertFalse(fail_data["passed"])

    def test_pcm_formats_decode_and_gain_scaling(self) -> None:
        # u8, s32le, f32le encode + decode + gain scaling
        for fmt in ("u8", "s16le", "s32le", "f32le"):
            pcm = emu.generate_pcm_sine(440.0, 16000, 0.1, amplitude=0.5, channels=1, sample_format=fmt)
            decoded = emu.decode_pcm_bytes(pcm, channels=1, sample_format=fmt)
            self.assertEqual(len(decoded[0]), 1600)
            scaled = emu._scale_pcm(pcm, fmt, 0.5)
            decoded_scaled = emu.decode_pcm_bytes(scaled, channels=1, sample_format=fmt)
            rms_orig, _, _ = emu._rms_and_peak_db(decoded[0])
            rms_half, _, _ = emu._rms_and_peak_db(decoded_scaled[0])
            self.assertAlmostEqual(rms_orig - rms_half, 6.02, delta=0.5)

        # s24le packed 24-bit signed little-endian decoding (positive and negative values)
        def pack_s24(val: int) -> bytes:
            raw = val & 0xFFFFFF
            return bytes((raw & 0xFF, (raw >> 8) & 0xFF, (raw >> 16) & 0xFF))

        s24_bytes = pack_s24(4194304) + pack_s24(-4194304)  # +0.5 and -0.5 in 2-ch frame
        s24_ch = emu.decode_pcm_bytes(s24_bytes, channels=2, sample_format="s24le")
        self.assertAlmostEqual(s24_ch[0][0], 0.5, delta=1e-5)
        self.assertAlmostEqual(s24_ch[1][0], -0.5, delta=1e-5)

    def test_argument_validation_and_wav_float_guard(self) -> None:
        with self.assertRaises(ValueError):
            emu.generate_pcm_sine(0.0, 16000, 0.1)
        with self.assertRaises(ValueError):
            emu.generate_pcm_sine(8000.0, 16000, 0.1)  # >= Nyquist
        with self.assertRaises(ValueError):
            emu.generate_pcm_sine(440.0, 16000, 0.1, channels=2, right_freq_hz=9000.0)
        with self.assertRaises(ValueError):
            emu.write_wav_file("/tmp/unused.wav", b"\x00" * 4, 16000, 1, sample_width=4, sample_format="f32le")

        per_ch = [[0.1] * 1600]
        with self.assertRaises(ValueError):
            emu.analyze_channels(per_ch, sample_rate=16000, skip_ms=200.0)  # exceeds 100 ms duration
        with self.assertRaises(ValueError):
            emu.analyze_channels(per_ch, sample_rate=0)
        with self.assertRaises(ValueError):
            emu.analyze_channels(per_ch, sample_rate=16000, window_ms=-5.0)
        with self.assertRaises(ValueError):
            emu.analyze_channels(per_ch, sample_rate=16000, max_dropout_pct=150.0)

        script = TOOLS_DIR / "airpods_pro2_emulator.py"
        with tempfile.TemporaryDirectory() as td:
            raw_path = Path(td) / "tiny.raw"
            raw_path.write_bytes(emu.generate_pcm_sine(440.0, 16000, 0.2, channels=1))
            for bad_args in (
                ["analyze-pcm", str(raw_path), "--rate", "0"],
                ["analyze-pcm", str(raw_path), "--channels", "0"],
                ["analyze-pcm", str(raw_path), "--window-ms", "0"],
                ["analyze-pcm", str(raw_path), "--skip-ms", "500"],
                ["analyze-pcm", str(raw_path), "--max-dropout-pct", "105"],
                ["inject-mic", "--freq", "9000", "--rate", "16000"],
                ["inject-mic", "--format", "f32le", "--save-wav", str(Path(td) / "bad.wav")],
                ["serve", "--alias", "   "],
            ):
                res = subprocess.run(
                    [sys.executable, str(script), *bad_args],
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    text=True,
                    check=False,
                )
                self.assertNotEqual(res.returncode, 0, f"Expected failure for {bad_args}")

    def test_desktop_default_safety_guard(self) -> None:
        baseline = ("alsa_output.razer", "alsa_input.rode")
        with mock.patch.object(emu, "get_default_sink_and_source", return_value=baseline):
            self.assertTrue(emu._verify_desktop_defaults(baseline))

        with mock.patch.object(
            emu,
            "get_default_sink_and_source",
            return_value=("bluez_output.B0_60_88_AE_1B_C1.1", "alsa_input.rode"),
        ):
            with self.assertRaises(RuntimeError):
                emu._verify_desktop_defaults(baseline)

    def test_pipewire_stream_input_discovery_and_inject_mic_routing(self) -> None:
        pw_objects = [
            {
                "id": 201,
                "type": "PipeWire:Interface:Node",
                "info": {
                    "state": "running",
                    "props": {
                        "node.name": "bluez_output.B0_60_88_AE_1B_C1.1",
                        "media.class": "Stream/Input/Audio",
                        "api.bluez5.profile": "headset-audio-gateway",
                        "api.bluez5.codec": "msbc",
                    },
                },
            },
            {
                "id": 202,
                "type": "PipeWire:Interface:Port",
                "info": {
                    "props": {
                        "node.id": 201,
                        "port.name": "input_MONO",
                        "port.direction": "in",
                    }
                },
            },
        ]

        def fake_pactl(args: list[str]) -> list[dict]:
            if args == ["list", "cards"]:
                return [
                    {
                        "name": "bluez_card.B0_60_88_AE_1B_C1",
                        "active_profile": "audio-gateway",
                        "profiles": {"audio-gateway": {"available": True}},
                        "properties": {"api.bluez5.address": "B0:60:88:AE:1B:C1"},
                    }
                ]
            if args == ["list", "source-outputs"]:
                return [
                    {
                        "index": 55,
                        "corked": False,
                        "sample_specification": "s16le 1ch 16000Hz",
                        "properties": {"node.name": "bluez_output.B0_60_88_AE_1B_C1.1"},
                    }
                ]
            return []

        popens: list[list[str]] = []
        run_cmds: list[list[str]] = []

        class FakeProc:
            def __init__(self, cmd: list[str]) -> None:
                self.cmd = cmd
                self.returncode = 0
                self.stdout = io.BytesIO(b"")
                self.stdin = io.BytesIO()
                self.stderr = io.BytesIO(b"")

            def poll(self) -> int:
                return 0

            def communicate(self, input: bytes = b"", timeout: float | None = None) -> tuple[bytes, bytes]:
                self.written = input
                return b"", b""

            def terminate(self) -> None:
                pass

            def wait(self, timeout: float | None = None) -> int:
                return 0

        def fake_popen(cmd: list[str], **_kwargs: object) -> FakeProc:
            popens.append(cmd)
            return FakeProc(cmd)

        def fake_run_cmd(cmd: list[str], timeout: float = 10.0) -> subprocess.CompletedProcess[str]:
            run_cmds.append(cmd)
            if cmd[:2] == ["pw-link", "-o"]:
                return subprocess.CompletedProcess(cmd, 0, stdout=f"{cmd[2]}:output_MONO\n", stderr="")
            return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")

        with (
            mock.patch.object(emu, "pactl_json", side_effect=fake_pactl),
            mock.patch.object(emu, "pw_dump_json", return_value=pw_objects),
            mock.patch.object(emu, "get_default_sink_and_source", return_value=("alsa_out.razer", "alsa_in.rode")),
            mock.patch.object(emu.subprocess, "Popen", side_effect=fake_popen),
            mock.patch.object(emu, "_run_cmd", side_effect=fake_run_cmd),
            mock.patch("sys.stdout", new_callable=io.StringIO) as fake_out,
        ):
            # Explicit --sink must still resolve stream-input metadata
            info = emu.resolve_bluez_node_info("sink", explicit_node="bluez_output.B0_60_88_AE_1B_C1.1")
            self.assertEqual(info["kind"], "stream-input")
            self.assertEqual(info["input_ports"], ["bluez_output.B0_60_88_AE_1B_C1.1:input_MONO"])

            args = argparse.Namespace(
                peer="B0:60:88:AE:1B:C1",
                sink=None,
                freq=1000.0,
                rate=16000,
                channels=1,
                format="s16le",
                amplitude=0.5,
                duration=0.1,
                save_raw=None,
                save_wav=None,
                allow_non_bluez=False,
            )
            rc = emu.cmd_inject_mic(args)
            self.assertEqual(rc, 0)
            payload = json.loads(fake_out.getvalue())
            self.assertEqual(payload["sink_kind"], "stream-input")
            self.assertEqual(payload["backend"], "pw-cat+pw-link")
            self.assertTrue(payload["desktop_defaults_untouched"])

        self.assertEqual(popens[0][0], "pw-cat")
        self.assertIn("--target", popens[0])
        self.assertIn("0", popens[0])
        pw_links = [c for c in run_cmds if c[0] == "pw-link" and "-o" not in c and "-i" not in c]
        self.assertEqual(len(pw_links), 1)
        self.assertTrue(pw_links[0][2].endswith("bluez_output.B0_60_88_AE_1B_C1.1:input_MONO"))

    def test_audio_sink_paplay_and_loopback_routing(self) -> None:
        def fake_pactl(args: list[str]) -> list[dict]:
            if args == ["list", "sink-inputs"]:
                return [
                    {
                        "index": 77,
                        "corked": False,
                        "properties": {"node.name": "bluez_input.B0_60_88_AE_1B_C1.2"},
                    }
                ]
            if args == ["list", "sinks"]:
                return [
                    {
                        "name": "bluez_output.B0_60_88_AE_1B_C1.1",
                        "state": "RUNNING",
                        "properties": {"api.bluez5.profile": "headset-audio-gateway"},
                    }
                ]
            return []

        pcm_sample = emu.generate_pcm_sine(600.0, 16000, 0.04, channels=1)
        popens: list[list[str]] = []

        class FakeLoopProc:
            def __init__(self, cmd: list[str]) -> None:
                self.cmd = cmd
                self.returncode = 0
                self.stdout = io.BytesIO(pcm_sample) if cmd[0] == "parecord" else io.BytesIO(b"")
                self.stdin = io.BytesIO()
                self.stderr = io.BytesIO(b"")

            def poll(self) -> int:
                return 0

            def communicate(self, input: bytes = b"", timeout: float | None = None) -> tuple[bytes, bytes]:
                return b"", b""

            def terminate(self) -> None:
                pass

            def wait(self, timeout: float | None = None) -> int:
                return 0

        with (
            mock.patch.object(emu, "pactl_json", side_effect=fake_pactl),
            mock.patch.object(emu, "pw_dump_json", return_value=[]),
            mock.patch.object(emu, "get_default_sink_and_source", return_value=("alsa_out.razer", "alsa_in.rode")),
            mock.patch.object(emu.subprocess, "Popen", side_effect=lambda cmd, **_kw: popens.append(cmd) or FakeLoopProc(cmd)),
            mock.patch("sys.stdout", new_callable=io.StringIO) as fake_out,
        ):
            args = argparse.Namespace(
                peer="B0:60:88:AE:1B:C1",
                source=None,
                sink=None,
                rate=16000,
                channels=1,
                format="s16le",
                gain=0.5,
                duration=0.5,
                allow_non_bluez=False,
            )
            rc = emu.cmd_loopback(args)
            self.assertEqual(rc, 0)
            payload = json.loads(fake_out.getvalue())
            self.assertEqual(payload["source_kind"], "sink-input")
            self.assertEqual(payload["sink_kind"], "sink")
            self.assertEqual(payload["backend"], "paplay")
            self.assertEqual(payload["bytes_forwarded"], len(pcm_sample))
            self.assertTrue(payload["desktop_defaults_untouched"])

        self.assertIn("--monitor-stream=77", popens[0])
        self.assertEqual(popens[1][0], "paplay")

    def test_mock_dbus_adapter_save_and_partial_restore(self) -> None:
        set_calls: list[tuple[str, object]] = []
        recorded_events: list[tuple[str, dict]] = []

        class FakeAdapterProps:
            def __init__(self, initial_powered: bool) -> None:
                self._initial_powered = initial_powered

            def GetAll(self, _iface: str) -> dict:
                return {
                    "Address": "04:68:74:9D:F5:04",
                    "Powered": self._initial_powered,
                    "Alias": "asrock",
                    "Discoverable": False,
                    "DiscoverableTimeout": 180,
                    "Pairable": True,
                }

            def Set(self, _iface: str, name: str, val: object) -> None:
                set_calls.append((name, val))
                # Simulate failure on DiscoverableTimeout while still restoring remaining properties
                if name == "DiscoverableTimeout" and int(val) == 180:  # type: ignore[arg-type]
                    raise RuntimeError("transient dbus error")

        class FakeDbusModule:
            Boolean = staticmethod(lambda x: bool(x))
            String = staticmethod(lambda x: str(x))
            UInt32 = staticmethod(lambda x: int(x))

        def make_srv(initial_powered: bool) -> emu.AirPodsEmulatorServer:
            srv = emu.AirPodsEmulatorServer.__new__(emu.AirPodsEmulatorServer)
            srv.adapter = "hci0"
            srv.adapter_path = "/org/bluez/hci0"
            srv.alias = "AirPods Pro 2 (Mock)"
            srv.peer = None
            srv.status_file = None
            srv.poll_interval = 1.0
            srv.auto_trust = True
            srv.adapter_props = FakeAdapterProps(initial_powered)
            srv.saved_state = {}
            srv.events = []
            srv.agent = None
            srv._restored = False
            srv.record_event = lambda kind, data: recorded_events.append((kind, data))  # type: ignore[method-assign]
            return srv

        with mock.patch.object(emu, "dbus", FakeDbusModule):
            # Case 1: Powered=False must restore Alias/Discoverable*/Pairable BEFORE Powered=False
            srv_off = make_srv(initial_powered=False)
            srv_off.save_and_configure_adapter()
            self.assertFalse(srv_off.saved_state["Powered"])
            self.assertEqual(srv_off.saved_state["Alias"], "asrock")

            set_calls.clear()
            srv_off.restore_adapter()
            self.assertEqual(
                [name for name, _ in set_calls],
                ["Alias", "DiscoverableTimeout", "Discoverable", "Pairable", "Powered"],
            )
            self.assertEqual(set_calls[-1], ("Powered", False))
            self.assertEqual(recorded_events[-1][0], "adapter_restore_error")
            self.assertIn("DiscoverableTimeout", recorded_events[-1][1]["errors"])

            # Idempotent second call
            set_calls.clear()
            srv_off.restore_adapter()
            self.assertEqual(set_calls, [])

            # Case 2: Powered=True must restore Powered=True FIRST before other properties
            srv_on = make_srv(initial_powered=True)
            srv_on.save_and_configure_adapter()
            self.assertTrue(srv_on.saved_state["Powered"])
            set_calls.clear()
            srv_on.restore_adapter()
            self.assertEqual(
                [name for name, _ in set_calls],
                ["Powered", "Alias", "DiscoverableTimeout", "Discoverable", "Pairable"],
            )
            self.assertEqual(set_calls[0], ("Powered", True))


if __name__ == "__main__":
    unittest.main(verbosity=2)
