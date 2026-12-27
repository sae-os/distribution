"""Exercise the lab safety checks without a hypervisor."""
import os
import runpy
import unittest
from unittest.mock import patch

check_guest = runpy.run_path("scripts/lab.py")["check_guest"]


class LabChecks(unittest.TestCase):
    def setUp(self):
        self.guest = dict(name="lab", ide2="local:iso/dev.iso,media=cdrom", serial0="socket")

    @patch.dict(os.environ, LAB_NAME="lab")
    def test_diskless(self):
        check_guest(self.guest)

    @patch.dict(os.environ, LAB_NAME="lab")
    def test_misconfigured(self):
        for change in [dict(name="other"), dict(serial0="physical"), dict(ide2="local:disk"),
                       dict(scsi0="local:disk"), dict(virtio0="local:disk"), dict(sata1="disk")]:
            with self.subTest(change=change), self.assertRaises(SystemExit):
                check_guest(self.guest | change)


if __name__ == "__main__":
    unittest.main()
