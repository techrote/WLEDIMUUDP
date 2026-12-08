"""Executed contracts for native replay, truthful provenance and loopback HTTP."""
from __future__ import annotations

import hashlib
import http.client
import json
import math
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import threading
import unittest

from fixtures import CSV_HEADER, SCORES, make_trace
from server import (
    CONFIG_DEFAULTS, LabError, LabServer, NativeEngine, find_engine,
    strict_json, validate_config, validate_network, validate_trace,
)


def stationary_csv(count=500, period_us=4460, origin=0):
    rows = [CSV_HEADER]
    rows.extend(f"{origin + i * period_us},0,0,1,0,0,0,1" for i in range(count))
    return "\n".join(rows) + "\n"


def wrapped(csv, kind="synthetic"):
    return {
        "schema": "wledimuudp.imu-trace.v1", "title": "Test trace",
        "source": {"kind": kind, "description": "Deterministic automated test input."},
        "csv": csv,
    }


class FixtureAndInputTests(unittest.TestCase):
    def test_seeded_scores_are_exactly_repeatable(self):
        one = make_trace({"score": "performance", "seed": 123})
        self.assertEqual(one, make_trace({"score": "performance", "seed": 123}))
        self.assertNotEqual(one["csv"], make_trace({"score": "performance", "seed": 124})["csv"])

    def test_every_score_has_monotonic_bounded_sensor_samples_and_provenance(self):
        for score in SCORES:
            with self.subTest(score=score["id"]):
                trace = make_trace({"score": score["id"], "duration_s": 12})
                self.assertEqual(trace["source"]["kind"], "synthetic")
                rows = trace["csv"].splitlines()
                self.assertEqual(rows[0], CSV_HEADER)
                previous = -1
                for row in rows[1:]:
                    parts = row.split(",")
                    self.assertEqual(len(parts), 8)
                    timestamp = int(parts[0])
                    self.assertGreater(timestamp, previous)
                    previous = timestamp
                    values = [float(v) for v in parts[1:7]]
                    self.assertTrue(all(math.isfinite(v) for v in values))
                    self.assertTrue(all(abs(v) <= 8 for v in values[:3]))
                    self.assertTrue(all(abs(v) <= 1024 for v in values[3:]))
                    self.assertIn(parts[7], ("0", "1"))

    def test_score_has_a_stationary_calibration_lead_in(self):
        trace = make_trace({"score": "percussion"})
        for row in trace["csv"].splitlines()[1:257]:
            parts = row.split(",")
            self.assertLess(math.sqrt(sum(float(v) ** 2 for v in parts[4:7])), 0.1)
            self.assertLess(abs(float(parts[3]) - 1), 0.002)

    def test_generator_rejects_unbounded_or_ambiguous_controls(self):
        for options in (
            {"duration_s": 121}, {"duration_s": 0}, {"seed": 1.25},
            {"seed": -1}, {"tempo_bpm": float("nan")}, {"intensity": True},
            {"score": "not-a-score"}, {"shell": "anything"},
        ):
            with self.subTest(options=options):
                with self.assertRaises(ValueError):
                    make_trace(options)

    def test_json_rejects_nonfinite_values(self):
        for value in ('{"x":NaN}', '{"x":Infinity}', '{"x":-Infinity}'):
            with self.assertRaises(LabError):
                strict_json(value)

    def test_unknown_trace_provenance_stays_unknown(self):
        trace = validate_trace(wrapped(stationary_csv(), "unknown"))
        self.assertEqual(trace["source"]["kind"], "unknown")

    def test_config_rejects_unknown_keys_booleans_and_unbounded_rates(self):
        for data in ({"exec": "x"}, {"gain": True}, {"rate_hz": 51}, {"rate_hz": 0},
                     {"rate_hz": 25.5}, {"profile": "microphone"}, {"response": float("inf")}):
            with self.subTest(data=data):
                with self.assertRaises(LabError):
                    validate_config(data)

    def test_trace_rejects_wrong_schema_and_unbounded_csv(self):
        for trace in ({}, {**wrapped("x"), "schema": "audio"},
                      wrapped("x" * (3 * 1024 * 1024 + 1)), wrapped("é"),
                      {**wrapped(stationary_csv()), "source": {"kind": "microphone"}}):
            with self.assertRaises(LabError):
                validate_trace(trace)

    def test_outage_is_bounded_and_unambiguous(self):
        self.assertEqual(validate_network({}), {"outage_start_s": 0.0, "outage_end_s": 0.0})
        for model in ({"outage_start_s": 5}, {"outage_start_s": 5, "outage_end_s": 4},
                      {"outage_end_s": 121}, {"destination": "1.2.3.4"}):
            with self.assertRaises(LabError):
                validate_network(model)


class NativeReplayTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.binary = find_engine(os.environ.get("KINETIC_PROBE"))
        cls.engine = NativeEngine(cls.binary)
        cls.score = make_trace({"score": "showcase", "duration_s": 18})

    def replay(self, trace=None, **config):
        return self.engine.replay(
            validate_trace(self.score if trace is None else trace),
            validate_config(config), validate_network({}),
        )

    def cli(self, csv, *args):
        return subprocess.run(
            [str(self.binary), "replay", *args], input=csv.encode("ascii"),
            capture_output=True, timeout=20, check=False,
        )

    def test_engine_declares_exact_offline_schema_and_all_profiles(self):
        info = self.engine.description
        self.assertEqual(info["packet_bytes"], 44)
        self.assertFalse(info["network_emission"])
        self.assertTrue(info["synthetic_spectrum"])
        self.assertEqual({p["slug"] for p in info["profiles"]},
                         {"balanced", "ambient", "performance", "percussion", "orientation"})

    def test_replaced_engine_cannot_reuse_stale_artifact_identity(self):
        with tempfile.TemporaryDirectory(prefix="kinetic-engine-test-") as directory:
            copied = Path(directory) / self.binary.name
            shutil.copy2(self.binary, copied)
            engine = NativeEngine(copied)
            with copied.open("ab") as stream:
                stream.write(b"\0")
            with self.assertRaisesRegex(LabError, "changed since startup"):
                engine.replay(
                    validate_trace(wrapped(stationary_csv(10))),
                    validate_config({"calibration": "reference"}), validate_network({}),
                )

    def test_actual_packet_bytes_decode_to_every_displayed_field(self):
        result = self.replay()
        self.assertGreater(len(result["frames"]), 500)
        for frame in result["frames"]:
            packet = frame["packet"]
            raw = bytes.fromhex(packet["hex"])
            self.assertEqual(len(raw), 44)
            self.assertEqual(raw[:6], b"00002\0")
            self.assertEqual(bytes(raw[i] for i in (6, 7, 17, 34, 35)), b"\0" * 5)
            self.assertEqual(list(raw[18:34]), packet["fftResult"])
            self.assertTrue(all(v <= 254 for v in raw[18:34]))
            self.assertEqual(raw[16], packet["samplePeak"])
            for offset, field in ((8, "sampleRaw"), (12, "sampleSmth"), (36, "FFT_Magnitude"), (40, "FFT_MajorPeak")):
                value = struct.unpack_from("<f", raw, offset)[0]
                # Native JSON prints max_digits10; reading it back as binary32
                # must reproduce the exact original bytes, not approximate UI DSP.
                self.assertEqual(struct.pack("<f", packet[field]), struct.pack("<f", value))
            self.assertTrue(packet["valid"])
        digest = hashlib.sha256(b"".join(bytes.fromhex(f["packet"]["hex"]) for f in result["frames"])).hexdigest()
        self.assertEqual(digest, result["packet_sha256"])

    def test_repeated_replay_is_byte_deterministic(self):
        first = self.replay()
        second = self.replay()
        self.assertEqual(first, second)
        self.assertEqual(first["trace_sha256"], hashlib.sha256(self.score["csv"].encode("ascii")).hexdigest())
        self.assertEqual(first["summary"]["actual_packets_sent"], 0)

    def test_distinct_profiles_produce_distinct_control_streams(self):
        streams = set()
        for profile in ("balanced", "ambient", "performance", "percussion", "orientation"):
            result = self.replay(profile=profile)
            streams.add(result["packet_sha256"])
        self.assertEqual(len(streams), 5)

    def test_packet_clock_is_independent_of_sensor_clock_and_never_looks_ahead(self):
        result = self.replay(wrapped(stationary_csv(500)), calibration="reference")
        frames = result["frames"]
        self.assertEqual(result["meta"]["scheduler"], "independent-ideal-packet-clock")
        self.assertGreater(len(frames), 105)
        self.assertTrue(any(f["timestamp_us"] != f["sensor"]["timestamp_us"] for f in frames))
        for previous, frame in zip(frames, frames[1:]):
            self.assertEqual(frame["timestamp_us"] - previous["timestamp_us"], 20000)
        for frame in frames:
            self.assertLessEqual(frame["sensor"]["timestamp_us"], frame["timestamp_us"])
            self.assertEqual(frame["features"]["timestamp_us"], frame["sensor"]["timestamp_us"])

    def test_nondivisor_rate_uses_ceiling_period(self):
        result = self.replay(wrapped(stationary_csv(500)), calibration="reference", rate_hz=29)
        self.assertEqual(result["summary"]["packet_period_us"], math.ceil(1_000_000 / 29))
        self.assertGreaterEqual(result["summary"]["minimum_frame_interval_us"], math.ceil(1_000_000 / 29))

    def test_simulated_outage_changes_eligibility_not_mapping(self):
        trace = validate_trace(self.score)
        cfg = validate_config({})
        connected = self.engine.replay(trace, cfg, validate_network({}))
        outage = self.engine.replay(trace, cfg, validate_network({"outage_start_s": 8, "outage_end_s": 10}))
        self.assertEqual(connected["packet_sha256"], outage["packet_sha256"])
        self.assertEqual(connected["summary"]["generated_frames"], outage["summary"]["generated_frames"])
        self.assertGreater(outage["summary"]["suppressed_frames"], 0)
        for frame in outage["frames"]:
            self.assertEqual(frame["emission_eligible"], not (8e6 <= frame["t_us"] < 10e6))
        self.assertEqual(outage["summary"]["actual_packets_sent"], 0)

    def test_sample_gap_never_generates_from_stale_features(self):
        trace = make_trace({"score": "recovery", "duration_s": 15})
        result = self.replay(trace)
        self.assertTrue(any(e["event"] == "timing-gap" for e in result["events"]))
        self.assertTrue(any(e["event"] == "input-invalid" for e in result["events"]))
        self.assertTrue(any(e["event"] == "input-recovered" for e in result["events"]))
        for frame in result["frames"]:
            self.assertLessEqual(frame["timestamp_us"] - frame["features"]["timestamp_us"], 100000)
        self.assertFalse(any(10.11e6 < f["t_us"] < 10.69e6 for f in result["frames"]))

    def test_provided_calibration_reports_effective_parameters(self):
        trace = wrapped(stationary_csv(100), "captured")
        trace["calibration"] = {
            "gyro_bias_dps": [0.0, 0.0, 0.0], "gravity_reference_g": 1,
            "accel_noise_floor_g": 0, "gyro_noise_floor_dps": 0,
        }
        result = self.replay(trace)
        event = result["events"][0]
        self.assertEqual(result["meta"]["config"]["calibration"], "provided")
        self.assertEqual(result["source"]["kind"], "captured")
        self.assertEqual(event["calibration"], result["summary"]["final_calibration"])
        self.assertGreater(event["calibration"]["accel_noise_floor_g"], 0)
        self.assertGreater(event["calibration"]["gyro_noise_floor_dps"], 0)

    def test_startup_requires_a_qualified_stationary_window(self):
        trace = wrapped(CSV_HEADER + "\n" + "\n".join(f"{i*5000},0,0,1,100,0,0,1" for i in range(600)) + "\n")
        result = self.replay(trace)
        self.assertFalse(result["summary"]["calibrated"])
        self.assertEqual(result["summary"]["generated_frames"], 0)
        self.assertEqual(result["summary"]["calibration_rejections"], 2)

    def test_gain_zero_mutes_new_profiles_without_changing_legacy_contract(self):
        for profile in ("ambient", "performance", "percussion", "orientation"):
            result = self.replay(profile=profile, gain=0)
            self.assertTrue(all(f["packet"]["sampleSmth"] == 0 and not any(f["packet"]["fftResult"]) for f in result["frames"]))
        first = self.replay(profile="balanced")
        muted_control = self.replay(profile="balanced", gain=0)
        self.assertEqual(first["packet_sha256"], muted_control["packet_sha256"])

    def test_malformed_csv_is_rejected_before_any_partial_output(self):
        bad_traces = [
            "wrong,header\n0,0,0,1,0,0,0,1\n",
            CSV_HEADER + "\n0,nan,0,1,0,0,0,1\n",
            CSV_HEADER + "\n0,0,0,1,0,0,inf,1\n",
            CSV_HEADER + "\n0,0,0,1,0,0,0,true\n",
            CSV_HEADER + "\n0,0,0,1,0,0,0,1,extra\n",
            CSV_HEADER + "\n0,0,0,33,0,0,0,1\n",
            CSV_HEADER + "\n0,0,0,1,0,0,0,1\n0,0,0,1,0,0,0,1\n",
            CSV_HEADER + "\n5,0,0,1,0,0,0,1\n4,0,0,1,0,0,0,1\n",
            CSV_HEADER + "\n9007199254740992,0,0,1,0,0,0,1\n",
            CSV_HEADER + "\n0,0,0,1,0,0,0,1\n120000001,0,0,1,0,0,0,1\n",
            CSV_HEADER + "\n" + "1" * 513,
        ]
        for csv in bad_traces:
            with self.subTest(csv=csv[:80]):
                process = self.cli(csv)
                self.assertEqual(process.returncode, 2)
                self.assertEqual(process.stdout, b"")

    def test_row_count_bound_precedes_processing(self):
        result = self.cli(stationary_csv(30001, 1))
        self.assertEqual(result.returncode, 2)
        self.assertEqual(result.stdout, b"")
        self.assertIn(b"30000", result.stderr)

    def test_invalid_cli_controls_and_duplicate_flags_are_rejected(self):
        for args in (
            ("--rate", "51"), ("--rate", "-1"), ("--profile", "microphone"),
            ("--gain", "nan"), ("--gain", "-1"), ("--profile", "ambient", "--profile", "percussion"),
            ("--calibration", "reference", "--calibration-values", "0,0,0,1,0.003,0.15"),
            ("--outage-start-us", "10", "--outage-end-us", "9"),
        ):
            with self.subTest(args=args):
                result = self.cli(stationary_csv(10), *args)
                self.assertEqual(result.returncode, 2)
                self.assertEqual(result.stdout, b"")

    def test_large_absolute_timestamps_keep_exact_relative_timing(self):
        result = self.replay(wrapped(stationary_csv(500, origin=9007199000000000)), calibration="reference")
        self.assertEqual(result["meta"]["origin_timestamp_us"], 9007199000000000)
        self.assertEqual(result["summary"]["minimum_frame_interval_us"], 20000)


class HttpBoundaryTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        engine = NativeEngine(find_engine(os.environ.get("KINETIC_PROBE")))
        cls.server = LabServer(0, engine)
        cls.thread = threading.Thread(target=cls.server.serve_forever, kwargs={"poll_interval": 0.05}, daemon=True)
        cls.thread.start()
        cls.origin = f"http://127.0.0.1:{cls.server.server_port}"

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()
        cls.server.server_close()
        cls.thread.join(timeout=2)

    def request(self, method, path, value=None, headers=None, raw=None):
        connection = http.client.HTTPConnection("127.0.0.1", self.server.server_port, timeout=25)
        outgoing = {"Origin": self.origin, "X-Kinetic-Token": self.server.token, "Content-Type": "application/json"}
        outgoing.update(headers or {})
        body = json.dumps(value).encode() if raw is None and value is not None else raw
        try:
            connection.request(method, path, body=body, headers=outgoing)
            response = connection.getresponse()
            return response.status, dict(response.getheaders()), response.read()
        finally:
            connection.close()

    def test_info_and_static_assets_are_local_and_protected(self):
        status, headers, body = self.request("GET", "/api/info")
        self.assertEqual(status, 200)
        info = json.loads(body)
        self.assertFalse(info["network_emission"])
        self.assertEqual(info["token"], self.server.token)
        self.assertIn("frame-ancestors 'none'", headers["Content-Security-Policy"])
        self.assertEqual(headers["Cross-Origin-Resource-Policy"], "same-origin")
        self.assertNotIn("Access-Control-Allow-Origin", headers)
        for path in ("/", "/app.js", "/style.css"):
            self.assertEqual(self.request("GET", path)[0], 200)

    def test_wrong_host_and_foreign_origin_are_rejected(self):
        for method, headers in (
            ("GET", {"Host": "evil.example"}),
            ("GET", {"Origin": "https://evil.example"}),
            ("POST", {"Origin": "https://evil.example"}),
            ("GET", {"Sec-Fetch-Site": "cross-site"}),
            ("GET", {"Sec-Fetch-Site": "same-site"}),
        ):
            self.assertEqual(self.request(method, "/api/info", {}, headers=headers)[0], 403)

    def test_mutation_requires_session_token_and_json(self):
        self.assertEqual(self.request("POST", "/api/generate", {}, headers={"X-Kinetic-Token": ""})[0], 403)
        self.assertEqual(self.request("POST", "/api/generate", {}, headers={"Content-Type": "text/plain"})[0], 415)

    def test_never_serves_config_files_or_arbitrary_paths(self):
        for path in ("/config/wifi.local.hpp", "/../../.git/config", "/server.py", "/api/run", "/?file=secrets"):
            self.assertEqual(self.request("GET", path)[0], 404)
        self.assertEqual(self.request("POST", "/api/run", {"command": "anything"})[0], 404)

    def test_real_http_replay_uses_native_engine_and_emits_no_network_packets(self):
        request = {"trace": wrapped(stationary_csv()), "config": {"calibration": "reference"}}
        status, _, body = self.request("POST", "/api/replay", request)
        self.assertEqual(status, 200)
        replay = json.loads(body)
        self.assertGreater(len(replay["frames"]), 100)
        self.assertEqual(replay["summary"]["actual_packets_sent"], 0)
        self.assertEqual(replay["engine_sha256"], self.server.engine.sha256)
        self.assertEqual(len(bytes.fromhex(replay["frames"][0]["packet"]["hex"])), 44)

    def test_compare_keeps_all_profiles_and_source_identity(self):
        status, _, body = self.request("POST", "/api/compare", {
            "trace": wrapped(stationary_csv(350)), "config": {"calibration": "reference"},
        })
        self.assertEqual(status, 200)
        runs = json.loads(body)["runs"]
        self.assertEqual(len(runs), 5)
        self.assertEqual(len({run["trace_sha256"] for run in runs}), 1)
        self.assertTrue(all(run["summary"]["actual_packets_sent"] == 0 for run in runs))

    def test_oversized_and_nonfinite_requests_are_rejected(self):
        # The server must reject from Content-Length before reading the body.
        # Sending the entire rejected body races an intentional early close.
        self.assertEqual(self.request(
            "POST", "/api/replay", raw=b"{}",
            headers={"Content-Length": str(4 * 1024 * 1024 + 1)},
        )[0], 413)
        self.assertEqual(self.request("POST", "/api/generate", raw=b'{"intensity":NaN}')[0], 400)


if __name__ == "__main__":
    unittest.main()
