import binascii
import importlib.util
import json
import math
import struct
import sys
import tempfile
import unittest
from unittest import mock
from pathlib import Path

MODULE_PATH = Path(__file__).resolve().parents[1] / "record_imu.py"
SPEC = importlib.util.spec_from_file_location("record_imu", MODULE_PATH)
recorder = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(recorder)


def packet(timestamp=1, sequence=0, valid=1, accel=(0.0, 0.0, 1.0)):
    prefix = struct.pack("<4sQ6fIBB", b"WIMU", timestamp, *accel,
                         0.0, 90.0, -30.0, sequence, valid, 1)
    return prefix + struct.pack("<H", binascii.crc_hqx(prefix, 0xFFFF))


class SensorRecordingTests(unittest.TestCase):
    def test_fragmentation_at_every_small_chunk_size(self):
        source = packet(100, 0) + packet(4560, 1)
        for size in range(1, 65):
            decoder = recorder.StreamDecoder()
            records = []
            for start in range(0, len(source), size):
                records.extend(decoder.feed(source[start:start + size]))
            self.assertEqual(2, len(records), size)
            self.assertEqual(90.0, records[0][5])
            self.assertEqual(0, decoder.sequence_gaps)

    def test_corrupt_candidate_is_skipped_without_inventing_samples(self):
        damaged = bytearray(packet(4560, 1))
        damaged[16] ^= 1
        decoder = recorder.StreamDecoder()
        records = decoder.feed(packet(100, 0) + damaged + packet(9020, 2))
        self.assertEqual([100, 9020], [row[0] for row in records])
        self.assertEqual(1, decoder.sequence_gaps)
        self.assertEqual(1, decoder.corrupt_candidates)

    def test_log_noise_and_partial_tail_remain_visible(self):
        decoder = recorder.StreamDecoder()
        records = decoder.feed(b"status offline\r\n" + packet(100, 2) + b"WIM")
        self.assertEqual(1, len(records))
        self.assertGreater(decoder.skipped_bytes, 0)
        self.assertEqual(2, decoder.sequence_gaps)
        self.assertEqual(b"WIM", decoder.buffer)

    def test_timestamp_restart_or_duplicate_is_explicit(self):
        for next_time in (100, 99):
            decoder = recorder.StreamDecoder()
            decoder.feed(packet(100, 0))
            with self.assertRaisesRegex(ValueError, "reversed/repeated"):
                decoder.feed(packet(next_time, 1))

    def test_nonfinite_packet_with_valid_crc_is_rejected(self):
        decoder = recorder.StreamDecoder()
        self.assertEqual([], decoder.feed(packet(accel=(math.nan, 0.0, 1.0))))
        self.assertEqual(1, decoder.corrupt_candidates)

    def test_invalid_flag_is_preserved(self):
        records = recorder.StreamDecoder().feed(packet(valid=0))
        self.assertEqual(0, records[0][-1])

    def test_document_preserves_calibration_and_public_configuration_only(self):
        decoder = recorder.StreamDecoder()
        rows = decoder.feed(packet(100, 0))
        calibration = {"gyro_bias_dps": [0.0, 0.0, 0.0], "gravity_reference_g": 1.0,
                       "accel_noise_floor_g": 0.003, "gyro_noise_floor_dps": 0.15}
        result = recorder.document(rows, {"calibration": calibration, "profile": "percussion",
                                          "private": "not-copied"}, decoder,
                                   {"kind": "unknown"})
        self.assertEqual(calibration, result["calibration"])
        self.assertNotIn("private", json.dumps(result))
        self.assertFalse(result["capture"]["physical_lighting_observed"])
        self.assertTrue(result["csv"].startswith(recorder.HEADER + "\n"))
        self.assertEqual("unknown", result["source"]["kind"])

    def test_offline_header_metadata_and_crc_records_decode(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "capture.bin"
            path.write_bytes(recorder.METADATA_PREFIX + b'{"profile":"ambient"}\n' +
                             packet(100, 0) + packet(4560, 1))
            records, metadata, decoder = recorder.decode_file(path)
            self.assertEqual(2, len(records))
            self.assertEqual("ambient", metadata["profile"])
            self.assertEqual(0, decoder.corrupt_candidates)

    def test_calibration_copies_only_public_finite_numeric_fields(self):
        calibration = {"gyro_bias_dps": [0.0, 1.0, -1.0], "gravity_reference_g": 1.0,
                       "accel_noise_floor_g": 0.003, "gyro_noise_floor_dps": 0.15,
                       "private": "not-copied"}
        self.assertNotIn("private", recorder.public_calibration(calibration))
        for invalid in (float("nan"), True, "1.0", {"private": "not-copied"}):
            with self.assertRaisesRegex(ValueError, "calibration"):
                recorder.public_calibration({**calibration, "gravity_reference_g": invalid})

    def test_instrument_metadata_cannot_carry_nested_or_unknown_values(self):
        self.assertEqual({"profile": "ambient", "output_gain": 1.0},
                         recorder.public_instrument({"profile": "ambient", "output_gain": 1.0,
                                                     "private": "not-copied"}))
        for invalid in ({"profile": {"private": "not-copied"}}, {"response": float("inf")},
                        {"packet_rate_hz": True}, {"packet_rate_hz": 50.5}):
            with self.assertRaisesRegex(ValueError, "instrument"):
                recorder.public_instrument(invalid)

    def test_explicit_capture_stops_and_preserves_bounded_final_read(self):
        connection = mock.Mock()
        connection.in_waiting = 88
        connection.readline.return_value = recorder.METADATA_PREFIX + b'{"profile":"ambient"}\n'
        connection.read.return_value = packet(100, 0) + packet(120000101, 1)
        fake_serial = mock.Mock()
        fake_serial.Serial.return_value = connection
        with mock.patch.dict(sys.modules, {"serial": fake_serial}), mock.patch.object(
                recorder.time, "monotonic", side_effect=[0, 0, 0, 0, 121]):
            rows, metadata, decoder = recorder.capture_serial("explicit-test-port", 120, 115200)
        self.assertEqual([100], [row[0] for row in rows])
        self.assertEqual(1, decoder.limit_discarded_records)
        self.assertEqual([mock.call(b"t"), mock.call(b"T"), mock.call(b"t")],
                         connection.write.call_args_list)
        self.assertIs(connection.dtr, False)
        self.assertIs(connection.rts, False)
        connection.close.assert_called_once()
        self.assertEqual(1, recorder.document(rows, metadata, decoder, {})["capture"]["samples"])

    def test_empty_and_overlong_recordings_fail(self):
        decoder = recorder.StreamDecoder()
        with self.assertRaisesRegex(ValueError, "no complete"):
            recorder.document([], {}, decoder, {})
        rows = [(0, 0, 0, 1, 0, 0, 0, 1), (120000001, 0, 0, 1, 0, 0, 0, 1)]
        with self.assertRaisesRegex(ValueError, "exceeds"):
            recorder.document(rows, {}, decoder, {})


if __name__ == "__main__":
    unittest.main()
