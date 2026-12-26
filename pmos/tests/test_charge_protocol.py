import unittest
from pathlib import Path

# Load the monitor's pure helpers without a desktop session or GTK.
source = (Path(__file__).resolve().parents[1] / "apps/charge-monitor/charge-monitor").read_text()
exec(source[source.index("PROTOCOLS ="):source.index("def value(")])


class Modes(unittest.TestCase):
    usb = {"ONLINE": "1", "USB_TYPE": "Unknown [SDP] DCP CDP"}

    def test_cc_only(self):
        self.assertEqual(active_protocol(self.usb, None, None), "USB")
        self.assertIsNone(active_protocol({}, None, None))
        self.assertIsNone(active_protocol({"ONLINE": "1", "USB_TYPE": "[PD]"}, None, None))

    def test_contract(self):
        for raw, name in (("0", None), ("1", "PD"), ("2", "PPS"),
                          ("3", "AVS"), ("4", None), (None, None)):
            self.assertEqual(active_protocol(self.usb, "usb_power_delivery", raw), name)
            self.assertIsNone(active_protocol({"ONLINE": "0"}, "usb_power_delivery", raw))
        self.assertIsNone(active_protocol(self.usb, None, "2"))

    def test_vendor(self):
        for name in ("FlashCharge", "UFCS"):
            self.assertEqual(active_protocol(dict(self.usb, ACTIVE_PROTOCOL=name), None, None), name)
            self.assertIsNone(active_protocol({"ONLINE": "0", "ACTIVE_PROTOCOL": name}, None, None))


if __name__ == "__main__":
    unittest.main()
