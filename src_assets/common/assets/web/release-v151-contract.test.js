import { readFileSync } from 'node:fs'
import { join } from 'node:path'
import { describe, expect, it } from 'vitest'

const read = (path) => readFileSync(join(process.cwd(), path), 'utf8')

const currentNotes = () => read('docs/release-notes/v1.5.1.md')

const expectedAssets = [
  'Polaris-arch-x86_64.pkg.tar.zst',
  'Polaris-fedora44-x86_64.rpm',
  'Polaris-fedora45-x86_64.rpm',
  'Polaris-steamos3.8-x86_64.pkg.tar.zst',
  'Polaris-steamos3.9-x86_64.pkg.tar.zst',
  'Polaris-ubuntu24.04-x86_64.deb',
].sort()

// The fenced bash blocks of a Markdown text, each as written.
const bashBlocks = (text) => [...text.matchAll(/```bash\n([\s\S]*?)```/g)].map((match) => match[1])

describe('v1.5.1 release contract', () => {
  // These four are what the source says it builds, not what the last release was. Two of them are
  // only read during a package build, so a mismatch surfaces as a failed SteamOS job rather than as
  // a failed test, which is why they are pinned here where a local run sees them. They moved here
  // from the v1.5.0 contract when 1.5.1 opened.
  it('pins the version every packaging surface agrees on', () => {
    expect(read('CMakeLists.txt')).toContain('project(Polaris VERSION 1.5.1')
    expect(read('docs/benchmark-control-openapi.json')).toContain('"collector_version": "1.5.1"')
    expect(read('packaging/linux/SteamOS/namcap-reviewed-warnings.txt')).toContain(
      'usr/bin/polaris-1.5.1',
    )
    expect(read('scripts/ci/build-steamos-package.sh')).toContain('EXPECTED_PKGVER="1.5.1${POLARIS_PRERELEASE_LABEL}-1"')
  })

  // The release workflow refuses a tag whose notes file is missing or empty, and a prerelease reads
  // the notes of the release it precedes, so this file has to exist from the moment the version opens.
  it('has curated notes a prerelease can publish', () => {
    const notes = currentNotes()
    expect(notes.split('\n')[0]).toBe('# Polaris v1.5.1')
    expect(notes.trim().length).toBeGreaterThan(0)
  })

  it('ships exactly the six supported packages and installs them from this tag', () => {
    const notes = currentNotes()
    for (const asset of expectedAssets) {
      expect(notes).toContain(asset)
      expect(notes).toContain(
        `https://github.com/papi-ux/polaris/releases/download/v1.5.1/${asset}`,
      )
    }
    const assetsLine = notes.split('\n').find((line) => line.startsWith('**Assets:**'))
    expect(assetsLine).toBeDefined()
    for (const asset of expectedAssets) {
      expect(assetsLine).toContain(asset)
    }
  })

  // A host that 1.5.0's --enable-kms left with a polaris-kms line in /etc/group cannot install
  // 1.5.1 until the line is out, so the notes carry the way out by hand. They carry it exactly as
  // the Bazzite guide prints it, so the two cannot drift apart.
  it('gives the rpm-ostree way out exactly as the Bazzite guide prints it', () => {
    const guide = read('docs/bazzite.md')
    const update = guide.slice(guide.indexOf('## Update'), guide.indexOf('## Optional DRM/KMS capture'))
    const wayOut = (text) => bashBlocks(text).filter((block) => block.includes('groupdel polaris-kms'))
    const check = (text) => bashBlocks(text).filter((block) => block.includes("grep '^polaris-kms:' /etc/group"))
    expect(wayOut(update)).toHaveLength(1)
    expect(check(update)).toHaveLength(1)
    expect(wayOut(currentNotes())).toEqual(wayOut(update))
    expect(check(currentNotes())).toEqual(check(update))
    // The membership file comes first, so the account keeps the group once the line goes.
    const lines = wayOut(update)[0].split('\n')
    const file = lines.findIndex((line) => line.includes('/etc/userdb/$USER:polaris-kms.membership'))
    expect(file).toBeGreaterThanOrEqual(0)
    expect(file).toBeLessThan(lines.indexOf('sudo groupdel polaris-kms'))
  })
})
