// The first-run Marketplace's suggestions (#743). A browse that asks for launcher presence comes back with
// launcher_presence ("native" or "flatpak") on a first-party game source offer whose launcher the host
// found. That hint only explains a suggestion: installing, granting, discovering and importing each wait
// for the player's own press. The console also requires bytes that inspect verified, so a community copy
// or a separately authored mirror with a familiar ID is never suggested.
import { installationLabel } from './marketplace-capability.js'

const PRESENCE = ['native', 'flatpak']
const storageKey = 'polaris.marketplace.v1.not-now'
let volatile = []

// The host's hint for a packaged Polaris Catalog source offer, or '' for anything else. The packaged catalog
// names itself on browse and inspect alike; an owner-configured mirror without that name keeps its card
// under Browse All but never inherits a suggestion, even for the same bytes.
export function launcherHint(row) {
  if (!row || row.kind !== 'source' || !polarisCatalog(row) || !PRESENCE.includes(row.launcher_presence)) return ''
  return row.launcher_presence
}

// The packaged first-party catalog names itself; owner-configured repositories keep their own wording.
export const polarisCatalog = row => row?.origin === 'repository' && row.repository_kind === 'polaris'

// Remembered between reads by exact bytes and catalog, so a Plugin Repositories readback without the hint keeps it.
export const presenceKey = row => `${row?.repository_kind}:${row?.id}@${row?.digest}`

export function presenceMark(row) {
  const hint = launcherHint(row)
  return hint ? `Launcher found on this PC · ${installationLabel(hint)}` : ''
}

// Not Now, and uninstalling a suggested source, are the player's answer for this browser. Nothing is
// written to the host; the offer stays under Browse All.
function readStored() {
  try {
    const value = JSON.parse(localStorage.getItem(storageKey) || '[]')
    return Array.isArray(value) ? value.filter(id => typeof id === 'string') : []
  } catch { return volatile }
}
export function declinedSuggestions() {
  return new Set(readStored())
}
export function declineSuggestion(id) {
  const ids = [...new Set([...readStored(), id])]
  try { localStorage.setItem(storageKey, JSON.stringify(ids)) } catch { volatile = ids }
  return new Set(ids)
}
