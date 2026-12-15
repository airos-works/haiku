#!/usr/bin/env python3
# Distributed under the terms of the MIT License.
"""Check the clocks and failure handling of boot_times.py."""

import io
import sys
import unittest
from unittest.mock import Mock, patch

from boot_times import main, read_boot


LOG = b"""    2.050 boot: firmware 1500 ms, boot loader 500 ms before the kernel
    2.100 scheduler_init: found 4 logical cpus and 3 cache levels
    5.050 BOOT_PROBE start 3000000
    6.050 BOOT_PROBE deskbar 4000000 1
    6.550 BOOT_PROBE tracker 4500000 2
    6.551 BOOT_PROBE ready 4501000
    9.553 BOOT_PROBE healthy 7503000
"""


def read(data, **options):
    path = Mock()
    path.read_bytes.return_value = data
    return read_boot(path, **options)


class BootTimesTest(unittest.TestCase):
    def test_clocks(self):
        self.assertAlmostEqual(read(LOG), 4.501)
        self.assertAlmostEqual(read(LOG, x86=True), 6.501)
        self.assertAlmostEqual(read(LOG, elapsed=True), 6.551)

    def test_x86_cpu_count(self):
        single = LOG.replace(b"4 logical cpus", b"1 logical cpu")
        self.assertAlmostEqual(read(single, x86=True), 4.501)

        for count in (b"", b"0 logical cpus",
                      b"4 logical cpus scheduler_init: found 1 logical cpu"):
            with self.subTest(count=count), self.assertRaises(ValueError):
                read(LOG.replace(b"4 logical cpus", count), x86=True)

    @patch("sys.argv", ["boot_times.py", "--x86", "boot.log"])
    def test_x86_command(self):
        single = LOG.replace(b"4 logical cpus", b"1 logical cpu")
        for log, total in ((single, 4.501), (LOG, 6.501)):
            with self.subTest(total=total), patch("sys.stdout", io.StringIO()) as output:
                with patch("pathlib.Path.read_bytes", return_value=log):
                    main()
                self.assertIn(f"Median {total:.3f} s", output.getvalue())

    def test_missing_clock(self):
        with self.assertRaises(ValueError):
            read(LOG.split(b"\n", 1)[1], x86=True)
        with self.assertRaises(ValueError):
            read(LOG.replace(b"6.551 ", b""), elapsed=True)

    def test_incomplete_or_inconsistent(self):
        for log in (LOG + LOG, LOG.split(b"healthy")[0],
                    LOG.replace(b"4000000 1", b"4000000 0"),
                    LOG.replace(b"4500000", b"4600000"),
                    LOG.replace(b"7503000", b"4502000")):
            with self.subTest(log=log), self.assertRaises(ValueError):
                read(log)

    def test_failure_after_ready(self):
        for failure in (b"PANIC:", b"Welcome to Boot Loader Death Land!",
                        b"Welcome to Kernel Debugging Land",
                        b"Thread 12 entered the debugger: Segment violation",
                        b"BOOT_PROBE failed"):
            with self.subTest(failure=failure), self.assertRaises(ValueError):
                read(LOG + failure)

    @patch("sys.stderr", io.StringIO())
    def test_invalid_arguments(self):
        for args in (["--check", "a"],
                     ["a", "b", "--compare", "c"],
                     ["--x86", "--elapsed", "a"]):
            with self.subTest(args=args), self.assertRaises(SystemExit) as error:
                with patch.object(sys, "argv", ["boot_times.py", *args]):
                    main()
            self.assertEqual(error.exception.code, 2)

    @patch("sys.stdout", io.StringIO())
    @patch("sys.stderr", io.StringIO())
    def test_comparison(self):
        def compare(before, after):
            argv = ["boot_times.py", "--elapsed", "--check", "a", "b", "c",
                    "--compare", "d", "e", "f"]
            with patch.object(sys, "argv", argv):
                with patch("boot_times.read_boot", side_effect=before + after):
                    main()

        compare([7.0, 8.0, 9.0], [6.6, 7.0, 9.0])
        compare([7.0, 8.0, 9.0], [7.0, 8.0, 9.0])
        # Either median can hide a slowdown visible in the other.
        for before, after in (([7.0, 8.0, 9.0], [7.1, 7.5, 9.1]),
                              ([7.0, 7.5, 9.0], [6.9, 8.5, 8.0])):
            with self.subTest(after=after), self.assertRaises(SystemExit) as error:
                compare(before, after)
            self.assertEqual(error.exception.code, 1)


if __name__ == "__main__":
    unittest.main()
