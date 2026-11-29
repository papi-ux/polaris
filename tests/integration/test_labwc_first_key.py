#!/usr/bin/env python3
"""Run test_labwc_first_key.py BUILD/tests/test_polaris_platform --evidence NEW_DIRECTORY.

Requires labwc, wlr-randr, dbus-run-session and Python GTK 3. The compositor
uses a software renderer, one headless output and its own configuration.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time
import xml.etree.ElementTree as ET


CASE = "WaylandVirtualInputTests.DISABLED_FirstKeyOnFocusedLabwcClient"


def observe(root):
    import gi
    gi.require_version("Gdk", "3.0")
    gi.require_version("Gtk", "3.0")
    from gi.repository import Gdk, Gtk

    window = Gtk.Window(title="Polaris first key")
    window.set_default_size(320, 240)

    def mapped(_widget, _event):
        (root / "mapped").write_text("mapped\n")
        return False

    def check_focus(widget, _clock):
        seat = widget.get_display().get_default_seat()
        if widget.is_active() and seat and seat.get_capabilities() & Gdk.SeatCapabilities.KEYBOARD:
            (root / "focused").write_text("keyboard\n")
            return False
        return True

    def key(widget, event):
        code = event.hardware_keycode
        down = event.type == Gdk.EventType.KEY_PRESS
        edge = "down" if down else "up"
        modifiers = ""
        if code == 58:  # KEY_M
            modifiers = " ctrl" if event.state & Gdk.ModifierType.CONTROL_MASK else " plain"
        with (root / "keys").open("a") as output:
            print(code, edge + modifiers, file=output)
        if code == 56 and not down:  # trailing KEY_B release
            (root / "observed").write_text("done\n")
            Gtk.main_quit()
        return True

    window.connect("map-event", mapped)
    window.add_tick_callback(check_focus)
    window.connect("key-press-event", key)
    window.connect("key-release-event", key)
    window.show_all()
    Gtk.main()


def run_case(binary, root):
    # The caller has given dbus-run-session a private bus and a fresh home.
    xml = root / "gtest.xml"
    host = subprocess.Popen([binary, "--gtest_filter=" + CASE, "--gtest_also_run_disabled_tests",
                             "--gtest_output=xml:" + str(xml)])
    observer = None
    try:
        deadline = time.monotonic() + 45
        while host.poll() is None and time.monotonic() < deadline:
            name = (root / "socket").read_text().strip() if (root / "socket").exists() else ""
            if name and observer is None:
                if Path(name).name != name or not (Path(os.environ["XDG_RUNTIME_DIR"]) / name).is_socket():
                    raise RuntimeError("Test did not publish a socket in its private runtime")
                observer = subprocess.Popen([sys.executable, "-I", __file__, "--observe"],
                                            env=dict(os.environ, WAYLAND_DISPLAY=name, GDK_BACKEND="wayland"))
            time.sleep(0.01)
        if host.poll() is None:
            raise TimeoutError("Native keyboard test timed out")
        if host.returncode:
            return host.returncode
        cases = ET.parse(xml).findall(".//testcase")
        if len(cases) != 1 or cases[0].get("result") != "completed" or not (root / "observed").exists():
            raise RuntimeError("The first-key test did not run to its final observation")
        return 0
    finally:
        for child in (observer, host):
            if child is not None and child.poll() is None:
                child.terminate()
                child.wait(timeout=5)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", nargs="?", type=Path)
    parser.add_argument("--evidence", type=Path)
    parser.add_argument("--observe", action="store_true")
    parser.add_argument("--inside", action="store_true")
    args = parser.parse_args()
    if args.observe:
        observe(Path(os.environ["POLARIS_FIRST_KEY_FIXTURE"]))
        return 0
    if args.binary is None:
        parser.error("the native test_polaris_platform binary is required")
    binary = args.binary.resolve(strict=True)
    if args.inside:
        return run_case(binary, Path(os.environ["POLARIS_FIRST_KEY_FIXTURE"]))

    labwc = shutil.which("labwc")
    if not labwc:
        raise RuntimeError("labwc is required")
    if not args.evidence:
        parser.error("--evidence must name a new directory")
    root = args.evidence.resolve()
    root.mkdir(mode=0o700, parents=True)
    return run_isolated(binary, root, labwc)


def run_isolated(binary, root, labwc):
    runtime = root / "runtime"
    runtime.mkdir(mode=0o700)
    tools = root / "bin"
    tools.mkdir()
    wrapper = tools / "labwc"
    wrapper.write_text('#!/bin/sh\nexport WLR_RENDERER=pixman\nexec "$POLARIS_TEST_LABWC" "$@"\n')
    wrapper.chmod(0o700)
    config = root / ".config" / "labwc-polaris"
    config.mkdir(parents=True)
    (config / "rc.xml").write_text("<labwc_config><core><xwaylandPersistence>no</xwaylandPersistence></core></labwc_config>")
    (config / "autostart").write_text("#!/bin/sh\n")
    # Wayland socket paths must fit in sockaddr_un even under long evidence paths.
    runtime_fd = os.open(runtime, os.O_DIRECTORY)
    try:
        env = dict(PATH=str(tools) + ":" + os.environ["PATH"], LANG="C.UTF-8",
                   HOME=str(root), XDG_RUNTIME_DIR=f"/proc/{os.getpid()}/fd/{runtime_fd}",
                   XDG_CONFIG_HOME=str(root / ".config"), XDG_CACHE_HOME=str(root / ".cache"),
                   XDG_DATA_HOME=str(root / ".local" / "share"), XDG_STATE_HOME=str(root / ".local" / "state"),
                   POLARIS_FIRST_KEY_FIXTURE=str(root), POLARIS_TEST_LABWC=labwc,
                   LABWC_UPDATE_ACTIVATION_ENV="0", NO_AT_BRIDGE="1")
        return subprocess.call(["dbus-run-session", "--", sys.executable, "-I", Path(__file__).resolve(), "--inside", binary], env=env, cwd=root)
    finally:
        os.close(runtime_fd)


if __name__ == "__main__":
    sys.exit(main())
