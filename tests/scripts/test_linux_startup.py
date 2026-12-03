import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
FIXED_PATH = "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"
PASSED = b"Startup environment check: passed\n"
FAILED = b"Startup environment check: failed\n"


@unittest.skipUnless(sys.platform.startswith("linux"), "Linux executable startup")
class LinuxStartup(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        scratch = tempfile.TemporaryDirectory()
        cls.addClassCleanup(scratch.cleanup)
        cls.program = Path(scratch.name) / "startup"
        compiler = os.environ.get("CXX", "c++")
        library = Path(scratch.name) / "libobserver.so"
        subprocess.run([compiler, "-shared", "-fPIC", str(ROOT / "tests/fixtures/linux_startup_library.cpp"),
                        "-o", str(library)], check=True)
        subprocess.run([compiler, "-std=c++20", "-I", str(ROOT), str(ROOT / "tests/fixtures/linux_startup.cpp"),
                        str(library), "-o", str(cls.program)], check=True)

    def invoke(self, mode, environment):
        return subprocess.run([self.program, mode], env=environment, capture_output=True, timeout=5)

    def test_capture_helper_starts_with_session_settings(self):
        allowed = {name: "sample" for name in (
            "HOME USER LOGNAME DISPLAY WAYLAND_DISPLAY XDG_RUNTIME_DIR XDG_SESSION_TYPE XDG_SESSION_ID "
            "XDG_SESSION_DESKTOP XDG_CURRENT_DESKTOP DBUS_SESSION_BUS_ADDRESS XAUTHORITY LANG LANGUAGE LC_TIME "
            "POLARIS_GAMESCOPE_COMPOSITE_CURSOR POLARIS_PORTAL_DMABUF POLARIS_PYROWAVE_GPU_INPUT "
            "POLARIS_SERVICE_RESTART POLARIS_STREAM_SINK"
        ).split()}
        allowed["POLARIS_PORTAL_DBUS_ADDRESS"] = "unix:path=/run/user/1000/polaris-portal/bus"
        other = {name: "unused" for name in (
            "PATH GDK_PIXBUF_MODULEDIR GDK_PIXBUF_MODULE_FILE GIO_EXTRA_MODULES GTK3_MODULES GTK_EXE_PREFIX "
            "GTK_IM_MODULE_FILE GTK_MODULES GTK_PATH QML2_IMPORT_PATH QML_IMPORT_PATH QT_PLUGIN_PATH "
            "QT_QPA_PLATFORM_PLUGIN_PATH LIBVA_DRIVERS_PATH LIBVA_DRIVER_NAME GBM_BACKENDS_PATH "
            "LIBGL_DRIVERS_PATH LIBGL_DRIVERS_DIR __EGL_VENDOR_LIBRARY_DIRS __EGL_VENDOR_LIBRARY_FILENAMES "
            "VK_ICD_FILENAMES VK_DRIVER_FILES VK_ADD_DRIVER_FILES VK_LAYER_PATH VK_ADD_LAYER_PATH "
            "VK_INSTANCE_LAYERS VK_LOADER_LAYERS_ENABLE SPA_PLUGIN_DIR PIPEWIRE_MODULE_DIR PIPEWIRE_CONFIG_DIR "
            "POLARIS_OTHER XDG_SESSION_OTHER SUDO_USER UNLISTED"
        ).split()}
        result = self.invoke("helper", allowed | other)
        self.assertEqual((result.returncode, result.stderr), (0, PASSED))
        expected = ["1 1 0", *(f"{k}={v}" for k, v in allowed.items()), "PATH=" + FIXED_PATH]
        self.assertEqual(result.stdout.decode().splitlines(), expected)

    def test_desktop_keeps_the_original_environment_and_tray(self):
        entries = {"UNLISTED": "", "PATH": "/example", "DISPLAY": ":1", "POLARIS_OTHER": "a=b"}
        result = self.invoke("desktop", entries)
        self.assertEqual((result.returncode, result.stderr), (0, b""))
        self.assertEqual(result.stdout, ("0 0 1\n" + "".join(f"{k}={v}\n" for k, v in entries.items())).encode())

    def test_helper_adds_path_to_an_empty_environment(self):
        result = self.invoke("helper", {})
        self.assertEqual((result.returncode, result.stderr), (0, PASSED))
        self.assertEqual(result.stdout.decode(), f"1 1 0\nPATH={FIXED_PATH}\n")

    def test_real_mode_detection_agrees_before_constructors_and_at_main(self):
        result = self.invoke("auto", {"OTHER": "original"})
        self.assertEqual(result.returncode, 0)
        if result.stderr:
            self.assertEqual(result.stderr, PASSED)
            self.assertEqual(result.stdout.decode(), f"1 1 0\nPATH={FIXED_PATH}\n")
        else:
            self.assertEqual(result.stdout, b"0 0 1\nOTHER=original\n")

    def test_check_refuses_an_unlisted_entry_or_changed_path(self):
        for env in ({"PATH": FIXED_PATH, "OTHER": ""}, {"PATH": "/example"}, {}):
            with self.subTest(env=env):
                result = self.invoke("check", env)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual((result.stderr, result.stdout), (FAILED, b""))


if __name__ == "__main__":
    unittest.main()
