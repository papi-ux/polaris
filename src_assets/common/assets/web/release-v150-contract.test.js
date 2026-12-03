import { existsSync, readFileSync } from 'node:fs'
import { join } from 'node:path'
import { describe, expect, it } from 'vitest'

const read = (path) => readFileSync(join(process.cwd(), path), 'utf8')

const currentNotes = () => read('docs/release-notes/v1.5.0.md')

const section = (notes, heading, next) => {
  const start = notes.indexOf(heading)
  const end = notes.indexOf(next, start)
  expect(start).toBeGreaterThanOrEqual(0)
  expect(end).toBeGreaterThan(start)
  return notes.slice(start, end)
}

const expectedAssets = [
  'Polaris-arch-x86_64.pkg.tar.zst',
  'Polaris-fedora44-x86_64.rpm',
  'Polaris-fedora45-x86_64.rpm',
  'Polaris-steamos3.8-x86_64.pkg.tar.zst',
  'Polaris-steamos3.9-x86_64.pkg.tar.zst',
  'Polaris-ubuntu24.04-x86_64.deb',
].sort()

const debugAssets = [
  'Polaris-debug-arch-x86_64.pkg.tar.zst',
  'Polaris-debug-steamos3.8-x86_64.pkg.tar.zst',
  'Polaris-debug-steamos3.9-x86_64.pkg.tar.zst',
]

