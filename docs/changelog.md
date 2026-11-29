# Changelog

Every public Polaris release, newest first, with what changed in each.

Older historical tags remain in the repository for continuity, but the current public product line
starts at `v1.0.0`.

## v1.5.1

- On rpm-ostree hosts such as Bazzite and Fedora CoreOS, `--enable-kms` gives the account the `polaris-kms` group with a systemd userdb membership file, `/etc/userdb/<user>:polaris-kms.membership`, and never writes the group into `/etc/group`. A `polaris-kms` line there, which 1.5.0's `--enable-kms` copied from `/usr/lib/group` and the usual steps for joining such a group add by hand, makes rpm-ostree refuse every change while `polaris-kms` is layered, system updates included, with `Could not find group 'polaris-kms' in group file`. `--enable-kms` takes that line out with `groupdel`, after keeping copies of `/etc/group` and `/etc/gshadow` as `.before-polaris` (numbered when that name is taken) and giving every account on the line its own membership file (names with no account, and `root`, are left out), and puts the line back exactly as it was if login still lacks the group afterwards. Plain `--setup-host` changes nobody's groups there: it says the line is there and names the command. `--disable-kms` removes the membership file by its name. Membership is read from the account's group list the way login builds it, so a userdb membership counts and running either command again changes nothing. Where `/etc/nsswitch.conf` would not let login ask systemd, `--enable-kms` refuses before it changes anything, names the line that decided, and never gives the group through `/etc/group`. A host that already has the line has to take it out by hand before it can update; the Bazzite guide's Update section and Troubleshooting show how.
- When an import cannot write the library file back, the error the console shows and the log line say why, with the path: a read-only file, with `chmod u+w` to make it writable, or a link into the read-only Nix store, to be replaced by a regular copy; a link to another read-only file names that file. Reading the reason changes nothing on disk, and any other failure keeps "The imported games could not be saved." Thanks to Elkiehirvi for the report in [discussion #820](https://github.com/papi-ux/polaris/discussions/820).
- A launch whose program, named by a full path, or whose working folder is missing is refused before anything starts, as `app_program_missing` or `app_working_folder_missing` with the entry and the path, and both codes are in the launch refusal table in Troubleshooting; an entry whose working folder was missing used to start in Polaris's own folder. An app whose program exits within 10 seconds of launch logs how it exited, and the stopping event the client reads says the same. The wait for the client's first ping ends when the host ends the session, so the host no longer logs a ping timeout that blames a firewall for a stream it ended itself.
- On Fedora 45 the Update Center's package card read "Fedora 44 RPM release assets" above the right Fedora 45 pair. It now names the Fedora release the update helper picked the pair for, which the update plan already carries, and a plan that does not carry one gets "Fedora RPM release assets" with no number.

## v1.5.0 - 2026-11-19

- A Private Stream running in headless labwc no longer offers native touch and pen that its isolated input route cannot deliver, so clients can use their mouse fallback. The offer follows the admitted runtime, including on resume; supported desktop and mirror routes, controller touch and other capabilities keep their existing behavior.
- The AppStream metainfo dates a release by its commit, so software centers such as Discover and GNOME Software show 1.5.0's real date. Every semver build wrote `<release version="…" date="1990-01-01">`, because only a date-style version (`YYYY.MMDD.N`) carried a date. The date is now the first of `POLARIS_RELEASE_DATE=YYYY-MM-DD` (a CMake variable or the environment; an invalid date fails the configure), the committer date of `HEAD` in UTC when `.git` exists, or `SOURCE_DATE_EPOCH` when it is after 2020-01-01; otherwise CMake warns and keeps 1990-01-01. The configure log names the source, and a Nix path flake with a pre-2020 time leaves the date unset instead of passing 1970-01-01. The Building guide says what a tarball build needs.
- The sidebar's **Command Palette** row keeps its shortcut chip on the label's line on every platform. On Linux and Windows the wider Ctrl+K chip wrapped onto a line of its own, which grew the row from 42 to 70 px and pushed the version line past the bottom of a 1289×864 window. The chip no longer shrinks and the label takes the room that is left; the collapsed rail still stacks the icon over its chip.
- Fedora 45 gets its own release pair, `Polaris-fedora45-x86_64.rpm` and `Polaris-kms-fedora45-x86_64.rpm`, beside Fedora 44's. Each is built in its own release's public Fedora container with GCC 15 and CUDA on: Fedora 44 keeps NVIDIA's CUDA runfile, now pinned by SHA-256 and checked before it runs, and Fedora 45 installs NVIDIA's CUDA RPMs from a locked list. The spec's compiler and CUDA branch covers 45, and the workflow's static checks require both families and both asset pairs. The build job's install smoke runs on separately named copies signed with a throwaway key, since RPM 6 refuses unsigned packages, and the uploaded pair stays untouched. The two pairs are not interchangeable; `VERSION_ID` in `/etc/os-release` names the one to install. The install guides, Quick start and Compatibility describe Fedora 44 and 45 as supported equally.
- The release job signs each finalized Fedora pair with the package repository's existing key (`58017EDFFA9F803E07ED26F835F13F14FAAD15CC`) before upload, reusing the repository's `rpmsign` step and its RSA key ID check, and verifies the signatures independently. Each signed family is then installed in a clean, digest-pinned Fedora container with the vendor public key imported, no lab key or signing secret, and signature checking on; a failure there stops publication. The job needs `POLARIS_REPO_GPG_PRIVATE_KEY` and `POLARIS_REPO_GPG_KEY_ID`.
- Polaris compiles against OpenSSL 4, which Fedora 45 ships. The certificate code uses OpenSSL's public accessors and const-correct subject names, as OpenSSL 4 requires; OpenSSL 3 builds are unchanged, and a test now verifies generated certificates' signatures.
- Every release package records the commit it was built from. Each release job exports the checked-out commit before configuring, so `polaris --version`, Doctor and support bundles name it; the published Fedora 1.4.13 package left it blank.
- Live Tuning's redesign gains the fixes its release-candidate runs on a Retroid Pocket 6 and its simulation bench called for. Bursty loss that does not depend on the bitrate no longer drags a stream below half its request for long stretches: over 1000 seeded 1200-second runs at 1%, 2% and 2.9% such loss, time below half is 1.07% or less in both wire models, against up to 1.94% before, and no run reaches the floor. At the floor, loss over 20% that is also clearly over the 10% background can cost is the link's: the stream holds there and climbs back only in judged steps of at most 1.5 times, instead of returning to where the episode started. A return to the request that no report has judged yet is taken back when reports stop for 2.5 seconds, and tried again three reports after they return. When a hold that was clean turns to a link's loss, the episode restarts, Live Tuning never settles at or above the rate where the link fell, and the stream climbs back a judged step at a time instead of jumping to the old link's rate. A live bitrate change reaches the encoder after the next encoded frame instead of at the next 30-frame statistics update. The acceptance bench still passes 22 of its 26 cases. See `docs/live-tuning.md`.
- When Epic Private Stream refuses because another AppImage is running, the signed-in host console names it, for example `example.AppImage (an AppImage) is running; quit it to use Private Stream`, and Mission Control reads the JSON explanation of a refused launch instead of showing only its HTTP status. The name comes from the same pinned observation as the refusal: protected session and system tasks are placed by their roles, unrelated processes that start, exec or exit between listings are judged by what changed, and two AppImages, one that vanishes or an unclear identity keep the generic text. Paired clients keep the generic text, and the journal logs only a fixed reason code, never the name, a path or a command line. Admission and refusal codes are unchanged.
- Library, the launch card and Mission Control name an Epic title's source as Epic and what it runs as, Windows via Proton, instead of raw values such as `epic_launcher`. Epic Private Stream admission reads the unified cgroup line on a host that also mounts a v1 hierarchy, such as Mullvad's split tunnelling, instead of stopping at `launcher_inventory_incomplete`.
- An End confirmation in Mission Control retires when the stream or the application it named changes, so it cannot end a replacement stream or a same-named app, and queued events for the old one are refused. A refused End keeps keyboard focus in the card, and narrow cards wrap their content and stack their actions with doubled text.
- Desktop Takeover on Hyprland takes the physical monitors off the layout after powering them off, and waits until that has settled before the session starts, so the streamed output is the only one and the pointer cannot travel onto a dark monitor. Monitors that were already asleep leave the layout too, and restore brings each back with the power state recorded for it. Thanks to Dimariqe for [PR #799](https://github.com/papi-ux/polaris/pull/799).
- Gamescope Stream finds its own nested gamescope and Xwayland sockets when a client has connected through their path. Each such connection adds a queued or connected row beside the listener in `/proc/net/unix`, and one was enough for the readiness and ownership checks to call the nested display not ready until the 30-second deadline. They now select the single listening row; a second listener or any other row shape still fails closed. Found while looking into [#806](https://github.com/papi-ux/polaris/issues/806).
- An HDR Gamescope Stream attempt whose producer offers only 8-bit formats, as a stock gamescope does, ends through the stream's own video-error path with an HDR-unavailable reason instead of retrying, and is never retried as SDR. The decision reads that capture's own current PipeWire format inventory; missing or stale evidence keeps the ordinary retry, and a shared capture retires only the affected viewer. Thanks to Jailoris for the report in [#806](https://github.com/papi-ux/polaris/issues/806).
- A session the host ends, because its app exited or End was pressed on the host or in the console, ends gracefully on the client. Polaris sent the termination and then disconnected the peer at once, and that disconnect could discard the termination before the client read it, so clients saw an unexpected disconnect (error -1). The peer now gets up to 500 ms to acknowledge first, and the session status stops reporting streaming during teardown, so a client no longer reconnects and relaunches the app that just ended.
- Stopping the service while a launch is in flight no longer crashes Polaris with SIGSEGV: a private app still holding its controller is retired before input shuts down.
- Saving one option in Configuration keeps the settings the page does not send, such as the capture and compositor choices, instead of resetting them to defaults; an option returned to its default is sent as an explicit reset. Saves, startup creation and migrations write `polaris.conf` atomically with mode 0600 or stricter, and the installer launcher and the Nix modules seed a missing one the same way without replacing an existing file, directory or link.
- On a fresh account, Polaris creates the missing parts of its state directory owner-only (0700) instead of through the umask, so a umask of 002 no longer leaves `~/.config` group-writable and then refused. An existing unsafe parent is still refused, and sign-in answers 503 `private_state_unavailable` with the reason and remedy instead of a bare 500, naming no absolute path before sign-in.
- The anonymized diagnostics export removes home-directory account names, file URIs included, and its sharing notice explains what it still cannot remove. Headless KDE guidance tells a missing desktop login apart from headless boot, and an idle Host Virtual Display no longer warns about a missing output when telemetry confirms it is idle. Thanks to jokke009, whose setup in [discussion #813](https://github.com/papi-ux/polaris/discussions/813) found these. On ostree hosts such as Bazzite, `--enable-kms` copies the exact `polaris-kms` group entry from `/usr/lib/group` before joining it, and names the recovery command if joining fails after that ([#806](https://github.com/papi-ux/polaris/issues/806)).
- When a video consumer falls behind, the full video queue drops its oldest frame instead of clearing itself, so the newest frames survive; capacity drops are counted against the stream that owned the frame, apart from network loss. The dashboard's Bitrate and Loss sparklines mark recorded Live Tuning decisions and tell a request from an encoder confirmation.
- Opt-in wire pacing: `wire_pacing = enabled` spaces each session's video packets at its negotiated bitrate times `wire_pacing_headroom` (200% by default). On a clean Wi-Fi link to a Retroid Pocket 6 at 30 Mbps with that headroom it spread each frame's packets over about 3.7 ms at the host, with no measurable change in video frame loss; its effect on end-to-end delay has not been measured.
- New fuzz targets for RTSP requests, the typed control-stream messages, GameStream launch queries, selective FEC feedback and the config validator, and the review around them, found these, all fixed: an RTSP end-of-message check that read one byte past its buffer, handler reads of fields a message did not carry (a SETUP target without `=`, an empty ANNOUNCE attribute), a leaked node on a repeated RTSP header, control handlers reading fixed-size records from short payloads, a GCM input shorter than its tag throwing on the control thread, signed overflow in numeric query parsing, and a `/launch` with no app that carried on after its refusal and answered success.
- The Ubuntu DEBs ship their maintainer scripts executable: CPack's Debian policy permissions are on for both packages, so `postinst` is executable instead of 0644.
- The Nix package drops its obsolete `pcre` dependency and keeps `pcre2`, allowing evaluation on nixpkgs revisions that have removed legacy PCRE. Thanks to Elkiehirvi for [PR #819](https://github.com/papi-ux/polaris/pull/819).
- `gamescope-polaris` builds on stable NixOS 26.05: it carries its own shaders-path and gamescopereaper patches and postPatch at the revision `flake.lock` pins, instead of taking them from the host's nixpkgs. A flake check covers the patch phase, and the Nix README names the narrowest unfree packages to allow (`steam`, `steam-unwrapped`).
- The AI optimizer keeps a session diagnosis that came back clean, such as a healthy source-paced stream at 90 fps against a 120 fps target, instead of adding frame-rate issue tags to it afterwards.
- Web dependencies: vue-i18n moves to 11.4.16 and undici to 7.30.1 for the high advisories that stopped the audit, and the unused Codecov bundle plugin is removed.
- Docs: the streaming guides give one LAN port table derived from the source, with scoped firewalld and ufw examples, and **Where games run** recommends Private Stream for AMD and Intel and Private Stream (GPU-native) for supported NVIDIA hosts.
- `polaris --version` no longer disturbs a running host. It used to load the whole configuration, print it twice, rewrite the running service's run record (`last_run.json`) so that it named the finished `--version` process as still running, and say that "the previous Polaris run did not record an exit" about a service that was up. Until that service next stopped normally, a real crash of it would have been reported as a kill, without its backtrace. `--version` now prints two lines and reads no configuration: `Polaris version: <version> commit: <sha>` and, on Linux, `Build features: cuda=<enabled|disabled> vulkan=<enabled|disabled>`, followed on a terminal by Ursa Minor. Both texts are the ones it printed before, without the `[date time]: Info: ` log prefix and without the other start-up lines, so a check that greps for them still matches. No other command (`--creds`, an unknown command) and no second Polaris started beside a serving one reads, writes or reports on the run record or writes crash evidence any more, and a start that fails and returns (for example because the web port is taken) records its own exit instead of being reported as killed on the next start.
- Live Tuning gains an experimental native downward trial, off by default: `adaptive_bitrate_native_downward = enabled` is a config-file-only host setting that Settings leaves alone and the configuration API refuses. With it on, a Nova client's native packet reception reports can permit one floor-clamped 15% downward request that is then held, with no automatic return; with it off, the host only records the reports. See `docs/native-packet-reception-feedback.md`.
- A Nova client that offers it reports which original video packets its native queue accepted and when, over a privately negotiated control extension (`0x7F10`). The host records them beside a bounded ledger of every frame its sender began, with the encoder setting that frame carried and what the send calls returned. They are an observation only: not a packet census, a loss denominator, a clean or recovery signal or a capacity estimate, and by default no bitrate, FEC, Doctor, action or policy writer reads them. A client that also sends a coherent frame-submission snapshot gets a `frame_submission_receipt` in its telemetry answer and in `client_media_interval`: the frames since its previous snapshot joined to one exact encoder setting, with the units it submitted, the frames absent at decoder submission and the payload bytes over its interval, or the named reason there is none. Frames absent at submission are not network loss, the payload rate is neither capacity nor the encoder's achieved rate, and none of it reaches Live Tuning, FEC, pacing, the network verdict or the legacy counters. A native NVENC session now starts at the rate its SDK last accepted and records that provenance, and the opt-in wire pacer spaces a frame's packets by the encoder setting that frame carried. See `docs/doctor.md` and `docs/native-packet-reception-feedback.md`.
- A paired Nova client that is the sole active owner of its session can ask the host for Doctor's optional AI explanation of the current reading, with one explicit `POST /polaris/v1/doctor/explanation`. Session status says first whether the host can answer (`doctor.ai_explanation_request`: a configured provider, permission for this app session and a fingerprint of the finding the answer must match), and the answer is plain informational text beside the deterministic Doctor result. It defines no action, bitrate, confidence or next-launch policy; a host without a provider, or a client without permission, keeps the Doctor it had. Nova's own notes cover its **Explain this reading with AI** action.
- `scripts/validation/virtual-display/` holds A/B measurement scripts for Host Virtual Display runs: a streamed pattern page and its launcher, a measurement run, a comparison and their tests. The sampler reads system and stream measurements and writes a private receipt; the launcher opens the pattern in a separate Firefox profile. These tools do not change Polaris settings. Thanks to coreydeli. ([#805](https://github.com/papi-ux/polaris/pull/805))
- Nix flake installs can fetch Granite's pinned SPIRV-Tools dependency again. Granite's nested `third_party/spirv-tools` submodule pointed at a fork that no longer advertises the pinned commit, and Nix's git fetcher takes nested submodules from advertised refs only, so the documented flake install with `?submodules=1` failed. Polaris now takes Granite from papi-ux/Granite, upstream `b6cffd5c` plus one metadata change that fetches that pin from KhronosGroup; Granite's code and the PyroWave build are unchanged. Thanks to Elkiehirvi for the report in [#814](https://github.com/papi-ux/polaris/issues/814).
- An existing source checkout keeps Granite's old URL in `.git/config` and in Granite's nested module config, so run `git submodule sync --recursive`, update `third-party/Granite`, then sync again before `git submodule update --init --recursive`; the Building guide, the PyroWave reference and the Nix README carry the steps.
- The AI optimizer's per-game history no longer doubles its session and poor-outcome counts: the host reads the history file once, so the profile list, the history view, a game reset and the host's own startup no longer add the file to itself again, and a session reported while the host is still starting is kept.
- The Linux Library import panel has an opt-in **Epic Private Stream setup** checklist, even when no Epic games were found. It separates historical desktop observation and a host-owned successful-scan receipt from current launcher and selected-game checks. The host reports prerequisite support as unknown, so a selected title is never labelled ready; its Windows setup-folder and runtime diagnostics still distinguish unknown, absent and busy results. Launch checks run independently. Checks pause when the panel or tab closes and expire instead of keeping stale green states.
- When the host's encoder check could not start NVENC and selected the CPU encoder, Mission Control and Doctor & Support say so before a stream: "NVENC is unavailable on this GPU with this build, so video is encoded on the CPU", with what to check: the NVIDIA driver, whether the package's CUDA build covers the GPU's generation (the host log shows `cudaErrorNoKernelImageForDevice` when it does not), and the package variant `polaris --version` reports. The notice reads the existing `encoder_selection` evidence (`preferred_encoder` `nvenc`, `selected_encoder` `software`, `fallback_used` true), keeps the host's selection reason beside it, and stays silent before the first encoder check and for a fallback to another hardware encoder. Encoder selection, settings and the CUDA architectures a package is built for are unchanged, and no GPU is judged by its model. Reported in [discussion #813](https://github.com/papi-ux/polaris/discussions/813).
- Mission Control can save **Allow source-paced VRR (experimental)** without an "Unsupported config key" error.
- Spaces is no longer a preview. The console drops its Preview labels and the docs drop the preview wording. The section is now **Current limits**, and `spaces.md#preview-limits` links become `#current-limits`. The limit shown on the Spaces page no longer says there is no runtime download, because Host Setup has one. One Space at a time still holds.
- Mission Control shows a live session card first while a stream runs: the game and its cover, the device playing it, how long the stream has run, **Disconnect Client** and **End**. Its actions move below the details at phone width. A connection chip appears only when the host confirms it from its own Tailscale peer status (direct, DERP relay or peer relay), so a local stream has none. The stream status adds `session_elapsed_s`, the host's own count, so a page opened mid-stream shows the time too. See `docs/mission-control.md`.
- The stream stats show how each streaming client's own handshake split its bitrate request. `clients[].handshake_bitrate_units` carries that client's `bitrate_units` object, the one the session status serves, under `units`. While a row has no record of its own, `available` and `reason` (`handshake_not_recorded` or `not_streaming`) say so, so a row is never given another stream's figures. It is an as-of diagnostic with `action_authority` false and no top-level copy. The paired session status, capabilities, Live Tuning and Doctor are unchanged. See `docs/live-tuning.md#bitrate-units`.
- Doctor's findings read in plain language, with what is happening, what to try and one action first. Confidence, the evidence rows and Explain move one level down, behind **Why Doctor says this**. A frame pacing finding now names a concrete step, and an issue without its own step no longer repeats the headline as its advice. Only the wording changes on the host: no field is renamed, and Nova for Android shows the new text. Nova for Linux draws its own Doctor copy from `primary_issue` and keeps it for now.
- Press the version in the sidebar five times for a small code panel; Escape closes only the panel, so on a phone the navigation drawer stays open and focus returns to the version. `polaris --version` also draws Ursa Minor on a terminal; output sent to a pipe or a file is unchanged.

- First-time setup shows the correct TCP and UDP streaming ports for the configured host port, with the optional web console listed separately.
- Mission Control's frame-health pill, its tooltip and the Session Snapshot's frame timing row name what the interval error is measured against: the requested frame interval on a fixed-grid stream, or the encoder handoff against the source's own frame intervals on a source-paced one. With no current source timing evidence they say so and show no number. Live Tuning's `frame_pacing` reason reads "frame timing variation observed" instead of a bare Stable or Adjusting. None of these labels say VRR, active or Hz; they describe host timing, not the client display.
- Update Center can update an existing native Fedora 44 or 45 x86_64 RPM install with the host's approval. **Review update** asks the host to select the newest official Stable release, or the newest Stable, Beta or release candidate with **Include beta releases** on, labels it, and lists the exact release, assets, asset IDs and SHA-256 digests. It takes only the pair named for the host's exact Fedora release, never another release's; a downgrade is refused, and `polaris-kms` is updated only when it is already installed. **Install with host approval** opens the operating system's administrator prompt on the active local desktop: the console has no password field, the install, cancel and Finish routes need a console cookie and CSRF token, and Bearer keys keep read access only. After approval a root helper fetches the official metadata again over system-CA HTTPS, compares it with the review, and runs RPM directly on the exact verified files, with no dependency resolver and no package scripts. Before that it checks both packages against the vendor public key Polaris ships, in a private keyring, and refuses an unsigned package or one signed by another key; only when RPM's keyring lacks that key does it import the shipped key and log it, and `rpm -U` then runs with the host's signature enforcement unchanged. An update waits for streams, pending launches, apps kept for resume, Spaces and other host-admin work, and never ends a session. **Finish** restarts Polaris on request and checks that the installed target is the one running. Other package families keep their guided instructions. See `docs/updates.md`. The installed journey runs for real only once a release is published, so it has not been checked end to end on a host yet.
- Games from Epic's official Linux Preview, as a preview integration. Library scans and imports its completed installs and launches them in Mirror Desktop through the desktop launcher, which must already be running; Epic keeps sign-in, installs, updates, Proton and cloud saves, and a pending update or ambiguous install stays unavailable until Epic resolves it. When a title already imported through Heroic verifies as the same catalog item, the scan shows one entry with an explicit **Use Epic Launcher** or **Use Heroic** choice; switching keeps the entry's UUID, artwork, history and settings, and an existing Heroic entry is never switched automatically. Game Mode, Host Virtual Display and Spaces are refused, and native Linux Epic games are not enabled; Private Stream is the entry below.
- Epic games in labwc Private Stream, on an explicit `headless_stream` choice for the app; imported entries still default to Mirror Desktop and existing entries and host defaults are not migrated. While Epic runs on the host desktop, a Library scan or provider selection retains in memory a proof of that exact launcher executable (an AppImage's original backing file included); quit Epic, and the private session starts its own launcher with the one requested URI as the compositor's startup client. Admission refuses unless a census shows no owner Epic launcher, requested game or title-prefix server, sets aside only session and system processes it can attribute to the user manager, a vendor unit or a login session, and refuses on any incomplete or unreadable check; a refusal names the confirmed blocking program in the host console. Under `headless_gamepad_isolation`, Polaris mounts a retained AppImage outside the sandbox and starts only its `AppRun` inside. A game born within 30 seconds of the request can be retained for a graceful close; End closes the whole owned private session, its new Epic launcher and any other game started in it, and leaves anything outside it running. Hands-on checks of this route are pending.
- Epic games are unmanaged by default: Disconnect and Resume keep them running, and End Session or **Disconnect Client** ends the stream and leaves the game open. In Mission Control, the signed-in host console can grant, in two steps, permission for the exact game instance it observes; End Session or **Disconnect Client** then asks that instance to close, **Turn off close on End** revokes the grant without a signal, and a replaced or restarted game needs a new confirmation. Polaris does not attribute a game's lifetime automatically and does not close the launcher or other games; a game whose identity cannot be verified, or whose exit is not confirmed, is left for you to close on the host.
- First Space setup offers NVIDIA cards for the runtime that borrows this PC's NVIDIA driver. Setup chooses that `nvidia-host` runtime on supported NVIDIA hosts, but discovery tags their cards `nvidia`, and both the graphics card picker and activation compared the two exactly, so setup stopped at "No accessible graphics card matches this runtime." Both now follow one rule: NVIDIA cards fit `nvidia` and `nvidia-host`, and AMD and Intel cards fit `default`. The chosen card's identity, device access, image and driver checks, and storage and journal ownership are unchanged. ([#807](https://github.com/papi-ux/polaris/issues/807))
- A Space launch refused for its media settings names the setting at fault, such as HDR, the encoder, the resolution, the frame rate, the bitrate, the audio channels or the display mode saved for the device, with the step that fixes it, still under `space_display_options`. A refusal the host cannot attribute keeps the general message, and the log records only the field name. When RTSP setup asks a Space for media its worker cannot carry, the host still answers 400 and now logs which fields differ, such as codec, dynamic range, chroma, width, height, frame rate or audio, with the settings a Space accepts. When the worker caps a requested video bitrate at its ceiling, an info line gives the requested, selected and ceiling rates once the worker acknowledges the media setup. The Space media contract, the 8 Mbps ceiling, bitrate selection and the 400 response are unchanged. ([#809](https://github.com/papi-ux/polaris/issues/809))
- On a Docker daemon that reports AppArmor confinement, such as a typical Ubuntu install, the Spaces security check reports `apparmor_unsupported` instead of ready. Docker's built-in AppArmor profile blocks mounts that Steam's sandbox needs, Steam can describe that as unavailable user namespaces even when basic user namespaces work, and Polaris has no verified AppArmor support for Steam Spaces, a customized policy included. The container backend refuses a Steam media worker on such a daemon before creating it; inventory, stopping existing workers and validation keep working. Host Setup offers the packaged SELinux helper only when installing that policy is the fix. No host policy, sysctl, capability or seccomp setting changes, nothing runs privileged or unconfined, and this adds no AppArmor profile or support. ([#808](https://github.com/papi-ux/polaris/issues/808))
- A Space worker the container backend refuses now logs one warning that names the check, where the host log only said `Space worker was not started: seat start status 4, worker result 5`. Every refusal in the backend's launch says what it found in words a host owner can act on: the paths of GPU or virtual input nodes that changed or aren't read-write, a worker folder or capability file that isn't private, Polaris running as root, the container runtime, the Space's volume or network, the Steam security file, AppArmor, or `docker run`'s exit code with a pointer to `journalctl -u docker`, since Docker's own error text isn't captured yet. The start warning names both results too: `seat start status 4 (worker_rejected), worker result 5 (backend_rejected)`. Every refusal returns what it did before, and the client's answer is unchanged. ([#821](https://github.com/papi-ux/polaris/issues/821))
- A virtual DualSense waits, for at most two seconds, until its own input devices, including an event node, exist and have settled before they are registered, so a private launch under strict gamepad isolation no longer starts the game with no controller while the log says the pad was created. The kernel adds a DualSense's gamepad, motion and touchpad inputs after the pad is created, and the isolation binds exactly the registered devices. A pad whose devices never appear fails its allocation and is reported instead of registering nothing, and only that controller, for its owner, waits 10 seconds before another attempt. Xbox and Switch virtual pads keep registering at once.
- A Steam game with several launch options, such as Hades, says so before and during a stream: Mission Control and the game's `steam_launch.mode_reason` now note that Steam may ask which version to start. Polaris reads the options from `appinfo.vdf` and changes no Steam setting. The launch itself is unchanged, so Steam's dialog still appears. See `docs/steam-lifecycle.md`.
- Doctor's Steam Input finding under strict gamepad isolation judges the pads the host actually created. It called a definite conflict for the Polaris Xbox virtual controller whenever any saved local Steam profile opted Xbox controllers in, or any per-game override forced Steam Input on, even when the only pad was a DualSense, as a Steam Controller client gets, or no pad was active. It is definite now only when an Xbox pad is active and every inspected local profile opts Xbox controllers in. Other saved settings are a watch that names the case: DualSense or Nintendo Pro pads only, opt-in in only some profiles, Force On overrides not matched to the launched game, a pad of unknown kind, or no pad since the last stream ended. The definite finding keeps its lead position, confidence and manual guidance.
- Host Virtual Display says why it cannot run when Polaris has no desktop session or KWin refuses it, instead of asking for `linux_streaming_output`. On a host that boots without a monitor and nobody logged in, such as one set up with `--enable-headless-boot`, the mode card, the Virtual Display panel and a refused launch now say that `WAYLAND_DISPLAY` is not set and to log in to a Plasma or Hyprland Wayland session, automatically if need be, then restart Polaris; they no longer suggest Mirror Desktop, which needs the same session. On Plasma, when KWin will not create a screen, for example because `--enable-kms` gave Polaris a file capability, the reason leads with what KWin refused and names kscreen-doctor as a fallback that only borrows a connector, so it no longer reads as a request for a dummy plug. The panel shows KWin's reason once. Thanks to jokke009 for the report in [discussion #813](https://github.com/papi-ux/polaris/discussions/813).

- Newly created game libraries remain writable when the packaged template is read-only, including Nix store installs. Existing library files and permissions stay unchanged. Thanks to winterofhell, who found this in [PR #811](https://github.com/papi-ux/polaris/pull/811).

- Nix packages honor the importing host's CUDA choice and retain Vulkan headers and the loader in non-CUDA builds. New per-user configurations use automatic encoder selection and translate the `labwc` option to Private Stream's `headless_stream` token; existing settings stay untouched. The configured Gamescope helper wins its name in Home Manager/hjem profiles. The package now reports the current project version and its flake's Git revision when available, instead of a fixed July version and commit; path-only inputs report an unknown commit. These packaging/default changes do not establish NixOS GPU or streaming acceptance. Thanks to winterofhell, whose [PR #811](https://github.com/papi-ux/polaris/pull/811) found the non-CUDA Vulkan, encoder and `labwc` defaults and the Home Manager helper collision.

- This release is 1.5.0, not 1.4.14. The number changed at beta.2 to say how much the train carries since 1.4.13; nothing else about the beta channel changed. Every version pin moved with it (`project(Polaris VERSION 1.5.0)`, the SteamOS `EXPECTED_PKGVER`, the reviewed namcap warning, the benchmark collector version, the notes file `docs/release-notes/v1.5.0.md` and its contract test). `v1.4.14-beta.1` stays published as the prerelease it was, and a host on it or on `1.5.0-beta.2` reaches 1.5.0 through an ordinary upgrade.
- The NixOS game-host module now imports without colliding with nixpkgs' unrelated Polaris music-server module. Importing it reserves `services.polaris` for game streaming; the two modules cannot use that same namespace together. Thanks to winterofhell for [PR #811](https://github.com/papi-ux/polaris/pull/811).
- SteamOS 3.9 gets its own package trio, `Polaris-steamos3.9-x86_64.pkg.tar.zst` with its `Polaris-kms-steamos3.9-x86_64.pkg.tar.zst` helper and `Polaris-debug-steamos3.9-x86_64.pkg.tar.zst` symbols, built against Valve's SteamOS 3.9 repositories, because SteamOS 3.9 cannot load the 3.8 package's Boost libraries. Each SteamOS package now depends on the exact Boost libraries of its own release, so pacman refuses the other release's package, and the Update Center selects the package for the release the host runs. The 3.9 package declares the split `libgcc` and `libstdc++` runtimes where 3.8 keeps `gcc-libs`; the 3.8 package, compiler flags, native code and units are unchanged. The 3.9 install guide names the `v1.5.0-beta.2` tag, because `releases/latest` does not select a prerelease.

- Mission Control is one stage for what is happening now: the running title while streaming, the next title while idle, and an unavailable or loading state, each with one main action (Show Display, Launch, Open priority fix when a launch check needs attention, or Doctor & Support). The readings along the stage's lower edge show a dash and the reason when the host sent nothing, never 0, and the quality grade appears only when frame rate, latency, encode time and judged loss were all observed. Frame health, pacing, the runtime path, host vitals, launch checks and host and browser history move into one Diagnostics disclosure. The display preview starts only from Show Display; stream status reads unavailable after five seconds without a connection; and Disconnect resolves exactly one pairing record with the stream's client name and a non-blank UUID, where the old lookup never found one against a real host. **Recent games** is a shelf of up to eight posters under the idle stage: selecting a poster features it without launching, and **Launch** on the poster, shown on hover, keyboard focus and always on touch, starts it. The Spaces card appears only while a Space session runs or changes, or when Spaces needs attention. See `docs/mission-control.md`.
- An opt-in sixth theme, `< Congratulations, Director >` (id `director`), follows Nova's Director theme: a near-black charcoal stage with warm white text and red kept to signals and focus, and no particles on its stage. Polaris Aurora stays the default, stored choices are kept, and OLED keeps true black. The space themes gain nebula depth, varied stars and diffuse galaxy cores with restrained motion, and the field keeps its stars across resizes. Long ROM launcher names and folder warnings stay inside their cards.
- The console works on phones and tablets in portrait and landscape and with doubled text. The shell picks its drawer layout from its own width, the drawer scrolls so its footer stays reachable on short landscape screens and returns focus on Escape, the theme picker stays on screen through rotation and drawer scrolling, and the Settings action bar no longer hides its own buttons on short screens. These were checked in Chromium with touch emulation and mocked host APIs, not on a physical phone or tablet.
- Inside Nova's Host Console, the console uses Nova's theme for the visit without changing the saved one, keeps an explicit choice across reloads, and hides page-level guide links while contextual help stays. **Launch** hands the selected title to Nova on the current device through Nova's confirmed launch flow; a missing host ID disables that handoff with a reason.
- The console can read an entry's background and logo from the host artwork cache Nova uses, at `GET /api/apps/<uuid>/artwork/hero` and `GET /api/apps/<uuid>/artwork/logo`, chosen as Nova chooses them and revalidated by entity tag. A Steam title missing either answers 404 at once and fetches the missing images from Steam's public CDN in the background, one fill per entry at a time and at most once an hour after a failure; it never uses the SteamGridDB key, and nothing is fetched for a Desktop or utility entry or after **Remove artwork**. Mission Control's stage shows the background behind the title and the logo in place of its text, keeping the softened cover and the text when either is missing or the logo is too dark to read.
- Desktop Steam can outlive End Session on Host Virtual Display and Mirror Desktop streams. `keep_desktop_steam_running` (off by default) is the host default, and each app can inherit it, keep Steam running or close the Steam it started; with keep on, End Session asks the game that stream launched to close, removes the stream output and leaves desktop Steam alone. Steam or a game that was already open stays desktop-owned. Paired clients with launch permission read desktop Steam status at `GET /polaris/v1/host/steam` and request `open`, `big_picture` or `quit` at `POST /polaris/v1/host/steam/action` with the observed revision; quitting an active game needs `confirm_game_quit`. Viewers, another client's session, private runtimes and Game Mode are refused, and unknown ownership reads as unavailable. Game Mode's Steam and the private Disconnect, Resume and End rules are unchanged.
- Source-paced VRR, opt in and default off. `vrr_source_pacing` (Audio/Video, Stream pacing) lets a Private Stream whose capture proves its timing preserve the game's own frame cadence for a client that requests VRR, with a bounded fallback to the fixed grid and a named `fallback_reason`. The permission is frozen for the session, and the host's console and Doctor evidence carry requested and effective host pacing, and authenticated session status exposes capture timing evidence (`capture_timing` schema 1: route, presentation clock, accepted-image counts and the compositor clock mapping). Doctor keeps fixed-grid grading unless the host reports fresh source-time observations for the same stream generation; the `source_cadence` aggregate is reserved and not emitted yet. None of this changes encode pacing or packet timestamps when the switch is off. Eligible streams are H.264 or HEVC SDR on NVENC or an FFmpeg encoder, captured from the generation-owned labwc compositor with a lease; Mirror Desktop and other capture routes, AV1, HDR, PyroWave and the parallel encode loop keep the fixed grid. One hands-on check on a KDE host saw a VRR-capable Moonlight build log VRR enabled and KWin run adaptive sync on that output, without the display's own refresh readout or a correlated frame trace. Presented cadence is not trace-verified yet. Nova for Linux and Android can optionally pace decoded video by host frame times at a fixed display refresh, off by default. Current Nova builds send no VRR request; this client pacing setting does not enable the host's source-paced VRR route. The design follows Nonary's VRR work in Moonlight, credited in `docs/doctor-source-cadence.md`.
- Leave Game Mode Before Launch. An app with `"leave-game-mode-before-launch": true` in apps.json has its private launch switch the Deck from Game Mode to Desktop Mode first, through `steamosctl switch-to-desktop-mode`, after proving the installed steamos-manager, the session records, logind, this account's user manager and Polaris's own survival of the switch; a proof that cannot be read refuses the launch with a `prelaunch_*` code before anything changes. The same desktop goes back to Game Mode when the launch fails before it reaches the client or when the client ends the session. The forward switch and a return after a failed launch are bounded to 85 seconds together, and the return after a session ends has its own 45 seconds; resume, watch, input-only, profile and Space launches never switch. It needs SteamOS Manager 26.4.1, which ships with SteamOS 3.9; on SteamOS 3.8 (26.2.1) an opted-in launch is refused before anything changes. Checks on a docked Steam Deck OLED on SteamOS 3.9.2, with Moonlight on a PC, covered leaving Game Mode for an opted-in launch and five minutes of picture, sound and controls, including reconnects, on an earlier build. After the fixes, the updated build passed a separate focused End check and returned to Game Mode without a manual switch. A failed launch was also checked for return to Game Mode. The observed streams ran H.264 at about 60 fps through the Gamescope portal; HEVC, 120 fps, HDR and other devices are not checked. ([#792](https://github.com/papi-ux/polaris/issues/792))
- Recording, experimental and host only. Host & Runtime has a Recording tab over `recording_enabled`, `recording_replay_buffer`, `recording_replay_buffer_minutes` (1 to 60, default 5) and `recording_output_dir`, with the policies Off (default), Manual continuous and Replay buffer; the settings take effect after a restart and never start a file themselves. A signed-in host admin starts, stops and saves through `/api/recording/start`, `/api/recording/stop` and `/api/recording/save-replay`; `GET /api/recording/status` reports the buffered window, keyframe count, whether replay is waiting for a keyframe and what last trimmed it. The replay buffer holds one eligible stream's encoded video from a keyframe onward, capped at 128 MiB or 32,768 packets, and empties until the next keyframe when the limit removes its starting one; saves snapshot the buffer under a short lock and write outside it, one at a time, never overwriting an existing file. Continuous files are bound to one stream generation and codec and written from a 16 MiB queue off the broadcast thread. Output is raw Annex B `.h264`, `.hevc` or `.av1` with no audio, container or timestamps; `ffmpeg -i recording.hevc -c copy output.mkv` makes it playable. The device editor gains **Approve recordings for this device**, a stored host-admin choice that no client can use yet and that no access preset, pairing or PIN grants.
- Honest Tailscale evidence. Doctor's Tailscale peer card and the support export ask the local tailscaled, through its read-only status, whether the paired control connection and the active stream's matching peer are Tailscale peers, and label them direct, DERP or peer relay only with recent traffic; an address range, a generic VPN or a hostname proves nothing, and missing, denied, stale or ambiguous evidence stays unknown. Paired Nova clients for Android read the same fact at the capability-gated `GET /polaris/v1/network/connection`. Each HTTPS server runs one bounded collector so a stalled daemon cannot block other requests. This describes the control connection, not the video or audio route, and grants no bitrate or quality authority.
- Doctor shows the host's configuration findings before a stream. `capture_set_aside_by_mode` is a note that the configured mode captures through another backend than polaris.conf names, in the host log's words; `stream_mode_unavailable` is a warning with the refusal reason, such as a missing labwc. The capture evaluation's own findings carry `stale: true` until the next stream evaluates them again, and the console shows them as unverified with the step that verifies them. When the console loses the host, the cards go too.
- Doctor shows the running session's display mode and names a differing host default separately, so an explicit per-game Mirror Desktop no longer reads as Private Stream. Its generic pacing advice no longer tells players to avoid VRR; it asks them to check the game's frame cap and the capture timing first. On SteamOS Game Mode, a read-only collector reports the compositor's adaptive-sync feedback as an aged observation bound to the stream's actual producer, with fixed reason codes, and never as the current VRR state.
- An idle host says Waiting for a stream, exports no default zeros, and the post-session report labels captured quality as historical, keeps absent measurements unavailable and assigns no client blame by default; quality from several clients is never attached to one client's ended session. Stream stats stay responsive during End Session (`session_changing` marks the teardown), and `GET /api/apps` answers from the nonblocking session snapshot with `current_app_available`, so Library and Dashboard suspend Launch and Stop while identity is unknown instead of queueing behind cleanup.
- Live Tuning diagnostics keep a bounded history (64 entries, host monotonic time, overflow reported) of controller decisions, encoder-confirmed rates, unapplied or stale requests and recreation boundaries, scoped to the stream that produced them. Stats and Doctor's advanced evidence also retain the newest validated client media interval (exact frame deltas, separate host-arrival and client-counter clocks, epoch and sequence) and a cadence receipt (admitted reports, gap resets, latest gap and preceding state, longest arrival interval). Media-rate attribution stays unknown because report clocks do not identify encode or send time; this record changes none of the controller's policy, thresholds or defaults.
- Live Tuning's loss handling is redesigned. It reads each client media report's own frames; 1.4.13 averaged every report with the 0% each control ping brought, ten a second, so it rarely cut for the loss Nova reports. It no longer cuts for a single high round trip reading either: a Steam Deck's Wi-Fi background scan lifts that reading to about 83 ms for 5 seconds every five minutes, and 1.4.13 cut the stream each time. A probe starts when loss rises over the stream's own usual level in two of three reports, each losing 3% of its frames or more, so one burst never starts one. The probe tells a link limit, which Live Tuning settles just under and retries after 8 reports and then about every 20, from loss that does not depend on the bitrate, which it learns and leaves alone. A round trip time that rises and stays is a queue, and Live Tuning cuts until it drains. On its acceptance bench it settles 0.3% to 2% under a shrunk link, is back at the request a median 12 seconds after the link recovers and within 28 seconds every time, and never takes a stream with up to 2.5% random loss below half its bitrate or to the floor; its replay of the Deck's scans makes no cut. A link that shrinks just as the client's reports pause still goes unnoticed until they return. The reasons Live Tuning reports now say what it is doing, such as `holding_under_the_link` or `loss_independent_of_bitrate`; its states are unchanged. While Live Tuning is on and the encoder can change its rate live, Doctor no longer takes a bitrate step of its own for sustained frame loss, which used to turn Live Tuning off for the stream: it rechecks and says what Live Tuning found. For loss that does not get better at a lower bitrate it points at the Wi-Fi link instead, and for loss too light for Live Tuning to cut it says Live Tuning keeps the bitrate.
- Live Tuning is on by default. A new install, and a host whose settings file never stored the setting, streams with it on. Every settings save before 1.5.0 also wrote Live Tuning's value into `polaris.conf`, so most existing hosts hold `adaptive_bitrate_enabled = disabled` without having chosen it: the first start of 1.5.0 turns a file that keeps it off on once, says so in the log, and records `live_tuning_on_by_default` in `settings_migrations.json` beside the settings file, so turning Live Tuning off afterwards in Quick Controls or Audio/Video settings keeps it off. A record Polaris cannot read changes nothing, and a settings file the store refuses is tried again at the next start. Live Tuning still adjusts only encoders that accept a bitrate change mid-stream.
- With Live Tuning on, a Linux host using NVENC can raise FEC for one stream when its client sends fresh media reports and selective feedback about partly lost frames, as Nova does, and the encoder can change its bitrate in place. It lowers the video bitrate so the parity fits inside the negotiated budget, waits for the encoder to confirm each change, and can restore the configured FEC. Since Live Tuning is on by default, so is this; other streams keep the configured FEC. The raise and restore were checked on a Retroid Pocket 6; whether they reduce lost frames has not been measured.
- Settings explains what Save changes, when a restart is needed and that restarting disconnects active streams, keeps edits made while a save is in flight, and holds restart-needed state until the restart completes. PyroWave gets one card above Encoder Profiles with availability, requested and encoded bitrate and the encoder input route. Launch cards name the provider and the physical-screen outcome, Host Virtual Display explains borrowed versus created displays and monitor restoration, and only available alternatives are offered. Troubleshooting's controller detection refreshes when a device is plugged in after the page opened, retires capabilities when devices change, explains unavailable rumble and reports browser effect failures; Settings search has an accessible name, Enter and Escape navigation, and opens only the disclosures that enclose a match. Library rows get a prominent Launch action, a consistent poster fallback and Move up/down that keep canonical order until Save order, secondary copy is more readable, and the Settings command bar takes less space.
- Encoder initialization stops after a bounded, cancellable sequence of attempts instead of rebuilding the encoder after every failure; a resume with no VRAM free used to log 99 NVENC failures in eleven seconds before the client timed out with generic advice. Capture publication and Vulkan uploads retain the correct producer generation through consumer completion and return PipeWire storage only to its current owner.
- GPU-native DMA-BUF capture: a conversion image's clone retains the published capture owner until its last consumer releases it, and a partial descriptor duplication failure closes only the duplicates it made; a lease that `vkQueueSubmit` rejected for host or device memory is released at once, while the stream generation is still refused. Gamescope cleanup inside a PID namespace accepts a readable process group or session id of 1, which is valid there, without granting cleanup authority to an unrelated group.
- Client media timestamp gaps at or above 2^63 no longer wrap negative past the five-second coverage bound; the unsigned delta is compared directly, exactly 5,000 ms stays accepted, larger gaps reset the baseline and a wrapped counter is rejected without replacing the last receipt.
- The timing benchmark applies its thirty-minute sample expiry on every authorized read, supersedes strictly older open runs for the same device on an accepted create so a reconnected device is not blocked by its old run, and rejects a start for a retired session generation with `rejected_session_no_longer_active`.
- A warm CMake tree reconciles its cached prepared FFmpeg tag and URL with the current source before downloading, so a pin change no longer fetches the old archive and fails the hash check; a tag or base URL typed on the command line stays the choice it was, and an ambiguous legacy cache entry stops with the cached and source values and recovery instructions. The pinned release, its nine hashes and the NVENC 13.0 ceiling are unchanged. ([#791](https://github.com/papi-ux/polaris/issues/791))
- Native Moonlight End on a stream with its own nested host session no longer times out after 30 seconds. Polaris used to hold the response while it stopped that session on the only HTTPS executor; End is now admitted through an owned stop ticket, answered, and torn down on one server-owned worker after the response write completes or fails. While that End is pending, serverinfo reports no resumable game and cleanup pending without waiting on process or encoder locks, authenticated `/polaris/v1/` requests get a typed 503 `cleanup_pending` after revoked certificates are refused, and new launches stay fenced until teardown and any return to Game Mode finish. The worker is joined at shutdown, existing cleanup budgets stay, and a stalled transport still has the existing 300-second response timer.
- With headless boot enabled (linger and the boot service link), `polaris.service` skips the desktop tray at startup, KMS `ExecStart` overrides included, so closing the Desktop Mode compositor no longer ends the host through the tray's GTK display connection and restarts the service. Direct launches and desktop services without headless boot keep their tray setting.
- A Vulkan HEVC probe packet the host cannot parse is rejected instead of being treated as a readable packet that lacks VUI, so `hevc_vulkan` no longer advertises an unusable HEVC path on SteamOS, and a failed base HEVC probe also withdraws forced Main10 when a stale capability bit still offers HDR. Readable packets without VUI keep the existing repair, and other backends are unchanged. This reports capability conservatively; it does not repair the encoder's output, and HEVC on that route stays unavailable until the underlying encoder and parser issue is fixed.
- Doctor reads Nova's PyroWave latency availability and frame provenance. A CPU API-return duration is no longer decode or render latency, accepted present requests stay request counts rather than rendered frames, unknown measurements export as null, and older Nova PyroWave samples without the new fields stay unknown. Classification, stability and trial actions need two covered windows that both carry the required measurements; a measured second window cannot fill a gap in the first. No encoder, renderer, pacing, bitrate or device setting changes.
- Leave Game Mode Before Launch, fixes from its first Deck runs. The installed steamos-manager is read from SteamOS's own package database (`/usr/lib/holo/pacmandb`), since `/var/lib/pacman/local` does not exist there. The launch waits inside the existing readiness step for a fresh process observation of the new desktop instead of being refused by a stale Game Mode answer, within the original deadline. Desktop Steam is rechecked just before the private Gamescope helper starts, keeping the admitted consent in a launch-local copy and refusing without it. The persistent SteamRT3 desktop client is recognized, and a private Steam that already exited is refused before readiness instead of streaming its teardown. A consented desktop Steam shutdown goes through the no-launch forwarding client instead of `steam -shutdown`, whose launcher could start a replacement client, and waits for a starting client's command receiver within the same ten-second deadline, rechecking Game Mode before dispatch and sending nothing if the receiver never appears. A Close from the console retires the stream's own RTSP media before terminating the app and returning to Game Mode, leaving unrelated media alone.

- The post-session report labels captured quality as historical and keeps missing measurements
  unavailable. An idle host no longer assigns client blame or reports default zero loss and encoder
  timing. Retained capture facts stay visible when no historical quality sample was captured, and
  quality from multiple clients is not attached to one client's ended session.

- Desktop Takeover on Hyprland supports the Lua dispatcher interface and restores monitor power even when the desktop has no windows to move. The existing special-workspace safety checks stay in place. ([#783](https://github.com/papi-ux/polaris/pull/783))
- Moonlight players can opt in to **Close Steam on the host to start games** for each paired device. It is off by default, asks desktop Steam to quit before a private Steam launch, and refuses the launch if Steam does not finish closing. It leaves SteamOS Game Mode and unsaved game state alone. Nova for Android keeps asking the player at launch. ([#797](https://github.com/papi-ux/polaris/pull/797))
- The **Where games run** cards name Private Stream as the starting point for AMD and Intel GPUs, and Private Stream (GPU-native) for supported NVIDIA hosts. Thanks to coreydeli for the hint clarification. ([#804](https://github.com/papi-ux/polaris/pull/804))

- The 1.5.0 notes and the PyroWave guide distinguish a client bitrate request from the encoder
  rate, give the calibrated handheld 31 dB target (214.898 Mbps requested / 192.396 Mbps video at
  1080p120 4:4:4 with 10% FEC and stereo audio), and separate automatic recommendations up to
  300 Mbps from a host-advertised manual limit up to 500 Mbps. Older hosts without that feature
  keep the 300 Mbps manual fallback. Nova for Linux, in Beta, includes PyroWave in its standard
  1.5.0 package; the separate 1.4.13 PyroWave Alpha remains historical guidance.
- Doctor's local network-path probe reports listener checks and UDP hints without grading a
  client's media path, manufacturing healthy zeroes from missing measurements or borrowing another
  stream's bitrate ceiling. Raw probe samples stay ungraded advanced evidence. Doctor's sustained
  media-loss correction is verified and reversible for the active stream. (Live Tuning's own loss
  handling was redesigned later in this release; see its entry above.)
- Heroic exact-game shutdown on Host Virtual Display remains unresolved. The pending-cleanup
  safeguard retains the session owner and virtual screen; it does not grant authority to terminate
  an unverified process. An accepted End game request does not prove the game exited. Private Stream
  remains the recommended default, and an existing host's selected mode is preserved.

- With HEVC or AV1 set to Auto, Nova now sees the codecs Polaris detected as available. The paired capability list used the Auto setting itself instead of the encoder result, so a working codec could appear Unavailable before launch. A codec that is disabled or fails its encoder check remains unavailable.
- If End game cannot finish cleaning up a Host Virtual Display session, Polaris keeps its virtual screen and session owner available for another End attempt. Removing the screen first could move a surviving game to your physical monitor. This safeguard also keeps the session when screen removal fails; it does not make an unverified Heroic process safe to terminate. Private Stream keeps its existing shutdown route.

- Host Virtual Display is offered only when Polaris can both create and capture its screen. GNOME Wayland and other desktops without a supported output-pinned provider no longer appear supported just because EVDI can create a connector. A forced or stale launch gives a reason before adding a display; Mirror Desktop and Private Stream remain alternatives. KWin permission setup and native Hyprland streaming keep their existing routes. This does not add GNOME virtual-screen streaming. (#796)

- An app entry has one **Launch as** setting in place of **Mirror the host desktop** and **Always create Virtual Display**. It offers Host default, or one of Private Stream, Private Stream (GPU-native), Gamescope Stream, Host Virtual Display, Desktop Takeover and Mirror Desktop, each greyed out with the reason when this host cannot run it. A mode other than Host default applies to every client, Moonlight included, so one Moonlight library can offer a private game, the real desktop and a desktop on a screen of its own on any host. Always create Virtual Display did nothing on a Private Stream host, so a Moonlight player got an empty private session and no reason; Host Virtual Display now gives one there. When the host cannot run an app's mode, the launch is refused before the stream with `app_launch_mode_unavailable` and the reason, never started in another mode, and a launch that names a different mode for such an app is refused with `app_launch_mode_pinned`. Browser Stream runs an app set to a Private Stream mode on any host and refuses one set to any other fixed mode before starting it. `launch_mode` in `/polaris/v1/games` carries `launch_as`, `launch_as_available` and `launch_as_unavailable_reason`, and an app set to a fixed mode offers only that mode. apps.json moves to version 15. An entry with Mirror the host desktop becomes Mirror Desktop, which keeps its rules. An entry you set Always create Virtual Display on becomes Host Virtual Display, which is refused with the reason on a host that has no virtual display backend, where it used to start in the host's mode. A game imported from Steam, Lutris, Heroic or a ROM folder, which had that flag without anyone setting it, becomes Host default, as does any entry with a Steam app id, so on a host whose mode is not Private Stream it follows that mode instead of getting a virtual display. The old keys are still read, and still written beside `launch-as` together with `launch-as-basis`, so an edit made on an older Polaris is not lost. (#790)

- Absolute mouse input lands where it was aimed on a desktop with a rotated or scaled monitor, with
  wlroots capture, and with KMS capture when Wayland names every output KMS sees (#793). Both
  measured the desktop from each monitor's mode, which is in output pixels before the monitor is
  turned or scaled, and placed each monitor by its xdg-output position, which is after. A
  1920x1080 monitor turned to portrait beside a 2560x1440 one made the desktop 4480x1440 instead of
  3640x1920, so the middle of the main monitor took its pointer at 1040,960 instead of 1280,720.
  Each monitor is measured now by the rectangle it covers on the desktop: xdg-output's logical
  size, or, from a compositor that sends none, the mode turned by the output's transform and
  divided by its scale. The desktop is counted in desktop pixels, those logical units times the
  largest whole scale among the monitors, so the pointer still reaches every physical pixel of a
  HiDPI monitor, and a lone 3840x2160 monitor at scale 2 measures 3840x2160, as it did. KMS
  capture takes Wayland's rectangles only when Wayland matched an output to every active CRTC on
  the cards it opened, and otherwise measures every CRTC by its mode, as it did. The streamed
  monitor's frame stays in output pixels for capture and encode. The fix applies when the streamed
  monitor is not itself rotated 90 or 270 degrees. Streaming a monitor rotated that way behaves as
  in 1.4.13: its picture comes out as it did, sideways wherever the capture hands the frame back
  unturned, and its absolute input keeps every number 1.4.13 gave it, so the pointer lands where it
  did then, which on the reporter's desktop is the main monitor. Turning that picture upright is a
  later fix.
  Touch and pen on every other stream use the corrected desktop size, and still leave out the
  streamed monitor's place on the desktop. Portal, KWin and X11 capture are unchanged. Reported
  and diagnosed by ertywastaken.

- Absolute mouse input for a monitor right of or below another lands on that monitor, with
  wlroots, KMS and X11 capture, NvFBC included. Linux left the streamed monitor's place on the
  desktop out of every absolute point, so the pointer landed on whichever monitor sits at the
  desktop's corner, where Windows always put the place in. It goes in now, counted from the
  desktop's own corner, which is left of or above the origin when a monitor sits there. With
  wlroots or KMS, a stream of a monitor rotated 90 or 270 degrees still leaves it out, as 1.4.13
  did, and so does KMS
  capture of a CRTC that appears after it measured a desktop Wayland named. Portal and KWin
  capture give the stream no place on a larger desktop, so they are unchanged. Touch and pen
  still leave the place out.

- With Live Tuning on, round trip time alone stays Live Tuning's to cut for, and Doctor only
  rechecks it, saying what Live Tuning's own rule does rather than promising a cut.

- The Dashboard quotes the loss Doctor judges as well. Its Loss tile, the tile's colour, the quality
  grade and the loss chart read the newest one second report, and so did the stream's client line
  once the host began filling it, so on the Retroid Pocket 6's HEVC run they swung between 0% and
  7.4% beside a Doctor that held 1.9%. They now show the window's figure, coloured as Doctor judges
  it, and no figure until the host has judged one. A client row carries that figure and stops
  serving it once its reports are more than five seconds old, as Doctor does.

- With Live Tuning on, Doctor judges PyroWave's bitrate advice on the rate the stream is set to.
  It judged Live Tuning's moving target, so a stream set between PyroWave's starved line and the
  rate Doctor would raise it to went from no finding to "set more bitrate" and back with every cut
  Live Tuning made for a Wi-Fi RTT spike, though Live Tuning was about to bring the bitrate back on
  its own. The same held for a stream that wants more than Doctor raises it to, such as 3840x2160
  at 120 fps in 4:4:4 set to 320 Mbps by hand: a cut read as a reduction Doctor's restore would
  undo, and frames held to the cut's smaller byte budget filled it more often, so the finding came
  and went with every cut. A cut no longer counts as such a reduction, and the share of frames at
  the byte budget leaves out frames sent while Live Tuning has cut the stream below its set rate.
  The session status's `pyrowave_bitrate.starved`, which the console's PyroWave readout words, judges
  the set rate as Doctor does, where it came and went with the same cuts beside a headline that held.
  Whether Live Tuning sits at its PyroWave floor still reads the live rate.

- A bitrate step Doctor verifies leaves its headline judging the step's own readings. Doctor
  verified the step against the newest readings after it while the headline went on judging a window
  that still held the readings that asked for it, so a verified step left "Sustained network
  pressure" and another lower bitrate step on offer for most of 20 seconds, which pressing only
  answered by asking to finish or undo the step already taken. It went the other way too: a
  stepped-down stream that went on losing 4% of its frames verified on two clean reports, beside a
  headline that still called it pressure. Doctor now verifies the step against the window judged
  afresh from the moment the encoder applied it, and once it verifies the headline's judgement
  starts over from that moment too. Neither counts the first report after the step, which covers the
  second before it and still carries the loss the step was taken for, so a step that cures 23% loss
  verifies. A step whose own readings are still pressure rolls back, and its readings stay in the
  window.

- Doctor's control channel finding holds steady as well. It came and went with ENet's newest
  estimate of the control channel's own loss against 2%, which on the Retroid Pocket 6's HEVC run
  read 1.08 and then 2.81 on consecutive polls, so the headline could still go between that finding
  and nothing every second. The estimate is now averaged over the same 20 seconds with the same
  band, noted from 2% and dropped below 1%, and the stream stats carry it in `network_verdict` as
  `control_loss_pct`. It still never counts as network pressure.

- A verdict read between two client reports quotes the figure its band was judged on. The band
  moved only when a report arrived, while the figure was worked out again whenever it was read, so
  once a lossy second left the window between reports, which PyroWave's reports a second or more
  apart leave room for, a pressure row could read 0.70%, below the 1% that clears it. Figures whose
  readings have stopped are no longer served either: once the client's newest media report is more
  than five seconds old, or the host has had no reading for two, the stream stats, the tuning
  block, Doctor's evidence and the session status call that loss or RTT stale, where they went on
  quoting the old figure with "elevated" beside it while Doctor said it was not judging it. A
  session that ends is still graded by the verdict the window last reached. That grading runs after
  a dropped client's readings have stopped, and the freshness check read every abrupt disconnect as
  a clean network.

- Doctor and the session status call the live bitrate controller Live Tuning, as everything else
  does. Doctor's network findings said "Auto Safe already owns the live bitrate correction" and
  offered "Recheck Auto Safe", a name that appeared nowhere else a player could see.

- The console quotes the same loss. The post-session report, the Fix My Stream checklist, the
  session snapshot and the issue draft read the verdict's video frame loss over 20 seconds, with the
  frame counts behind it, instead of the newest one second report, and say which loss it is: frames
  that never arrived whole after FEC, beside the frames the host dropped before sending, which are a
  different count. A PyroWave session whose last second lost 32.7% of its frames, while the host
  dropped 0.96%, was reported as "Network packet loss was 32.7%" and put on the network. The report
  names the network only when the window judged its loss as pressure, and until the host has judged
  any the snapshot says the loss is not judged yet instead of 0%, or, for a Moonlight or Artemis
  client, which sends no media reports, that it does not report it. Doctor's loss row says the same
  of such a client instead of waiting for five reports. A session whose client dropped keeps the
  loss the window last judged in its report, as the host does, though the host's last live payloads
  before the ping timeout call that loss stale, and a stale round trip is not graded. It keeps it
  only while the window still holds the reports it was judged on: a session whose reports stopped
  more than 20 seconds before it ended is graded on no loss, as the host grades it.

- Until its redesign, Live Tuning's loss handling was still 1.4.13's: it heard every control ping as a
  reading with no loss and averaged it with each client media report once a second. Its redesign is
  the "Live Tuning's loss handling is redesigned" entry above. The tuning block now carries Doctor's figure as `network_loss_pct`
  beside `adaptive_packet_loss_ewma`, Live Tuning's own average, and the console's Live Tuning row
  shows Doctor's. The row read the controller's average, already a percentage, as a fraction, so
  0.078% showed as 7.8%.

- Doctor grades the network from that verdict. Its headline, the evidence it cites, the Auto Fix it
  offers and the session status's `network_risk` all read the same 20 second judgement, so one
  second that lost a burst of frames, or one Wi-Fi RTT spike, no longer flips the verdict. On the
  Retroid Pocket 6's recorded HEVC run Doctor changed its headline 12 times in 24 seconds, between
  "Control-channel retries were observed" and "Sustained network pressure". It now names the
  pressure once, seven seconds in, and keeps it. The PyroWave run's RTT spikes turned its bitrate
  advice into a network warning and back six times in 30 seconds, and now leave it alone. The loss
  row reads "Video frame loss" and says how many of how many frames never arrived whole after FEC
  recovery, loss stops counting once the client's media reports are more than five seconds old, and
  the control channel finding no longer tells a player not to lower quality while Live Tuning is
  lowering it. A quality restore Doctor offers on that judgement is verified on it too, at every
  reading while the restore is under way, so light loss like the Retroid Pocket 6's, a 7.4% report
  every few seconds in a window under 2%, no longer rolls back the restore it was offered on.

- The stream stats carry `network_verdict`, video frame loss and round trip time judged over the
  last 20 seconds rather than from the newest report. Its loss is the share of video frames the
  client expected and never received whole, after FEC recovery, with the frame counts behind it, and
  its RTT is the median of the host's readings. Loss becomes pressure at 2% and clears only below
  1%, RTT at 28 ms and below 20, and a window with fewer than five reports has no verdict. A
  stream's own client row now says its loss arrived: it read `packet_loss_available: false` on
  every codec while the top level had the loss, which is how a check of a PyroWave session
  concluded the client's loss never reached the host. The host log also says once a stream when a
  client's media reports start counting, when reports come too far apart to count, and, at most
  every half minute, when one is refused.

- A client can set up to 500 Mbps by hand. The endpoints a paired client sets its own bitrate
  through, its client settings' `target_bitrate_kbps`, a live bitrate change, a resolved launch's
  `bitrateKbps`, the launch profile route and a Space's resolver, stopped at 300000 kbps, below
  PyroWave's own advice for 3840x2160 at 120 fps on a device's own screen. They now take 1000 to
  500000 kbps. A Space still streams at its encoder's 8 Mbps and says so when it normalizes a
  request, and a Doctor trial on a stream above 300 Mbps is no longer refused. Capabilities announce
  the limit as `manual_bitrate_max_kbps`, so a client offers more than 300 Mbps only to a host that
  takes it. The RTSP handshake a Moonlight client uses never had this limit and still has none of
  its own: `max_bitrate` alone bounds it. Doctor's PyroWave raise, and every bitrate the host
  recommends on its own, still stop at 300 Mbps.

- NVENC's VBV buffer no longer overflows at the new bitrates. With `nvenc_vbv_increase` at 258% or
  more, a 500 Mbps stream at 60 fps overflowed the buffer size FFmpeg takes before the increase was
  divided down, and the standalone NVENC encoder wrapped its own at 30 fps. Both now grow the buffer
  in 64 bits and hold it to what the encoder's field takes. The default increase, 0, never hit it.

- PyroWave's advice for a device's own screen is calibrated to a check by eye. On a Retroid Pocket 6,
  200 Mbps was right for Control at 1920x1080, 120 fps and 4:4:4, where the author's 35 dB target
  asked about 400. The own screen figure now aims for 31 dB, which asks about 215 there, and the
  television or monitor figure keeps 35 dB until someone checks it on a big screen. Session status
  and `GET /polaris/v1/pyrowave/advice` carry the new target as `far_target_db` beside `target_db`,
  and Nova's estimator will mirror it; until that change lands, Nova reads both figures at 35 dB.
  The model's figures stay uncapped there, and the console and Doctor say so wherever one passes
  the 300 Mbps Polaris recommends on its own. Doctor quotes one figure, the request a player sets
  with FEC and audio included, and names what held it there when the 300 Mbps cap or `max_bitrate`
  did. While Live Tuning owns the bitrate it says what to set as the live bitrate instead, the same
  goal at the encoder, because a live bitrate applies there. Session status carries the stream's rate as a
  request, `request_kbps`, beside `encoder_kbps`, and the console and Doctor's evidence read it that
  way, so a stream at 200 Mbps no longer shows as an encoder at 179 against advice of 215. It reads
  a stream as starved only when it runs more than a tenth below that figure, so the 200 Mbps judged
  right reads healthy, and the share of frames that fill PyroWave's byte budget no longer makes a
  stream starved. That share decides one thing now. Where the 300 Mbps cap or `max_bitrate` holds the
  figure below the model's, as for 3840x2160 at 120 fps in 4:4:4 on a device's own screen, where the
  model asks about 328, a stream within a tenth of that limit and still below the model's figure,
  with more than 80% of its recent frames filling the budget, gets its own Doctor finding,
  `pyrowave_needs_more_than_allowed`. Doctor names the model's figure and the limit and suggests a
  lower resolution or frame rate, or HEVC. Where only the cap holds the stream, it adds that a player
  can set more by hand, up to 500 Mbps or the host's `max_bitrate` if that is lower. Doctor changes
  no bitrate itself there, and a stream its
  quality restore would bring back to its launch bitrate gets that restore instead
  ([PyroWave reference](pyrowave-reference.md#how-polaris-advises-and-tunes-pyrowave)).

- Session status says what a stream's bitrate request was split into, on every codec. A client
  asks for one bitrate for the video, its FEC, the audio and the packet overhead, and the host
  hands the encoder what is left, but only a PyroWave stream published any of those figures. While
  a stream runs, `GET /polaris/v1/session/status` now carries `bitrate_units`: `requested_kbps`,
  what the client asked for; `warp_factor`, `cap_kbps` and `cap_source`, what the host did to it;
  `split_kbps`, the total it split, which is null for a watcher at its owner's rate or a client
  that sent no bitrate; `encoder_kbps`, where that left the encoder; `live_encoder_kbps`, the rate
  the encoder runs at after a live bitrate or Live Tuning; the `audio_kbps` and `fec_percentage`
  that came off; and `formula`, `stream_bitrate_v1`, which turns `split_kbps` into
  `encoder_kbps`. Capabilities announce it as `bitrate_units_v1`. A client is answered about its
  own stream, or about the first one running when it has none here. A Space's stream carries none
  yet. `pyrowave_bitrate.assumes` and the PyroWave Live Tuning floor now use the FEC share a
  stream started with rather than the host's setting after a reload, and
  `GET /polaris/v1/pyrowave/advice` answers a client that is streaming for its own stream's audio
  and FEC, so advice asked for during a 5.1 stream asks a little more than stereo. Before a launch
  it still assumes stereo.
- Gamescope Stream starts on a stock gamescope again, SteamOS's included. Since 1.4.12 the nested
  session launcher and the idle compositor passed `--pipewire-composite-cursor` to gamescope on
  every launch, and only Polaris's own gamescope build has that option. SteamOS's gamescope
  3.16.23 and Fedora's 3.16.29 exit on it with `unrecognized option '--pipewire-composite-cursor'`,
  the launcher then logged `failed to record an exact nested gamescope generation`, and the client
  got a 503. On SteamOS, where labwc cannot be installed, that was the only private route. Both now
  ask the gamescope they are about to run whether its `--help` lists the option, once per launch,
  pass it only when it does, and log which way it went. On a stock gamescope the stream has no
  pointer drawn in, as before 1.4.12. `POLARIS_GAMESCOPE_COMPOSITE_CURSOR=0` still turns the option
  off, and `POLARIS_GAMESCOPE_COMPOSITE_CURSOR=1` now forces it on, for a patched build whose help
  does not list it. A host wired with `scripts/install` gets the fix once those helpers are
  installed again from this version, since package updates never touch them. On 1.4.12 and 1.4.13,
  add `Environment=POLARIS_GAMESCOPE_COMPOSITE_CURSOR=0` under `[Service]` with
  `systemctl --user edit polaris` and restart the service. A `scripts/install` host runs its idle
  compositor as a unit of its own, so add the same line with
  `systemctl --user edit polaris-gamescope-idle` too, then restart both. (#792)
- On Fedora, removing only `polaris-kms` no longer removes the Spaces security setup from the
  Polaris you keep. The helper package carried the main package's install and removal scripts, so
  `sudo dnf remove polaris-kms` ran `polaris-spaces-setup remove`, and every update printed the
  install message twice. The helper now carries no scripts. On 1.4.13, update first, then remove
  the helper.
- Desktop Takeover no longer hands hyprctl a special workspace name that hyprctl would read as
  request syntax. hyprctl chooses which request to send by looking for text such as `/--batch` or
  `/hyprpaper` anywhere in its arguments, so a special workspace named, say, `special:a/--batch;x`
  could turn the move into a different request. A special workspace whose name holds `/`, `;`,
  `--`, `\`, `[` or `]` now stays where it is, and the host log names it and says why; every other
  workspace moves as before. One opened on the stream's output during the session is left there
  for Hyprland to move when that output closes. Regular workspaces are moved by number, so their
  names were never involved. (#788)
- The Ubuntu package depends on PipeWire's client library, `libpipewire-0.3-0t64`, which Polaris
  links for PipeWire audio and portal capture. The 1.4.13 `.deb` left it out, so on an Ubuntu 24.04
  system without PipeWire, such as the minimal `ubuntu:24.04` image, apt installed Polaris without
  it, and every `polaris` command, `sudo -H polaris --setup-host` first, stopped with
  `libpipewire-0.3.so.0: cannot open shared object file`. apt now installs it with Polaris. On
  1.4.13, `sudo apt install libpipewire-0.3-0t64` fixes it.
- A PyroWave stream the host cannot capture for is refused before it starts, with the reason. On a
  KDE desktop in HDR with capture through kms, KWin scans the desktop out in sixteen bit float,
  which PyroWave cannot read. The host used to find that out at the first frame, after the client
  had negotiated the codec and built a decoder, so the stream connected and carried nothing.
  The host now reads the format of the framebuffer capture would read before the stream, and a
  launch or resume that names PyroWave in the new `videoCodec` launch parameter is refused with
  `pyrowave_capture_unreadable`, whose message says the desktop is in HDR and what to do instead. A
  client that does not name its codec is refused at the RTSP handshake with status 503, before any
  decoder is built. The capabilities reply leaves PyroWave out of `capture.codecs` when no launch
  on the host could stream it, and says why in `capture.pyrowave_unavailable`, with a reason of
  `not_built`, `no_vulkan_device`, `fp16_capture` or `capture_route_unsupported` and a message for
  the player. A host that can run Private Stream keeps offering PyroWave, because Private Stream
  captures its own session rather than the desktop. A capture setting that only NVENC can use,
  `nvfbc`, now refuses PyroWave by name too. The same checks refuse a stream that would share the
  host's one capture with another codec's stream, one PyroWave and the other not, with
  `capture_in_use_by_other_codec`, where the second stream used to get no picture.
- The launch refusal `kms_capture_needs_capability`, `polaris --help` and the troubleshooting
  guide no longer say that every install or update removes the KMS capability. Since 1.4.13 the
  polaris-kms package carries it on a helper that updates keep. Another change in this release
  took that advice out of the startup log but left it in these three places. The refusal now says
  to run `--enable-kms` once and do what it prints, since it may ask for a new login first, and
  that the package keeps the capability across updates.

- `--setup-host --enable-kms` on a host whose service already runs the polaris-kms helper says
  nothing needs reloading or restarting, and leaves the drop-in as it is. It used to write the
  same drop-in again, which alone makes systemd ask for a daemon-reload, and told a working host
  to reload and restart. A service that is pointed at the helper but runs something else still
  gets the reload steps, and so does one that runs an older copy of the helper an update has
  since replaced. Only the service's own processes count, so a Polaris started from the desktop
  is not taken for it. The run also stops saying DRM/KMS capture is on when polaris.conf sets
  capture to something else: for `portal` or `kwin` it says Polaris gives the capability up at
  startup, for Autodetect that KMS is used only where its search reaches it, and for any other
  backend that capture goes through that one, each with the setting that captures through KMS.

- With betas included and nothing newer to offer, the Update Center says what its check found. It
  read "This host is on the latest public release." whether or not a beta had been looked for, so
  the beta channel looked unchecked. It now says no beta newer than the installed version is
  published yet, and names the newest build: the stable release, or the beta this host already
  runs. A development build is named by the release it was built from. On a host with the
  polaris-kms helper, the Package card lists the helper's package and digest beside Polaris, since
  the install command takes both, and says so when a release has no helper package for that host.

- The System page has a Capture row under Host Now that says where DRM/KMS capture stands for the
  capture this host is set to. KMS readiness counts only where capture would use KMS. A host set to
  `capture = portal` or `kwin`, or left on Autodetect in Mirror Desktop or Desktop Takeover or with
  KWin screens, starts Polaris without capabilities on purpose, because the portal and KWin refuse
  a program that holds one. A polaris-kms helper that runs there without CAP_SYS_ADMIN reads as KMS
  not in use, with how to switch to it, and never as a helper without its capability. A stream mode
  that captures its own display another way, such as Private Stream, reads as setting KMS aside,
  and names Mirror Desktop and the Headless Dongle as the modes that capture the real screen
  through KMS. A host set to KMS reads as ready when it holds the capability, and otherwise names
  the one step still missing, with its command and a Copy button: installing polaris-kms,
  `--enable-kms`, the login that brings the polaris-kms group in, and a reboot where lingering
  keeps the service manager, the run that turns on a drop-in host setup parked, starting the
  service rather than a Polaris started from the desktop, or a restart. Reinstalling polaris-kms
  is the advice only when the helper itself carries no capability. Where it says how to switch, it
  also says that choosing a stream mode in Settings sets capture again, Mirror Desktop to the
  portal, so KMS is chosen after the mode. The row also shows the capture
  setting, what the host's stream mode captures through, and what the stream running now, or the
  last one from `last_session`, opened; with more than one client streaming, it says how many. A
  capture setting that found nothing is named as that setting rather than as Autodetect, and a
  helper an update replaced under the running service still counts as the helper.
  `/api/stats/system` reports all of it as `kms_capture`.

- The Doctor no longer reports `kms_capture_needs_capability` on a host that starts without
  capabilities for the portal or KWin. Autodetect in Mirror Desktop or Desktop Takeover, or with
  KWin screens, gives every capability up at startup, so its search meets KMS without one and
  moves on, which is the design. The finding told that host, often one already running the
  polaris-kms helper, to run `--enable-kms`, which changes nothing about its stream.
- A stream that fails to start on the client is named now. A client that negotiates a stream and
  then cannot build its decoder, as an Android TV client whose GPU cannot run PyroWave does,
  connects and leaves within a fraction of a second. The host then waited out its ping timeout and
  logged `Initial Ping Timeout` once for each socket, which reads as a network fault, and a support
  report made afterwards said only that no stream was active and suggested exporting the report it
  was part of. The host now logs the stream every session negotiated as it starts: client, codec,
  bit depth, chroma, resolution and frame rate. A start the client left gets one line instead of the
  two timeouts, naming the codec and how long after connecting the client left, and the last
  session's record keeps that outcome. For fifteen minutes after such a start, while nothing
  streams, Doctor, the Fix My Stream checklist and the support report lead with
  `stream_failed_to_start` and a next step: for PyroWave, choose HEVC or H.264 for that device or
  update the client; for any other codec, the client's own error message names the cause. A client
  that stays connected while its video never arrives, or leaves only after waiting several seconds
  for it, still gets a real `Initial Ping Timeout`, now naming the UDP port and the firewall or path
  problem that usually causes it. The report no longer suggests exporting itself.

- Doctor, the support report and the Update Center no longer call the polaris-kms DRM/KMS helper a
  stale copy. A host whose service runs `/usr/libexec/polaris/polaris-kms`, which the polaris-kms
  package installs and replaces on every update, read as running "a copy outside the package" that
  updates never change. It now reads as the packaged DRM/KMS helper. A binary an update replaced
  while it runs, which the kernel reports with a `(deleted)` suffix, reads as the packaged binary
  it is, so the Update Center gives restart advice rather than copy advice. A real copy, such as the
  old Bazzite guide's `/usr/local/bin/polaris-kms`, keeps its warning.

- The support report's header fills in what the host already knew. The Driver line reads the
  NVIDIA driver version from the kernel module, Session/compositor names the desktop and, for KDE
  Plasma and GNOME, the compositor they always use, and with nothing streaming the Client line
  names the last stream's client and says it was the last stream.
- The private-stream stop route asks the game's owned windows to close, in order, while the stream's
  private display is still up, before stopping that display. This is not a guarantee that every
  launcher can close its game cleanly. It used to stop the display
  with the app still on it, or in the same instant it asked the app to quit. Alan Wake 2, started
  from Heroic's Flatpak, crashed together with Heroic when its stream ended, and Heroic never
  recorded the playtime; Control, quit from Nova, had sixteen processes killed after two seconds of
  SIGTERM. Polaris now sends the game's windows the ICCCM close request, `WM_DELETE_WINDOW`, which
  is what a player's click on the close button sends and what Wine hands a Windows game as the close
  from its title bar. Each window is chosen by the process the X server says made it, through
  X-Resource, so Steam's and a launcher's own windows are never asked and a game in a Flatpak
  sandbox is still found. The game has its app's exit timeout to close, at least 10 seconds, and the
  stop moves on as soon as it has. One that does not close gets SIGTERM with 5 seconds of grace. One
  with no window to ask, such as a native Wayland one, gets 10, or its app's exit timeout when that
  is longer and it is not a Steam game. SIGKILL comes only after that, and it is the only step
  logged as a warning. A Flatpak launcher that started the game, such as Heroic, is quit after the
  game: it gets up to 3 seconds to see the game return and record it, then SIGTERM, and its sandbox
  is ended only as a last resort. Only what the stream started is touched: a Flatpak launcher is
  recognized by Flatpak's own record of each running instance, checked against the kernel, and an
  app that was already open on the desktop, such as a slicer or a browser, is never signalled. The
  app's part of the stop has one 30 second deadline, the most the host already let an app take to
  exit, and the check after the display stops gives anything it still finds two seconds. The host
  log names each step, and the stream readout's `last_session` keeps it as `app_stop`: which step
  ended the game and how long it took, what was stopped, how the launcher quit, the Flatpak
  instances the stream owned and left alone, and whether the check after the display stopped found
  everything. When the host cannot account for a stream's processes, the log now names each one it
  could not, and Flatpak's own sandbox processes no longer keep the host from finishing a stream's
  cleanup. The sixteen "upgraded Steam cleanup command" lines a host with Steam apps logged at every
  start and every stream's end are gone.

- The first Space of a launcher made from the Spaces page can be made on Docker's containerd image
  store, the default on a fresh Docker 29 install (#664). There every such create was refused with
  `spaces_change_not_saved` and nothing was made, so a PC whose Steam Space came from Steam's first
  Space setup could not add a first Heroic or Lutris Space. That store knows a runtime image by the
  manifest digest it was pulled by, and the create named the image by the config digest in the
  runtime catalog, which the store holds nothing under. The create now names the image by the Id
  Docker reports for the verified runtime, as Steam's first Space setup already did, and Polaris
  still makes the Space only after Docker describes exactly that image. Docker's classic image store
  reports the config digest, so nothing changes there.

- Launch refusals that Moonlight shows word for word no longer send a Moonlight player to Nova.
  Moonlight shows a refusal's reason and fix as one line of text, and several named Nova or Nova's
  Play Setup: desktop Steam that did not exit said "Nova did not start a private stream",
  `encoder_probe_failed` against the private compositor said to pick Private Stream (GPU-native) in
  Play Setup, and refused Space launches said to update Nova or to set Play Setup to Auto frame rate
  with HDR off. They now name the setting instead, the launch mode, HDR, the frame rate and a
  Space's bitrate and size limits, or the client app, which is right for Nova and for Moonlight
  alike. The codes are unchanged.

- A Moonlight player can start a Steam game on a Linux host that has Steam open on its desktop. A
  private stream of a Steam app cannot start beside desktop Steam, because the Steam in the private
  session would fight the one on the host's screen, so the launch was refused with
  `desktop_active_private_stream_refused`. Nova for Android asks its player whether to close desktop
  Steam and sends the answer with the launch, but Moonlight cannot ask, so a Moonlight player had to
  quit Steam at the host. Each device now has a **Close Steam on the host to start games** switch
  under **Devices, Edit Access**, off by default for new devices and for devices already paired.
  With it on, a launch from that device quits desktop Steam, waits up to ten seconds for it to exit,
  and starts the stream. If Steam is still running, the launch is refused with
  `desktop_steam_shutdown_failed`, as a Nova launch that asked for the same already was. Anything
  unsaved in that Steam is lost, and since Polaris knows only the apps it started, a game someone is
  playing from that Steam at the host may close with it, so a launch closes Steam only after someone
  has turned the switch on. With the switch off, the device's launches are refused as before, unless
  the app's own **Close desktop Steam for private launches** switch is on. Nova for Android still
  asks its player first, because the launch policy it asks from leaves the switch out, and Nova for
  Linux, which never asked, now gets what Moonlight gets. Under Steam Game Mode, Steam is never
  closed. The refusal now names the switch. The switch is shown only on a Linux host;
  `/api/clients/list` names the host platform on Linux and macOS as it already did on Windows, and
  lists the switch as `close_desktop_steam`, which `/api/clients/update` sets and an update that
  leaves it out keeps.

- Mission Control says which kind of client each live stream belongs to, Nova or Moonlight /
  Artemis, as the Devices page already did, so it is clear at a glance what that stream can use.
  The host sleep setting now says only Nova can put the host to sleep; Moonlight has no sleep
  control.

- Doctor names the kind of client a stream belongs to, and for Moonlight and Artemis, what they
  cannot use. The host reads the kind from the device's pairing record at launch or resume, as the
  Devices page does, and serves it as `client_family`, `nova` or `moonlight`, for the stream and for
  each client. Doctor's `client_family` row says for a Moonlight-protocol client that Polaris gets
  no media loss from it, so Doctor works from round-trip time and host evidence; that PyroWave, Live
  Tuning from the client and choosing the launch mode per launch are Nova only, though Artemis can
  ask for Host Virtual Display; and that Live Tuning on Mission Control still tunes the stream.
  Session Snapshot on Doctor & Support shows a Client type tile with the same note, the support
  report's Client line names the kind before the device, and Mission Control takes the kind from the
  stream itself, so two devices that share a name no longer hide it.
- Doctor's advice for a Private Stream host whose hidden compositor could not hand over DMA-BUF no
  longer says to pick Private Stream (GPU-native) in Play Setup, which Moonlight does not have. Nova
  can choose that mode for one launch, and every client gets it from Where games run. The first-run
  launch mode step says Moonlight and other clients get the mode chosen there, where it said each
  game could pick its own mode in Nova's Play Setup.
- The pairing settings and the Trusted Network card say that Nova pairs without a PIN from a
  trusted subnet and other clients use a PIN. They read as if any device on the subnet did, while
  the host approves without a PIN only a Trusted Pair request, which only Nova sends.

- The compatibility guide has one table of what each client gets: Nova for Android, Nova for
  Linux, Moonlight, Artemis and Browser Stream, row by row from pairing to refusal detail, and what
  the host can set for a Moonlight player instead. It also gains an Intel row, which says plainly
  that no Intel GPU has been through release validation, 4:4:4, Vulkan Video and PyroWave rows,
  what each stream mode needs from the desktop, HDR by stream mode, and the host requirements. The
  Moonlight guide, the FAQ, the device guide and the quick start stop saying that Trusted Pair
  works for Moonlight, that Moonlight can watch another player's stream, that `max_sessions` has
  to be raised for one watcher, and that the Desktop entry streams the private compositor.
- The codec readout under **Settings > Encoder Profiles** has a 4:4:4 row and a PyroWave row, and
  shows on the NVENC and Software tabs as well as VA-API and Vulkan Video. The 4:4:4 row says
  whether the active encoder offers clients 4:4:4, and plainly which encoders in the build can: on
  Linux only the software encoder, for H.264 on the CPU, while NVENC, VA-API and Vulkan Video stream
  4:2:0, and PyroWave where the host can run it. The PyroWave row says whether the host offers
  PyroWave and that it streams only to Nova. When the host does not offer it, the row shows the
  host's own reason and message, the same `capture.pyrowave_unavailable` a client gets, where
  before the console never mentioned the codec. A host that offers PyroWave only to stream modes
  with their own compositor also shows the refusal a launch into its own mode gets. While a
  PyroWave stream runs, the row shows its route and the bitrate advice with its conditions: the own
  screen and television figures, the FEC they include, the model's rule, the encoder rate, the
  share of frames at the byte budget and where Doctor's raise goes. `encoder_codec_support` on
  `GET /api/config` gains `yuv444` and `pyrowave` for this, and session status's `pyrowave_bitrate`
  gains `assumes`, the FEC share and audio cost its figures were grossed up for, as the advice route
  already names them.

- Polaris now knows what bitrate a PyroWave stream needs. It carries the model PyroWave's author
  published and evaluates it at 35 dB, the level the author calls good quality, for a television or
  monitor, and at 31 dB for a device's own screen: for 1920x1080 at 60 fps, about 101 Mbps in 4:2:0
  and 109 Mbps in 4:4:4 on a device's own screen, and about 246 and 298 on a television or monitor,
  as what to set at the default 10% FEC with stereo audio. Nova's estimator ports the same model,
  and a fixture in Polaris's tests pins the host's figures. While a
  PyroWave stream runs, session status carries the advice, the rate the encoder runs at, and the
  share of recent frames that reached PyroWave's byte budget, which the host used to write only to
  its log. `GET /polaris/v1/pyrowave/advice` answers the same figures before a launch, announced as
  `pyrowave_advice_v1`. The model is an objective metric on four game clips, and the own screen
  target one check on one device
  ([PyroWave reference](pyrowave-reference.md#how-polaris-advises-and-tunes-pyrowave)).

- Doctor can raise a PyroWave stream that is short of bits. When the stream runs more than a tenth
  below the advice for a device's own screen, as a request, and the network is clean, Doctor offers
  one tap to raise it to that advice, never above 300 Mbps or `max_bitrate`,
  in the same guarded steps with the same verification and Undo as its other bitrate fixes. The
  raise can go above the bitrate the player asked for. Live Tuning goes above a request only to
  lift one below `adaptive_bitrate_min` to that floor. While Live Tuning is on, Doctor says what to set instead. A stream with no
  saved paired profile can now climb back after a reduction too, to the bitrate it opened at, where
  Doctor used to offer nothing. The bitrate row in Doctor's evidence, which always read pass, now
  reflects network pressure and a stream short of its goal.

- A PyroWave stream is no longer cut to an H.264 sized bitrate behind the player's back. A launch
  decides its bitrate before it knows the codec, so the Stability preset's 15 Mbps cap, a device
  profile's rate and a saved paired profile (Keep in Step) capped a PyroWave request at the
  handshake. A PyroWave stream now keeps its client's own request, and only `max_bitrate` caps it;
  the host log and session status name any cap that applied or was set aside. Live Tuning cuts a
  PyroWave stream no lower than half its advice, never above the request, where it stops and Doctor
  suggests HEVC or a lower mode. The health report's safe bitrate keeps a PyroWave stream's own
  rate instead of suggesting a handheld's 16 Mbps. PyroWave's encode time now counts in
  `encode_time_ms`; it ran outside the timer. Live Tuning does not cut a PyroWave stream for that
  time, since a lower bitrate does not shorten it, and Doctor asks for a smaller picture instead. A
  PyroWave stream cut below a request that already meets its advice climbs back to that request, and
  a saved paired profile no longer caps that climb.

- A live bitrate set by hand turns Live Tuning off for that stream only. It used to save
  `adaptive_bitrate_enabled` as disabled, so every later stream started with Live Tuning off. Live
  Tuning now reads as off until the stream ends, the next stream starts with the saved preference,
  and switching it on during the stream resumes it.

- The adaptive bitrate ceiling no longer cuts the bitrate a client asked for. Live Tuning climbs
  above a client's request only to reach `adaptive_bitrate_min`, so `adaptive_bitrate_max`, 100 Mbps
  unless changed, did one thing: it cut any stream whose encoder rate was above it, whatever the codec.
  FEC and audio come off a request before the encoder sees it, so at the default 10% FEC that is a
  request above about 112 Mbps. With adaptive bitrate on, such a stream dropped to 100 Mbps half a
  second in and never came back, and every PyroWave stream Nova asks to run at 180 Mbps or more is
  one. With it off, a live bitrate change from a paired client, which Nova's Deck HUD sends, was
  clamped to 100 Mbps, and Doctor read the clamped figure as the current bitrate, so its one step
  took a PyroWave stream running at 161 Mbps to 100 and Undo put back 100. Now a stream keeps the
  bitrate it opened at, a live change applies as asked up to the endpoint's 500000 kbps, and Doctor
  steps and undoes from the bitrate the encoder runs at. The host cap stays with `max_bitrate`,
  which now also caps a live change, at the encoder rate its description names. A launch applies it
  to the request before FEC and audio come off, so a launch at the cap encodes a little lower. A
  host that set `max_bitrate` below a live change now gets `max_bitrate`, where the adaptive ceiling
  used to decide. `adaptive_bitrate_max` limits nothing now. Polaris still reads it so existing
  settings files load, and logs a warning when a file sets it, so a host that used it as a cap
  knows to move that cap to `max_bitrate`. The settings page drops its field, and the adaptive range
  there names the client's request as its ceiling. A stream at or below the configured ceiling runs
  as before, and a request below `adaptive_bitrate_min` still starts at that floor.

- A client that reaches the host over WireGuard, Tailscale or another tunnel with no MAC of its own
  now learns the MAC address of the host's network card for Wake-on-LAN. The host used to report
  none for such a tunnel, and a client that had never seen the host on its own network had nothing
  to send a magic packet to. Polaris now reports the MAC of the card that holds the default route
  and has a link when the one the client reached has none. A tunnel that carries Ethernet, such as
  ZeroTier or an OpenVPN tap device, has a MAC of its own, and the host still reports that one. On
  a host with two network cards, a client that checks in over a tunnel now stores the default route
  card's MAC in place of the one it learned on its own network. Whether a magic packet sent from
  outside the host's network reaches a sleeping host still depends on that network.

- The AMD notes in the VA-API encoder settings name the driver they describe. The quality preset
  and strict frame bitrate notes began "On AMD", but Polaris sends the quality presets as bit
  fields, and pairs the single-frame buffer with CBR, only when the VA-API driver is Mesa radeonsi,
  so they now say "On AMD (Mesa radeonsi)". Balanced is described as having no measurable encode
  cost on VCN 4, where it was measured, rather than as costing no extra encode time anywhere, and
  the driver's slower quality presets as too slow for a 4K AV1 stream at 60 fps on VCN 4, rather
  than as unable to keep up with 4K at 60 fps on any card. The Vulkan tuning select no longer puts
  "same as low latency on AMD" in the Ultra-low latency option, which every GPU showed; the
  description under the select says it for AMD instead. The v1.4.13 entries for the two VA-API
  changes name the driver as well.

- On AMD with Mesa radeonsi or RADV, a still screen in H.264 or HEVC no longer streams at the full
  bitrate. In constant bitrate, both drivers pad frames with filler data up to the target, and
  FFmpeg has no option to turn it off, so an idle desktop at 20 Mbps sent 20 Mbps, 99.8% of it
  filler. A decoder discards filler data, so Polaris now removes it from each frame before sending:
  in the [earlier RX 7900 XTX encoder-output tests](https://github.com/papi-ux/polaris/pull/785),
  a synthetic still screen at 1080p60 fell from 20 Mbps to about 0.04 Mbps, with every decoded picture
  identical. That driver-output test did not include a live Moonlight or Nova stream. It covered
  VA-API and Vulkan, whose default rate control is constant bitrate; other AMD generations were
  not tested in that report. AV1 was never padded.

- A Space that could not be created says why in the host log. The client is still answered with
  `spaces_change_not_saved`, which the Spaces page reads, and the log now names the check that
  stopped it: the Docker command that failed and how, a Docker answer without a field Polaris
  checks, a Docker or runc binary Polaris does not trust, rootless Docker, an image labelled for
  another launcher or not labelled at all, a volume or network of the same name left from an earlier
  attempt, a catalog Polaris could not lock, read or write, or one that belongs to another account.
  The first Space of a launcher names the runtime it is waiting for and whether Docker lacks it,
  holds a different image under its name, or did not answer. A Space change that throws logs what
  the exception said, where it used to log only that it failed.

- On AMD, Auto tries Vulkan Video first on Gamescope Stream captured through the portal (#635),
  where it used to try VA-API alone and never probed Vulkan Video at all. The [historical reporter's
  RX 9070 XT readings](https://github.com/papi-ux/polaris/issues/635) at 4K60 were host processing
  latency of 9 ms with Vulkan Video and 16 ms with VA-API, not encoder-only frame timings.
  These are the reporter's earlier measurements, not a new benchmark.
  The portal hands Vulkan Video every frame in system memory, and the encoder probe runs that same
  upload, so a probe that fails falls back to VA-API as before. Vulkan Video offers less on this
  route. AV1 is the trade: it carries none in this build, so a client that preferred AV1 loses it,
  and one that cannot decode HEVC, or any client on a host with `hevc_mode = 1`, is left with H.264.
  A launch that switches to Gamescope Stream for itself from a mode that offered AV1 is worse off:
  its client chose AV1 before the launch, and the host refuses that stream as it starts, with no
  reason the client can show, where it used to stream AV1 on VA-API. An AV1 refusal on any host now
  names, in the host log, the setting or the encoder that took AV1 away. Here it says Auto encodes
  Gamescope Stream with Vulkan Video, which carries no AV1, and that `av1_mode = 2` keeps VA-API and
  AV1 there. HDR goes too on this route, because the upload reads 8-bit frames only and a 10-bit HDR
  frame read that way is garbled, so the host stops offering HEVC Main10 and Nova's library stops
  marking its games HDR. Keeping VA-API does not bring HDR back on its own: on the portal VA-API
  takes frames through the same 8-bit system memory upload unless `POLARIS_PORTAL_DMABUF=1` is set,
  and HDR through that unvalidated route is not proven. `POLARIS_PORTAL_DMABUF=1` applies to
  VA-API only, so a host that set it now streams Vulkan Video over shared memory. AV1 Support set to always
  advertise AV1 (`av1_mode = 2` or `3`), or HEVC Support set to advertise HDR (`hevc_mode = 3`),
  keeps VA-API on this route, as `encoder = vaapi` does, and each of these keeps the DMA-BUF opt-in,
  which applies wherever VA-API encodes on the portal. The encoder selection Nova reads names the
  new policy `amd_gamescope_vulkan_ram`, or `amd_gamescope_vaapi_codec_setting` when a codec setting
  keeps VA-API, each with its own reason. On a card or Mesa without Vulkan Video encode, every
  launch tries it first, falls back to VA-API and reports the fallback; `encoder = vaapi` skips the
  attempt. Every other stream mode, Steam Game Mode's own screen, Gamescope Stream with `capture`
  set to `kms`, `wlr` or `x11`, builds without Vulkan Video, and every NVIDIA and Intel host
  decide as before; on Gamescope Stream with one of those captures the reason says the capture keeps
  VA-API, instead of calling the host outside Gamescope Stream. One risk is known: nothing retires
  Vulkan Video on Gamescope Stream if it passes the probe and then fails on the live stream, which
  only Private Stream can do so far. A host that sees that should set `encoder = vaapi` and say so
  on #635.

- The codecs a host advertises follow its stream mode between launches. When Steam Game Mode takes
  the configured mode or gives it back, a launch that switched stream mode for itself ends, or a
  client saves another host default mode, the first client request afterwards probes the encoder
  again, so serverinfo, the app lists and the resolved launch profile describe the encoder the next
  launch gets. Until the next launch the host used to keep the codecs of the mode it had left. That
  request takes one probe longer to answer. Only the private compositor Private Stream starts can
  probe Private Stream, so on a return to Private Stream that request drops the other mode's encoder
  and advertises what the private compositor's own probe found, running that probe first when the
  host has no record of it. A probe that fails leaves the codecs the host already advertised, and the
  next launch probes again.

- A launch that asks for HDR from an encoder that passed its probe but offers no HDR is refused
  with `encoder_offers_no_hdr`, which names the encoder, instead of `encoder_probe_failed` and "No
  video encoder could start". On AMD Gamescope Stream under Auto that is Vulkan Video, which a
  launch switching to Gamescope Stream for itself can reach after the mode it came from advertised
  VA-API's HDR. The refusal and the Doctor's HDR finding name the settings that keep VA-API there,
  and say that VA-API takes the same 8-bit upload there unless `POLARIS_PORTAL_DMABUF=1` is set, so
  neither promises HDR from it.
  With `ignore_encoder_probe_failure` set, that launch is refused instead of starting a stream that
  never shows a frame.

- Vulkan Video on the portal ends a stream that hands it a 10-bit frame instead of garbling it.
  The system memory upload copied a packed 10-bit HDR frame, which the portal delivers for an HDR
  stream on Gamescope Stream, into an 8-bit BGRA image, so `encoder = vulkan` with HDR there
  streamed garbled frames with nothing in the log. Polaris now logs once that Vulkan Video on the
  portal streams SDR only and ends the stream, telling the client its video could not be encoded,
  as it does for a DMA-BUF frame on that route. `encoder = vulkan` on Gamescope Stream also stops
  offering HDR there, so Nova's library stops marking its games HDR and an HDR launch is refused
  with `encoder_offers_no_hdr`. HEVC Support set to advertise HDR (`hevc_mode = 3`) is kept as
  written: the host offers HDR, and such a stream ends at its first 10-bit frame. The encoder
  selection reason for `encoder = vulkan` says which of the two a host gets, and a host that moves
  into or out of Gamescope Stream probes again, so what it advertises follows the route.

- Every package builds Polaris with link-time optimisation again, as releases before 1.4.13 did.
  In 1.4.13 the Arch and SteamOS packages opted out of it, and the setting that was meant to keep
  it off the vendored PyroWave trees turned it off for the Polaris binary in every package.
  Vulkan Video and PyroWave now use distinct loader symbols and scaler shader types, which fixes
  the conflicts that needed LTO off, so neither the opt-out nor that setting remains.

- `sudo -H polaris --setup-host --enable-kms` no longer stops the Polaris user service from
  starting. It pointed the service at the DRM/KMS capture helper straight away, but only members of
  the `polaris-kms` group may run the helper, and a session picks up a new group only at login, so
  until the next login the service failed with status=203/EXEC. Host setup now reads the groups the
  account's running `systemd --user` holds. Until `polaris-kms` is among them it parks the change in
  `20-polaris-kms.conf.disabled-until-relogin`, which systemd ignores, and says to log out and back
  in, then run the command again. Where lingering keeps that service manager running from boot to
  shutdown, it says to reboot instead: headless boot turns lingering on, other user services can
  too, and so does an `--enable-headless-boot` in the same run. The second run turns it on, and
  running it more than once is safe.

- A host that 1.4.13 left unable to start Polaris, with the service pointed at the DRM/KMS helper
  before its session held the `polaris-kms` group, starts again after `sudo -H polaris --setup-host`
  and the reload and restart it prints. That plain run, which the package notes print, said "nothing
  to do" there. It now parks that drop-in until the login, together with the old Bazzite recipe's
  drop-in when that still names the copy in `/usr/local/bin/polaris-kms` an earlier run deleted,
  which would otherwise take over and fail the same way. On a host still running that copy, the
  plain run keeps the copy and its capability until the helper can take over, where it used to
  delete the copy that was capturing and leave a service that could not start, and the recipe's
  drop-in now goes with the copy. The plain run turns a parked drop-in on after the login, but it
  never adds the account to the group, and when `polaris-kms` is not installed it leaves the drop-in
  parked and says what turns it on or removes it.

- `sudo -H polaris --setup-host --disable-kms` removes a parked drop-in too, and every drop-in beneath
  the one it removes that points at the helper or the copy, so the service then runs the packaged
  binary as the summary says, not a leftover drop-in naming a copy that is gone.

- The package notes no longer say DRM/KMS capture has to be set up again after every update. The
  `polaris-kms` package keeps the capability across updates, so the notes now say to install it and
  run the setup step, and to run it once more after a new login or a reboot if it asks.

- The DRM/KMS capture log line and the Doctor's `kms_capture_needs_capability` and
  `capture_backend_substituted` findings no longer say to run `--enable-kms` again after each install
  or update, or that an update replaces the binary without the capability. The `polaris-kms` package
  keeps the capability on its own helper across updates, and the first run may only park the change
  until a new login, so they now say to run `sudo -H polaris --setup-host --enable-kms` once, do what
  it prints, and then restart Polaris. Troubleshooting sends a host still running the old Bazzite
  copy to `polaris-kms` instead of refreshing the copy after every update.

- A PyroWave stream's encoder selection reason says where its colour is converted. It read "PyroWave
  is encoding with Vulkan after CPU color conversion." for every PyroWave stream, which has been
  wrong since GPU colour conversion became the default. The reason now comes from the stream's own
  encoder and opens with the answer: it imports captured DMA-BUF frames and converts colour on the
  GPU without a CPU upload at the encoder input, it converts on the GPU after copying captured frames
  from host memory, or it converts on the CPU, which `POLARIS_PYROWAVE_GPU_INPUT=off` asks for and a
  host falls back to when the GPU path cannot start. It says how the encoder took the frames, not how
  capture filled them. Before the first captured frame it says that is not known yet, and again
  after capture opens the display again, until the new display's first frame. Nova receives this
  reason in the session status, about its own stream even while Watch Stream or a Browser Stream
  runs beside it or its reconnect overlaps the stream it replaced, and the live stream stats carry
  the same answer as `pyrowave_route` on the stream's client and in `last_session`.

- The web console shows the encoder selection. Troubleshooting's advanced diagnostics read the
  Detected GPU driver, Encoder policy, Preferred and Fallback encoder, Fallback used and Selection
  reason from the Doctor in the live stream stats, which was built without the selection, so they
  read unknown, and the Fallback encoder none, on every host. They now show the selection of the
  stream that is running, the one every running stream shares, or the host's own when nothing
  streams, and nothing when two streams were selected differently.

- The session status answers each client about its own stream's codec and encoder. With Watch
  Stream running beside a stream, a reconnect overlapping the stream it replaced, or a Browser
  Stream running beside even a single stream, the encoder block's `codec`, `active_backend`,
  `effective_backend`, `fallback_allowed` and `selection` came from whichever encoder had sampled
  last, so a PyroWave stream beside an HEVC watcher could be told it ran HEVC with the Auto reason,
  the watcher that PyroWave had not encoded a frame yet, and a stream beside a Browser Stream that
  it ran Browser Stream's H.264. They now come from the stream the response names as
  `session_generation`, in either startup order and before a reconnect's first frame. The session
  health beside them, and in the other paired endpoints, takes that stream's codec and encoder for
  `active_encoder`, `encoder_selection`, the AV1 part of `decoder_risk`, `safe_codec` and the
  CUDA-disabled NVENC finding, so the `issues`, `primary_issue`, `limiting_factor`, `auto_action`,
  `grade`, `summary`, `recovery_policy` and Doctor that follow from them can change as well, and so
  can the session status `auto_quality` and `profile_state` built from that health, whose
  `current_profile.preferred_codec` is the encoder block's `codec`. The encoder's target device,
  residency and format, which decide Nova's 10b, GPU and CPU labels and the 10-bit part of
  `decoder_risk`, and the frame rate, bitrate, encode time and pacing are still the host's,
  whichever encoder wrote them last. A request that names no stream of its own reads everything as
  before.

- Vulkan Video on the portal no longer streams a black picture when capture hands it a DMA-BUF frame
  (#635). The portal gives Vulkan Video its frames in shared memory by policy, and the upload that
  takes them read a DMA-BUF frame, which has no pixels in host memory, as black: a build with the
  portal's DMA-BUF offer to Vulkan Video opened streamed black at full frame rate with nothing in the
  log. Polaris now logs once for the stream that this route takes shared memory only and ends the
  stream, telling the client its video could not be encoded, instead of building the session again
  for every frame. The frame an encoder starts on, before capture delivers one, is still black.

- A stream that Polaris ends because its encoder can never produce a picture for it now tells the
  client why. That is the Vulkan Video case above, and PyroWave refusing a DMA-BUF format it cannot
  read, a frame format its session was not built for, or an HDR stream from a display that is not in
  HDR. Polaris used to drop the connection with no reason, which Nova read as a network drop: on
  Android it reconnected up to four times, each new stream met the same refusal and logged it again,
  and then it showed a generic connection error. The stream now ends with the code Moonlight clients
  know as a video encoding failure, so Nova on Android shows its fatal video encoding error and does
  not reconnect, and Nova on the Steam Deck stops without retrying on its own.

- When a stream ends, the live stream stats keep what it captured as `last_session`: its
  `stream_instance_id`, client name, start and end times in UTC, its `capture` block as it stood
  when the stream ended, and the codec and encoder that stream reported. It is the most recently
  ended session on this host, including a viewer that ends while another client keeps streaming, and
  it stays after the last stream ends until another one does or Polaris restarts. Packet loss and
  latency are not kept. With two clients streaming at once, or a Browser Stream running beside one,
  each client's fps, bitrate, encode time, codec and size under `clients[]` are now that client's
  own; the first client used to take every stream's values. Each client also carries the
  `encoder_backend` its own stream sampled, the one `last_session` keeps, and with one client
  streaming it repeats at the top level. `/polaris/v1/session/status` is unchanged.

- The live stream stats say, for each client under `clients[].capture`, which capture backend
  polaris.conf names, which one the stream asked for, which one opened and the route inside it.
  When one of the host's rules set polaris.conf's choice aside, such as a stream mode, a launch into
  another mode, a substitution or a Host Virtual Display, `mode_override_reason` names the rule.
  When the portal could not take the gamescope node or the KWin output it asked for and took a
  ScreenCast instead, `route_fallback_reason` says which; a host whose compositor is not KWin has
  no KWin output to fall back from and reports none. docs/doctor.md lists every value. Transport,
  residency and format come from the frames that client's encoder accepted from the display that
  opened, and read `unknown` until that display delivers one, including after a display is opened
  again, so an opened backend is never taken as evidence that frames stayed on the GPU. With one
  client streaming, the same answers appear at the top level as `capture_backend_preference`,
  `capture_backend_requested`, `capture_backend_opened`, `capture_backend_route`,
  `capture_mode_override_reason` and `capture_route_fallback_reason`. Each client also carries a
  `stream_instance_id`, which the support export keeps readable. `/polaris/v1/session/status` is
  unchanged.

- A beta or release candidate now sorts below the release it precedes in every package format, so
  that release replaces it through an ordinary upgrade. The 1.4.13 betas carried `1.4.13` itself,
  and dnf answered the 1.4.13 release with "Nothing to do", which left beta testers on the beta. A
  tag like `v1.4.14-beta.1` now builds `1.4.14~beta.1` for RPM and DEB and `1.4.14beta.1` for
  pacman, with `polaris-kms` pinned to that same version, and the host reports `1.4.14-beta.1`, so
  the Update Center can tell a beta from its release. Stable packages keep exactly the versions they
  had. A host still on a 1.4.13 beta needs one reinstall by hand, which
  [Leave a 1.4.13 beta](updates.md#leave-a-1413-beta) gives for each distribution.

- The 1.4.13 release notes say what shipped. They called Polaris 1.4.13 matched with Nova 1.4.13
  while Nova 1.4.13 was still in beta; they quoted a 0.49 ms PyroWave frame from a path that Private
  Stream, wlroots and X11 capture never take; and they still sent readers to the packages of a
  prerelease. They now tell a host that ran 1.4.13-beta.2 or beta.3 to reinstall the release over
  it, because the two share the version 1.4.13 and a package manager can treat the release as
  installed. A release page is published from the notes its tag carries, so a stable tag is now
  refused while its notes still hold the line the release notes template gives beta testers, or a
  rewording of it the check knows, or call the release matched with a Nova version.

- A KDE host with `capture = kms` and an HDR display now says why PyroWave cannot stream from it.
  KWin scans out sixteen bit float there, which the codec cannot read, and capture reported that
  scanout as eight bit BGRA, so diagnostics named the wrong format while the stream carried no
  video.
  Capture now reports the format as sixteen bit float, Doctor raises
  `capture_format_unreadable_by_pyrowave` with the fix, and the log names the format (`AB4H`) and
  says to turn HDR off on the host display or capture by another route.

- A settings file Polaris refuses to read now says why, on the read side as well as the save side
  (#782). Settings used to sit on its loading placeholder and the log said nothing, because the
  console got a bare 503. Now the log names the file, the reason and the fix once, when the reason
  changes, where a folder Polaris refused used to log an error on every request. Settings shows the
  same three in place of the placeholder: a file others can write, a symbolic link, a second hard
  link, a file owned by another user, one too large, a missing file, a lock file in the way, or a
  folder on the way to it that Polaris will not trust, a linked folder included. A restart that comes
  back to an unreadable file counts as a host that is up, and the sign-in check no longer sends
  the console to Reconnecting over it. A save on such a file answered "Settings changed. Refresh
  before saving." when it carried a revision and "Failed to write config file" when it did not,
  and Live Tuning answered 500 `save_failed`. `POST` and `PATCH /api/config` now answer with the
  503 and the file, reason and fix the read gives, Live Tuning answers 503 `config_unreadable`
  with the same three, and Settings, Quick Controls, the Live Tuning switch, the first-time setup
  steps and the update preference show them in place of their generic failure, where a setup step
  showed the bare code `config_unreadable`. Every other page of the console shows one banner with
  the file, the reason and the fix, first-time setup included, where Dashboard, System and Apps
  took the refusal for missing settings and said nothing, and the Doctor reports it as `settings_file_unreadable`. Both say that only
  settings are held up: apps, pairing and the console password are kept in other files and still
  save.

- On AMD, Auto says why it never tries Vulkan Video outside Private Stream (#635). It called every
  route but the labwc private compositor a desktop capture route, Gamescope Stream included, and
  never said Vulkan Video was not a candidate there, so a Gamescope Stream host read it as a Vulkan
  probe that had failed. The reason now opens with the answer, that Auto prefers VA-API on those
  routes and does not try Vulkan Video. It then names `encoder = vulkan` as the way to choose it and
  says what that costs there: no AV1, and on portal capture, frames through system memory. A host
  set to `encoder = vulkan` now reads a reason that opens with Vulkan Video and the same two costs,
  where it used to say only that the encoder passed validation. Before the first stream, the Doctor
  also says that Vulkan Video on the portal keeps frames in system memory by policy, with the cause
  `vulkan_portal_system_memory_by_design`. The portal log calls it policy where it used to blame the
  build, and says `POLARIS_PORTAL_DMABUF=1` applies to VA-API only when that is set. The
  `encoder_auto` log line says `exact_live_probe_required` is an Auto policy flag and not a probe
  result, and adds `next_probe_reuse`, the reuse gate's own answer for the next probe. It reads
  `if_unchanged` only where the gate would reuse this probe, which is NVENC on the labwc private
  compositor, and `off` everywhere else with the reason a fresh probe runs, Vulkan Video and every
  Gamescope Stream route included.

- When Auto falls back from the encoder it prefers, the encoder selection reason now opens with the
  fallback, for example "Preferred encoder [vaapi] did not satisfy this runtime; selected
  [software] instead.", and the sentence saying what Auto prefers follows it. The fallback used to
  close the reason, after the whole policy sentence, which on AMD outside Private Stream runs to
  several lines. A fallback is the one case the Doctor grades encoder selection as watch, and so the
  one case Nova's Doctor card can show this reason, in a caption two lines long.

- `capture = kwin` and `capture = drm` open what they name. Capture has always opened the portal
  for kwin and KMS for drm, but the check Polaris runs to find a working backend did not know
  either name, found nothing for it, and swapped in a backend of its own: a kwin host streamed
  through KMS when the binary held the capability, and a drm host through whatever the automatic
  choice found. A kwin host now captures through the portal, and Polaris drops its capabilities
  at startup for it as it does for `capture = portal`, because the portal and KWin refuse a
  caller that holds them. A drm host captures through KMS, and the startup log and the Doctor
  treat it as the KMS host it is. The places that still compared the setting word for word read
  the two names the same way now. On a dongle, a kwin host keeps the streaming output in SDR, as
  portal capture needs, and keeps the desk visible until the screen sharing prompt is approved,
  where it used to blank it and get no video. On Gamescope Stream, a kwin host keeps Main10 and
  10-bit AV1 when the portal's stand in probe fails them, as a portal host does. And
  `runtime_backend`, which session status also reports as `capture.backend`, says `portal` where
  it said `kwin`.

- `capture = auto` written in polaris.conf now counts as capture left unset. On Gamescope Stream
  it gets the portal an unset capture gets. On a Mirror Desktop host `runtime_backend` and the
  session status `capture.backend` say `host` where they said `auto`, and in Private Stream the
  Doctor's HDR finding names the wlroots path, as it does for an unset capture.

- The host says when a stream mode sets aside a capture backend you chose. Private Stream
  captures through wlroots whatever `capture` says, Host Virtual Display and Desktop Takeover
  capture their display through the portal or wlroots, and a launch that enters Gamescope Stream
  or the dongle from another mode captures through the portal. Each of these used to be an info line at most, and is now a
  warning that names the mode, the backend polaris.conf names, the one used instead, and how long
  that lasts. A mode loaded from polaris.conf is said once logging starts, so it reaches
  polaris.log, where it used to reach only standard output. The warnings name the backend
  polaris.conf holds, so a host set to kms under Host Virtual Display is no longer told it chose
  the portal the mode put in its place, and a host with capture unset is not warned at all. When
  a Gamescope Stream or dongle launch fills an unset capture with the portal, it says so at info,
  as the dongle already did at load.

- The Doctor's HDR finding names Mirror Desktop, as the host's stream mode, for `capture = kms`.
  It also listed Host Virtual Display, Desktop Takeover and Gamescope. It now says which modes set
  kms aside and for how long: Host Virtual Display and Desktop Takeover capture through the portal
  or wlroots, and loading either one replaces kms for a Mirror Desktop launch as well until Polaris
  restarts, while Gamescope Stream and the dongle keep kms only as the host's own mode and capture
  through the portal when a launch enters them from another mode. `kms_capture_needs_capability` now appears only where KMS
  is what a launch into the host's mode asks for: `capture = kms` or `drm`, capture unset outside
  Private Stream, Gamescope Stream and the dongle, or a configured backend that captured nothing,
  whose automatic stand in searches KMS first. It no longer tells a Private Stream host, which
  captures through wlroots, or a Gamescope Stream host with capture unset, which a launch fills
  with the portal, to grant a capability that would change nothing about its stream. The HDR
  recipe in the runtime, troubleshooting and configuration docs says the same.
- `GET /polaris/v1/session/status` carries the asking client's own stream's VRR record as optional
  `vrr`: the requester-scoped record Doctor v2 is already handed, with `schema`, `requested`,
  `requested_from`, `host_permission`, `effective`, `pacing_mode`, `fallback_reason`,
  `capture_pacing`, `session_generation`, `host_adaptive_sync` and, once the host has recorded a
  pacing receipt for the stream, `host_pacing`. It is served whether Doctor is enabled, collecting
  or off, and is absent when that stream has no record: another client's, a Watch row's or an
  ended session's record never stands in. `docs/nova-contract.json` declares it as `session_vrr`
  and `session_vrr_host_pacing` for Nova's adaptive presentation readers. Pacing, policy and
  Doctor grading are unchanged. See `docs/vrr-capture-timing-evidence.md`.

## v1.4.13 - 2026-09-26

- PyroWave, an experimental intra only Vulkan compute codec, is built into every Linux package:
  Fedora 44, Arch, Ubuntu 24.04 and SteamOS 3.8, and each `polaris-kms` package. Only a Nova client
  that selects it by name gets it, and there is no host setting. Every frame is a key frame, so it
  decodes much faster than H.264, HEVC or AV1 and needs far more bandwidth: it is for a wired link.
  Nova for Android selects it in its 1.4.13 beta; Moonlight never asks for it, and Auto never picks
  it. HDR on it has not been shown end to end. See [PyroWave](pyrowave.md).

- Turning DRM/KMS capture back off is one command. `sudo -H polaris --setup-host --disable-kms`
  removes the capability from the binary, the copy of the binary the Bazzite recipe may have left in
  `/usr/local/bin/polaris-kms`, and the service drop-in that pointed at that copy, in the order that
  never leaves the service pointing at a binary that is gone. It reports what it removed, and says
  so plainly when there was nothing to remove.

- On AMD with Mesa radeonsi, the VA-API encoding quality presets are sent as the bit fields the
  driver reads, not as a point on the range it reports. Read as a scale, Balanced landed on the
  speed preset with VBAQ. Polaris now sends the speed preset for Prefer speed, the balanced preset
  with VBAQ for Balanced, and the balanced preset with pre-encoding and VBAQ for Prefer quality,
  which is what the driver already ran for it. The driver's quality and high-quality presets stay
  unused: on an RX 7900 XTX they took AV1 at 4K from 4.6 ms to 17 and 32 ms a frame, too slow for
  60 fps. The startup log says `quality_mapping=radeonsi`. Other drivers keep the range mapping.

- On AMD with Mesa radeonsi, automatic VA-API rate control uses CBR wherever it applies the
  single-frame buffer: for AV1, and for H.264 and HEVC with the strict frame bitrate limit on. The
  driver keeps to that buffer only in CBR. On an RX 7900 XTX the largest frame after a scene change
  was two to three times the average frame in CBR and twelve to fifteen times it in VBR, where
  Polaris used to put it, for 0.05 dB of PSNR or less. Intel keeps VBR, and an explicit
  `vaapi_rc = vbr` is still honoured.

- The Vulkan encode quality select offers every level H.264 and HEVC support. The highest level
  was taken across AV1 as well, which the Vulkan encoder never uses, so a driver reporting fewer
  AV1 levels would have hidden levels the other codecs have.

- The encoder tabs say what a quality choice costs in latency. VA-API presets and Vulkan quality
  levels note which choices spend more encode time on every frame. The Vulkan tuning select
  no longer calls the driver default "let ffmpeg decide (default)": on AMD it turns the encoder's
  low-latency mode off, and ultra-low latency behaves exactly like low latency there.

- A Vulkan session and the settings page no longer race on the per-codec quality level counts.
  They were plain integers written when a session opened its device, under a lock that other
  readers also held shared, and are now atomic.

- Settings save on a host whose umask is 002, which is the default for a user account on Ubuntu
  (#769). Polaris created `polaris.conf` through the umask, so it came out writable by the group,
  and the settings store refuses a file anyone else can write: every save failed, from the
  console's first setup on. Polaris now takes the group and other write bits off at startup, which
  also repairs a host that was set up this way, and a save refused for this reason says so in the
  log with the command that fixes it.

- The Vulkan encoder no longer crashes Polaris the moment it starts, which on an AMD GPU is the
  encoder Auto tries first for Private Stream. The PyroWave codec links volk, whose global
  variables share the names of the Vulkan functions Polaris calls, and those calls bound to the
  variables at link time. Polaris now builds with `VK_NO_PROTOTYPES` and resolves every Vulkan
  function it calls from the loader by name, which also covers the CUDA DMA-BUF import path.

The encoder settings pages say what this GPU will actually encode. The VA-API and Vulkan tabs gain a read-only **Hardware codec support** panel that reports the result of Polaris's live probe: the active encoder plus H.264, HEVC and AV1 rows with HDR markers where the probe accepted a Main10/P010 configuration. Polaris advertises AV1 to clients whenever this hardware passes AV1 validation and falls back to HEVC when it does not, so `av1_mode` stays on its default and the panel shows what that resolves to; when a codec is off, the panel says why — you switched it off in Settings, or the encoder cannot do it. The panel refreshes after a restart from the console or tray, since changing the encoder changes what Polaris advertises.

The Vulkan tab gains an encode quality select (`vk_quality`). Level 0 is the driver default and always works; higher levels trade encode speed for quality where the driver exposes them, with valid values running 0 through one less than the driver's reported maximum — four on AMD GPUs with VCN 4 or newer (so 0–3), three on older ones such as the Steam Deck (0–2). Polaris reads each codec's count from the probed device during encoder probing and serves it in `encoder_codec_support` as `vk_quality_max`, so the select only offers levels the driver actually exposes, level 0 until a live probe reports them. A saved value above that maximum is clamped to it when the session starts, with a warning logged; FFmpeg's own guard has an off-by-one that lets a value of exactly N through, and an explicit Vulkan selection stays strict rather than falling back to another encoder.

The Vulkan rate control Auto option now means what it says. Polaris passed a raw zero to FFmpeg, which selected the driver's default rate control instead of letting FFmpeg resolve one; config value 0 now maps to FFmpeg's Vulkan auto sentinel, and because Polaris always sets a stream bitrate, auto resolves to variable bitrate when the driver advertises VBR and to constant bitrate otherwise. Explicit modes are still passed to the driver as-is and fail validation if unsupported.

The VA-API tab's selects use the same styling as every other settings control; they referenced classes that do not exist in the console, so they rendered unstyled.

Docs: the configuration reference gains a [VA-API Encoder](configuration.md#va-api-encoder) section and documents the Vulkan options (`vk_tune`, `vk_rc_mode`, `vk_quality`), including what auto rate control resolves to on this host and which quality levels the probed driver offers.

Developers: the three Vulkan codec tables share one option set, and the rc-mode-to-FFmpeg mapping is a free function covered by unit tests; the codec support panel reads a response-only `encoder_codec_support` key on `GET /api/config`.

## v1.4.12 - 2026-09-22

- A host in Steam Game Mode streams the Game Mode screen. A Steam Deck, or any host running a gamescope Steam session, has one screen and one Steam while Game Mode is up, and both belong to the session, so until now a client could only reach such a host from Desktop Mode. Every stream from a host in Game Mode now shows that screen, whatever stream mode is configured: the configured mode is held while the session lasts and comes back in Desktop Mode. Video comes from the PipeWire node gamescope exports, attached directly with the gamescope ScreenCast portal as the fallback, keyboard and mouse go in through the session's libei socket, and a controller arrives as a virtual pad that Game Mode's Steam picks up like one that was plugged in. Proven on a Steam Deck OLED on SteamOS 3.8.16. See [Handhelds and Game Mode](handhelds.md#streaming-from-game-mode).
- A Steam title launched from a client on a Game Mode host opens in Game Mode. The launch is handed to the Steam that is running the session. A host configured for Private Stream no longer tells the client that desktop Steam is active, which made the client offer to close it first, and nothing closes that Steam: not the shutdown a Private Stream asks for, not the `steam -shutdown` cleanup every Steam title carries when its stream ends, and not a shutdown kept over from Desktop Mode. Ending the session on purpose (End Session on the client, Close App or Disconnect in the console) asks only the title the stream opened to close. A title that was already open on the device is joined without a second launch, which Steam would answer with "Game already running" drawn over the game, and it is left open when the session ends. A client that drops, a paused session that times out, or a Polaris that restarts closes nothing. A Steam title set to launch through Big Picture is launched once, directly, since Game Mode is Big Picture already.
- A stream that starts on a Game Mode screen that is standing still gets its first frame. gamescope sends a frame only when the window in front draws, and it remembers the last one it sent across viewers, so the client showed black until someone pressed a key. Polaris now asks that window to draw once.
- A launch that fails after it was admitted in Game Mode closes the title it opened. When capture or the handoff to the client failed, the rollback stopped the session without calling that an end, and ending on purpose is the one thing that closes a title in Game Mode, so the title stayed open with no stream attached.
- A stream that paused before the host went into Game Mode says why it cannot resume. In Game Mode every launch streams the Game Mode screen, so a paused Private Stream no longer matched and the resume got a bare 409. It is refused with `game_mode_started_since_pause` and the fix: end the session and start the game again, which streams the Game Mode screen.
- Touch lands where it is aimed in Game Mode on a Steam Deck. gamescope gives a touchscreen it cannot tie to a screen, which is every virtual one, the orientation of the screen it is showing, and a Deck's panel is mounted right side up, so each tap from a client was turned 270 degrees and landed somewhere else on the screen. Polaris now works the turn out the way gamescope does, from whether the screen is external, `--force-orientation`, the panel's orientation and its shape, and turns each touch back before sending it. Touch is also placed against the Game Mode screen when gamescope fits that screen into a larger frame with a bar down each side.
- The Desktop tile opens on a Game Mode host right after Polaris restarts. A client's first look at a host after a restart can be its settings and its game list, and both still named the configured Private Stream, which a Game Mode host cannot run, so Nova planned another mode and refused the Game Mode mirror the host answered with. Those answers name the mirror now, as the profile a launch asks for already did.
- Nova's Desktop tile opens Desktop. The library left out the entry named Desktop and showed the Low Res Desktop sample in its place, whose prep command sets an X11 output named HDMI-1 with xrandr and fails on nearly every host, so every desktop stream started with a failed command. The library now lists Desktop, leaves out the sample while it is unchanged and a Desktop entry exists, global prep commands or not, and new installs no longer get it. An apps.json already on a host is not changed, and a Low Res Desktop someone edited stays in the library.
- The SteamOS install starts Polaris at boot. It runs `sudo -H polaris --setup-host --enable-headless-boot`, where it used to leave boot start as a second step, so a Steam Deck keeps Polaris running between Desktop Mode and Game Mode from the first install. The Update Center's SteamOS command keeps boot start as the host has it, so an update never turns it back on after `--disable-headless-boot`.
- A host that may not announce itself on the network says so. SteamOS ships avahi with publishing turned off, and Polaris logged `avahi::entry_group_new() failed: Not permitted` at every start; it now says clients will not find the host on their own and names the addresses to add it by. The SteamOS guide says how.
- Conditions a host is in on purpose are no longer logged as errors: a Polaris binary set up without KMS capture, a host with no desktop Wayland session, as in Steam Game Mode or at boot, and a GPU without an AV1 encoder, whose refusals FFmpeg reports as errors during the encoder check. A host set to KMS capture whose binary lost the permission to an update still gets the error and the command that fixes it, and a host that never asked for KMS no longer gets a "Silent failure" for it.
- A VA-API host's H.264 encoder is read right. The encoder check decomposed every unit of its test frame, and a VA-API encoder at constant bitrate pads frames with filler data FFmpeg cannot decompose, so one unreadable unit failed the whole frame: the SPS went unread, the check reported that the encoder writes no VUI, and each H.264 stream then tried to rewrite an SPS it could not read. Polaris now decomposes only the parameter sets and slice headers it needs, for H.264 and HEVC alike, and a frame with no active SPS returns nothing instead of crashing the reader.
- `sudo -H polaris --setup-host` refreshes the Bazzite KMS runtime copy when it has fallen behind the package. The Bazzite guide made `/usr/local/bin/polaris-kms` during every install until 1.4.5, and no package update touches a file under `/usr/local`, so those hosts kept running the build they first installed: `rpm -q polaris` reported the new version while the console reported the old one, and a copy older than 1.4.8 could not say why. Setup now compares the copy with the packaged binary, replaces it and restores its DRM/KMS capability when they differ, and says to restart the service. Only that one path is ever replaced, and only by the packaged binary.
- The Update Center says when the host process is older than the console it serves. Every build serves the web files the package installed, so after an update the console is new even when the process behind it is not. A host older than 1.4.3 reports no installed package version and one older than 1.4.8 no running binary, so until now such a host only ever read "Update available" for a package that was already installed. It now reads "Console is newer than the host", with the restart and the `--setup-host` refresh to try, and it needs no release check to say so.
- The gaming runtime for NVIDIA graphics borrows this PC's own driver files instead of carrying a copy of one driver version. A driver update no longer strands a Space, and no longer needs a new runtime image, a new Polaris release and a move of every Space. Polaris checks each file first: owned by root, where the driver package puts it, and built for the architecture it claims, then passes it to the Space read only and never changes it. A Space made on an older runtime keeps working and can move to the borrowing one from its card.
- Host Setup gains an NVIDIA driver files check while an NVIDIA driver is loaded. It names this distribution's own 32 bit driver package when that half is missing, which is the case that otherwise shows up as a 32 bit game rendering nothing under Proton.
- A Space can run Heroic Games Launcher or Lutris, beside Steam. Heroic reads the games installed through its Epic, GOG and Amazon backends, Lutris reads its own database, and both show in the client's library with the launcher's own tile first, so a title starts from Nova like a Steam one and runs on Proton or Wine inside the Space. A controller reaches those titles. Heroic's own menus do not see a controller yet in a Space; use touch or the mouse there.
- A Space is made by naming its launcher. The Spaces page lists every launcher this PC can make a Space for, says before creating the first Space of a launcher that its runtime will be downloaded, a few gigabytes, and follows the job as it runs. A Space copies the runtime of a live Space of its launcher, so only the first one downloads anything. The page no longer promises a Steam sign-in: a Heroic or Lutris Space keeps a sign-in of its own.
- Typed text reaches a Space. A Moonlight client sends a key with a high byte set, and the Space input read all sixteen bits and dropped every key it did not know, so only a few bare keys such as Escape ever arrived.
- A title started from a launcher in a Space shows on the stream. The launcher's environment named gamescope's own Wayland socket, a title that finds one takes it, and with no Steam to say which window is the game gamescope ranked it below the launcher, so a Heroic title ran at full speed behind Heroic's library.
- A launcher window fills the stream in a Space. Lutris opened at 800x600 in the middle of the stream with black bars at both sides, although the Space starts gamescope with `--force-windows-fullscreen`: the pinned gamescope sizes a window that names its own size to that size in both places the flag should reach. The runtime carries the upstream fix for both.
- A Space is offered the newer build of its runtime. A move was offered only when a Space's image was built for another NVIDIA driver or a runtime that borrows this PC's driver became available, so a fixed runtime could never reach a Space that already borrowed the driver. `/api/multiseat/profiles` gains the reason `runtime_updated`, on any graphics.
- A Space on an older build of a runtime that borrows this PC's NVIDIA driver starts. Whether a Space borrows the driver was asked of the catalog alone, so once the catalog named a newer build, a Space still on the older one got no driver files, its worker stopped with `libcuda.so.1 did not arrive`, and the client heard only that the Space's runtime did not start.
- A Space stream no longer sends a keyframe every half second. The Space encoder ran a fixed 60 frame keyframe interval, which at 120 fps is a bitrate spike and a quality pulse twice a second on an 8 Mbps stream. It now sends a keyframe when the client asks for one, as the host encoder does.
- When the Spaces controller stops admitting launches for a pass, the log says why: the reconcile line carries `backend_observation_error` with the inventory's own reason, such as a timed out listing. A worker rejected because its container does not match its launch now names the part that differs.
- A Heroic Space starts with Heroic's update check off, so the image's pinned Heroic no longer opens a dialog over the whole stream telling the player to update through a package manager a Space does not have, and the Heroic and Lutris runtimes carry `xz`, without which no Windows game could be set up. A GTK launcher draws its icons inside a Space: Lutris aborted before its first window because GTK's image loader asks for a sandbox a Space refuses.
- A Space library names a cover only where one can exist, the launcher's own poster and a title the artwork providers can look up, so a client stops asking for artwork that was never there, and the launcher tile keeps its poster while the library itself cannot be read.
- Mouse and keyboard reach a game under `gamescope_stream`. That mode had gamepads only: the one compositor-local input route is for labwc, so mouse and keyboard fell through to host uinput, which a headless Gamescope has no seat to read. Polaris now speaks to Gamescope's own emulated-input server over libei, the road XWayland's XTEST support already takes, and Unicode text goes the same way. The route is built when `libei-1.0` is present, every official package now carries it, and when the socket cannot be reached input falls back to host uinput exactly as before.
- Under Gamescope, touch and pen from the client are no longer forwarded to the host desktop.
- The pointer is visible in a `gamescope_stream` stream. Gamescope keeps its cursor out of the PipeWire capture unless asked, on the grounds that a consumer would draw its own, and Moonlight and Nova draw none. `POLARIS_GAMESCOPE_COMPOSITE_CURSOR=0` turns it off again for a client that does.
- Polaris on a `gamescope_stream` host no longer exits when it restarts its own gamescope (#744). Such a host runs Polaris with `DISPLAY` pointing at the Xwayland of the idle gamescope, which Polaris stops and starts again for an HDR session, for a nested session and to recover the idle compositor. The system tray held an X connection to that server, and when the server went away Xlib ended the process from inside the tray's event loop, with no log line and no cleanup, which looked from a client like the session dying during launch. The tray now stays off a display Polaris restarts and the log says why; a desktop's own display keeps its tray.
- A packaged gamescope session wrapper runs (#745). Polaris ran the `polaris-gamescope-session` inside its own package before any on PATH, so a packager's wrapper, the one that exports which gamescope the session should use, never ran: on NixOS the nested session took the distro's gamescope, without the HDR capture patches, or failed to start at all under the security wrapper PATH offered. `POLARIS_GAMESCOPE_SESSION` now names the launcher to run and wins when it is an absolute path to an executable file, the Nix module sets it to its own wrapper, and a stale copy on PATH is still named as before. Reported with a full diagnosis by kubicgruenfeld.
- A host that streams through Gamescope's portal capture can offer HDR. The encoder check at startup runs against a placeholder image that can only be 8 bit on that path, so its 10 bit attempt failed before the encoder was asked, Polaris advertised SDR only, and clients refused to start an HDR stream. That verdict is now treated as unknown there, only where the 8 bit check passed, and the live stream still fails loudly if the capture cannot carry 10 bits.
- A client profile's HDR setting has three states in the console: Auto, On and Off. It was a checkbox, so a profile that followed the client showed as unticked, and saving the form turned Auto into a forced Off that the console could not undo. A client asking for HDR against a profile forced off got SDR where it expected PQ, which looks heavily oversaturated.
- A device can watch a stream whatever resolution it would ask for. A watcher is handed the owner's stream as it is and a request for any other mode is refused with 412, but the mode was only said inside that refusal's sentence. serverinfo now says what there is to watch, the stream's size, rate, depth and codec and whose it is, and whether a game left open has anybody attached, and the 412 carries the same fields, so a client asks right the first time.
- A watcher's request is no longer rewritten by the display mode saved for its device. A saved mode replaced the mode in every request, a watch request included, so a handheld with 1920x1080x120 saved asked to watch a 60 fps stream, asking for exactly the stream's mode, was rewritten to 120 and refused by the watch check.
- Device Access on the Spaces page is one table. A row is a device, a column is a place it may play, Desktop and then each Space, and the last column is its Default Space. It replaces a Device Access list on every Space's card, a Desktop Access list and a Default Space list, which took four sections to say what one device could reach. A device with one place to play is told that place, where it used to get a dropdown with one option, and **Save** shows only beside a choice that has not been saved. On a narrow window the same rows show as one card per device.
- The table changes every device at once. An **Every device** row has **All** and **None** for each column, each a single change, where letting thirteen devices into a Space was thirteen saves and every save restarts Spaces. None asks first, because the devices' Default Space there goes with them. `POST /api/multiseat/access/all` takes a Space or `desktop` and `allowed`, and the host picks the devices, so an out of date page cannot add one that was just unpaired.
- **Give Desktop Access with a Space**, a switch above the table. While it is on, a device you let into a Space can open Desktop too. It is off until you turn it on, since Desktop is your whole account, and it leaves devices you have already set up as they are.
- A Space's card is shorter. It sums up who can open it, "Retroid Pocket 6, Pixel 10 Pro and 10 more", where it spelled out every name, and names its launcher.
- A device that was unpaired leaves the Spaces lists the next time a device's access is changed on the Spaces page, which is also when a device that was paired again needs its access back. Unpairing never told Spaces, so the id stayed in every Space's device list, in Desktop Access and as a Default Space for good; one test host still named a Default device that had been unpaired weeks earlier. Nothing is forgotten on a run that could not read its paired devices, where the list is short for another reason.
- The list a paired device gets of its own Spaces says which launcher each one opens, as an optional `launcher` word such as `steam`, so a client can tell Spaces named after people apart. Nova shows it under each name in Change Space.
- Leaving a Space from the client is no longer logged as `Worker media failed: the worker transport ended`. Polaris let go of the worker's connection before it marked the stream as ending, so the same clean exit was written down as an ended stream or as an error depending on timing, and with Steam Big Picture it was usually the error.
- Quitting a game from inside it, in a Space, ends the stream as an ending. The launcher's helper returned success, but the worker counted every helper that stopped as a failure, so it reported `worker runtime launcher-process-tree exited unexpectedly`, left with status 1 and dropped its connection, which Polaris could only log as `Worker media failed: the worker transport ended`. The worker now reads how the launcher ended, tells Polaris the stream is over with the `end_of_stream` message the protocol always had, and leaves with status 0. A launcher that fails, and any other helper that stops, is still a failure. What the player sees does not change: the stream ends and Nova returns to the library. This is in the worker image, so it arrives with the next published runtime.
- A Space's worker no longer reports `runtime session bus exited unexpectedly (exit status 0)` and a failed stop after a clean disconnect (#734). The worker stops each helper by signalling its process group, so the helper's child could exit a moment before the helper heard its own stop. This is in the worker image, so it arrives with the next published runtime.
- Changing a device's access to a Space answers "Space access saved". It answered "Default Space saved", and when the change failed the Spaces page said the Default Space was not saved.
- Keeps exactly `Polaris-arch-x86_64.pkg.tar.zst`, `Polaris-fedora44-x86_64.rpm`, `Polaris-steamos3.8-x86_64.pkg.tar.zst`, and `Polaris-ubuntu24.04-x86_64.deb` as the official package assets

## v1.4.11 - 2026-09-19

Host Virtual Display on KDE Plasma gets the game, the controller and the touch it was missing, Spaces keep working across an NVIDIA driver update and a reboot, Mirror Desktop streams again when the capture setting does not fit the desktop, and couch co-op gets clearer. Nova 1.4.11 comes out alongside it. Existing configurations and paired devices remain valid.

- Host Virtual Display on KDE Plasma 6 uses KWin's own screen by default, even with EVDI loaded. The automatic order tried EVDI first, and an EVDI screen on Plasma is a monitor like any other: it kept whatever layout KWin had stored for it (a 1.35 scale on the test host) and was not primary, so a game opened fullscreen on the primary monitor while the stream showed an empty desktop. The KWin screen is placed at scale 1, ranked after your monitors and gets the game, as tested live with Hades. The automatic order is now the KWin screen on Plasma, then EVDI, then Hyprland, then kscreen-doctor, a Plasma host that gets the KWin screen no longer has the EVDI module loaded for it, and a Backend set to `evdi` still uses EVDI.
- Host Virtual Display on KDE Plasma gives the game the focus on the stream screen. KWin moved the window there but kept the focus at the desk, so the game ignored the controller and taps until someone clicked it on the host.
- Touch and pen from the client land on the KWin stream screen. KWin spread them over every monitor, so a tap landed wherever that point fell on the whole desk. Polaris ties them to the stream screen while it exists and unties them when it goes, undoes a tie to its own screen that a crash left behind, and keeps a tie you made yourself in System Settings.
- Your monitors stay where they are when Host Virtual Display starts on Plasma. KWin applied a layout it had stored for "these monitors plus a Polaris screen", which on the test host moved a monitor 1024 pixels to the right for the whole stream. Polaris now puts every monitor back where it was in the same step that places the stream screen.
- The Doctor names three Host Virtual Display problems on Plasma: another backend used in place of the KWin screen, with the reason; a stream screen at a scale other than 100%; and touch or pen that could not be tied to the stream screen, with KWin's answer. Troubleshooting lists every host finding now, not just the first, and a finding that needs nothing done reads as a note. The Virtual Display panel says why a KWin screen could not be used.
- Spaces work with NVIDIA driver 615.71.09. The NVIDIA runtime bakes in the NVIDIA userspace for one driver version, and 1.4.10 shipped only the 610.57.04 image, so a host that updated its driver was told to download a runtime that did not exist for it. A 615.71.09 runtime is now published, signed and admitted next to the 610.57.04 one, and Host Setup picks the one that matches the driver loaded on your PC.
- A Space made before an NVIDIA driver update can move to the runtime for the new driver and keep its Steam sign-in and installed games. A Space keeps the runtime it was made with, and that runtime carries the NVIDIA userspace for one driver, so after the host updated its driver the Space started with a mismatched userspace and failed without saying why, and the only way back was a new Space with an empty Steam home. Polaris now refuses that launch before anything starts, with `space_runtime_driver_mismatch` and a fix Nova shows, and the Space's card on the Spaces page says which driver it was made for and which one the PC runs. **Move To The Runtime For Driver** downloads the runtime for the loaded driver when it is missing, then points the Space at it and changes nothing else: its home, name, network, devices and Default Space stay, and the home is not prepared again. A move is refused while a Space stream or another change to Spaces is running, and when the new runtime needs a different kind of home, and a move that stops partway leaves the Space as it was. `/api/multiseat/profiles` gains `runtime_driver`, `host_driver`, `runtime_mismatch` and `runtime_move` per Space, with `runtime_move_available` and `runtime_move_job`; the move is `POST /api/multiseat/profiles/runtime`.
- Spaces survive a reboot that renumbers the graphics devices. Guided setup saved the card's `/dev/dri/cardN` and `renderDN` paths, and the kernel does not keep those numbers from one boot to the next: an EVDI display or another GPU that starts first takes them, so after an ordinary reboot Spaces stayed off with a log line about the separate input owner that had nothing to do with it. Polaris now finds the card by the PCI address setup saved with it and uses the card and render nodes that address has on this boot, in memory only, so the saved configuration is left as setup wrote it. Only nodes the kernel lists under that exact device are used, the container still gets real `/dev/dri` names, and the NVIDIA device nodes are checked as before and never rewritten. When the card is gone, its driver has not loaded yet, or its nodes no longer match setup, Spaces stay off and the log says which, and turning on `multiseat_moonlight_input` alongside Spaces gets a line of its own.
- A desktop stream uses the capture backend Polaris found. With Mirror Desktop and `capture = wlr` on KDE or GNOME, which have no wlroots capture protocols, the capture-source check substituted another backend and Polaris said it was using it, but every stream still asked for wlr by name, found nothing and ended a moment after it started, and Nova showed "Error code: -1". A stream now asks for what the check can serve: a private labwc session always asks for wlr, a substitution makes it ask for auto so it lands on the substitute, and a session that owns an exact output or runs in Gamescope keeps the configured backend.
- Changing the host default stream mode from Nova rechecks capture. The change was saved and applied live, but capture stayed checked for the old mode until a restart, so Private Stream asked a Mirror Desktop list for wlr and found nothing. The change is now logged, capture is checked again when no stream is running, and a launch checks again whenever the configuration changed since the last check. The chosen encoder is kept, so the client that made the change is not offered H.264 alone until the next launch.
- A launch whose capture cannot start is refused with `capture_backend_unavailable` and a message naming the capture method and the mode, instead of starting and dropping the connection a moment later. `kms_capture_needs_capability` and `no_capture_backend` keep precedence where they apply.
- `polaris --help` explains `--setup-host`, each of its options, and points at `polaris --setup-host --help`.
- A device that only watches a stream no longer adds a controller to the host. Every session created controller 0 when it started, a watcher's included, so a couch co-op game counted a second player that nobody held.
- The Steam Controller (2026) gets an emulated DualSense when the client says that is what it has, as Moonlight's development builds do. The DualSense carries the controller's gyro and its touchpads, which an Xbox pad dropped, and the two touchpads land on the left and right halves of the DualSense touchpad so a game sees both. A pad created before the app launched keeps what the client declared, so the split works there too.
- Troubleshooting's controller test names every player on the host and the pad each one emulates.
- Keeps exactly `Polaris-arch-x86_64.pkg.tar.zst`, `Polaris-fedora44-x86_64.rpm`, `Polaris-steamos3.8-x86_64.pkg.tar.zst`, and `Polaris-ubuntu24.04-x86_64.deb` as the official package assets

## v1.4.10 - 2026-09-18

Spaces open up, a paired client can put the host to sleep, and Host Virtual Display on KDE Plasma gets a screen of its own from KWin. This is the first release whose compiled runtime catalog admits published Steam runtimes, so a Space can be created on a released build. Completion estimates, Find Cover, ROM folder emulators and support bundles got attention too. Nova 1.4.10 comes out alongside it, and Sleep Host needs both. Existing configurations and paired devices remain valid.

- A Space can be created on a released Polaris. The runtime catalog compiled into this build admits the two Steam runtimes published to `ghcr.io/papi-ux/polaris-worker-steam` by digest: one for NVIDIA hosts on driver 610.57.04 and a default one for AMD and Intel. Host Setup downloads the one this host needs without registry credentials, and first Space setup completes. The NVIDIA runtime was exercised end to end on an NVIDIA host, from the same published bytes to a played Steam game and a clean teardown; the default runtime has not run on AMD or Intel hardware yet. The runtime packages move to the 2026-09-18 snapshot, which carries the libinput and PipeWire fixes. A host on 1.4.9 keeps its empty catalog, so creating a Space needs this update.
- Support bundles, pre-filled GitHub issues, copied support text and the evidence sent to an AI explanation no longer carry network addresses. Credentials were already redacted by name, but an address has no name in front of it, so a line such as a client's session start went out with its address in full. Each address now becomes a label that keeps what kind it was, such as `lan`, `cgnat` (the range Tailscale uses on IPv4), `tailscale`, `link-local` or `public`, and stays the same throughout one export, so a bundle can still show a client moving from the LAN to a tailnet without saying which address it had. Loopback, multicast and example addresses stay readable. The support bundle version is now 5.
- Host Virtual Display on KDE Plasma 6 gets a screen of its own from KWin instead of borrowing one of your monitors. KWin creates the screen for each stream at the client's resolution, Polaris places it beside your monitors and asks for the client's refresh rate with kscreen-doctor (120 and 144 Hz work when KWin accepts the mode), and the screen goes away with the stream, or with Polaris if it stops. The screen is ranked after all of yours and never made primary, so Plasma leaves every desktop, its icons and its panel on the monitor they were on; a small KWin script loaded for the stream moves windows that open during it, the game included, onto the stream screen, and leaves the desktop's own prompts, such as polkit's, where you are. No EVDI, dummy plug or VNC server is involved. KWin virtual screens carry no HDR; an HDR request streams SDR and the Doctor says why. The new `linux_virtual_display_backend` setting (Backend, on the Virtual Display panel) picks EVDI, KWin, Hyprland or kscreen-doctor instead of the automatic order, applies without a restart, and a chosen backend that cannot run refuses the launch with its reason. KWin never offers a screen to a Polaris that holds the capability `--enable-kms` grants, so with Backend set to KWin and capture left on `auto` or `portal`, Polaris drops it at start. `/api/vdisplay/status` gains `backend_preference`, and `/api/vdisplay/backends` lists the KWin backend. (#727)
- When Polaris drops the capabilities its binary carries, for a portal capture path or a host set to KWin screens, it now does so right after reading its configuration, before it starts any thread, and refuses to make the process dumpable while another thread exists. The drop used to run after logging had started a thread, and `capset()` changes only the calling thread, so that thread kept `cap_sys_admin` inside a process other programs of the same user could attach to.
- A private headless stream no longer rebuilds its whole capture and encode pipeline about once a second while the screen is still, as it did while Steam Big Picture loaded at the start of a session. The stream turns cursor painting on at its first frame, and the ext-image-copy capture reused the session it already had, which cannot change that setting, then waited on it for a frame an idle screen never sends. The session is now created again with the cursor setting the stream asked for, and a new session sends its first frame at once. Every path that used to rebuild without a word now logs why.
- The Doctor says how the client reached the host and how its display mode was chosen, and keeps both after the stream ends, since a support bundle is usually exported after disconnecting. Session Snapshot gains **Network path** (`lan`, `cgnat` for the range Tailscale uses on IPv4, `tailscale`, `link-local`, `public` or `loopback`, never the address), which on a tailnet says to run `tailscale ping` on the client to see whether Tailscale is relaying the stream, and **Display mode**. When a device's Display Mode Override replaced the mode the client asked for, which is why such a client cannot choose 1080p, the Doctor checklist shows a **Display mode** warning that says where to clear it. Both reach the Doctor evidence and the pre-filled GitHub issue. A host that could not raise its capture and encode thread priority reports that as a host configuration warning with the limits that applied, instead of only in one log line at the first stream. `/api/stats/stream` gains `client_network_path` and `display_mode_decision` (`requested`, `applied`, `pinned_by_host`).
- A paired client can put the host to sleep. Turn on **Allow Clients To Sleep This Host** in Settings and a paired client that is not watch only can suspend the machine with `POST /polaris/v1/host/sleep`; Polaris refuses while a stream is still running. `GET /polaris/v1/host/power`, and the same block on the capabilities response, say whether this host can sleep, whether the setting is on, whether the calling client may ask, and why not when the answer is no, so a client can offer the control only where it will work. A host whose polkit wants interactive authentication for suspend, which is what usually breaks `systemctl suspend` when Polaris runs it, is named as `polkit_denied` with the rule to allow instead of failing quietly.
- Host sleep reports whether the host actually slept. logind can accept a suspend and still fail it, for example when a task blocked in a FUSE mount will not freeze, so Polaris watches for thirty seconds after the request and serves `last_sleep_outcome` (`none`, `pending`, `suspended` or `failed`), `last_sleep_reason`, `last_sleep_message` and `last_sleep_at` on the host power block. Nova 1.4.10 uses it to stop saying the host went to sleep when it stayed awake.
- The configuration docs gain Before you turn it on, four checks for host sleep that were all found on one working desktop: the firmware wake setting and the cold power-down it needs, why `Wake-on: g` proves nothing, USB devices that wake the host again within seconds, and a task stuck in a network or FUSE mount that aborts the suspend.
- Settings, General says under **Allow Clients To Sleep This Host** whether this host can sleep, before any client asks. When it cannot, it says why: polkit wants a password a remote request cannot give, with a link to the rule that allows it, the host reports that it cannot suspend, or logind did not answer. It also says when the last sleep request was accepted and the host never went down. New console route: `GET /api/host/power`.
- Find Cover in the app editor works again. It looked covers up from the browser, which the console's content security policy blocks, so the panel stayed empty. It now runs Nova's SteamGridDB search on the host: you can change the name it searches for, up to five matching games that have a poster show with their titles and years, read from all ten SteamGridDB returns so "Heroic" finds Heroic Games Launcher, picking a game shows up to five of its posters as Nova's Artwork Studio does, the previews come from the host, and a missing key, a SteamGridDB failure or a search with no match each say so instead of showing nothing. A missing key links to the field in Settings. The saved cover is the full image, not the preview. The console routes are `GET /api/covers/search?name=&uuid=`, `POST /api/covers/choices` with `{uuid, provider_game_id, title, steam_appid}`, `GET /api/covers/preview/<token>?uuid=` and `POST /api/covers/select` with `{uuid, token}`.
- A cover saved in the console shows on the Apps and Dashboard pages at once. The cover route told the browser to keep an image for a day under a URL that names the entry rather than the image; it now revalidates each cover against its file.
- A launcher, an emulator or a desktop entry no longer shows a completion time. The estimate is looked up by title, and a launcher's title is an ordinary word, so the Heroic entry was given the hours of a game called Heroic Dungeon. Only an entry that names one game is looked up: by Steam app id, by ROM file, or by the id a Heroic or Lutris import carries for its game. A manual entry is taken at its word, and an estimate already saved for a launcher is no longer shown.
- Completion estimates resolve again. How Long To Beat renamed its search routes in September 2026 and retired the old ones, so every lookup failed without a word and the dataset stopped growing. Polaris uses the new routes, and a lookup outage now logs one warning until the next success instead of nothing. A short title no longer takes a longer one's estimate: the match allowance scales with the title's length, so "Eden" no longer matches "BioEden".
- The Heroic launcher entry has its own poster, `heroic.png`, drawn like the Steam and Lutris ones around Heroic's icon. New imports publish the entry with it, and an existing launcher entry without an image gets it once when Polaris starts.
- Nova shows a launcher's bundled poster (`lutris.png`, `heroic.png`). The name was read against the working directory, so only the utility entries resolved theirs.
- Changing an entry's image reaches Nova. Polaris kept the poster it copied the first time, so a second cover pick or another file left Nova on the old one; a cleared image now also stops showing the copy.
- A cover picked with Find Cover after artwork was picked for the entry in Nova now shows in Nova. The Nova pick outranked the entry's image, so the console showed the new cover while Nova kept the old poster. Saving the entry now drops the picked poster and keeps the picked background, logo and icon. Any other image keeps the pick, whether you typed the path yourself or a library rescan refreshed an imported cover.
- Find Cover asks for a name when the entry has none instead of opening an empty panel, and a failure the host gave no reason for says so in words rather than as an HTTP status code. When the console sign-in has expired, it says to sign in again.
- An emulator install from Flathub that finishes while you are on another console page is reported when you come back to Apps, and the folder list is scanned again, as it is when you watch the install finish.
- The right-click menu on an empty Private Stream screen can be read. Its notes were cut off at labwc's 200 px menu width, so they looked like buttons that did nothing (#715). The notes are shorter, and Polaris writes a `themerc-override` beside its labwc configuration that gives the menu more room; one of your own is left alone.
- Session Snapshot's **Network path** calls the `cgnat` range "Tailscale or another VPN" and a link-local address "A direct cable", and the tailnet note leads with what to do when the stream stutters.
- The app editor's **Needs command** badge and **Command: Missing** summary count a detached command, so launcher entries such as Heroic and Lutris no longer look broken.
- A game imported from a ROM folder launches the emulator this host has now. An entry saved while its emulator was missing kept the bare binary name, so installing the Flatpak afterwards still started an empty session with a black screen; launch now resolves the folder's emulator file, `PATH` and the Flatpak each time, and a launch whose emulator is still missing is refused with `emulator_not_installed`, naming the emulator, the game and the fix. A command you edited after import runs as you wrote it.
- A missing preset emulator can be installed from the ROM folders panel with **Install From Flathub**. The host runs Flatpak for its own account without a shell, adds the Flathub remote for that account only when it is missing, shows the install on the folder card while it runs, and points that emulator's imported games at the Flatpak when it finishes. A failure shows Flatpak's own reason (DuckStation is no longer on Flathub). New route: `POST /api/library/emulators/install`; `GET /api/library/sources` gains `installable` and `install_job` on presets and folders.
- Keeps exactly `Polaris-arch-x86_64.pkg.tar.zst`, `Polaris-fedora44-x86_64.rpm`, `Polaris-steamos3.8-x86_64.pkg.tar.zst`, and `Polaris-ubuntu24.04-x86_64.deb` as the official package assets

## v1.4.9 - 2026-09-16

A setup update shaped by a fresh install: quick setup covers the encoder, the launch mode and a trusted network as well as artwork and AI explanations, saved settings apply without a restart, restart from the console and the tray works again, Nova's artwork alternatives work, a Space can be removed for good and its host setup fixed from the Spaces page, and host setup, the KMS guidance, the Spaces helper and the Spaces page say what they found. Nova 1.4.9 comes out alongside it, and Nova 1.4.8 keeps working with this host. Existing configurations and paired devices remain valid.

- A saved SteamGridDB key or AI provider setting takes effect while Polaris runs: the cover search, Nova's artwork search and AI explanations use the new value at once. The save response carries `restart_required`, and the settings page and the first-run wizard ask for a restart only when a saved change still needs one.
- Host setup removes an `/etc` copy of the udev rules or modules-load configuration that an older Polaris installed, recognising every version Polaris shipped, and its closing summary names a copy it keeps because that copy may hold a local edit.
- Every Polaris install or update replaces the binary without the KMS capture capability. The startup log, the Doctor, a refused launch and the package notes now say to run `sudo -H polaris --setup-host --enable-kms` again after each one.
- KWin screencast permission entries are one per binary: an update no longer adds another `dev.polaris-stream.app.Polaris.kwin.*.desktop` file, and the entries Polaris wrote for binaries that no longer exist are removed.
- Virtual display cards such as evdi no longer log a missing render node or the NVENC different GPU warning; real GPUs still do.
- The Linux desktop entry and its Run in Terminal action carry the Polaris icon (every package except openSUSE shipped `Icon=` empty), and the tray's playing, pausing and locked icons each carry their own badge.
- `polaris-spaces-setup` names what it refuses: SELinux modules it does not manage with their priorities and the `semodule` command that removes them, the Polaris processes still running, and an input rule that differs from the packaged one. An input rule identical to the packaged one is adopted instead of refused.
- On a build without a published gaming runtime, the Spaces page reads as ready and waiting: the Gaming runtime check becomes a neutral waiting row left out of the count, standing in for the Spaces configuration check, Host Setup says Host ready, and nothing says host preparation comes first.
- Restart from the console and the tray works again and cooperates with systemd. The request no longer depends on a SIGINT that any shell command running at that moment could swallow, which is how a saved SteamGridDB key never reached the running host. Under `polaris.service` Polaris now exits with status 75 and the unit starts the installed binary, so a restart after an update runs the new version; other launch paths re-execute in place as before, and `systemctl stop` or `restart` always gets a real exit instead of a process that outlives the stop timeout.
- AI explanations in Codex subscription mode follow the Codex CLI. The model list comes from the catalog the CLI caches for the signed-in account, the CLI's configured model is the default and replaces the hosted-API pre-fill in the settings tab, and a request Codex refuses shows Codex's own sentence (for example that a model is not supported with a ChatGPT account) in the test result and the log instead of a bare exit code. The Claude hints move to Sonnet 5 and Opus 5.
- The first-run wizard gains two optional steps. Artwork checks a SteamGridDB key against SteamGridDB before saving it (a new `POST /api/covers/key/check`, which never stores the key), and AI Explanations offers the provider choice, sign-in, model list, test and enable from the AI tab in a compact form. Both steps can be skipped, both say that the host reads the new settings after a restart, and the last step offers that restart. The SteamGridDB field in Settings says the same.
- Host Virtual Display says what it will do on a KDE host without EVDI. There the kscreen-doctor fallback cannot add a display; it borrows a connector and resizes it, and the mode card now says so instead of promising an added display. The kscreen-doctor setup panel stays on the settings page after a connector is saved, lists the connectors the host found, says when a new choice still needs a restart, and warns when the connector is the primary output, is lighting the desktop, or has nothing plugged in. The settings page also re-reads the host's display capabilities when you come back to the tab, so a restart from the tray or systemd no longer leaves the mode card and the panel showing the answer from before the restart (#633)
- Host Virtual Display can be chosen again on a KDE host that relies on the kscreen-doctor fallback while it runs another mode, such as Private Stream. Loading the configuration retired `linux_streaming_output` for modes that own no connector, and the default `headless_swap_mode` made that happen on every start, so the mode read as unconfigured and its card stayed greyed out asking for a connector the file already had. A mode switch from a client also erased the connector from `polaris.conf`. The connector in the file now keeps Host Virtual Display available and is what the fallback borrows, while modes that own no connector still retire it for capture, and the dashboard preview no longer crops a private session to it. The same holds for a connector left from Headless Dongle: on a host without EVDI, Host Virtual Display is now offered with that dummy plug, and an app that asks for a virtual display on a host that is not streaming privately borrows it (#633)
- The app editor shows **Mirror the host desktop** on Linux. It was already why the bundled Desktop entry streams the real desktop on a Private Stream host, but it could only be changed by editing `apps.json`, and the launch modes and troubleshooting guides still said Desktop opens an empty private session. New entries now save the setting explicitly, and both guides and the app editor reference describe what Desktop actually does and how to get an empty private session instead (#715)
- Docs: the README catches up with 1.4.8 (the Spaces preview and its limits, the ROM folder library, 240 FPS on created displays, refusals that say why, the capture forecast), and a [Spaces or regular streaming](spaces-or-regular.md) page puts the two side by side in one table, linked from the Spaces guide.
- Docs: an [uninstall page](uninstall.md) in the order that works: the Spaces policies first while the helper still exists, then the package, then what the package leaves behind (rule copies under `/etc`, a `/usr/share/polaris` that other files kept alive, the Spaces security record, your own additions) and `~/.config/polaris` with a keep-or-wipe table. Every distribution page links it.
- Docs: the Spaces guide explains the security helper's three refusals (a policy at another priority, a Polaris process still running, an input rule it did not install) and the fix for each.
- New installs start in Private Stream: the first start writes `linux_stream_mode = headless_stream` when labwc and wlr-randr are on the PATH, and a host without them, such as SteamOS, keeps Mirror Desktop. Existing configurations keep their mode, and the bundled Low Res Desktop entry mirrors the desktop like Desktop does.
- On a build without a published gaming runtime, the Spaces page says plainly that a Space cannot be created yet, points at regular streaming meanwhile, and leaves out the setup steps that cannot run.
- Removing a Space can now delete it for good. Remove Space offers two choices: archive, still the one selected, which keeps the Space's games and saves for Restore, or remove for good, which deletes its installed games, saves and Steam sign-in once you type the Space's name. An archived Space offers Remove for good beside Restore. The host checks the typed name itself, refuses while any Space stream runs, keeps the last Space because new Spaces are made from an existing one, and deletes through Docker only the volume and network it created for that Space, proven by their label, driver, options and mountpoint. If Docker stops partway the Space stays archived and removing it again finishes; the response names a volume or network left behind (`kept_volume`, `kept_network`), and `/api/multiseat/profiles` announces the ability as `removal_available`.
- Two Spaces host checks can be fixed from the Spaces page. **Polaris access to Docker** offers Give Polaris access to Docker, which starts Docker, sets it to start with the PC, and adds the account Polaris runs as to the docker group, and **Spaces security support** offers Install security support. Polaris runs the packaged `polaris-spaces-setup` through pkexec with one fixed operation (`POST /api/spaces/setup/host-action`), and polkit opens the password prompt on the host's desktop, so someone signed in at the host approves every change and a browser elsewhere can only start the request. The packages ship `dev.polaris-stream.app.Polaris.policy` with one action per operation, each asking for an administrator every time. Polaris refuses in words on an image based host, without the helper, pkexec or that exact policy, without an active local desktop session, or while a Space, a stream or the first Space setup is active, and Space launches and Spaces changes, Remove for good included, wait while a change runs. The helper leaves only the Polaris that asked out of its busy check, counts a running Space by its SELinux domain, and gains a `docker-access` operation; the Docker access check says when the account already joined the group and only a restart of the PC is missing. The terminal steps stay beside each button.
- Nova's artwork alternatives work. `POST /polaris/v1/games/<id>/artwork/choices/<kind>` lists up to five SteamGridDB images of one kind for a chosen match, each as an expiring selection token whose preview the candidate route serves, and the match route applies picked tokens given as `selections`. A pick replaces only the kinds it names, keeps the other custom images, and commits every pick or none. An expired or foreign token gets a 409 with `artwork_choice_expired` or `artwork_choice_mismatch`, and capabilities announce `artwork_choices_v1` when a SteamGridDB key is set. Earlier hosts had no such route, so Nova said the alternatives could not be loaded.
- Quick setup has eight steps: Credentials, GPU and Encoder, Launch Mode on Linux, Network, Artwork, AI Explanations, Pair Client, and First App last because it leaves the wizard. GPU and Encoder reads the new `GET /api/setup/hardware`, which lists each GPU with its driver and the codecs VA-API can encode, the encoder Polaris picks and why, and advice such as the Mesa driver swap an AMD card needs on Fedora for H.264 and HEVC. Launch Mode saves the same settings the Settings page writes for a mode. Network lists the private networks on this PC's real interfaces from `GET /api/setup/networks`, so the home network can be trusted with one click, and a saved trusted network now applies to pairing at once, without a restart.
- Host Setup on the Spaces page has a Gaming runtime check. It names the runtime this PC needs, the NVIDIA build for the loaded driver or the default one, says when the build includes none or the driver does not match, and offers Download, which fetches and verifies the runtime without preparing a Space. When the runtime is already on the PC, first Space setup prepares without a download and its button says Prepare.
- Spaces turned on from the Spaces page can start and change. First Space setup wrote the marker that ties the Spaces IPC directory to its controller inside that directory, where the Space workers' startup check refused it, so no Space could start and every Spaces change failed with Space settings could not be restored until a restart. The marker now sits beside the directory, and a host set up by an earlier build repairs itself at its next start. The Spaces controller also logs why it cannot close or rebuild, where it used to fail without a word.
- Developers: a lab build can compile another Spaces runtime catalog and pull runtimes from another registry with the CMake cache options `POLARIS_SPACES_RUNTIME_CATALOG_FILE` and `POLARIS_SPACES_RUNTIME_REPOSITORY`, to test Spaces end to end without publishing a runtime. Release workflows never set them, and a unit test fails if one does. `containers/multiseat/RUNTIME-DISTRIBUTION.md` has the steps.
- The game library marks Steam Big Picture on the desktop with `steam_big_picture`, by the rule Polaris already uses for its Big Picture launch and cleanup handling: the bundled name, or a command that opens Big Picture on an entry that is not a Steam game. Nova's Play Setup can then pair it with a Space's Big Picture in either direction, where it used to grey out the other side because Big Picture has no Steam app id to match. A client that does not read the key sees no change.
- Automatic artwork only takes a match that is the entry. A Steam title finds its SteamGridDB game by app id, and any other entry takes a SteamGridDB search result only when its title is the entry's name, ignoring case, punctuation and trademark signs, instead of the first result, which gave Low Res Desktop the artwork of Low Magic Age. Entries that stream the desktop never look artwork up, and artwork an earlier build downloaded for them is removed and never offered again. The app editor gains **Remove artwork**, which deletes every picture downloaded or picked in Nova for an entry and stops automatic lookup for it (`POST /api/apps/artwork/remove`, a marker beside the entry's cached artwork that `GET /api/apps` lists as `artwork_lookup_off`), and **Find artwork again** (`POST /api/apps/artwork/find`), which turns the lookup back on.
- Default Space only sets where a device opens first. Saving Desktop as a device's Default Space used to remove the device from every Space; now its Spaces stay under Device Access, so a device can open Desktop first and still change to its Space in Nova. Default Space offers Desktop once the device has Desktop Access and a Space only once the device may open it, and the host refuses anything else with a sentence that says what to tick (`desktop_access_required`, `space_access_required`). Unticking a Space under Device Access is how a device leaves it, its Default Space included, and a device that can no longer launch games gets **Remove from Spaces**. The Space catalog records a Desktop default as `desktop_default_clients` in schema 5, written only when a device has one, and Nova reads it as `default_space_id` `desktop`.
- When two paired devices share a name, for example Nova and Nova Debug on one handheld, the Devices page and every device list on the Spaces page add when each one paired, or a number when even that repeats.
- Keeps exactly `Polaris-arch-x86_64.pkg.tar.zst`, `Polaris-fedora44-x86_64.rpm`, `Polaris-steamos3.8-x86_64.pkg.tar.zst`, and `Polaris-ubuntu24.04-x86_64.deb` as the official package assets

## v1.4.8 - 2026-09-16

A Spaces preview matched with Nova v1.4.8, with a library that fills from a folder of emulator games, higher frame rates on the displays Polaris creates, and launch refusals that say why. Spaces is for configured hosts only and has no public runtime download yet. Existing configurations and paired devices remain valid.

- A refused Space launch now says why, the way a refused host launch does: Nova shows the host's sentence and the one change that fixes it (the Space is being played on another device, this device already has a Space running, every Space slot or the encoder is taken, no Space is assigned or selected, the assignment changed) instead of "Space Could Not Start". Host messages about Spaces use the words the console and Nova use: Space, never profile or seat, and one sentence for "stop the Space streams first".
- The Spaces list a device reads now says why, not just whether: `unavailable_reason` when the host cannot offer Spaces to it (the controller is missing, stopping or reconfiguring, or no Space is assigned to the device), `switch_blocked_reason` when a stream must end first, `default_space_id`, the host's Space budget as `capacity` (`concurrent_limit`, `concurrent_active`, also on the console's `/api/multiseat/profiles`), and per Space `can_open` with a `blocked_reason` (in use, starting, stopping, at capacity), so a second player sees "one Space at a time" before pressing Open instead of after. The capabilities route announces `spaces_v1` on any host with Spaces, whichever Space or Desktop the device has picked, and the Space session status says `starting` during the start window. All of it is optional keys on the existing schema.
- First Space setup says what blocks it. The setup snapshot carries `unavailable_reason` (`already_configured`, `runtime_not_published`, `journal_fault`, `journal_locked`, `closing`), the job carries `blocked_by` (`journal_fault`, `runtime_withdrawn`, `no_eligible_gpu`, `closing`) and, when its journal could not be secured, a `recovery` record naming the retained image and reference, and every host check carries a `doc_anchor` into the Spaces guide, so the console can link the fix instead of showing a dead button. The one thing the job cannot report is download progress, and the docs stop claiming it.
- The Spaces console speaks the console's grammar. Every string is translatable (a `spaces` locale namespace instead of English literals in eight components), Space status and host checks render as the same status badges Doctor uses, Remove, Restore and the setup restart go through the confirmation dialog with Escape, a focus trap and the change's impact spelled out, the restart reconnects on its own through the shared host-restart helper instead of asking you to, and the buttons, inputs, checkboxes and disclosures are the shared ones. Polling pauses while the tab is hidden and backs off while the host does not answer, and a background refresh no longer disables every control for a moment every ten seconds. A running Space stream now disables the controls it blocks and says which device to stop, instead of sending the request to a refusal; a Desktop Access grant reports its real result (it always read "not confirmed" before); the page no longer shows "Create your first Space" before the first snapshot has loaded or when the load failed; a host's refusal reason reaches the message on 400-class errors; archived Spaces are no longer offered as the base for a new one; a card's device list and its Device Access list apply the same permission filter. Host Setup leads the page until the host can offer Spaces, checks sit two per row and link the guide section that fixes them (the host's own `doc_anchor` when it sends one), the Docker and security steps for your distribution are on the failing check with a Copy button (package installs are withheld on immutable hosts), the first-setup card says why the download is unavailable, what blocks the job and what was kept for recovery, and the sidebar marks Spaces as a preview and lists it on Linux hosts only.
- Docs: the Spaces guide is rewritten in the order a player meets it (what a Space is and whether you need one, Docker, the host checks with one section per check, the first Space, recovering an interrupted setup, more Spaces, device access, playing, renaming and removing, sound, what to do when it fails), with the preview status, capability tables, audio protocol and catalog notes moved to `research/container-multiseat-preview-status.md` behind one "Preview limits" link. Nova's Spaces payloads (`spaces_snapshot`, `space`, `spaces_capacity`, `space_library`, `space_library_game`, `space_ref`, `space_launch_mode`, `space_legacy_game`) are declared in `docs/nova-contract.json`, built by one function each so the contract audit reads their shape from the source.
- Spaces preview: an optional Spaces tab manages separate Steam sign-ins, games, and saves. Assign paired devices, allow access to additional Spaces, rename player environments, or remove and restore them while retaining their data. Ordinary streaming keeps its existing setup.
- Spaces guides Docker and security setup on the host, with persistent preparation progress and retry controls. First runtime download remains unavailable until an approved image is published; initial setup permits one active Space. See the [setup guide](spaces.md) and [current acceptance results](research/container-multiseat-acceptance-20260915.md) for supported paths and remaining audio limits.
- Import games can bring emulator games in from a ROM folder. Add the folder and the emulator in the import console (Eden, Dolphin, Cemu, DuckStation, PCSX2, PPSSPP, mGBA, or your own command with `{rom}` in it); every file the emulator can load becomes a candidate named from its filename with the region and version tags removed, update and DLC dumps are skipped, the entry launches the emulator straight into the game with the pad the platform expects, and the emulator itself is published once next to its games. The folder is remembered, so a rescan finds games added later, and covers come from SteamGridDB when a key is set. (#699)
- Docs: an [emulators guide](emulators.md) covers the whole path for emulator games, from what each emulator needs before a game boots (keys, BIOS, a Flatpak allowed to read the folder, the pad to map once) through import and covers to saves on End Session and the Nova face-button choice.
- Quitting a private-compositor session now gives the app its own Exit Timeout to leave after SIGTERM (at least two seconds, at most thirty) before SIGKILL; it was a fixed two seconds regardless of the setting, which cut an emulator's save write short. Entries imported from a ROM folder get ten. An app that ignores SIGTERM now holds End Session for its timeout instead of two seconds.
- A ROM folder card names what its emulator still lacks before a game boots, with the fix: Eden's `prod.keys`, Cemu's `keys.txt`, a BIOS image for DuckStation or PCSX2, or a Flatpak that cannot read the folder (checked against its metadata and overrides, with the `flatpak override` command spelled out). The add-folder form shows the same for the chosen emulator, and Library health counts the folders that are ready.
- A ROM folder import picks up a cover that already exists: next to the game (`<name>.png`, or a `covers`, `boxart` or `media` folder beside it), in ES-DE's downloaded media for that system, or among RetroArch's boxarts for it, native or Flatpak. The image is copied into Polaris's covers directory and set as the entry's artwork, so console and Nova show it without a SteamGridDB key.
- The library list tells Nova what a ROM folder entry is: emulator entries carry the console as `platform` (`switch`, `psx`, `gba` and so on) and the emulator as `runtime`, with `platform_label` and `runtime_label` naming them, and the host announces `library_emulators_v1`. A client that reads the labels shows "Nintendo Switch · Eden" on the tile; the JSON library route's `source` filter also accepts any source name as apps.json spells it.
- A launch command that single-quotes an argument, such as a path with a space or an AppImage under a folder with a space, is now split the way a shell would before it runs. The command runner kept the quotes and split the path in two, so such an entry never launched; commands without single quotes or backslashes run exactly as before.
- The support bundle keeps two previous runs instead of one, so a freeze, a reboot and an export no longer lose the run that had been streaming, and it carries the kernel's GPU-related lines for this boot and the previous one (NVIDIA Xid, i915 hangs, hung tasks, other stacks' virtual display modules) when the journal is readable, saying so when it is not. A Polaris that cannot bind its RTSP port now names the process holding it, since every Sunshine-family host uses the same port, and keeps that reason in the crash record instead of "unspecified".
- The Doctor now pairs the encoder node Polaris actually uses against the GPU the compositor renders on, whether `adapter_name` was set or Polaris chose the node itself, and knows the compositor's GPU before any stream has started. On a hybrid laptop that names the split (iGPU desktop, NVIDIA encoder) with both ways out: keep everything on the iGPU, or keep NVENC and turn off NVIDIA runtime power management. Virtual display drivers (evdi, vkms, hermes-kms, vibeshine_drm, udl) are no longer counted as GPUs when Polaris picks an encoder node. Docs: a hybrid laptop section and the order to bisect a whole-machine freeze in.
- The console's system-stats poll no longer re-enumerates the host's Wayland outputs every three seconds. Each enumeration was a fresh client connection to the compositor with a DMA-BUF feedback round trip and nine log lines, and on a laptop that hard-froze during a Mirror Desktop stream the freeze landed on one of those polls while KWin was reading the screen back for the stream. The display list is now cached: refreshed at most every 30 seconds while idle, once when a private-compositor stream starts or ends, never during a stream of the desktop itself, and the enumeration logs at debug so a support bundle keeps its evidence instead of two thousand copies of the monitor list.
- A refused launch now says why. Every place the host refuses a launch records a reason, and the launch and resume responses carry it as the message the client shows, with the one change that fixes it, plus stable `error_code` and `error_action` attributes for Nova. A failed encoder probe names the capture cause when there is one (no capture backend, KMS without the capability) and the NVENC driver detail when that is the reason; a private compositor that did not start, a declined screen sharing prompt, a missing labwc, a virtual display that could not be created, and the previous session still tearing down each get their own code. Moonlight shows the message; before this, all of them were "error 503".
- Says which binary is really running. `--setup-host` reports a user service pointed at a copy of the binary that no longer exists, with the two ways out, and warns when the service runs a copy outside the package that updates will not touch; the Update Center names that copy instead of asking for a restart that would change nothing; the Doctor and the support bundle carry a `running_binary` row. The Bazzite DRM/KMS recipe creates exactly this copy.
- The Doctor now says, before any stream, when capture on this host will copy frames through system memory for the configured mode, and why: a package built without CUDA on NVIDIA, an X11 session, a hidden headless compositor that could not hand over DMA-BUF at its last attempt, or the VA-API copy path that AMD and Intel take by design. Each cause names its one fix, and the GPU-native advice no longer fires on a build where it cannot work. The support bundle carries the forecast with `build_has_cuda`.
- The Ubuntu 24.04 package is built with CUDA from this release, like the Fedora and Arch packages, so NVIDIA hosts on Ubuntu get the GPU-native capture path instead of a copy through system memory. The Arch package now points at `nvidia-utils` as the NVIDIA runtime dependency instead of the CUDA toolkit, which is only needed to build.
- The Doctor now says when KMS capture was refused because the binary lacks `CAP_SYS_ADMIN`, and names the one command that grants it, instead of blaming compositor protocols and steering you off the only capture path that carries HDR. The HDR finding names the working recipe: `capture = kms` with a stream mode that shows the real HDR output.
- Docs: the configuration that carries true HDR on Linux today, all five gates with the journal line that names each one, in `runtime.md`, `configuration.md` and `troubleshooting.md`; and how to point MoonDeck Buddy at Polaris' `apps.json` in `moonlight.md`.
- Launches where Polaris creates the display itself (Private Stream, Host Virtual Display, Desktop Takeover, Gamescope) were capped at 120 FPS by three separate literals, and `/serverinfo` advertised a different number again, so a 144 or 165 Hz client was either refused before connecting or quietly served 120. One ceiling now, 240 by default and settable with `headless_max_refresh_rate`, advertised and enforced from the same value (#686)
- Keeps exactly `Polaris-arch-x86_64.pkg.tar.zst`, `Polaris-fedora44-x86_64.rpm`, `Polaris-steamos3.8-x86_64.pkg.tar.zst`, and `Polaris-ubuntu24.04-x86_64.deb` as the official package assets

## v1.4.7 - 2026-09-12

A controller and configuration update matched with Nova v1.4.7. The virtual DualSense maps the way a real one does, and the per-user configuration directory stops being created in a state Polaris then refuses to use. Existing configurations and paired devices remain valid.

- Corrects the virtual DualSense's button and stick mapping. Polaris advertised the HID version a USB DualSense reports while creating the pad on the Bluetooth bus, and that combination matches no entry in the controller database clients read, so they fell back to a layout from before the kernel's PlayStation driver existed: face buttons rotated, and the triggers and the right stick swapped for each other. Clients that reach the pad directly were always correct, which is why the same pad could behave in one game and not the next (#660, #634)
- Rests the virtual DualSense with its sticks centred and its triggers released. Of the report's six axes only three were given a starting value, so a pad nobody had touched reported both sticks pushed hard left and the right trigger half pulled until the first real input arrived (#660)
- Repairs a per-user configuration directory that a privileged run left owned by root. `--setup-host` now hands it back to the account Polaris runs as, walking it without following symbolic links, and corrects its permissions as well as its owner (#654, #637)
- Stops creating that directory in a state Polaris then refuses to use. It is narrowed to the owning account when it is created rather than inheriting whatever the account's umask allows, which on common desktop defaults left it writable by its group and made saving credentials fail from the first run (#659, #637)
- Names the directory that actually refused, and the remedy that matches the fault. The message reported the directory above the one it had inspected, so it paired one directory's path with another's permissions, and it only ever offered to correct ownership even when ownership was already right (#663, #637)
- Says which driver was running when the hardware encoder did not start, so a host that silently drops to software encoding names the driver version it found instead of leaving the reason in a discarded log line (#657, #650)
- Explains that unreadable saved authorization state is not fatal: the host clears it, continues with a new identity, and says that any client paired before then has to pair again (#663)
- Stops building two files without optimisation on compilers that no longer need the workaround, after measuring that the internal compiler error it existed for is gone (#656)
- Continues the experimental multiseat foundation, still default off and unreachable in production: a negotiated media contract between worker and controller, and the DRM primary node a nested gamescope seat needs in its device catalog (#648, #662)
- Keeps exactly `Polaris-arch-x86_64.pkg.tar.zst`, `Polaris-fedora44-x86_64.rpm`, `Polaris-steamos3.8-x86_64.pkg.tar.zst`, and `Polaris-ubuntu24.04-x86_64.deb` as the official package assets

## v1.4.6 - 2026-09-11

A correctness update for Linux hosts that stream a private display, and for three failures that used to happen in silence. A game's stored virtual-display preference no longer overrides a host that already provides the session's display, a paused session no longer changes what the host recommends to other clients, and an encoder, a driver reading and a refused directory now each say what went wrong. Existing configurations and paired devices remain valid.

- Stops an app's stored virtual-display preference, or a client that never locked its topology, from moving a private headless host onto the host virtual display. A locked client choice, the paired always-virtual default, an explicit session stream mode and desktop mirroring all still win, so the mode stays reachable by asking for it rather than by inheriting it (#649)
- Keeps a session-scoped display override out of the topology the host recommends to other clients. The override stays in force for its own session, including the whole paused-session resume window, but is no longer read back as the host's own default, so one client's choice can no longer become the next client's recommendation (#649)
- Reports when a host virtual display backend replaces an explicitly configured capture backend for that session, instead of substituting it silently (#649)
- Records which input moved a session off the host's own topology, so a silent promotion no longer reads in the log exactly like a deliberate choice (#651)
- Adds a contract over the launch topology resolver: across every registered path and every combination of the resolver's inputs, a private host must either defer to its own default or return a topology the caller named (#651)
- Rejects nvidia-smi's failure banner as a driver version. The banner was stored in the driver cache, which is keyed on the tool's path and modification time rather than its content, so a single bad reading survived restarts and stopped the encoder cache from noticing a driver change; an already-poisoned cache now heals itself
- Names the directory that refused to hold private state, along with its owner, its mode, the user Polaris runs as, and the remedy. One run under sudo leaves the per-user configuration directory owned by root, after which saving credentials fails permanently, and since v1.4.5 it failed with nothing in the log at all
- Keeps libav errors at the default verbosity instead of silencing them. An encoder that cannot start because the graphics driver is older than the linked FFmpeg's nvenc API now reports both versions, rather than falling back to software encoding without explanation
- Keeps exactly `Polaris-arch-x86_64.pkg.tar.zst`, `Polaris-fedora44-x86_64.rpm`, `Polaris-steamos3.8-x86_64.pkg.tar.zst`, and `Polaris-ubuntu24.04-x86_64.deb` as the official package assets

## v1.4.5 - 2026-09-10

A Bazzite and Live Tuning update matched with Nova v1.4.5. Live Tuning is one saved host preference that every console surface and paired client reads the same way, Bazzite Desktop launches prepare capture before the stream starts, hosts running a Steam Game Mode session learn why they go offline and how headless boot keeps them reachable, and `--setup-host` reports it. The supported Bazzite RPM path was exercised end to end on an NVIDIA Open host with a Retroid Pocket 6. Existing configurations and paired devices remain valid.

- Reworks the supported Bazzite RPM guide around staged installation, explicit reboot, local-RPM replacement, and boot-independent service setup; moves the composefs KMS copy into an optional section and keeps Game Mode hardware limits and the withdrawn system extension explicit
- Shares one saved Live Tuning preference across Quick Controls, the Audio/Video settings page, paired session status, and session events, independent of AI provider sign-in. Clients see the requested bitrate separately from the encoder-confirmed rate, with waiting, measuring, applying, adjusting, stable, unavailable, and unknown states; turning Live Tuning off holds the last confirmed bitrate, and an explicit fixed bitrate supersedes adaptive ownership (#641)
- Prepares desktop capture before stream startup on Bazzite, normalises the resume policy, keeps native audio ownership with the session, and corrects CUDA conversion ownership and upload ordering, so a Bazzite Desktop launch or resume no longer prepares the portal too late or inherits unsuitable display semantics (#639)
- Refreshes display capabilities once the host is back after Save + Apply, so Host Virtual Display no longer stays unavailable on the settings page because of a stale capability response; late responses cannot overwrite the new snapshot and Reset Changes keeps the refreshed capabilities (#642, #633)
- Keeps DualSense reports in order: a periodic report can no longer land after newer button updates and replay stale input; the sender and reader threads are retained and joined, and descriptors close if construction fails (#643, #634)
- Preserves the configured physical identity of every virtual input device on all nine uinput creation paths and keeps descriptor ownership until destruction, so reserved-device udev rules identify them reliably (#644, #494)
- Protects unused encoder capability probes from a null-frame flush, adds actual submission/teardown regressions for the first-launch Vulkan crash, and keeps Doctor from telling a stable AMD VA-API/SHM user to switch to Auto with a promised fallback (#628)
- Repins native PipeWire session audio when the stream omits its PID by resolving its owning client, while preserving session markers, unrelated desktop audio, and the no-default-sink-claim setting (#629)
- Recognises hosts with a Steam Game Mode session (SteamOS, Bazzite deck images, CachyOS handheld edition, other gamescope-session hosts). `--setup-host` says why Polaris goes offline when the host leaves Desktop Mode and prints the headless-boot command, `/api/stats/system` reports `game_mode_host` with Game Mode-aware boot readiness and display-session guidance, and the console names a running Game Mode session instead of asking for a desktop restart. New handhelds guide with the Game Mode validation recipe (#626)
- Adds the experimental multiseat worker foundation (default off and unwired in production), a maintained offline system-extension assembler with locked inputs, a read-only Bazzite host observer for local acceptance runs, and steadier Doctor CI fixtures (#640, #645, #646)
- Keeps exactly `Polaris-arch-x86_64.pkg.tar.zst`, `Polaris-fedora44-x86_64.rpm`, `Polaris-steamos3.8-x86_64.pkg.tar.zst`, and `Polaris-ubuntu24.04-x86_64.deb` as the official package assets

## v1.4.4 - 2026-09-06

A packaging and setup update matched with Nova v1.4.4. The application menu entry starts the same Polaris service that autostart and headless boot use, and a privileged setup run no longer mistakes root's own device access for a ready desktop account. Existing configurations and paired devices remain valid.

- Starts the packaged user service instead of a second process. A desktop launch used to make the running service instance exit, and nothing brought it back once that window was quit or the session ended, which left a host that had been streaming fine with no Polaris until the next login. The menu entry, autostart, and headless boot now all point at the one service
- Stops a privileged `--setup-host` run from treating root's own access to `/dev/uinput` and `/dev/uhid` as proof that the desktop account is ready, so a user still missing the input group is reported instead of passed
- Adds a fail-closed Bazzite validation receipt checker that binds candidate bytes, source identity, image and driver identity, SELinux results, and physical hardware results, and runs it before release artifacts are bound
- Keeps exactly `Polaris-arch-x86_64.pkg.tar.zst`, `Polaris-fedora44-x86_64.rpm`, `Polaris-steamos3.8-x86_64.pkg.tar.zst`, and `Polaris-ubuntu24.04-x86_64.deb` as the official package assets

## v1.4.3 - 2026-09-05

A diagnostics and packaging update matched with Nova v1.4.3. Doctor names the gamescope session helper Polaris will run, the console and Nova get a coded answer when an artwork search fails, and partial configuration writes merge instead of rewriting the file. The standalone system extension initially shipped with this release and was withdrawn on September 5, 2026 because it did not include the runtime dependencies required by Bazzite. Existing configurations and paired devices remain valid.

- Shows a Gamescope Session Helper card in Doctor & Support on Linux hosts configured for `gamescope_stream`, naming the launcher Polaris will run, a stale copy shadowing it on PATH, and a launcher or runtime library installed from a different checkout
- Falls back to the bundled `polaris-gamescope-session` reference copy when no launcher is installed beside the binary or on PATH, so AppImage and build-tree hosts can start private sessions, and adds a shell test that exercises the gamescope stack installer
- Adds `PATCH /api/config`, which merges a partial write onto the existing configuration instead of rewriting the file from the request body the way `POST` does, and logs how many existing keys a `POST` left out
- Names the cause when an artwork search fails: the Nova-facing candidate search and the console cover search now answer with a stable code for a missing SteamGridDB key, a rejected key, rate limiting, or an unreachable provider instead of a bare status or an empty result
- Names the field when explicit launch fields are rejected, including the value seen, so a comma-decimal `fps` or a lock flag without its prerequisite no longer reads as "must be complete and within supported bounds"
- Tells the console when the installed Polaris package is newer than the running process, which is what a package upgrade without a service restart looks like
- Withdraws `Polaris-sysext-x86_64.raw`; do not use cached copies. Bazzite remains supported through the Fedora 44 RPM and `rpm-ostree`
- Keeps exactly `Polaris-arch-x86_64.pkg.tar.zst`, `Polaris-fedora44-x86_64.rpm`, `Polaris-steamos3.8-x86_64.pkg.tar.zst`, and `Polaris-ubuntu24.04-x86_64.deb` as the official package assets

## v1.4.2 - 2026-09-04

A stability and diagnostics update matched with Nova v1.4.2. Polaris lets a capable Nova client choose the encoder for a single game, closes a Linux Vulkan Video crash at disconnect, keeps SteamOS's gamescope file capability from breaking private streams, and stops stale helper installs from being debugged as Polaris bugs. Existing configurations and paired devices remain valid.

- Fixes a Linux Vulkan Video crash at client disconnect by closing FFmpeg's codec-owned picture views before releasing Polaris's converter resources, and records bounded teardown phase markers for field verification
- Advertises the encoder backends compiled into the host and lets a capable Nova client choose one for a single game without rewriting `polaris.conf`. Among per-game choices, Auto is the only fallback policy; an explicit backend is live-probed strictly, bound to the deterministic launch envelope, reported in session status, and restored to the host default at teardown. Persisted host choices retain their existing fallback behavior, except Vulkan which remains strict
- Keeps harmless low-latency LAN RTT jitter from reducing the Auto Safe bitrate, and keeps a clean Auto Safe recovery informational in Doctor while confirmed media loss still warns
- Makes machine-facing decimal parsing and formatting locale-independent across `/optimize`, display planning, launch profiles, compositor arguments, and telemetry, so a host running under a comma-decimal locale can launch again, and keeps GTK tray initialization from changing Polaris's numeric semantics
- Starts the private nested gamescope compositor with `no_new_privs`, so the `cap_sys_nice` file capability SteamOS and Arch ship on gamescope can no longer hide `/proc` ownership from the same-user checks that prove which compositor owns the stream; desktop Game Mode keeps its capability
- Runtime-masks the idle compositor unit only where one exists, repairs a leaked runtime mask on the idempotent stop path, and classifies the scripts/install layout of an idle unit with the host portal as `host-portal` instead of refusing it as inconsistent, so standalone packages and manual installs no longer wedge after a failed start
- Skips the private portal rebind on hosts without a private portal unit instead of polling an absent bus for eight seconds and logging a warning that read like a failure
- Resolves `polaris-gamescope-session` beside the Polaris binary before PATH, ships reference copies of the helper modules, and reports at launch when the launcher in use is shadowed by a stale copy or was installed from a different checkout
- Captures a labwc startup client's exit status and a bounded, redacted stderr tail when no private-session window appears, and records bounded per-session evidence for encoded frames that exceed the four-block FEC protection envelope; both stay informational in Doctor unless corroborating media-loss or pacing evidence exists
- Keeps exactly `Polaris-arch-x86_64.pkg.tar.zst`, `Polaris-fedora44-x86_64.rpm`, `Polaris-steamos3.8-x86_64.pkg.tar.zst`, and `Polaris-ubuntu24.04-x86_64.deb` as the official release assets

## v1.4.1 - 2026-09-03

A matched performance, access, and Linux workflow update for Nova v1.4.1. Polaris adds guarded experimental Vulkan Video for supported Linux DRM/KMS paths, memory-only guest pairing, Hyprland Desktop Takeover, and more precise Doctor and capture evidence. Existing configurations remain valid, and automatic encoder selection falls back when the exact Vulkan requirements are not met.

- Adds memory-only guest pairing for Nova QR and Manual PIN clients, with explicit access controls and automatic revocation after the device's final stream disconnect or a Polaris restart
- Adds an explicit Hyprland Desktop Takeover mode that creates a client-sized virtual output, moves the live workspaces onto it, blanks the original displays with DPMS, and restores the exact workspace layout before removing the virtual output on final disconnect
- Adds an experimental Linux Vulkan Video encoder for H.264 and HEVC across DRM/KMS, wlroots, and Portal capture; Auto promotes it only on a compatible AMD private-stream route with an exact live-frame safety probe and VA-API fallback, while an explicit Vulkan choice stays strict and AV1 remains disabled until the bundled FFmpeg path passes Vulkan validation
- Keeps Vulkan image imports and cursor overlays safe across asynchronous submissions with per-slot fences and descriptor sets, and exposes low-latency CBR tuning plus explicit KMS setup guidance in Settings
- Pins the prepared FFmpeg bundle carrying Vulkan queued-picture teardown and missing encode-queue error fixes, preventing capability probes and short sessions from leaking image views or opening a broken encoder
- Separates fresh-install Welcome setup from upgrade and reinstall sign-in across every supported distro guide, preserves existing host state by default, routes hosts with stored credentials away from the first-run wizard, and surfaces the real credential persistence error instead of a generic internal-server message
- Makes `Game Control` the default for every newly paired Nova or Moonlight-compatible client, providing the browse, launch, and input permissions needed to play without granting clipboard, file-transfer, or server-command access; renames the old non-launching `Standard Access` label to `Browse & Watch`, while leaving every existing device's saved permissions unchanged
- Shows the host cursor by default for new or unset configurations so Moonlight-compatible clients retain a usable pointer, including on DRM/KMS capture where the hardware cursor uses a separate plane; preserves explicit disabled settings, Nova's per-session coordination, and the runtime toggle
- Preserves write-only SteamGridDB, AI, and legacy API credentials when Settings or Quick Controls saves an otherwise complete redacted configuration; clearing a stored key now requires its explicit clear action
- Keeps deterministic Doctor output as the source of truth while allowing a configured provider to explain its redacted evidence; OpenAI subscription mode now invokes the signed-in Codex CLI through a private, bounded explanation-only workspace, and provider failure remains an informational `deterministic-fallback`
- Starts imported Flatpak Heroic titles through the launcher's normal visible cold-start protocol path instead of hiding the only actionable launcher feedback; exact older commands generated by Polaris migrate in place without changing UUIDs, artwork, profiles, prep commands, or custom fields
- Keeps transient stream startup work from becoming a frame-pacing verdict by collecting six complete video telemetry windows and requiring two consecutive warning observations; Doctor reports the incomplete window as unknown and retains its read-only pacing action
- Grades encoder time against the active stream's real FPS budget, keeps a measured-healthy SHM compatibility path informational instead of inventing a 60 FPS recovery, avoids recommending a GPU-native mode that already fell back, and points an AMD Private Stream explicitly pinned to VA-API toward Auto's Vulkan live probe with VA-API fallback
- Reports missing private-session managed-window evidence as inconclusive for fullscreen and XWayland surfaces instead of claiming that a working stream is empty or rendered on the host desktop
- Carries Heroic's recorded platform and Wine or Proton runtime into imported GOG and Epic titles, so a successful import launches through the runtime the player selected instead of discarding that per-game choice
- Says when client keyboard and mouse seat isolation cannot take effect by reading back the seat marker on each virtual input device and warning when the host input backend dropped it
- Names the exact wlroots connector selected for capture even when its human-readable description is blank, and preserves the regression where a requested `POLARIS-HEADLESS-*` output must never fall back to physical monitor zero
- Updates the web build lockfile to patched `@humanfs/node` and `postcss-selector-parser` releases, with `npm audit` reporting no known vulnerabilities

- Reworks the Video/Audio settings tab into mode, quality, and display cards that show live host state, adds `GET /api/settings/metadata` so the console knows each field's source, sync state, and last writer, and tells host defaults apart from the values a paired device overrides
- Gives Doctor & Support, Devices, System & Updates, and Security the shared console grammar: read-only status tiles, one button vocabulary, an AI panel that reports its real readiness, a previous-run banner that separates a crash from a deliberate stop, Session Snapshot rows that name the capture path and the last writer, and a per-device view of the host settings a client overrides
- Adds Sign out to the sidebar and the command palette, and a Clear history action on both Mission Control session lists backed by `POST /api/ai/history/clear`, which also empties the AI optimizer's stored session outcomes
- Moves the AI settings tab onto the same grammar with a guided provider setup and a readiness sentence, and gives the General, Input, Network, Advanced, and Files tabs localized headings with a pointer into the per-tab reference
- Moves the console's inline explanations into the documentation: new Play with Moonlight, Pair and manage devices, Add and edit apps, and Mission Control guides, a field reference for every settings tab in the configuration guide, and every (i) hint removed from the console in favour of one docs link per page and one-sentence inline descriptions
- Keeps exactly `Polaris-arch-x86_64.pkg.tar.zst`, `Polaris-fedora44-x86_64.rpm`, `Polaris-steamos3.8-x86_64.pkg.tar.zst`, and `Polaris-ubuntu24.04-x86_64.deb` as the official release assets

## v1.4.0 - 2026-09-01

A matched feature release for Nova v1.4.0. Doctor turns measured stream evidence into a clear explanation and, only when the evidence supports it, a reversible same-stream fix. Launch fields come from deterministic presets with field-level provenance, while history and AI remain unable to silently change a launch or inject a game-process limiter.

- Reports frame-pacing Watch evidence under the compatibility reason code `frame_pacing`, without contradictory Stable state or unsupported network/bitrate blame; static and duplicate-only content is not treated as a pacing fault without source-cadence evidence
- Removes history, recovery, and AI launch overlays; the legacy `apply_recovery_profile_next_launch` action is disabled, old recovery records are deprecated, non-applicable, and cancellable, and old apply/verify calls fail as `unsupported_deprecated`
- Resolves `auto`, `quality`, `high_fps`, and `stability` deterministically and returns source, reason code, lock, and normalization provenance for every resolved launch field, including separate width, height, and FPS provenance for mixed `high_fps` profiles
- Advertises the deterministic resolved-profile contract so Nova v1.4.0 refuses older Polaris launch policy rather than failing open to legacy history or AI settings
- Keeps topology exclusively under explicit app/client display semantics and stops synthesizing MangoHud, DXVK, or VKD3D frame limiters for game processes
- Binds optimize results to the canonical app UUID or ID and exact host-default, mirror, or private topology choice, advertises the versioned topology-assertion contract, and revalidates the complete deterministic profile before both fresh launch and resume
- Keeps Auto Fix only for same-stream bitrate changes with measured verification, conditional controller ownership, and automatic rollback that never overwrites a newer user/client bitrate; pacing uses Recheck or manual guidance
- Coordinates Doctor with Auto Safe: while the deterministic adaptive controller owns an active bitrate correction or recovery, Doctor explains the issue and offers a read-only Recheck instead of racing it with a stale second mutation
- Keeps the exact rollback target fixed until the encoder acknowledges it, then resumes the prior adaptive policy; verified actions return terminal copy instead of leaving clients to reuse an in-progress measurement message
- Ingests HUD-independent raw media counters from the authenticated active owner and exact stream generation, derives confirmed loss on the host, rejects stale coverage gaps, and enables acknowledged live bitrate reconfiguration for the Linux FFmpeg/NVENC path
- Binds live Doctor and paired bitrate/adaptive mutations to the exact app-session token and stream generation, retains idempotent terminal results for that whole generation, and restores Doctor's temporary target before accepting a newer adaptive-policy choice
- Gives Nova and the Polaris web UI the same typed Doctor success, conflict, and rollback-unconfirmed response contract, preventing a failed safety check from being presented as a successful fix
- Serializes paused-session expiry with launch and resume admission so an accepted reconnect cancels its timer before the lifecycle gate is released, while an expired timer cannot terminate the newly resumed game or admit media after teardown
- Adds disabled-by-default Doctor v2 shadow evidence and a separate authenticated, private, one-dimension trial contract; records expire after a 24-hour lifetime, every trial is one-shot, and actions remain hidden until dedicated acceptance enables them
- Keeps Steam Input manual and read-only without changing VDF files, Steam state, live streams, or launch policy
- Launches imported Heroic GOG and Epic titles through the matching native or Flatpak install using Heroic's current protocol, rejects browser-tampered runner/install metadata, deduplicates current and legacy command forms, and narrowly migrates Heroic entries generated by older Polaris releases
- Keeps built-in utility entries such as Virtual Display on their shipped host artwork instead of automatically matching an unrelated SteamGridDB game, and retires the stale automatic cache without removing an explicit Artwork Studio selection
- Clarifies Settings navigation, Linux launch modes, and capture paths around player impact; Headless Dongle remains a host-wide choice, planned modes stay visibly non-selectable, and backend details remain available without leading the decision
- Prevents wrapped nested Gamescope teardown from entering the affected 3.16 Vulkan destructor by keeping a session-owned primary child alive after exact-session Steam exits, then freezing and killing the exact marked private group; verifies whole-group kernel stop state first and positively drains separately grouped or leaderless private-session members while the keeper retains cleanup authority
- Refuses PipeWire DMA-BUF frames when the running package has no matching encoder importer; CUDA-disabled NVIDIA packages fall back to SHM/CPU capture before the first unusable GPU-only frame can reach the encoder
- Forwards non-cage detached Steam shutdown through Steam's no-bootstrap remote client, preventing a vanished listener from starting a replacement client while preserving retry authority when generation cleanup is incomplete
- Restores distro-package Gamescope sessions to their empty compositor baseline without requiring Nix-only services, and retains the exact recovery claim when safe cleanup cannot be proven
- Restricts AI and Codex CLI output to typed explanatory text that cannot define settings, actions, confidence overrides, or launch policy; subscription `deterministic-fallback` remains informational and quiet
- Retains the GCC 16, Ubuntu snapshot, exact release-source, sanitizer, Arch, public-hygiene, and CodeQL gates from the protected release base
- Keeps exactly `Polaris-arch-x86_64.pkg.tar.zst`, `Polaris-fedora44-x86_64.rpm`, `Polaris-steamos3.8-x86_64.pkg.tar.zst`, and `Polaris-ubuntu24.04-x86_64.deb` as the official release assets

## v1.3.13 - 2026-08-22

A Linux runtime reliability and configuration patch. Polaris now stops the exact Steam app workload before asking the private Steam client to exit, keeps nested compositor teardown serialized and generation-owned, restores several capture and encoder lifecycle invariants, and lets the AI Optimizer clear a stored API key through the same strict validation contract used by the rest of Settings.

- Quiesces the exact `SteamLaunch AppId=<id>` lineage, including token-stripped descendants, before requesting full private-client shutdown; requires the pinned Steam game-process stop event plus a bounded settle, and uses exact pidfd `SIGKILL` rather than entering Steam's crashing destructor when proof is incomplete
- Prevents the observed Depot Download HTTP teardown assertion by separating game removal, recording and AutoCloud exit work from global Steam client shutdown
- Serializes nested Gamescope stop transitions, preserves exact-generation compositor ownership, and sizes nested sessions from the final negotiated render geometry instead of imposing a standalone 4K120 fallback
- Releases only the EGL context a teardown thread actually bound, reprobes a missing deferred cage encoder before launch, and retires the initial GPU-native conversion object without racing active capture
- Detects Steam Input settings that can claim Polaris's isolated virtual controller, keeps the finding after a stream ends, deduplicates aliased Steam profile roots, and offers one guarded Doctor action instead of mutating settings silently
- Redacts private-session paths from public logs and keeps CI native-build classification, sanitizer coverage, package construction, `npm audit --audit-level=high`, and snapshot dependency handling fail-closed
- Accepts canonical boolean spellings without changing unrelated configuration parsing and explicitly allows a typed `clear_ai_api_key` operation while unsupported keys remain rejected
- Carries forward v1.3.12's reviewed Boost 1.92.0-1 Arch package contract, exact versioned Boost SONAME dependencies, package ELF/dependency verification, and current rolling Arch installation gate
- Keeps exactly `Polaris-arch-x86_64.pkg.tar.zst`, `Polaris-fedora44-x86_64.rpm`, `Polaris-steamos3.8-x86_64.pkg.tar.zst`, and `Polaris-ubuntu24.04-x86_64.deb` as the official release assets

## v1.3.12 - 2026-08-22

An Arch packaging compatibility hotfix. Polaris runtime and protocol behavior remain the v1.3.11 line; this release repairs the published package contract that allowed a Boost 1.91-linked binary to install on a rolling system that already provided Boost 1.92.

- Rebuilds the official Arch package against reviewed Boost 1.92.0-1 inputs while keeping the immutable package snapshot and the current rolling Arch observation as separate gates
- Declares the five linked Boost providers as exact versioned SONAME dependencies, including `libboost_locale.so=1.92.0-64`, so a future incompatible Boost transition fails during package resolution instead of at process launch
- Inspects the finished package's ELF `NEEDED` entries and requires every Boost SONAME to have a matching package dependency
- Installs the exact finished package against current rolling Arch, requires `ldd` to report zero unresolved libraries, and launches `polaris --version` before release publication can proceed
- Contains no Polaris runtime-code, protocol, configuration, or Nova client change; existing v1.3.11 configuration and Nova v1.3.7 pairing remain compatible
- Keeps exactly `Polaris-arch-x86_64.pkg.tar.zst`, `Polaris-fedora44-x86_64.rpm`, `Polaris-steamos3.8-x86_64.pkg.tar.zst`, and `Polaris-ubuntu24.04-x86_64.deb` as the official release assets

## v1.3.11 - 2026-08-19

A support, private-runtime recovery, display-truth, and reproducibility patch. Polaris can now preserve the evidence around crashes and silent failures, accept a bounded report from an authenticated paired client, recover private Steam and owned Gamescope reconnects, find Flatpak Heroic and Lutris libraries, keep PipeWire VAAPI capture on the safe SHM path by default, and stop describing requested display state as applied until the compositor reports it back.

- Reports the effective Private Stream path instead of only the configured choice, so a fallback or pending relaunch is visible in status and support evidence
- Finds Heroic and Lutris libraries in both native and Flatpak homes, emits the matching launch command, deduplicates the two sources, and validates launcher-controlled identifiers before placing them in a command
- Lets `linux_stream_mode = headless_dongle` auto-detect and configure its display topology even when display auto-management was initially disabled; this path was validated on a real 4K dummy-plug host with panel blanking and teardown restoration
- Publishes `session_overridable` in the mode catalog, keeping topology-swapping modes valid as host defaults while telling clients they cannot select them for one session
- Verifies Hyprland mode changes from compositor read-back, tries the Hyprland 0.56-compatible fallback when the first command reports success without applying, and reports requested versus actual geometry if neither form lands
- Records abnormal termination and actions that reported success without taking effect, then carries them into the redacted support bundle and pre-filled issue handoff
- Accepts a size- and rate-bounded client report only from its authenticated paired-client certificate and stores it beside host evidence for the next bundle
- Redacts credential names across separated, camel-case, run-together, quoted, structured, numeric, and Web UI `session_id` forms while keeping ordinary labels and numeric diagnostics readable; shared references and `Map`, `Set`, `Date`, and `Error` contents are preserved without weakening cycle handling
- Normalizes one quoting layer around trusted-subnet CIDRs, rejects an empty pairing identifier before session creation, and logs the stored identifier rather than the moved-from request value without claiming the separate VoidLink stall fixed
- Marks only compositor-private Steam with `POLARIS_PRIVATE_SESSION=1`, so that exact workload cannot be mistaken for desktop Steam and block a reconnect while missing or unreadable provenance remains fail-closed
- Ships `polaris-gamescope-session` and its shared runtime library in all four Linux package families with Bash dependencies and executable package receipts
- Finalizes the immutable runtime chosen by each launch generation, drains only Gamescope authority owned by Polaris, and reclaims only the proven-owned `gamescope-0` / `gamescope-0-ei` socket pair while ambiguous cleanup remains retryable and fail-closed
- Warns when a client HDR request reaches a final live SDR stream, outside encoder probes and after final colorspace selection, naming the black-video/working-audio symptom and immediate SDR recovery without changing protocol behavior
- Keeps PipeWire VAAPI capture on SHM by default for local Gamescope/KWin graphs and portal-remoted streams. CUDA DMA-BUF is unchanged; exact `POLARIS_PORTAL_DMABUF=1` is an operator opt-in for a host that has already proved that route, while unset, malformed, and exact `0` values remain on SHM
- Adds the public papi-ux Matrix Space to the README and System > Resources so community chat is available beside the existing docs, source, releases, and Discussions links
- Runs every sanitizer suite the repository defines, including the five audio, input, network, pairing, and video suites that had still been omitted after the first CI expansion
- Pins the Arch build container and package repositories to the immutable `2026/08/17` archive snapshot, removing live mirror database/package-pool skew from release builds
- Pins sanitizer and Ubuntu APT resolution plus the DEB smoke to snapshot `20260818T000000Z`, isolated from runner sources and stale indexes, with partial updates and exceeded deadlines failing closed
- Keeps `npm audit --audit-level=high` mandatory
- Retains exactly `Polaris-arch-x86_64.pkg.tar.zst`, `Polaris-fedora44-x86_64.rpm`, `Polaris-steamos3.8-x86_64.pkg.tar.zst`, and `Polaris-ubuntu24.04-x86_64.deb` as the official release assets
- Keeps the evidence limits explicit: the maintainer host is KWin rather than Hyprland, native/Flatpak discovery is contract-tested without a live Flatpak launcher install, Nova's user-facing report action opens Android's share sheet and does not yet automatically post to the paired-host endpoint, the known 4K dummy-plug SHM capture ceiling remains performance follow-up, and the affected RX 7800 XT has not physically tested this exact safe-default candidate. This release contains the stall by defaulting VAAPI to SHM; it does not claim the underlying DMA-BUF stall is fixed

## v1.3.10 - 2026-08-16

An install, launch, and crash-containment patch: SteamOS 3.8 becomes installable, nested Steam sessions start again after a v1.3.9 regression, VAAPI private-headless capture returns to the stable SHM path after a v1.3.9 crash report, private high-refresh capture holds its output rate, HDR advertisement returns on capable Mesa hosts, and Doctor stops reporting values the encoder never applied.

- Removes the `labwc` dependency from the SteamOS 3.8 package. Polaris links nothing from labwc, but declaring it pulled in wlroots0.19, which pins `libdisplay-info.so.2` and forced a downgrade of the `libdisplay-info` 0.3.0 that SteamOS runs KWin, Mesa, and Vulkan on, so no SteamOS install could complete. labwc is now an optional dependency and the Private Stream paths report it as missing rather than taking the desktop down
- Documents the pacman keyring bootstrap that SteamOS installs require. SteamOS ships without an initialized keyring, so the first transaction that downloads a dependency failed before installing anything; the SteamOS guide now runs `pacman-key --init` and `pacman-key --populate` while the root is writable, and explains which stream paths work on a Steam Deck
- Starts nested Steam sessions again. v1.3.9 bounded preparation commands by the app's exit-timeout, which defaults to five seconds, while the nested Gamescope helper needs up to about forty seconds to bring up a compositor, so every launch through that path was terminated mid-startup and returned a 503, on the HDR path as well as the SDR one. Nested startup now has its own 120-second budget and nested teardown its own 30-second budget, both reporting helper diagnostics to the Polaris service journal instead of failing silently. Steam games and Steam Big Picture now take the nested session for SDR clients as well as HDR, keeping the streamed picture and controller focus under one compositor, and the unused Nix `injectApps` option is removed rather than advertising a no-op
- Contains the VAAPI private-headless DMA-BUF regression reported after upgrading to v1.3.9 by restoring the conservative system-memory route for every VAAPI capture path, including buffers exported with `DRM_FORMAT_MOD_LINEAR`; affected hosts report `vaapi_headless_dmabuf_disabled_for_stability` with `capture_transport=shm` and `frame_residency=cpu`, while CUDA/NVENC GPU-native capture is unchanged
- Probes VAAPI HEVC Main10 with a real 10-bit P010 input surface instead of pairing the Main10 profile with an 8-bit surface, so capable Mesa hosts stop failing the capability probe and suppressing HDR advertisement; profile selection now follows the actual input format across Main, Main10, and RExt, and live-session fallback stays separate from capability detection
- Paces private-compositor screencopy capture from the compositor's own frame callbacks instead of placing a second fixed timer in front of it, so a private high-refresh output no longer settles at a capture source below its own refresh. Direct desktop capture stays fixed-interval to preserve client-rate limiting, and output refresh, capture-source FPS, encoded FPS, and capture pacing are now reported as separate values
- Reports only adaptive bitrate targets the encoder actually applied. A rejected runtime update no longer walks an internal VAAPI target down to the 2000 kbps floor while encoding at the session bitrate, live adaptive control is enabled only for encoders that support runtime updates, and Doctor evidence tracks the bitrate in real use
- Separates Doctor's backend detection from configuration readiness, states that Private Stream does not require the Virtual Display path, gives backend-specific configuration guidance, filters expected errors only inside the explicitly safe encoder-probe window, and reports target interval error and target FPS gap separately from network jitter
- Keeps `npm audit --audit-level=high` mandatory
- Builds the Nix `polaris-stream` package in CI for the first time. The job had never passed on any release: its checkout did not request git submodules, so `third-party/` arrived empty and the build died during configure
- Retains exactly `Polaris-arch-x86_64.pkg.tar.zst`, `Polaris-fedora44-x86_64.rpm`, `Polaris-steamos3.8-x86_64.pkg.tar.zst`, and `Polaris-ubuntu24.04-x86_64.deb` as the official release assets
- Records the field gates this release does not close: the SteamOS install fix is reasoned from the released artifact and Valve's package repositories rather than run on a Steam Deck, SteamOS Game Mode remains uncertified, and the VAAPI containment still needs the affected #367 host to confirm the SHM markers and absence of a new coredump; GPU-native VAAPI performance remains follow-up work in #409; and the private high-refresh pacing fix was measured on a host that does not reproduce #434, where it raised encoded cadence from roughly 116 to 120 FPS against a 120 Hz output, so the reporting host has still not confirmed it

## v1.3.9 - 2026-08-15

A Linux reliability and security patch for private-stream capture, compositor ownership, high-refresh cadence, and hostile-input boundaries.

- Enables VAAPI GPU-native capture only for the private headless ext-image-copy route when the captured DMA-BUF is explicitly `DRM_FORMAT_MOD_LINEAR`; tiled, invalid, missing, windowed-private, and direct-monitor modifiers remain on the SHM fallback, and Doctor preserves the exact fallback reason
- Makes capability-enabled Polaris work with `xdg-desktop-portal` by dropping capabilities before worker threads start and restoring ordinary same-user `/proc` access; explicit DRM/KMS capture retains its required capability on a separate process start
- Accepts capability-enabled owned Gamescope generations, warns when unsupported nested Gamescope WSI can hide a blocking dialog, and prevents owned Gamescope/Xwayland descendants from retaining Polaris listener sockets after host exit
- Creates and owns only an exact process-scoped Hyprland virtual output, verifies it before use, and fails closed instead of silently capturing a physical display
- Preserves high-refresh private-stream cadence, exposes launches that never attach, sees override-redirect windows during attach, and bounds preparation commands without releasing lifecycle ownership early
- Reapplies an explicit same-mode session choice when deterministic runtime, capture, or display companion state has drifted, while retaining the normalized no-op and teardown restoration paths
- Hardens Wayland frame ownership, VAAPI DRM PRIME descriptors, KMS render descriptors, portal/capture shutdown, session environment snapshots, and exact-generation cleanup boundaries
- Validates every client launch key, peer-declared control length, Steam app id, artwork URL/redirect hop, pairing PIN claim, and Doctor mutation boundary before use
- Keeps secondary-client telemetry while preventing duplicate control-channel network-risk samples
- Keeps `npm audit --audit-level=high` mandatory
- Retains exactly `Polaris-arch-x86_64.pkg.tar.zst`, `Polaris-fedora44-x86_64.rpm`, `Polaris-steamos3.8-x86_64.pkg.tar.zst`, and `Polaris-ubuntu24.04-x86_64.deb` as the official release assets
- Records the remaining field gates without treating CI as hardware proof: linear VAAPI headless capture still needs affected AMD 4K validation, Hyprland virtual-display ownership and same-mode session normalization need affected-host confirmation, and the supported Gamescope Stream route needs an end-to-end portal retest

## v1.3.8 - 2026-08-12

A safer private-stream daily driver: true-headless GPU-native capture, session-only launch choices, exact process ownership, an evidence-gated Doctor, bounded logs, benchmark controls, and a rebuilt web console.

- Enables a true-headless Vulkan/ext-image-copy path with a prefetched initialization frame
- Accepts a validated session-only `streamMode` launch override, re-evaluates capture sources around that session, reports display fallback explicitly, and leaves the persisted host default untouched; matching client support is versioned separately in Nova `v1.3.6`
- Owns detached-only workloads through exact PIDFD identity before detaching, signals and reaps only the captured session generation, stops retained private compositors safely, recaptures demonstrably transient `/proc` races to bounded quiescence while persistent or ambiguous attribution remains fail-closed, and hardens portal startup/cancellation and restore-token handling
- Exposes evidence-gated Doctor actions to recheck, perform one guarded bitrate reduction, restore a history-safe profile gradually, verify live telemetry, and Undo through the web console; matching Nova controls are versioned and released independently
- Caps runtime diagnostics at an 8 MiB active file plus one 8 MiB backup, bounds console/file queues, preserves record-time timestamps, and exposes an authenticated binary-safe tail API with a bounded browser view and truthful truncation state
- Adds authenticated bounded benchmark-run controls and T0-T2 host-stage evidence while keeping benchmark mode explicitly gated
- Rebuilds Mission Control around one status hero, one live strip, the Doctor, a safer preview, and five Nova-aligned themes
- Hardens render-node/GPU pairing, VAAPI-safe device selection, resume refresh restoration, HDR/YUV444 capability probes, virtual-display capture routing, and launch/resume status responses
- Records the bounded Retroid Pocket 6 release smoke of the exact source commit tagged as `v1.3.8`: true-headless `HEADLESS-1` capture, changing frames, session-only stream mode, durable Doctor apply/verify/Undo, exact-generation teardown, and clean restoration
- Keeps the remaining field-proof limits visible: the reporter's AMD 4K60 scenario and host-virtual-display route still need current-`v1.3.8` end-to-end confirmation, and SteamOS remains an experimental Desktop Mode package
- Keeps `npm audit --audit-level=high` mandatory
- Retains exactly `Polaris-arch-x86_64.pkg.tar.zst`, `Polaris-fedora44-x86_64.rpm`, `Polaris-steamos3.8-x86_64.pkg.tar.zst`, and `Polaris-ubuntu24.04-x86_64.deb` as the official release assets

## v1.3.7 - 2026-08-07

A use-after-free in VAAPI DMA-BUF capture that AMD hosts on DRM/KMS have been running, and CI that finally builds the nix packaging it patches.

- Fixes a use-after-free at the VAAPI DMA-BUF import boundary: the VRAM converter destroyed its imported surface before importing the replacement, while an in-flight conversion could still be using it. Reachable on DRM/KMS capture and the non-cage wlroots VRAM path, which is what AMD hosts have been running
- Fails closed on an invalid surface or texture selection rather than converting it, and closes duplicated DMA-BUF descriptors once ownership transfers
- Keeps the gamescope-polaris patch stack and the packaged compositor in step, so the `+polhdr2` stamp a session negotiates against is one a build proved
- Checks the vendored patch stacks on every push and builds the nix packages in CI, so a patch that cannot apply fails there rather than on a host
- Keeps `npm audit --audit-level=high` mandatory
- Retains exactly `Polaris-arch-x86_64.pkg.tar.zst`, `Polaris-fedora44-x86_64.rpm`, `Polaris-steamos3.8-x86_64.pkg.tar.zst`, and `Polaris-ubuntu24.04-x86_64.deb` as the official release assets

## v1.3.6 - 2026-08-07

Client-facing fixes for Nova, host setup advice that works on ostree systems, and gamescope session and HDR capture hardening.

- Prints the input-group command that works on ostree hosts, where the group lives in `/usr/lib/group` and `usermod -aG input` cannot find it; Bazzite gets `ujust add-user-to-input-group`
- Reports what the artwork resolve endpoint actually did, which Nova requires and no shipped build had ever sent, so library artwork update reported the host as unsupported
- Serves `platform` and `runtime` on library entries from the Lutris runner recorded at import, and only where the runner determines them
- Lets a manual artwork match decide which game a completion estimate is for, without falling back to the Steam app id that made the wrong estimate confident
- Records the fields Polaris serves to Nova in `docs/nova-contract.json`, derived from the source that serves them, and serves `vaapi_vendor` so a crash report names the driver generation
- Recovers gamescope session teardown from a dead nested marker, a non-leader attach, and an incomplete attach generation that refused later launches until restart
- Negotiates PipeWire capture formats against what the stream encodes, so 10-bit PQ cannot feed an SDR encode
- Claims the stream sink as the session default while streaming, and releases that claim only from the session that took it
- Keeps `npm audit --audit-level=high` mandatory
- Retains exactly `Polaris-arch-x86_64.pkg.tar.zst`, `Polaris-fedora44-x86_64.rpm`, `Polaris-steamos3.8-x86_64.pkg.tar.zst`, and `Polaris-ubuntu24.04-x86_64.deb` as the official release assets

## v1.3.5 - 2026-08-06

Package-update safety, Linux host integration owned by the package, and library playtime and completion estimates.

- Writes each mutable-distro download to the exact package filename with `wget --output-document`, preventing a pre-existing file from redirecting the new payload to `.1` or `.2` while a stale unsuffixed package is installed
- Makes Fedora, Arch, and Ubuntu update commands short-circuit after download, package-install, `sudo -H polaris --setup-host`, or restart failures
- Adds executable regression coverage for failed download, install, setup-host, and successful command paths across all three mutable package families
- Documents the v1.3.4 bootstrap caveat and provides exact-output commands for the first upgrade to v1.3.5
- Installs the udev rules and modules-load configuration as package files under `/usr/lib`, so the package manager owns them and removes them on uninstall
- Retires an unmodified `/etc` copy from an older install that would otherwise shadow the packaged rules, and keeps an edited copy with a warning naming the file in effect
- Lets `--setup-host` exit without root when the package already provides everything and the virtual input nodes are usable
- Adds a `polaris-debug` package to the Arch and SteamOS builds so `coredumpctl info polaris` yields a real backtrace
- Closes a `systemd-inhibit` process leaked on every session, and keeps a private session's virtual keyboard and mouse out of the desktop session logged in at the machine
- Warns at startup when seat isolation is enabled and the account Polaris runs as is not in the `input` group, which otherwise leaves the isolated devices unopenable by Polaris and by the streamed game
- Warns when `back_button_timeout` is shorter than the 100ms Home press it emulates, since the setting is milliseconds and a value like `2` turns nearly every Back/Select press into Home
- Reports the playtime Steam and Lutris already record on disk, and serves completion estimates from a local dataset first, with `beat_times_lookup` controlling the How Long To Beat fallback; both are announced through `/polaris/v1/capabilities` so clients can adopt them explicitly
- Adds a transactional custom artwork workflow with an authenticated resolver, bounded downloads, and atomic caching
- Surfaces per-app environment variables in the web UI
- Releases the host loopback when a session turns host audio off, instead of leaving an earlier session's loopback loaded for the life of the process
- Applies the session's requested resolution and refresh when preparing the streaming display
- Keeps `npm audit --audit-level=high` mandatory and clears the advisories that were failing every web build
- Retains exactly `Polaris-arch-x86_64.pkg.tar.zst`, `Polaris-fedora44-x86_64.rpm`, `Polaris-steamos3.8-x86_64.pkg.tar.zst`, and `Polaris-ubuntu24.04-x86_64.deb` as the official release assets

## v1.3.4 - 2026-07-31

Patch release adding a dedicated SteamOS 3.8 package lane and tightening Linux package, path, setup, and import safety.

- Added fail-closed packaged binary path validation with explicit source-prefix remapping and retained validation receipts
- Added secure Bazzite support for the `/home` to `var/home` layout without broad canonicalization
- Dispatched setup-host early and standardized public host-integration commands on `sudo -H polaris --setup-host`
- Made ImageMagick discovery locale-safe during Steam cover import
- Added a dedicated SteamOS 3.8 x86_64 package built against Valve's versioned repositories, with failure-safe installation and Desktop Mode package and startup validation only
- Kept physical Steam Deck gameplay, Game Mode, OLED 90 Hz, suspend and resume, and update persistence outside the certified support claim pending hardware evidence
- Kept `npm audit --audit-level=high` mandatory and the forbidden `webtransport-go v0.10.0` dependency absent
- Standardized the official release on exactly `Polaris-arch-x86_64.pkg.tar.zst`, `Polaris-fedora44-x86_64.rpm`, `Polaris-steamos3.8-x86_64.pkg.tar.zst`, and `Polaris-ubuntu24.04-x86_64.deb`

## v1.3.3 - 2026-07-30

Patch release focused on configuration-save hygiene, controller boundaries, Linux recovery guidance, and Nix session reliability.

- Stripped response-only runtime, stream-path, credential-presence, and virtual-display metadata before configuration saves so valid v1.3.2 settings edits no longer fail backend validation
- Kept display-planner presets idempotent across repeated selection and stale dongle-discovery responses
- Made tray URL launching locale-safe on Linux desktops
- Rebound preallocated gamepad controller feedback after device reuse so rumble and related output follow the active client
- Added default-disabled client-gamepad seat isolation with distinct virtual-controller identities and explicit Linux seat-policy limits
- Documented how Bazzite users can restore Sunshine after testing or uninstalling Polaris
- Kept Nix-composed idle/session scripts ShellCheck-clean and removed temporary authority files after failed atomic runtime publication
- Retained the exact release assets `Polaris-arch-x86_64.pkg.tar.zst`, `Polaris-fedora44-x86_64.rpm`, and `Polaris-ubuntu24.04-x86_64.deb`; Fedora 44 remains the sole Fedora package lane and `npm audit --audit-level=high` remains mandatory

## v1.3.2 - 2026-07-30

Reliability patch focused on stream lifecycle, Linux private-session isolation, reconnect recovery, and truthful host diagnostics.

- Hardened RTSP follow-up control admission, live-session command ownership, session teardown, and serialized PulseAudio operations
- Prevented private-stream controller input from also navigating host Steam Big Picture while preserving normal game input
- Hardened private Steam teardown ownership and bounded interrupted process waits without broadly terminating desktop Steam
- Prevented private-session relaunch races by waiting for the prior Steam singleton to be fully released
- Preserved authenticated web sessions across host restarts and improved recovery from transient host outages
- Tolerated near-target stream FPS so healthy sessions are not mislabeled as degraded
- Exposed clearer Linux GPU probe topology diagnostics for capture-path troubleshooting
- Hardened Dashboard smoke navigation so release checks do not issue duplicate route requests

### Security and release packaging

- Updated Browser Stream to `webtransport-go v0.11.1` and `quic-go v0.60.0`, fixing remote memory exhaustion from unknown capsule buffering (CVE-2026-57497 / GHSA-g35j-m5xg-vh3q)
- Removed vulnerable, unnecessary web fixture-server dependencies and added `npm audit --audit-level=high` as a permanent CI gate
- Standardized the official release on exactly `Polaris-arch-x86_64.pkg.tar.zst`, `Polaris-fedora44-x86_64.rpm`, and `Polaris-ubuntu24.04-x86_64.deb`; Fedora 42/43 remain historical rather than current package lanes
- Added explicit Arch `vulkan-headers` / `vulkan-icd-loader` and Fedora `vulkan-loader-devel` package requirements
- Cleared GCC 15 warning-as-error blockers in Browser Stream setup, dormant preview diagnostics, and Linux display-topology helpers so exact-tag package validation builds cleanly

### Linux stream modes / private runtime foundation
- Add first-class `linux_stream_mode` and `linux_private_runtime` config (Private Stream, Host Virtual Display, Mirror Desktop, GPU-native preference, Gamescope Stream, Headless Dongle).
- Keep legacy `headless_mode` / `linux_use_cage_compositor` / `linux_prefer_gpu_native_capture` as a compatibility mapping; UI and client-settings write both.
- Centralize mode resolve/apply/labels in `stream_display_policy`; path availability probes `gamescope` on PATH (and dongle outputs at apply).
- Introduce `stream_runtime` interface with labwc and gamescope adapters so process session start does not hard-code cage forever.
- Add `stream_path` registry (runtime × capture × topology) with reserved slots for community EVDI/Family Mode paths; honest `runtime_backend` for portal/host/gamescope/labwc.
- Document the path plugin contract in `docs/stream-paths.md`.
- Enable **Headless Dongle** path (`headless_dongle`): privacy/extended swap via kscreen-doctor (`display_topology`, `headless_swap_mode`); DRM sysfs connector discovery + `/api/linux/display-outputs` auto-suggest.
- Enable **Gamescope Stream** ownership: attach idle `gamescope-0` (start `polaris-gamescope-idle` if needed) or spawn owned headless; wrap app launches into that runtime; never use `gamescope-1` for portal.
- Harden portal/PipeWire capture: disconnect under loop lock; keep restore_token with invalidate+retry on SelectSources failure; wait for `AvailableCursorModes` ≠ 0; shared ownership so release cannot UAF negotiate/capture waiters.
- Solid-base stop path: Moonlight `/cancel` responds before nested teardown; owner cancel ignores stale sessiontoken (case-insensitive UUID); Browser Stream signals shutdown, **releases portal/PipeWire**, then joins capture (bounded) **before** pidfd-killing gamescope/labwc; `terminate_impl` and WebUI disconnect share the same prepare path.
- Harden Gamescope orphan recovery and nested teardown with generation-pinned socket reclamation, shared shell/C++ ownership locking, atomic session credentials, exact private-SID/pidfd cleanup, and fail-closed portal/idle rebinding.
- Dashboard preview tries labwc, gamescope-0/1, host Wayland (grim), then spectacle — works across stream paths.
- Web UI: selectable path cards write full config (including dongle outputs and gamescope/portal capture).
- SB-5 mode-neutral Steam apps (issue #5): migration v9 + load-time normalize unwrap `polaris-gamescope-session` hardwires to `steam-appid` + detached `rungameid`; gamescope path applies attach X11 env (no host Wayland) via `stream_runtime::wrap_cmd` / process. Optional Steam Big Picture may keep nested WSI shell.

## v1.3.1 - 2026-07-12

Security and pairing-state patch focused on current cryptography dependencies, durable client authorization, and clearer paired-device history.

- Updated the Browser Stream helper's Go cryptography and supporting modules, clearing the associated Dependabot alerts
- Added localized Added and Last seen values for paired clients while keeping unknown timestamps truthful for legacy records
- Hardened canonical X.509 client identity, revocation, duplicate-state validation, and authenticated request-time authorization snapshots
- Hardened paired-client persistence with private, cross-process atomic state replacement
- Improved paired-client controls so failed mutations remain visible instead of reporting false success in the web console

## v1.3.0 - 2026-07-11

Feature release focused on self-service stream diagnostics, safer release visibility, display planning, and more resilient Linux capture startup.

- Added a manual Update Center with release metadata, package guidance, and a visible update call to action in the web console
- Added deterministic Polaris Doctor diagnostics and privacy-safe support reports for host readiness, active streams, and post-session troubleshooting
- Added optional AI Doctor explanations that translate deterministic findings without replacing the local-first diagnostic source of truth
- Added native network-path probes for route, latency, packet-loss, and reachability evidence in support workflows
- Added native controller, isolation, and haptics diagnostics so input-path failures can be separated from client or game behavior
- Added a display resolution planner that explains requested, host, capture, and output-mode compatibility before launch
- Expanded Mission Control and Troubleshooting self-tests, support bundles, and issue-draft generation with clearer remediation steps
- Improved Linux desktop capture startup by self-healing stale Wayland, display, and session-bus environment values
- Hardened headless DMA-BUF capture so conversion failures fall back cleanly instead of leaving private streams stranded
- Clarified NVIDIA, AMD/VAAPI, GPU-native, and fallback guidance across the public setup and troubleshooting docs

## v1.2.1 - 2026-07-10

Patch release focused on CachyOS/Arch Settings reliability, Linux audio/capture diagnostics, and safer Moonlight-compatible host troubleshooting.

- Fixed Settings saves being blocked by an internal SteamGridDB clear-key flag, allowing unrelated Network and trusted-subnet changes to save normally
- Improved Settings pending-change handling so cancelled SteamGridDB key clears no longer reappear as phantom unsaved edits
- Added clearer backend error details for failed Settings saves so support can identify rejected config keys instead of treating every failure like a filesystem permission issue
- Improved PipeWire audio overrun diagnostics so stream support bundles and logs better explain audio-path failures during launch/connect attempts
- Clarified GPU-native Stream relaunch/fallback reporting for Linux hosts, including AMD/VAAPI SHM fallback messaging and vendor-neutral capture diagnostics
- Hardened Linux private/windowed compositor capture policy so cage/labwc runtime probes happen against the intended streaming runtime instead of a missing display context
- Refreshed public docs, screenshots, and install guidance for Moonlight-compatible users arriving through Fedora, Arch/CachyOS, Ubuntu, and Bazzite paths

## v1.2.0 - 2026-07-03

Feature release focused on Nova-ready private/headless streaming, Portable Chrome cockpit polish, safer launch contracts, Linux input/capture hardening, and broader package coverage.

- Added the Portable Chrome web theme with a dimmer Moonlight-grey early-2000s retro-futurist skin, stronger chrome panel depth, restrained green status accents, and generic theme-toggle cycling across every registered skin
- Improved npm run smoke:web so release smoke gates can target live Polaris or built static web assets, check hashed JS/CSS assets plus the unauthenticated login page, and report a clear preflight when the live HTTPS server is not running
- Added a guided AI Auto Quality optimizer setup checklist with clearer provider/auth/runtime cards and actionable draft test feedback
- Polished release accessibility/mobile readiness with named icon controls, live status regions, trapped confirmation-dialog focus, and non-sticky handheld review bars
- Polished Mission Control live-session hierarchy with a stronger top summary for stream quality, latency, FPS, loss, bitrate, capture path, and runtime mode plus collapsible secondary live panels
- Added a sticky Library import staging summary and review drawer with source counts, per-game removal, clear-all staging, and already-imported confirmation
- Reduced idle web console polling pressure by deduplicating overlapping system/stream stats fetches and backing off transient fallback failures
- Added a Settings pending-changes review drawer with safe before/after values, save/apply impact labels, jump links, and per-setting reset controls
- Added confirmation dialogs and async toast feedback for host-affecting web actions such as disconnecting clients, recovery controls, stale display cleanup, and restart-sensitive quick toggles
- Hardened Linux lock-screen dismissal so a failed loginctl unlock-session attempt continues through other graphical user sessions before falling back to loginctl unlock-sessions
- Added Polaris v1 client/session surfaces for Nova: client settings advertisement, session status/stop integration, stream event queueing, and paired-client launch/input permission hardening
- Hardened private/headless launch policy around desktop Steam, mirror-desktop intent, strict gamepad isolation, host virtual-gamepad metadata, and headless bwrap setup
- Improved NVIDIA/Linux capture contracts with CUDA/GPU-native capability checks, DMA-BUF fallback diagnostics, virtual display output preservation, and headless VAAPI capture reinitialization
- Added openSUSE Tumbleweed build coverage and refreshed package/release workflows for the current Fedora, Ubuntu, and Arch asset line

## v1.1.0

Feature release focused on the Polaris web console, Library workflows, safer pairing defaults, and NVENC split-frame hardening.

- Polished Mission Control degraded-state handling and Library management flows so active sessions, imports, and app editing are easier to scan and manage
- Renamed Auto Quality UI surfaces toward clearer stream-profile language
- Added a server-authoritative `Game Control` pairing access preset for QR/OTP and manual PIN pairing, granting list/view/launch plus input permissions without clipboard, file transfer, or server-command access
- Labeled paired clients with the exact Game Control permission mask as `Game Control` instead of `Custom Access`
- Hardened NVENC split-frame defaults by explicitly passing FFmpeg's disabled split-frame value when split-frame encoding is disabled
- Improved Linux lock-screen dismissal so Polaris falls back from a systemd manager session to the graphical login session before running `loginctl unlock-session`
- Added web, pairing, and video regression coverage for the new access preset and split-frame default behavior

## v1.0.18

Hotfix release focused on keeping cached AI launch profiles from forcing capable clients back to 720p.

- Bounded cached AI display-mode optimization by the explicit client request so Shield, Retroid, and Android TV launches that request 1080p keep a 1080p headless compositor
- Preserved history-safe recovery behavior so confirmed recovery profiles can still lower resolution or FPS when a recent session needs it
- Smoke-tested a Shield direct Steam launch with Nova `v1.0.10`, confirming the client request, Polaris-selected mode, labwc headless runtime, and Android decoder all used `1920x1080x60`

## v1.0.17

Hotfix release focused on session lifecycle cleanup after client End and terminate flows.

- Cleared stale paused/resumable session state when an app is explicitly terminated after the last stream client disconnects
- Emitted a terminal `stream_ended` lifecycle event from the terminate cleanup path so Nova can remove stale Active Session/Resume UI
- Made the session shutdown-request flag thread-safe between HTTPS controls and stream cleanup
- Added regression coverage for paused app termination, connected-client guards, duplicate idle suppression, and streaming cleanup handoff

## v1.0.16

Stability hotfix release focused on client certificate verification during reconnect and disconnect flows.

- Fixed a crash in HTTPS client certificate verification by giving each verification request its own OpenSSL `X509_STORE_CTX`
- Protected paired-client certificate state while concurrent HTTPS threads verify Nova/Moonlight clients
- Added regression coverage for concurrent certificate verification against the pairing certificate chain
- Rebuilt local master with CUDA enabled and smoke-tested a Retroid Pocket 6 direct Steam launch through headless labwc, DMA-BUF GPU capture, CUDA conversion, and NVENC
- Confirmed the direct Retroid launch path stayed clear of inherited MangoHud and cleaned up the isolated session without a new coredump

## v1.0.15

Hotfix release focused on keeping MangoHud out of Linux headless stream runtimes unless a game explicitly opts in.

- Suppressed inherited and session-pacing MangoHud injection for direct Steam game launches inside the headless cage compositor
- Kept explicit per-game MangoHud support available for direct game launches while continuing to block MangoHud for Steam Big Picture sessions
- Cleared `MANGOHUD_CONFIG` from the isolated `labwc` and XWayland runtime so compositor/helper processes do not inherit stale FPS-cap configuration
- Added policy coverage for direct headless cage launches and Steam Big Picture suppression
- Smoke-tested a direct Retroid Pocket 6 launch under a forced parent `MANGOHUD=1` environment and verified stream child processes did not retain `MANGOHUD*`

## v1.0.14

Patch release focused on Steam launch reliability, encoder/runtime polish, and safer Linux capture setup.

- Improved Steam library launch behavior, including direct Steam launch mode and non-default Steam library discovery
- Added NVIDIA NVENC split-frame encoding support, prepared FFmpeg wiring, configuration validation, and user-facing docs
- Improved Auto Quality and Adaptive Bitrate behavior so paired-client bitrate, recovery profiles, and clamp edge cases are handled more safely
- Added AMD GPU telemetry support and clearer dashboard handling for optional vendor-specific metrics
- Improved Linux unlock fallback, session cleanup, AMD headless DMA-BUF handling, and runtime diagnostics
- Added safe local development cleanup tooling with script coverage and building-guide documentation
- Hardened display selection so capture setup handles empty display lists without clamping against an invalid range

## v1.0.13

Patch release focused on AI Auto Quality, Nova coordination, and Linux stream pacing diagnostics.

- Added richer Nova/Polaris settings sync so launch optimization, applied stream settings, presentation state, adaptive bitrate status, and optimizer health are visible across both sides
- Merged adaptive bitrate behavior into the AI Auto Quality path so recovery decisions can consider network pressure, host frame pacing, encode pressure, and session history together
- Improved AI optimizer feedback handling so short low-confidence sessions do not incorrectly relax safe FPS caps or poison game profiles
- Added safer history-based recovery profiles, including FPS fallback behavior and clearer host-render-limited session grading
- Improved Linux headless stream reporting for DMA-BUF capture, CUDA conversion, encoder target, frame residency, and SHM/CPU fallback reasons
- Added resumable disconnect handling and cleanup improvements for Steam and isolated cage sessions
- Expanded optimizer, adaptive bitrate, stream stats, process migration, and web UI coverage for the new Auto Quality flow

## v1.0.12

Patch release focused on corrected Fedora/Bazzite NVIDIA release assets.

- Rebuilt Fedora 42, Fedora 43, and Fedora 44 release RPMs with CUDA enabled so NVIDIA/NVENC hosts can use the validated GPU-native upload path
- Added release validation that fails Fedora RPM packaging if a tagged release reports `Build features: cuda=disabled`
- Normalized the Fedora CUDA toolkit header patching flow for CUDA 13.2 headers and Fedora 42/43/44 release builds
- Fixed release dispatch packaging dependencies and Arch release validation so patch-release asset rebuilds are repeatable
- Kept the v1.0.11 Browser Stream and Linux runtime diagnostics behavior otherwise unchanged

## v1.0.11

Patch release focused on Browser Stream validation and Linux stream-runtime polish.

- Added experimental Browser Stream using WebTransport and WebCodecs, with `/browser-stream` routing and `/webrtc` compatibility aliases
- Added the Polaris-launched WebTransport helper, browser session API, WebCodecs playback, and browser keyboard, pointer, wheel, and touch input routing
- Added Browser Stream UI modes for Game Mode, in-game expansion, pop-out streaming, stream profiles, latency statistics, and unsupported-browser messaging
- Improved Linux stream runtime diagnostics, stream display policy reporting, and GPU-native/headless capture path explanations
- Improved Linux launcher integration, labwc refresh-rate handling, headless preview diagnostics, and stream cleanup behavior
- Fixed Browser Stream close handling so the helper, transport, cage runtime, and launched Steam game are cleaned up together
- Fixed Steam handoff after Browser Stream cleanup so Nova/Moonlight launches are not blocked by stale Steam child processes
- Fixed isolated Linux audio routing so game audio streams that move back to the host sink are returned to the Polaris virtual stream sink
- Added isolated Linux process cleanup for Steam-launched children that escape the direct app process group
- Fixed SHM capture color handling for reported wlgrab pixel formats and expanded unit coverage for the copy path
- Tightened HDR metadata gating, web config save behavior, and Browser Stream route/config/status test coverage

## v1.0.10

Patch release focused on Linux streaming diagnostics and host-session isolation.

- Gate true HDR streaming on display HDR metadata instead of client dynamic-range requests alone
- Add Linux true HDR diagnostics to logs, session status, and support data
- Document the KMS/DRM HDR validation path and current headless labwc SDR behavior
- Fixed Linux shader runtime path packaging so packaged builds can find shader assets correctly
- Isolated Linux headless audio routing so Polaris can capture its virtual stream sink without leaving the host desktop default sink redirected
- Added troubleshooting notes for Linux headless audio routing and HDR metadata validation

## v1.0.9

Patch release focused on Linux headless color correctness and support clarity.

- Fixed AMD/Mesa true-headless SHM color channel handling for reported 3bpp and 4bpp formats
- Prevented the first-run welcome wizard from staying on `Saving...` when browser-side credential saving fails
- Clarified Headless Stream vs Desktop Display behavior on Linux
- Clarified current Linux HDR/Main10 limits and the recommended SDR VAAPI validation path
- Documented that Polaris can be installed alongside Sunshine, but both hosts should not run on the same default GameStream ports at the same time
- Clarified that Moonlight is not inherently capped to 60 FPS; Polaris respects the FPS explicitly requested by the client

## v1.0.8

Patch release focused on Bazzite headless stream validation and host-session isolation.

- Fixed Linux EVDI virtual display output detection when Polaris opens a pre-created EVDI DRM card
- Documented the Bazzite EVDI `initial_device_count=1` setup path for virtual display validation
- Replaced the Bazzite service override heredoc with a `systemctl --user edit --stdin` command and documented the validated headless labwc success markers
- Clarified the recommended Bazzite Headless Stream optimization, expected SHM/RAM capture warnings, and host-input isolation success markers
- Routed headless labwc virtual input through the labwc socket and blocked host uinput fallback when the headless runtime is active
- Cleared host `DISPLAY` from cage-launched app and Steam follow-up commands so launched processes stay inside the stream runtime

## v1.0.7

Patch release focused on the first-run credential wizard.

- Documented the Bazzite composefs workaround for KMS capture: copy Polaris to `/usr/local/bin/polaris-kms`, apply `setcap` there, and run the user service from that writable copy
- Prevented the first-run credential wizard from staying on `Saving...` forever when the browser-side password request fails

## v1.0.6

Patch release focused on first-run Bazzite setup clarity and web credential routing.

- Redirect first-run `/login` and `/recover` visits to the welcome wizard when no web credentials exist
- Clarified first-run setup URLs in the README and Bazzite guide
- Updated the Bazzite guide to run `sudo polaris --setup-host --enable-kms` for the DRM/KMS capture path

## v1.0.5

Patch release focused on cleaner Bazzite/Fedora 44 packaging and headless runtime dependency coverage.

- Added the Linux headless runtime helpers to package dependencies: `labwc`, `wlr-randr`, Xwayland, and `xdpyinfo`/`x11-utils`
- Avoided GPU DMA-BUF capture when the build lacks a matching GPU upload path, preventing invalid CPU frame conversion in headless labwc sessions
- Added Fedora 44 RPM release assets for Bazzite 44 and Fedora 44 users
- Simplified the Bazzite install guide around one matching Fedora RPM layered through `rpm-ostree`

## v1.0.4

Patch release focused on Bazzite tester feedback and credential recovery.

Highlights:

- Fixed BGR0 CPU-frame conversion fallback by inferring packed row stride when capture reports `row_pitch = 0`
- Prevented headless `labwc` fallback paths from failing encode conversion with `src_stride=0`
- Updated the Bazzite guide with `labwc`/`wlr-randr` layering, Desktop Mode-first validation, and known log-message guidance
- Marked Bazzite and Ubuntu package paths as extremely experimental tester paths until broader real-hardware validation is complete
- Clarified web credential recovery: run `polaris --creds` as the same user, restart Polaris afterwards, and avoid shell-confusing placeholder commands

## v1.0.3

Highlights:

- Added an experimental Bazzite install path using the Fedora RPM through `rpm-ostree`
- Added a Bazzite validation checklist for desktop mode, gamemode, GPU, pairing, and headless behavior
- Added Ubuntu 24.04 DEB packaging: `Polaris-ubuntu24.04-x86_64.deb`
- Added an Ubuntu install guide with package, source-build fallback, and validation notes
- Polaris config saves now stay isolated from legacy Sunshine config paths

## v1.0.2

Patch release focused on validated Linux release packages.

Highlights:

- Fedora 42 and Fedora 43 RPMs now build with package-style install paths under `/usr`
- Fedora RPM smoke tests install the generated RPM, verify the packaged binary, and check shared-library resolution
- Fedora 43 is now part of the official release asset validation matrix
- Arch package validation now checks the package against the current distro Boost runtime before release upload
- Public install docs were refreshed for Fedora 43 and current Arch package dependency behavior

## v1.0.1

Patch release focused on dual-distro packaging, Linux runtime hardening, and public web-console polish.

Highlights:

- Arch joins Fedora as a first-class GitHub release package target, with refreshed `v1.0.1` assets for both distro paths
- Headless `labwc` startup, preview routing, and Mission Control preview-source labeling are improved
- Mission Control charting is split out and the web shell is hardened against local self-signed HTTPS chunk-load failures
- The web console now pauses polling and live telemetry while hidden, reducing idle browser and host load
- Browser smoke coverage now checks the key public routes against a live Polaris instance
- Trusted Pair diagnostics and trusted-subnet matching are clearer, including IPv6 support
- Client-requested display modes now cap AI/session optimization upshifts instead of being silently exceeded
- Control-shell AI cache handling is less noisy for Steam UI and desktop-style sessions

## v1.0.0

First public Polaris release.

Highlights:

- Linux-first host with a dedicated streaming compositor path
- Web UI for Mission Control, library management, pairing, settings, security, and troubleshooting
- Trusted Pair, QR pairing, and manual PIN pairing flows
- Live session preview, runtime telemetry, diagnostics, and quick controls
- Steam, Lutris, and Heroic library import flows
- Nova-aware launch modes, watch mode, and richer session-state integration
- Adaptive bitrate, AI optimizer support, and per-title tuning

## Release assets

Current official public assets:

- `Polaris-fedora44-x86_64.rpm`
- `Polaris-ubuntu24.04-x86_64.deb`
- `Polaris-arch-x86_64.pkg.tar.zst`
