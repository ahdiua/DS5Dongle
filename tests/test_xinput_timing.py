"""XInput timing logic with a simulated clock and no hardware access."""

from contextlib import redirect_stderr, redirect_stdout
import ctypes
import io
from pathlib import Path
import sys
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import xinput_timing as timing


class XInputTimingTests(unittest.TestCase):
    def test_nearest_ranks(self):
        self.assertIsNone(timing.percentiles({}))
        self.assertEqual(timing.percentiles({12: 1}), (12, 12, 12, 12))
        self.assertEqual(timing.percentiles({8: 1, 2: 45, 1: 50, 4: 4}), (1, 2, 4, 8))

    def test_gaps_include_unchanged_packets_and_scheduling_stalls(self):
        reader = Mock(side_effect=[0xfffffffe, 0xfffffffe, 0xffffffff, 0, 0, 8])
        clock = Mock(side_effect=[0, 5, 10, 30, 125, 130])
        changes, gaps = timing.measure(reader, 0, 130, clock)
        self.assertEqual(changes, {20: 1, 100: 1})
        self.assertEqual(gaps, {5: 3, 20: 1, 95: 1})

    def test_first_change_is_not_an_interval(self):
        for packets in ([2, 2, 2], [2, 4, 4]):
            changes, gaps = timing.measure(Mock(side_effect=packets), 0, 2, Mock(side_effect=[0, 1, 2]))
            self.assertFalse(changes)
            self.assertEqual(gaps, {1: 2})

    def test_slot_selection_and_disconnect(self):
        reader = [None, 0, None, 42].__getitem__
        self.assertEqual(timing.select_slot(reader, None), 1)
        self.assertEqual(timing.select_slot(reader, 3), 3)
        with self.assertRaisesRegex(RuntimeError, "槽位 2"):
            timing.select_slot(reader, 2)
        with self.assertRaisesRegex(RuntimeError, "未找到"):
            timing.select_slot(lambda slot: None, None)
        with self.assertRaisesRegex(RuntimeError, "断开"):
            timing.measure(Mock(side_effect=[1, 2, None]), 1, 20, Mock(side_effect=[0, 5, 10]))

    def test_reader_layout_and_errors(self):
        self.assertEqual(ctypes.sizeof(timing.XInputState), 16)
        dll = Mock()
        dll.XInputGetState.side_effect = [0, 1167, 5]
        with patch.object(timing.sys, "platform", "win32"), \
                patch.object(ctypes, "WinDLL", return_value=dll, create=True):
            read = timing.xinput_reader()
            self.assertEqual(read(0), 0)
            self.assertIsNone(read(1))
            with self.assertRaisesRegex(RuntimeError, "5"):
                read(2)

    def test_cli_with_fake_data(self):
        out = io.StringIO()
        with patch.object(timing, "xinput_reader", return_value=lambda slot: 987654321), \
                patch.object(timing, "measure", return_value=({1500000: 2}, {1000: 5})) as measure, \
                redirect_stdout(out):
            self.assertEqual(timing.main(["--slot", "2", "--duration", "0.25"]), 0)
        self.assertEqual(measure.call_args.args[1:], (2, 250000000))
        self.assertIn("P99=1.5000", out.getvalue())
        self.assertIn("max=0.0010", out.getvalue())
        self.assertNotIn("987654321", out.getvalue())

    def test_invalid_arguments_do_not_probe_slots(self):
        with patch.object(timing, "xinput_reader") as reader, redirect_stderr(io.StringIO()):
            for args in (["--duration", "0"], ["--duration", "nan"], ["--duration", "inf"],
                         ["--slot", "4"]):
                with self.assertRaises(SystemExit):
                    timing.main(args)
            reader.assert_not_called()


if __name__ == "__main__":
    unittest.main()
