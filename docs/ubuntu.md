# Install on Ubuntu 24.04

Ubuntu 24.04 is the first Debian-family target for a direct Polaris DEB package. This path is
extremely experimental and much more prone to breaking than the Fedora and Arch package paths while
real-hardware validation is still limited. The CI path builds and smoke-tests
`Polaris-ubuntu24.04-x86_64.deb`, and the asset is published with `v1.0.3` and later Polaris
releases.

The package does not run on Ubuntu 26.04. In a clean Ubuntu 26.04 container, apt installed the
1.4.13 package without an error, but every `polaris` command then stopped before starting, because
26.04 has no `libminiupnpc.so.17` or `libicuuc.so.74`: it ships miniupnpc 21 and ICU 78 instead.
No package on 26.04 provides those two, so it needs a package built for 26.04.

> [!WARNING]
> Treat the Ubuntu DEB as a tester package for now, not a stable recommended install. Ubuntu desktop
> environment differences, GPU driver packaging, compositor behavior, and Debian-family dependency
> drift can break this flow while support is still being validated.

## Release Package

```bash
wget --output-document=./Polaris-ubuntu24.04-x86_64.deb https://github.com/papi-ux/polaris/releases/latest/download/Polaris-ubuntu24.04-x86_64.deb &&
sudo apt install ./Polaris-ubuntu24.04-x86_64.deb &&
sudo -H polaris --setup-host &&
polaris
```

The 1.4.13 package does not pull in PipeWire. Where it is missing, as on a minimal Ubuntu image,
`--setup-host` stops with `libpipewire-0.3.so.0: cannot open shared object file`. Install it, then
run the chain again from `--setup-host`:

```bash
sudo apt install libpipewire-0.3-0t64
```

**Fresh install:** open `https://localhost:47990/#/welcome`, create the web UI account, and pair
Moonlight, Nova, or another GameStream-compatible client.

