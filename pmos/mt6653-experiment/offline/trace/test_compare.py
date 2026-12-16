"""Synthetic parser checks. No Android or Linux capture files required."""

import unittest

import compare


class CaptureTests(unittest.TestCase):
    def test_scheduler(self):
        refill = compare.scheduler_words(0xD6010, 0xFFC00000)
        self.assertEqual(refill[:7], [0] * 6 + [0x400000])
        self.assertEqual(refill[-1], 0xFFC00000)
        self.assertEqual(compare.scheduler_words(0xD6060, 0x41114000), [
            0, 0, 0, 0x4000, 0x14000, 0x114000, 0x1114000, 0x41114000])

    def test_rebased_timeout_ignores_earlier_values(self):
        for base in (0xE9000000, 0xEA000000):
            tag = (f"EP tag 02040006 EMI {base >> 16:x}/c00000 "
                   f"misc {(base + compare.MISC) >> 16:x}/9a100\n")
            monitors = "".join(f"monitor {i}={base + offset:x}\n"
                               for i, offset in enumerate(compare.MONITORS, 18))
            log = (monitors + tag + "rings after 0us fwdl=189/189 pc=0080c254\n" +
                   monitors + tag + "PATCH FINISH EVT failed\n")
            self.assertEqual(compare.terminal(log), base)
            with self.assertRaises(ValueError):
                compare.terminal(log.replace(monitors + tag + "PATCH", tag + "PATCH"))

    def test_transition(self):
        log = ("flight 40us pc=80c230 lr=80c152 x m18=ea69a200\n"
               "flight 45us pc=81a732 lr=81a6b2 x m18=ea69a200\n"
               "flight 50us pc=80c254 lr=80c1ce x m18=e9000000\n"
               "flight 55us pc=80c254 lr=80c1ce x m18=e9000000\n")
        self.assertEqual(compare.flight(log, 0xE9000000)[1], 5)
        with self.assertRaises(ValueError):
            compare.flight(log.replace("m18=e9000000", "m18=ea69a200", 1), 0xE9000000)

    def test_command_time_rollover(self):
        events = compare.commands(
            "[  9.999930] RX EVENT: ID[0x01] SEQ[4] LEN[12]\n"
            "[ 10.000330] TX CMD: ID[0x07] SEQ[5] LEN[68]\n")
        self.assertEqual(events[1][0] - events[0][0], 400)


if __name__ == "__main__":
    unittest.main()
