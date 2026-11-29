# Install on Bazzite

The supported Polaris installation on Bazzite is the matching Fedora RPM layered
with `rpm-ostree`. Install the package, reboot, run host setup, and start the user
service. Bazzite 44 uses `Polaris-fedora44-x86_64.rpm` from the
[latest Polaris release](https://github.com/papi-ux/polaris/releases/latest).

The RPM installation is supported. Capture and game compatibility still depend
on the GPU, driver, and host session; [Validation status](#validation-status)
records those limits. The withdrawn standalone `Polaris-sysext-x86_64.raw` image
is not part of this installation process.

## Before you install

Use a terminal on the Bazzite host, initially in Desktop Mode. Check the Fedora
base and the booted deployment:

```bash
rpm -E %fedora
rpm-ostree status
```

Use an RPM matching that Fedora version and architecture. If no matching asset
exists in the release, wait for a compatible release rather than installing an
RPM built for another Fedora version. If Polaris is already installed, follow
[Update](#update) instead of the fresh-install command.

On a Bazzite image built on Fedora 45, where `rpm -E %fedora` prints `45`, the
matching files are `Polaris-fedora45-x86_64.rpm` and
`Polaris-kms-fedora45-x86_64.rpm`, published from 1.5.0. The commands in this
guide take the Fedora 44 files; on Fedora 45, use `fedora45` in each file name
instead. The package layers and host setup completes on Bazzite 45.20261117.1;
streaming there has not been validated yet.

Polaris and Sunshine use the same default GameStream ports. Stop and disable the
Sunshine service you actually use before starting Polaris. Common unit names are
`sunshine.service`, `homebrew.sunshine.service`, and
`app-dev.lizardbyte.app.Sunshine.service`; inspect your user services first:

```bash
systemctl --user list-unit-files '*sunshine*' '*Sunshine*'
# Example for a native Sunshine user service:
systemctl --user disable --now sunshine.service
```

If you installed the withdrawn system extension, complete
[its removal](#system-extension-withdrawn) before layering the RPM.

## Install

### 1. Download and stage the package

For Bazzite 44 on x86_64:

```bash
rpm_name="Polaris-fedora44-x86_64.rpm"
curl --fail --location --output "./${rpm_name}" \
  "https://github.com/papi-ux/polaris/releases/latest/download/${rpm_name}" &&
sudo rpm-ostree install "./${rpm_name}"
```

Continue only after the transaction succeeds. If Polaris is already layered, this command
fails with `cannot install both polaris-... / conflicting requests`; that is the
[Update](#update) case, one transaction that replaces the old local package. Inspect the
pending deployment:

```bash
rpm-ostree status
```

The downloaded RPM appears under `LocalPackages`. It is still layered onto the
host; `LayeredPackages` lists packages requested from repositories by name.
Local RPMs do not update automatically when Bazzite updates. See
[Bazzite's package-layering documentation](https://docs.bazzite.gg/Installing_and_Managing_Software/rpm-ostree/).

Save your work, then reboot separately:

```bash
systemctl reboot
```

### 2. Set up the host after reboot

Confirm the new deployment is booted, then run setup as your normal desktop user
through `sudo`:

```bash
rpm -q polaris
sudo -H polaris --setup-host
```

Follow any input-access instructions printed by setup. If it reports missing
input-group membership, complete [Controller and input group](#controller-and-input-group)
and reboot or sign out and back in before continuing. A successful root device
check alone does not establish that the running user service can use input.

Start the packaged service:

```bash
systemctl --user enable --now polaris
systemctl --user is-active polaris
```

Normal Private Stream and portal capture do not require a manual binary copy or
`cap_sys_admin`. Use [Optional DRM/KMS capture](#optional-drmkms-capture) only when
you intentionally need that backend.

### 3. Open the console and pair

- **Fresh install:** open `https://127.0.0.1:47990/#/welcome` and create the
  web account.
- **Upgrade or reinstall:** open `https://127.0.0.1:47990/#/login` with your existing
  account. Package changes preserve credentials, paired devices, settings, and
  the library in `~/.config/polaris`.

Pair Nova or Moonlight from the console. If you forgot the existing web password,
use [credential reset](troubleshooting.md#web-ui-credentials); an update does not
require repeating first-run signup.

Neither the package nor `--setup-host` opens firewall ports. If the host runs
firewalld or ufw and a client on your network cannot find, pair with, or stream
from it, allow the ports from your local network only as shown in
[Allow the ports through a Linux firewall](moonlight.md#allow-the-ports-through-a-linux-firewall).

## First stream

Start with a modest client profile such as 1920×1080 at 60 FPS. Select the launch
mode for the app you intend to use:

- **Private Stream:** Polaris starts a separate compositor for the game. The
  app, capture, and supported input devices must all belong to that session.
- **Mirror Desktop:** captures the logged-in desktop. A Desktop app stream in
  this mode proves desktop capture, not a private game session.

Check the active mode, capture path, and encoder in Mission Control after the
client connects. A preferred Private Stream setting does not prove the active
session used it. Stop and inspect the launch result if the mode is unexpected.

For Private Stream, let Polaris create and select its Wayland socket. Do not
export `WAYLAND_DISPLAY` manually or add display-switch scripts for the initial
setup. SHM/CPU fallback can still provide a working stream; it is a performance
characteristic, not proof of a failed session. See
[launch modes and capture paths](launch-modes.md).

## Headless boot and Deck images

To keep Polaris available after reboot, before desktop login, or across switches
between Desktop Mode and Game Mode:

```bash
sudo -H polaris --setup-host --enable-headless-boot
systemctl --user enable --now polaris
```

This enables lingering for your account and attaches the user service to
`default.target`. Run it through `sudo` from your normal account so setup targets
the right user. To undo that startup policy, use
`sudo -H polaris --setup-host --disable-headless-boot`.

Verify after reboot or a mode switch:

```bash
systemctl --user is-active polaris
journalctl --user -u polaris --since "10 minutes ago" --no-pager
```

Service availability and capture availability are separate. Mirror Desktop
needs a graphical session. While Game Mode is running, every stream shows the
Game Mode screen instead, and Private Stream or Gamescope Stream wait for
Desktop Mode, because Game Mode owns the one screen and the one Steam. That
path is proven on SteamOS and still wants Bazzite results. Follow
[Handhelds and Game Mode](handhelds.md#streaming-from-game-mode) for what it
covers and its limits.

If you use the machine as an always-available streaming host, review automatic
suspend in Plasma's power settings. Lingering keeps the user service alive; it
does not keep a suspended computer reachable. A disconnected SSH session or a
locked screen is not by itself evidence that Polaris crashed.

## Controller and input group

Run this if setup reports that the account needs the `input` group:

```bash
ujust add-user-to-input-group
```

Bazzite can define this group in `/usr/lib/group`, so a plain
`usermod -aG input` may not find it. The Bazzite command handles that layout.
Reboot after changing the group to ensure both your login and a lingering user
manager inherit it. Check from the new session:

```bash
id -nG
sudo -H polaris --setup-host
systemctl --user restart polaris
```

Account-database membership and the supplementary groups of an already-running
service are different. If input is still unavailable, inspect the actual service
process rather than repeatedly adding the account to the group:

```bash
polaris_pid="$(systemctl --user show polaris -p MainPID --value)"
if [ "$polaris_pid" -gt 0 ]; then
  grep '^Groups:' "/proc/${polaris_pid}/status"
fi
ls -l /dev/uinput /dev/uhid
```

Keep SELinux enforcing. If logs show an input denial after group access is
correct, report the denial and package version; do not disable SELinux or grant
world-writable device permissions.

## Update

If DRM/KMS capture is on, check `/etc/group` before you update:

```bash
grep '^polaris-kms:' /etc/group
```

If that prints a line, take it out first, or the update fails. `--enable-kms`
in Polaris 1.5.0 copied that line there, and so do the usual steps for joining a
group that lives in `/usr/lib/group`. While it is there, rpm-ostree refuses
every change with `polaris-kms` layered, system updates included:

```text
error: While applying overrides for pkg polaris-kms: Could not find group 'polaris-kms' in group file
```

Give your account the group through systemd's userdb, then take the line out.
Run these as that account, not in a root shell, since `$USER` names it:

```bash
sudo install -m 0644 -o root -g root /dev/null "/etc/userdb/$USER:polaris-kms.membership"
sudo cp -a /etc/group /etc/group.before-polaris
sudo groupdel polaris-kms
systemctl reboot
```

If `/etc/userdb` does not exist, create it first with
`sudo install -d -m 0755 /etc/userdb`. If `/etc/group.before-polaris` is
already there, give the copy another name, such as
`/etc/group.before-polaris.1`, so the earlier one stays. `groupdel` takes out only the line in
`/etc/group`; the group itself stays in `/usr/lib/group`, where the package
keeps it. If it prints `cannot remove entry 'polaris-kms' from /etc/group`,
there was no line to take out. If the line named other accounts too, make the
same file for each of them before `groupdel`.
After the reboot `id -nG` lists `polaris-kms` again and the update goes through.
With 1.5.0 installed, do not run `--enable-kms` again after this: it copies the
line back. From 1.5.1 it uses that membership file itself.

Download the newer matching RPM, then replace the old local package request in
one transaction:

```bash
rpm_name="Polaris-fedora44-x86_64.rpm"
curl --fail --location --output "./${rpm_name}" \
  "https://github.com/papi-ux/polaris/releases/latest/download/${rpm_name}" &&
sudo rpm-ostree install --uninstall=polaris "./${rpm_name}"
```

Use this for an existing Polaris layer. A fresh install uses the command in
[Install](#install). The explicit replacement avoids the local-RPM
`cannot install both polaris-...` / `conflicting requests` error. Do not remove
unrelated layers or reset your configuration to resolve that error.

With `polaris-kms` layered too, that transaction fails with
`nothing provides polaris = ... needed by polaris-kms-...`, because the helper
needs its exact Polaris. Download both files of the newer release and replace
both in one transaction instead:

```bash
rpm_name="Polaris-fedora44-x86_64.rpm"
kms_name="Polaris-kms-fedora44-x86_64.rpm"
curl --fail --location --output "./${rpm_name}" \
  "https://github.com/papi-ux/polaris/releases/latest/download/${rpm_name}" &&
curl --fail --location --output "./${kms_name}" \
  "https://github.com/papi-ux/polaris/releases/latest/download/${kms_name}" &&
sudo rpm-ostree install --uninstall=polaris --uninstall=polaris-kms \
  "./${rpm_name}" "./${kms_name}"
```

After a successful transaction, inspect `rpm-ostree status`, save your work, and
reboot. The booted deployment is marked `●`; a pending version above it is not
running yet. The dashboard may therefore show the old version until reboot.

After reboot:

```bash
rpm -q polaris
sudo -H polaris --setup-host
systemctl --user restart polaris
systemctl --user is-active polaris
```

`--setup-host` reports a KMS runtime copy when the host has one, and does
nothing otherwise. This guide made that copy during every install until Polaris
1.4.5, so a host set up before then has one whether or not it uses DRM/KMS
capture. A copy under `/usr/local` is outside the deployment and does not change
with an RPM update or rollback, so `rpm -q polaris` can report the new version
while the service, and so the console, keeps running the old one. A copy made
before 1.4.8 cannot report this itself. With `polaris-kms` layered and you in
the `polaris-kms` group, `--setup-host` moves the service onto the packaged
helper and removes the copy, as [Optional DRM/KMS capture](#optional-drmkms-capture)
describes; from 1.5.1 that takes `--enable-kms` and a new login first. Without it,
`--setup-host` refreshes a stale copy from the packaged binary, as it has since
1.4.12, and asks you to install `polaris-kms`.

If setup reports that it pointed the service at the packaged helper and removed
the copy, the restart in the block above cannot bring Polaris back yet: until
your session holds the `polaris-kms` group, the service cannot run the helper,
as setup says. Remove `10-bazzite-kms.conf` and log out and back in, or reboot
where lingering is on, as
[Optional DRM/KMS capture](#optional-drmkms-capture) describes.

`sudo -H polaris --setup-host` says so when the service points at a copy, and
says which command to run when the copy is gone but its drop-in is not;
`systemctl --user cat polaris` shows the same drop-in. From 1.4.8 the Update
Center names the copy when the package is newer than the running binary, and the
Doctor's `running_binary` row names the binary that produced the report. If you
do not use DRM/KMS capture, remove the copy instead, as the end of the next
section shows.

## Optional DRM/KMS capture

Use this section only for explicit DRM/KMS capture, including a controlled Game
Mode capture test.

Capture through DRM/KMS needs a privileged helper, and on composefs-backed
Bazzite deployments adding a capability to the packaged binary under `/usr` can
fail even as root. The `polaris-kms` package solves both: it ships the helper
with the capability already recorded in package metadata, which rpm-ostree lays
down like any other file, so nothing has to be made writable and nothing has to
be repeated.

On a host that uses the
[Polaris repository](repositories.md#bazzite-and-other-ostree-hosts), layer it
by name:

```bash
sudo rpm-ostree install polaris-kms
systemctl reboot
```

A host installed from the downloaded RPM has no repository to find it in, and
that command answers `Packages not found: polaris-kms`. Layer the helper file of
the same release as the layered Polaris instead:

```bash
kms_name="Polaris-kms-fedora44-x86_64.rpm"
curl --fail --location --output "./${kms_name}" \
  "https://github.com/papi-ux/polaris/releases/latest/download/${kms_name}" &&
sudo rpm-ostree install "./${kms_name}"
systemctl reboot
```

`latest` is the same release only while the layered Polaris is the latest one;
if it is older, update Polaris first, as [Update](#update) shows.

After the reboot, once:

```bash
sudo -H polaris --setup-host --enable-kms
```

Log out and back in before you restart Polaris, then run the same command once
more and do what it prints. Where lingering is on, reboot instead: it keeps your
user service manager running from boot to shutdown, so logging out does not
restart it. Headless boot turns lingering on, and other user services can too;
`loginctl show-user $USER -p Linger` says whether it is on. The helper is
readable only by the `polaris-kms` group, `--enable-kms` adds you to it, and a
session picks up its groups when it starts. Running the command again is safe.

On Bazzite the `polaris-kms` group lives in `/usr/lib/group`, which rpm-ostree
builds again on every change from the packages that are layered. So
`--enable-kms` does not join you with `usermod`, which would put the group in
`/etc/group`, where it makes every later rpm-ostree change fail, system updates
included. It writes `/etc/userdb/$USER:polaris-kms.membership` instead, a file
systemd reads at login, and `id -nG` shows the group after your next login.
That takes systemd 249 or later, and an `/etc/nsswitch.conf` whose `group:`
line names `altfiles` and `systemd`, as Bazzite's does; on a host where login
would not ask systemd, `--enable-kms` stops before it changes anything and says
which line decided. If `/etc/group` already has a `polaris-kms` line,
`--enable-kms` keeps copies of `/etc/group` and `/etc/gshadow` as
`/etc/group.before-polaris` and `/etc/gshadow.before-polaris` (with `.1`, `.2`
and so on when those names are taken), gives every account on that line its
own membership file, and takes the line out with `groupdel`. Names on the line
with no account, and `root`, get no file and are left out. If login still does
not give the group after that, it puts the line back exactly as it was, so
nothing is lost. This needs Polaris 1.5.1; on 1.5.0, `--enable-kms` copies the
line into `/etc/group`, and [Update](#update) shows how to take it out.

Do not join `polaris-kms` with Bazzite's
[add-user-to-group steps](https://docs.bazzite.gg/Advanced/add-user-to-group/)
or with the two lines the 1.5.0 guide printed. Both copy the group into
`/etc/group`. That is fine for a group the image ships, like
`input`, but `polaris-kms` comes with a layered package, and a copy of it there
stops every update.

That is the whole recipe now. Updates and rollbacks leave it alone, because the
package owns the file that carries the capability.

If this host followed the older recipe, which copied the binary to
`/usr/local/bin/polaris-kms` by hand, plain `sudo -H polaris --setup-host`
moves the host across once you are in the `polaris-kms` group: it points the
service at the packaged helper, removes the copy, and takes the capability off
`/usr/bin/polaris`. In 1.4.13 the plain run also added you to the group. From
1.5.1 it no longer does on Bazzite, so after the reboot run
`sudo -H polaris --setup-host --enable-kms` first, log out and back in (or
reboot where lingering is on), and then run plain `sudo -H polaris --setup-host`.
`--enable-kms` on its own skips the move: until the new login it parks its
drop-in and the copy keeps capturing. If it says DRM/KMS capture is on straight
away, the copy is no longer used, and the plain run will not remove it; remove
it by hand with `sudo rm -f /usr/local/bin/polaris-kms` after the drop-in below.
The move in 1.4.13 left the old recipe's drop-in behind, still naming the
deleted copy; from 1.5.0 the move removes it too. If it is still there, remove
it:

```bash
rm -f ~/.config/systemd/user/polaris.service.d/10-bazzite-kms.conf
systemctl --user daemon-reload
systemctl --user cat polaris
```

`/usr/local/bin/polaris-kms` should appear nowhere in its output. Then log out
and back in, or reboot where lingering is on, as above, and run plain
`sudo -H polaris --setup-host` once more, doing what it prints. That copy is why
a Bazzite host could report one version through `rpm` while the console ran
another, since no update ever touched it.

The capability grants the access KMS needs; it does not select a capture backend
or validate Game Mode streaming.

To return to the packaged executable, ask Polaris to take the whole recipe back out. It removes its
drop-in, the copy, the capability on the packaged binary and, from 1.5.1, the membership file
`--enable-kms` wrote. In 1.4.13 it removes only the drop-in
that currently sets `ExecStart`, so on a host moved across from the older recipe, remove
`10-bazzite-kms.conf` first as shown above, or the service is left naming the deleted copy:

```bash
sudo -H polaris --setup-host --disable-kms
systemctl --user daemon-reload
systemctl --user restart polaris
```

By hand it is the same pieces:

```bash
systemctl --user stop polaris
rm -f ~/.config/systemd/user/polaris.service.d/10-bazzite-kms.conf
rm -f ~/.config/systemd/user/polaris.service.d/20-polaris-kms.conf
systemctl --user daemon-reload
systemctl --user start polaris
sudo rm -f /usr/local/bin/polaris-kms
sudo rm -f "/etc/userdb/$USER:polaris-kms.membership"
```

Other custom service overrides may still select another binary; inspect
`systemctl --user cat polaris` rather than removing unrelated overrides.

## Roll back

Select the previous deployment in the boot menu, or stage it explicitly:

```bash
sudo rpm-ostree rollback
rpm-ostree status
```

Save your work and reboot. Refresh any optional KMS copy from the now-booted
package. Your Polaris configuration and other `/var` contents are shared across
deployments; deployment rollback does not restore those files.

## Uninstall

```bash
systemctl --user disable --now polaris
sudo rpm-ostree uninstall polaris
rpm-ostree status
```

With `polaris-kms` layered too, name both packages in the uninstall line:

```bash
sudo rpm-ostree uninstall polaris polaris-kms
```

Naming `polaris` alone reports success and removes nothing, because the helper
requires its Polaris and rpm-ostree keeps it; if you already ran that, run
`sudo rpm-ostree uninstall polaris-kms` to finish.

Reboot after the transaction succeeds. If you used the optional KMS copy, remove
that copy and its dedicated drop-in. Keep `~/.config/polaris` to preserve your
account, paired devices, and settings for reinstalling.

For a clean slate, or to remove what the package leaves behind, see
[Uninstall Polaris, or start over](uninstall.md).

You can then re-enable the Sunshine service you used previously. Run one host
at a time because their default ports overlap.

## System Extension (withdrawn)

The standalone `Polaris-sysext-x86_64.raw` release image was withdrawn on
September 5, 2026 because its runtime dependencies were incomplete. It remains
withdrawn. Validation of newer private candidates does not make cached release
images usable, and the RPM's supported status does not promote the extension.

An old extension at `/var/lib/extensions/polaris.raw` persists across deployment
rollbacks. If the host reaches Desktop Mode, a TTY, or SSH, remove that specific
extension before installing the RPM:

```bash
systemctl --user disable --now polaris 2>/dev/null || true
sudo systemd-sysext unmerge &&
sudo rm -f /var/lib/extensions/polaris.raw &&
sudo systemd-sysext refresh
systemctl --user daemon-reload
sudo systemd-sysext status
```

The final status must not list `polaris`. Unmerge temporarily affects all active
system extensions; refresh restores the remaining installed extensions. For a
host that cannot reach login, ask in the
[Polaris Matrix room](https://matrix.to/#/#polaris:papi-ux.com) with the boot
symptom before attempting recovery. Switching deployments alone does not remove
an extension stored in `/var`.

## Validation status

| Area | Current scope |
|:-----|:--------------|
| Fedora 44 RPM on Bazzite | Supported installation, with explicit update and rollback steps, exercised end to end on an NVIDIA host on 2026-09-10 |
| NVIDIA / KDE Plasma Wayland Desktop Mode | Verified 2026-09-10 on `bazzite-nvidia-open` 44.20260908 with an RTX 4090 and the 1.4.5 RPM: staged install, reboot, host setup, a Private Stream game session at 1920x1080@120 with controller, game audio, and rumble from a Retroid Pocket 6, disconnect and resume, End Session cleanup, rollback to 1.4.4 and back. Capture ran on the system-memory path with NVENC; the GPU-native path needs a CUDA build |
| Bazzite Deck / Steam Game Mode | Boot-independent service setup is available; end-to-end Game Mode game streaming still needs hardware validation |
| AMD / Intel Bazzite hosts | Use the matching Fedora RPM; driver-specific capture, encoding, and Game Mode behavior need additional hardware coverage |
| Standalone system extension | Withdrawn; separate package, SELinux, lifecycle, and physical validation gates remain |
| Container multiseat | Separate development work; production activation remains off |

The NVIDIA Desktop Mode baseline is `bazzite-nvidia-open` `44.20260908`, a Plasma
Desktop image with autologin, not a Game Mode-capable Deck image. One host and one
GPU do not certify every released package, GPU, or Steam launch path. See [Compatibility](compatibility.md) and
[the system-extension validation requirements](https://github.com/papi-ux/polaris/blob/master/scripts/validation/bazzite/README.md).

## Troubleshooting

- **Host disappears after reboot or leaving Desktop Mode:** verify the user
  service and [headless boot setup](#headless-boot-and-deck-images), then check
  whether the computer suspended or the network disconnected.
- **Old version after update:** check the booted deployment with
  `rpm-ostree status`. If `rpm -q polaris` reports the new version and the
  console still shows an older one, the service is running a KMS runtime copy
  from an earlier install: `systemctl --user cat polaris | grep ExecStart` shows
  `/usr/local/bin/polaris-kms`. That copy is outside the deployment, so no update
  ever touches it. `sudo -H polaris --setup-host` moves the host onto the
  packaged helper and removes it, which is what stops this happening again,
  once you are in the `polaris-kms` group: from 1.5.1 run
  `sudo -H polaris --setup-host --enable-kms` and log in again first.
  Do not repeat first-run signup.
- **`Could not find group 'polaris-kms' in group file`:** every rpm-ostree
  change, system updates included, fails with this while `/etc/group` has a
  `polaris-kms` line. Take it out as the start of [Update](#update) shows.
- **Black screen or unexpected Mirror Desktop:** inspect the active launch mode
  and capture decision. A physical connector name alone does not diagnose an
  app-routing failure; use the session's actual backend and compositor records.
- **KMS capability warning while portal/private capture works:** use the normal
  installation. Apply the optional capability only for explicit KMS capture.
- **Input reaches the physical desktop during Private Stream:** stop the session
  and report the input-routing details as an isolation issue.

For a report, include the Bazzite image/Fedora version, Desktop or Game Mode,
GPU/driver, Polaris package version, active launch/capture mode, client and
requested resolution/FPS. These local checks help identify the installed and
running components:

```bash
rpm-ostree status
rpm -q polaris
systemctl --user status polaris --no-pager
systemctl --user cat polaris
journalctl --user -u polaris --since "10 minutes ago" --no-pager
command -v polaris grim labwc wlr-randr
```

Review logs before sharing them and remove credentials, pairing material, and
private network or account details.