**Upgrade or reinstall:** open `https://localhost:47990/#/login` and use the existing account.
APT package operations preserve credentials, pairing keys, settings, and the library under
`~/.config/polaris`; removing the DEB does not reset the web account. If needed, follow the
[credential reset](troubleshooting.md#web-ui-credentials) instead of returning to Welcome.

Neither the package nor `--setup-host` opens firewall ports. If the host runs firewalld or ufw and
a client on your network cannot find, pair with, or stream from it, allow the ports from your
local network only as shown in
[Allow the ports through a Linux firewall](moonlight.md#allow-the-ports-through-a-linux-firewall).

## Source Build Fallback

```bash
sudo apt-get update
sudo apt-get install -y \
  build-essential ccache cmake git ninja-build \
  libboost-all-dev libssl-dev libevdev-dev \
  libpulse-dev libopus-dev libcurl4-openssl-dev \
  libdrm-dev libgbm-dev libcap-dev libwayland-dev libei-dev \
  libpipewire-0.3-dev libx11-dev libxrandr-dev \
  libxfixes-dev libxi-dev libxcb1-dev libxcb-shm0-dev libxcb-xfixes0-dev libxcb-res0-dev \
  libva-dev libminiupnpc-dev libnotify-dev nlohmann-json3-dev \
  libappindicator3-dev libgtk-3-dev \
  libavcodec-dev libavformat-dev libavutil-dev libswscale-dev \
  glslang-tools libvulkan-dev \
  wayland-protocols grim labwc wlr-randr xwayland x11-utils nodejs npm

git clone --recursive https://github.com/papi-ux/polaris.git
cd polaris
npm ci --no-audit --fund=false
cmake -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DPOLARIS_ENABLE_CUDA=OFF \
  -DCUDA_FAIL_ON_MISSING=OFF
cmake --build build -j"$(nproc)"
sudo cmake --install build
sudo -H polaris --setup-host
polaris
```

Use `-DPOLARIS_ENABLE_CUDA=ON` only when the CUDA toolkit is installed and you specifically want a
CUDA-enabled local build.

## Update

Download the newer `.deb` to the exact filename and repeat the failure-safe chain. Writing to the
exact name matters: an existing file otherwise becomes `Polaris-ubuntu24.04-x86_64.deb.1` while
`apt` installs the stale original.

```bash
wget --output-document=./Polaris-ubuntu24.04-x86_64.deb https://github.com/papi-ux/polaris/releases/latest/download/Polaris-ubuntu24.04-x86_64.deb &&
sudo apt install ./Polaris-ubuntu24.04-x86_64.deb &&
sudo -H polaris --setup-host &&
systemctl --user restart polaris
```

If `polaris-kms` is installed, update both in one transaction instead, because the helper
requires the exact version of `polaris` beside it:

```bash
wget --output-document=./Polaris-ubuntu24.04-x86_64.deb https://github.com/papi-ux/polaris/releases/latest/download/Polaris-ubuntu24.04-x86_64.deb &&
wget --output-document=./Polaris-kms-ubuntu24.04-x86_64.deb https://github.com/papi-ux/polaris/releases/latest/download/Polaris-kms-ubuntu24.04-x86_64.deb &&
sudo apt install ./Polaris-ubuntu24.04-x86_64.deb ./Polaris-kms-ubuntu24.04-x86_64.deb &&
sudo -H polaris --setup-host &&
systemctl --user restart polaris
```

Installing the Polaris `.deb` alone makes apt remove the helper when the version changes, and on
a host that ran 1.4.13-beta.2 or beta.3 it replaces Polaris but keeps the beta's helper.

`--setup-host` exits without asking for root when the package already provides the udev rules and
modules-load configuration and the virtual input nodes are usable.

After the restart, return to `https://localhost:47990/#/login` with the existing web credentials.

## Uninstall

```bash
systemctl --user disable --now polaris
sudo apt remove polaris
```

If `polaris-kms` is installed, run `sudo -H polaris --setup-host --disable-kms` first.
`apt remove polaris` removes the helper with it.

Package-owned udev rules and modules-load configuration are removed with the package. Host
configuration in `~/.config/polaris` is left in place.

For a clean slate, or to remove what the package leaves behind, see
[Uninstall Polaris, or start over](uninstall.md).

## Optional Setup

Enable the user service if you want Polaris to start in the background:

```bash
systemctl --user enable --now polaris
```

Only enable DRM/KMS capture if you specifically need it. It takes a second package from the same
release as Polaris, and `--enable-kms` refuses without it. The link takes the latest release, so
[update](#update) Polaris first if yours is older:

```bash
wget --output-document=./Polaris-kms-ubuntu24.04-x86_64.deb https://github.com/papi-ux/polaris/releases/latest/download/Polaris-kms-ubuntu24.04-x86_64.deb &&
sudo apt install ./Polaris-kms-ubuntu24.04-x86_64.deb &&
sudo -H polaris --setup-host --enable-kms
```

The first time, log out and back in, or reboot where lingering is on (headless boot turns it
on; `loginctl show-user $USER -p Linger` shows it). Only members of the `polaris-kms` group can
run the helper, `--enable-kms` adds you to it, and a session picks up its groups at login. Then run
`sudo -H polaris --setup-host --enable-kms` again and do what it prints.

**Keep the `polaris-kms` group to accounts you trust.** Anyone in it can run the capture helper, which runs with elevated rights, so only add an account that needs DRM/KMS capture and that you trust. You only need the helper for DRM/KMS capture. Default compositor and portal capture, including KWin, and Headless Stream work without it.

The helper package sets the capability on its own file whenever it is installed or upgraded,
rather than on the Polaris binary. It requires the exact version of `polaris` it was built with,
so the two are installed and updated as a pair, as [Update](#update) shows. `--disable-kms`
points the user service back at the ordinary binary.

The default compositor and portal paths do not require granting KMS capability.
The experimental Vulkan Video encoder does not need it either: on portal capture its frames reach the
encoder through system memory, and this KMS setup with `capture = kms` gives it the GPU-native path
([Vulkan Encoder](configuration.md#vulkan-encoder)).

## Headless Labwc Checks

If a headless stream reports that video capture failed, confirm that the helper
programs used by the private labwc runtime are installed and visible to Polaris:

```bash
command -v labwc wlr-randr Xwayland xdpyinfo
labwc --version
```

`labwc: Required executable [labwc] was not found in PATH` means the package or
source install is missing the isolated compositor runtime. `labwc: Exited before
creating a Wayland socket` means labwc started but failed before it could expose
the stream-only Wayland socket; check the installed labwc/wlroots stack and retry
from a normal Wayland desktop session first.

## Validation Checklist

Please include these details when reporting Ubuntu issues:

- Ubuntu version from `lsb_release -a`
- package install or source build
- GPU model and driver stack
- desktop environment and display server, such as GNOME Wayland or KDE Wayland
- whether `sudo -H polaris --setup-host` completed successfully
- whether the web UI opens at `https://localhost:47990`
- client used for pairing, such as Steam Deck Moonlight, Android Moonlight, or Nova
- active capture path shown in the Polaris dashboard
- whether headless mode and virtual display behavior worked after a reboot

## Current Status

Ubuntu 24.04 builds and fast C++ tests run in CI. The DEB package is built, installed, checked for
unresolved shared-library dependencies, and published on tagged builds. That CI coverage proves the
package builds and installs, but the Ubuntu host runtime still needs broader real-hardware testing
before this path is marked recommended.
