"""Exercise reviewed desktop shortcuts with a real GApplication on a private session bus."""
import select
import subprocess
import sys
import tempfile
from contextlib import contextmanager
from pathlib import Path
from time import monotonic, sleep

from local_game_profiles import desktop, package_reference
from test_linux_sources import Profile, dump


@contextmanager
def child(args, **kwargs):
    with subprocess.Popen(args, **kwargs) as process:
        try:
            yield process
        finally:
            process.kill()


def read_line(process, waiting_for):
    assert select.select([process.stdout], [], [], 10)[0], f"timed out waiting for {waiting_for}"
    return process.stdout.readline().strip()


def exercise(root, profile, service_exe, dispatcher):
    source = "linux-game-shortcuts"
    apps = Path(profile.env["XDG_DATA_HOME"]) / "applications"
    bus_id = "org.example.PolarisActivation.desktop"
    exec_id = "org.example.PolarisExec.desktop"
    fallback = root / "unexpected-fallback"
    marker = root / "exec-only"
    desktop(apps / bus_id, f'touch "{fallback}"', extra="DBusActivatable=true\n")
    desktop(apps / exec_id, f'touch "{marker}"')

    _, offer = profile.select(source, package_reference(root / "mirror"))
    profile.change(source, "install", **offer)
    profile.change(source, "grant")
    reviewed = {row["legacy"]["desktop_id"]: row for row in profile.review(source)["records"]}
    for desktop_id in (bus_id, exec_id):
        profile.confirm(source, reviewed[desktop_id])
    saved = {row["catalog-local-game"]["desktop_id"]: row for row in profile.saved() if "catalog-local-game" in row}

    def launch(desktop_id):
        row = saved[desktop_id]
        env = dict(profile.env, POLARIS_SAVED_LOCAL_GAME=dump(row["catalog-local-game"]))
        return child([dispatcher, "--catalog-local-game", row["catalog-launch"]["target"]], env=env)

    with child([service_exe], env=profile.env, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as game:
        assert read_line(game, "GApplication startup") == "ready"
        with launch(bus_id) as helper:
            assert read_line(game, "first Activate") == "Activate"
            # Hold the reply after delivery. An immediate poll can race a dispatcher
            # that queued the request and is already exiting.
            try:
                early_status = helper.wait(timeout=0.25)
            except subprocess.TimeoutExpired:
                pass
            else:
                raise AssertionError(f"dispatcher exited {early_status} before the Activate reply")
            game.stdin.write("\n")
            game.stdin.flush()
            assert helper.wait(timeout=10) == 0, "desktop activation failed"
        assert game.poll() is None, "the application should outlive its dispatcher"

        with launch(bus_id) as helper:
            assert read_line(game, "second Activate") == "Activate"
            game.terminate()  # Lose the D-Bus name while holding the reply.
            assert helper.wait(timeout=10) == 2, "dispatcher reported success for a failed activation"
    assert not fallback.exists(), "a D-Bus failure must not run the desktop entry's fallback Exec"
    with launch(exec_id) as helper:
        assert helper.wait(timeout=10) == 0, "Exec-only desktop launch failed"
    # Exec launch completes after spawning. The child can create its marker later.
    deadline = monotonic() + 10
    while not marker.exists() and monotonic() < deadline:
        sleep(0.02)
    assert marker.is_file(), "the Exec-only application did not run"


if __name__ == "__main__":
    fixture, service, *override = (Path(arg).resolve() for arg in sys.argv[1:])
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        profile = Profile(root / "profile", fixture)
        runtime = root / "run"
        runtime.mkdir(mode=0o700)
        profile.env.update(HOME=str(profile.home), XDG_DATA_HOME=str(profile.home / ".local/share"),
                           XDG_DATA_DIRS=str(root / "system-data"), XDG_RUNTIME_DIR=str(runtime),
                           XDG_CONFIG_HOME=str(profile.home / ".config"), GIO_USE_VFS="local")
        with child(["dbus-daemon", "--session", "--nofork", "--print-address=1"],
                   env=profile.env, stdout=subprocess.PIPE, text=True) as bus:
            address = read_line(bus, "private session bus address")
            assert address.startswith("unix:"), address
            profile.env["DBUS_SESSION_BUS_ADDRESS"] = address
            exercise(root, profile, service, override[0] if override else fixture)
