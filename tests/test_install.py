"""Tests install.py against a fake DVR. Run: python -m unittest discover tests"""
import contextlib, io, os, runpy, sys, types, unittest
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BOOT = b"/mnt/mtd/modules/td3515 &\n" * 2


class InstallTest(unittest.TestCase):
    def run_install(self, *args, reply="", built=True):
        """Returns the exit code and whether install.py connected to the DVR."""
        connected = []

        class DVR:
            def __init__(self): connected.append(True)
            def run(self, c): return reply
            def get(self, p): return BOOT
            def put(self, data, p): pass

        with mock.patch.dict(sys.modules, dvr_shell=types.SimpleNamespace(DVR=DVR)), \
             mock.patch.object(sys, "argv", ["install.py", *args]), \
             mock.patch("os.path.isfile", return_value=built), \
             mock.patch("builtins.open", lambda *a: io.BytesIO(b"x")), \
             contextlib.redirect_stdout(io.StringIO()):
            code = None
            try:
                runpy.run_path(os.path.join(ROOT, "install.py"))
            except SystemExit as e:
                code = e.code
        return code, bool(connected)

    def test_unknown_argument_does_not_touch_dvr(self):
        for arg in ("uninstal", "--help"):
            code, connected = self.run_install(arg)
            self.assertIn("usage", code)
            self.assertFalse(connected)

    def test_missing_build_does_not_touch_dvr(self):
        code, connected = self.run_install(built=False)
        self.assertIn("out/vtap.so", code)
        self.assertFalse(connected)

    def test_install_result(self):
        self.assertIsNone(self.run_install(reply="installed")[0])
        self.assertIn("install failed", self.run_install(reply="syntax error")[0])

    def test_uninstall_result(self):
        self.assertIsNone(self.run_install("uninstall", reply="removed, reboot the DVR to finish")[0])
        self.assertIn("uninstall failed", self.run_install("uninstall")[0])


if __name__ == "__main__":
    unittest.main()