const assetsOn = (line) => (line.match(/`Polaris-[^`]+`/g) || []).map((name) => name.slice(1, -1))

// The release job refuses a tag whose finalized assets lack one of these binaries.
const requiredBinaryAssets = () => {
  const workflow = read('.github/workflows/build.yml')
  const start = workflow.indexOf('required_binary_assets=(')
  expect(start).toBeGreaterThanOrEqual(0)
  const list = workflow.slice(workflow.indexOf('(', start) + 1, workflow.indexOf(')', start))
  return list.trim().split(/\s+/).sort()
}

describe('v1.5.0 release contract', () => {
  // These four are what the source says it builds, not what the last release was. Two of them are
  // only read during a package build, so a mismatch surfaces as a failed SteamOS job rather than as
  // a failed test, which is why they are pinned here where a local run sees them. They moved here
  // from the v1.4.13 contract when 1.4.14 opened, and followed the release when it was renumbered 1.5.0 at beta.2.
  it('pins the version every packaging surface agrees on', () => {
    expect(read('CMakeLists.txt')).toContain('project(Polaris VERSION 1.5.0.1\n')
    expect(read('docs/benchmark-control-openapi.json')).toContain('"collector_version": "1.5.0"')
    expect(read('packaging/linux/SteamOS/namcap-reviewed-warnings.txt')).toContain(
      'usr/bin/polaris-1.5.0.1',
    )
    expect(read('scripts/ci/build-steamos-package.sh')).toContain('EXPECTED_PKGVER="${BUILD_VERSION}${POLARIS_PRERELEASE_LABEL}-1"')
  })

  // The release workflow refuses a tag whose notes file is missing or empty, and a beta reads the
  // notes of the release it precedes, so this file has to exist from the moment the version opens.
  it('has curated notes a beta can publish', () => {
    const notes = currentNotes()
    expect(notes.split('\n')[0]).toBe('# Polaris v1.5.0')
    expect(notes.trim().length).toBeGreaterThan(0)
  })

  it('ships exactly the six supported packages and installs them from this tag', () => {
    const notes = currentNotes()
    for (const asset of expectedAssets) {
      expect(notes).toContain(asset)
      expect(notes).toContain(
        `https://github.com/papi-ux/polaris/releases/download/v1.5.0/${asset}`,
      )
    }
    const assetsLine = notes.split('\n').find((line) => line.startsWith('**Assets:**'))
    expect(assetsLine).toBeDefined()
    for (const asset of expectedAssets) {
      expect(assetsLine).toContain(asset)
    }
  })

  it('offers the capture helper for every distro, and the debug packages Arch and SteamOS ship', () => {
    // A release asset is the only way to install the helper on SteamOS and Ubuntu, which have no
    // package repository. The debug packages have shipped since 1.4.13, whose notes never said so.
    const notes = currentNotes()
    for (const asset of expectedAssets) {
      expect(notes).toContain(asset.replace('Polaris-', 'Polaris-kms-'))
    }
    const debugLine = notes.split('\n').find((line) => line.startsWith('**Debug symbols'))
    expect(debugLine).toBeDefined()
    for (const asset of debugAssets) {
      expect(debugLine).toContain(asset)
    }
  })

  // Containment alone lets a release row go missing unseen, which is how the SteamOS 3.9 package was
  // built for a while before these notes named it. The three asset lines name exactly the binaries
  // the release job requires.
  it('names exactly the fifteen binaries the release job requires, each once', () => {
    const lines = currentNotes().split('\n')
    const lineFor = (prefix) => {
      const line = lines.find((candidate) => candidate.startsWith(prefix))
      expect(line).toBeDefined()
      return line
    }
    const named = ['**Assets:**', '**DRM/KMS capture', '**Debug symbols'].flatMap((prefix) => assetsOn(lineFor(prefix)))
    expect(named).toHaveLength(15)
    expect(new Set(named).size).toBe(named.length)
    expect([...named].sort()).toEqual(requiredBinaryAssets())
    expect(assetsOn(lineFor('**Assets:**')).sort()).toEqual(expectedAssets)
    expect(assetsOn(lineFor('**Debug symbols')).sort()).toEqual([...debugAssets].sort())
  })

  // The betas published these notes with the template's beta line in them. The stable tag publishes
  // them again as they stand, so the line is out now, in any wording
  // scripts/check-stable-release-notes.py knows, and the notes say nothing about a release that
  // does not exist yet.
  it('carries nothing the template wrote for beta testers', () => {
    const template = read('docs/release-notes/TEMPLATE.md')
    const lines = template.split('\n').filter((line) => line.includes('X.Y.Z is in beta'))
    expect(lines).toHaveLength(1)
    const betaLine = lines[0].replace('X.Y.Z', '1.5.0').replace(/ \(Beta notes only[^)]*\)$/, '')
    const notes = currentNotes()
    expect(notes.split('\n')).not.toContain(betaLine)
    expect(notes).not.toMatch(/\bwhile\s+1\.5\.0\s+is\s+(?:still\s+)?in\s+beta\b/i)
    expect(notes).not.toMatch(/the\s+prerelease\s+you\s+are\s+reading/i)
    expect(notes).not.toMatch(/does\s+not\s+exist\s+yet/i)
    expect(notes).not.toContain('This is 1.5.0-beta.2')
  })

  // Nova ships on its own schedule, and nothing at tag time can show that a Nova release named
  // here is out, which is how the 1.4.13 notes came to claim a pair that was not.
  it('never calls the release matched with a Nova release', () => {
    const notes = currentNotes()
    expect(notes).not.toMatch(/matched\s+(?:(?:with|to)\s+)?nova/i)
    expect(notes).not.toMatch(/matching\s+nova\s+(?:release|version|v?\d)/i)
    expect(notes).not.toMatch(/matched\s+pair/i)
  })

  // Moonlight users read the release page too, and Play Setup is a Nova screen they do not have.
  it('sends no reader to a screen only Nova has', () => {
    expect(currentNotes()).not.toContain('Play Setup')
  })

  // Each of these changes what a host does for someone who changed nothing, so each has to be in
  // the heads up, with the setting that brings the old behaviour back where there is one.
  it('names in the heads up what changes under someone who updates', () => {
    const headsUp = currentNotes().slice(currentNotes().indexOf('**Heads up'))
    for (const fact of [
      'On AMD, Auto now tries Vulkan Video first on Gamescope Stream through the portal',
      'It costs AV1 and HDR there, and a client that picked AV1 fails as it starts when its ' +
        'launch switches into Gamescope Stream from another mode.',
      '`encoder = vaapi` or `av1_mode = 2` keeps VA-API.',
      '`capture = kwin` now captures through the portal, and `capture = drm` through KMS.',
      '`adaptive_bitrate_max` limits nothing now.',
      'move a cap you relied on to `max_bitrate`, which now caps live changes too.',
      'A live bitrate set by hand turns Live Tuning off for that stream only',
      '`polaris-kms` needs its exact Polaris: install both files in one command.',
      // 1.4.13 built the Polaris binary without LTO in every package, not only on Arch and
      // SteamOS: the IPO switch meant for the vendored PyroWave trees was set in the scope
      // that creates the polaris target.
      'Every package builds Polaris with link time optimisation again, as before 1.4.13.',
    ]) {
      expect(headsUp).toContain(fact)
    }
  })

  // 1.4.13 shipped six changes its notes never mentioned. This release is where a reader finds out.
  it('announces the six changes 1.4.13 shipped without a word', () => {
    const carried = section(currentNotes(), '**Shipped in 1.4.13, announced now**', '**Heads up')
    for (const fact of [
      '`100.64.0.0/10`',
      'streaming uses `wan_encryption_mode`',
      'Heroic finds installed Amazon and sideloaded games',
      'report their platform and runtime without a re-import',
      'a Spaces checks section',
      'Mission Control shows running Space sessions',
      'Arch and SteamOS releases carry matching debug packages',
    ]) {
      expect(carried).toContain(fact)
    }
  })

  // Private app close requests are implemented, but an accepted End request is not proof of exit.
  // Host Virtual Display's retained-owner fence does not solve unverified Heroic ownership.
  it('describes private close requests without promising verified Heroic shutdown', () => {
    const notes = currentNotes()
    const visible = notes.replace(/<!--[\s\S]*?-->/g, '')
    expect(visible).not.toContain('PLACEHOLDER')
    expect(visible).not.toContain('Ending a Private Stream quits the app the way a player would')
    if (existsSync(join(process.cwd(), 'src/platform/linux/private_app_stop.h'))) {
      expect(visible).toContain("Private Stream asks the game's owned windows to close before stopping its display")
      expect(visible).toContain('An already-open desktop app is not signalled.')
    }
    expect(visible).toContain('Heroic games on Host Virtual Display still have an unresolved shutdown limitation')
    expect(visible).toContain('An accepted End game request is not proof that the game quit.')
    expect(visible).toContain("this update does not switch an existing host's chosen mode")
  })

  it('describes the live Epic checklist and the observed NVENC fallback', () => {
    const notes = currentNotes()
    expect(notes).toContain('**Epic Private Stream setup** checklist')
    expect(notes).toContain('Prerequisite support is unknown, so a selected title is never labelled ready.')
    expect(notes).toContain('Polaris checks again when you launch.')
    expect(notes).toContain('NVENC is unavailable on this GPU with this build, so video is encoded on the CPU')
    expect(notes).toContain('only for a confirmed NVENC-to-CPU fallback')
  })

  // The native downward trial merged with PR 621, so its config key may be named now; the notes and
  // the changelog have to keep saying it is off by default, set only in the config file, and not yet
  // qualified on devices. Current Nova builds still request no VRR.
  it('keeps the native trial a config-file opt-in and client VRR requests out of the shipped scope', () => {
    const notes = currentNotes()
    // The section is headed `## v1.5.0`, and gains ` - YYYY-MM-DD` on the day it is published.
    const unreleased = read('docs/changelog.md').split(/\n## v1\.5\.0(?: - \d{4}-\d{2}-\d{2})?\n/)[1].split('\n## ')[0]
    expect(notes).toContain('off by default and turned on only by `adaptive_bitrate_native_downward` in `polaris.conf`')
    expect(notes).toContain('full device qualification and any delivery-quality benefit remain unconfirmed')
    expect(unreleased).toContain('off by default: `adaptive_bitrate_native_downward = enabled` is a config-file-only host setting')
    expect(notes).toContain('Current Nova builds do not request VRR.')
    expect(notes).toContain("The host's separate **Allow source-paced VRR (experimental)** opt-in")
    expect(notes).toContain('does not request source-paced VRR from Polaris')
    expect(notes).not.toContain('The host tells a Nova stream what it did with that request')
    expect(unreleased).toContain('Current Nova builds send no VRR request')
    expect(read('README.md')).toContain('current Nova builds send no VRR request')
  })

  it('names the one-time default migration consistently', () => {
    for (const text of [currentNotes(), read('docs/changelog.md'), read('docs/live-tuning.md')]) {
      expect(text).toContain('`live_tuning_on_by_default`')
      expect(text).toContain('`settings_migrations.json`')
    }
    expect(read('docs/live-tuning.md')).toContain('chose Off deliberately before 1.5.0')
  })

  // Every figure is quoted with what it assumes. The PyroWave advice figures are the rows the
  // reference page computes from the model, so the two cannot drift apart unseen.
  it('quotes each number with the conditions it holds under', () => {
    const notes = currentNotes()
    const reference = read('docs/pyrowave-reference.md')
    expect(reference).toContain('| 1920x1080 at 60 fps, 4:2:0 | 101 Mbps | 246 Mbps |')
    expect(reference).toContain('| 1920x1080 at 60 fps, 4:4:4 | 109 Mbps | 298 Mbps |')
    expect(notes).toContain(
      "At 1920x1080 and 60 fps in 4:2:0 that's about 101 Mbps on the device's own screen and 246 " +
        'on a TV or monitor (109 and 298 in 4:4:4), at the default 10% FEC with stereo audio.',
    )
    // The own screen target is calibrated to the Retroid Pocket 6, and the notes quote its row.
    expect(reference).toContain('| 1920x1080 at 120 fps, 4:4:4 | 215 Mbps | 594 Mbps |')
    expect(notes).toContain('looked right at 200 Mbps. The figure there is 215, so 200 reads healthy.')
    // A stream is starved more than a tenth below the figure; the byte budget share no longer makes it so.
    expect(notes).toContain('runs more than a tenth below the lower of those figures')
    expect(notes).not.toContain('80% of its recent frames')
    // Held below the model by the cap or max_bitrate with the budget full, Doctor suggests a smaller
    // picture or HEVC, and where only its 300 holds the stream, a bitrate set by hand. The notes quote
    // the 2160p120 row the reference computes.
    expect(reference).toContain('| 3840x2160 at 120 fps, 4:4:4 | 328 Mbps | 699 Mbps |')
    expect(notes).toContain("as at 3840x2160 and 120 fps in 4:4:4 on the device's own screen")
    expect(notes).toContain("Doctor says so and suggests a lower resolution or frame rate, or HEVC. If only Doctor's 300 stands in the way, it adds that you can set more yourself.")
    expect(notes).not.toContain("It doesn't offer to change the bitrate there.")
    // A live bitrate applies at the encoder, so Doctor names a lower live figure while Live Tuning is on.
    expect(notes).toContain('With Live Tuning on it names the live bitrate instead, a little lower, because a live change skips the FEC and audio.')
    // The host takes up to 500 Mbps by hand and announces it; nothing it recommends goes past 300.
    expect(notes).toContain("Polaris takes a bitrate you set yourself up to 500 Mbps now, up from 300, and tells your client it does. Doctor's raise, and anything else Polaris recommends on its own, still stops at 300.")
    expect(notes).not.toContain('wherever your client sends its own bitrate')
    expect(notes).toContain('NVENC with `nvenc_vbv_increase` at 258% or more no longer overflows its buffer at 500 Mbps.')
    expect(notes).toContain('never past 300 Mbps or your `max_bitrate`')
    // Live Tuning lifts a request below adaptive_bitrate_min to that floor, so Doctor is not the only lift.
    expect(notes).toContain('Live Tuning lifting a request below `adaptive_bitrate_min` (2 Mbps by default) to that floor')
    // Live Tuning is on by default; while it is on Doctor's PyroWave finding is advice
    // to set a bitrate, not the one tap raise.
    expect(notes).toContain('With Live Tuning on (the default from 1.5.0), Doctor says what to set instead.')
    expect(notes).toContain('existing hosts get it once on upgrade.')
    // Adaptive parity is a Linux NVENC host feature for any Nova that reports partly lost frames, not a
    // Nova for Linux feature, and with Live Tuning on by default it is on by default too.
    expect(notes).toContain('With Live Tuning on, a Linux host using NVENC can raise FEC for a Nova stream that reports partly lost frames')
    expect(notes).toContain('Now that Live Tuning is on by default, so is this; other streams keep the FEC you configured.')
    // A tunnel that carries Ethernet, ZeroTier or an OpenVPN tap, still reports its own MAC.
    expect(notes).toContain('another tunnel with no MAC of its own')
    expect(notes).toContain("the TV figure hasn't been checked on a big screen yet, and Doctor's 300 Mbps ceiling may move")
    expect(notes).toContain('host processing latency of 9 ms with Vulkan Video and 16 ms with VA-API')
    expect(notes).toContain('not a new benchmark or an encoder-only measurement')
    expect(notes).toContain('https://github.com/papi-ux/polaris/issues/635')
    expect(notes).toContain('earlier RX 7900 XTX encoder-output tests')
    expect(notes).toContain('not a live game-stream measurement')
    expect(notes).toContain('https://github.com/papi-ux/polaris/pull/785')
    // Doctor's verdict holds over the network judge's window, and its band.
    expect(notes).toContain(
      'It now judges video frame loss and round trip time over the last 20 seconds, calls loss network ' +
        'pressure at 2% and clears it below 1%.',
    )
    expect(notes).toContain('the share of video frames that never arrived whole after FEC.')
    // With Live Tuning on, sustained loss is Live Tuning's to act on: Doctor measures again and takes no
    // bitrate step of its own. The step the betas offered, which turned Live Tuning off, is gone.
    expect(notes).toContain(
      'With Live Tuning on and loss at that level, Doctor measures again and says what Live Tuning found, ' +
        'and takes no bitrate step of its own.',
    )
    expect(notes).not.toContain('Doctor now offers to lower your bitrate one step')
    expect(notes).not.toContain('for the rest of that stream')
    expect(notes).not.toContain("Live Tuning's own loss handling is unchanged in this release.")
    // Live Tuning acts on the loss in each media report by the rule src/live_tuning_policy.h states, and
    // cuts for a queue, not for one high round trip reading.
    const loss = section(currentNotes(), '**Live Tuning, on and acting on lost frames**', '**PyroWave gets the bits it needs**')
    expect(loss).toContain('in two of three reports, each losing 3% of its frames or more')
    expect(loss).toContain('Live Tuning treats a sustained rise in round trip time as queue evidence and lowers the bitrate while checking whether it drains.')
    expect(loss).toContain('Doctor takes no bitrate step of its own for sustained loss.')
    // The final controller's own results stand: its policy tests with the real device replays. The
    // release candidates then ran on a Retroid Pocket 6 over a shaped link (#228, #659), so the notes
    // quote those runs and the bench, name what is still open, and no longer say device runs are to
    // come. Test counts change with every fix, so the notes quote none.
    expect(notes).toContain('Its policy tests pass on this build, including replays of real Retroid Pocket 6 and Steam Deck streams.')
    expect(notes).toContain('Live Tuning\'s loss handling passes 22 of the 26 cases on its replay bench.')
    expect(notes).toContain('On a Retroid Pocket 6 over a shaped link, with Live Tuning on')
    expect(notes).toContain("I'd like to fix both in 1.5.1, but that's not a promise.")
    expect(notes).not.toContain("Runs with this build on a Retroid Pocket 6 and a Steam Deck haven't been done yet.")
    expect(notes).not.toContain('70 Live Tuning policy tests')
    expect(notes).not.toContain('Retroid Pocket 6 and Steam Deck streams under a capped link')
    // A receipt placeholder left in the notes would reach the release page as written.
    expect(notes).not.toContain('[[')
    expect(notes).toContain("A link that shrinks while the client's media reports pause can go unnoticed without fresh congestion evidence")
  })
})
