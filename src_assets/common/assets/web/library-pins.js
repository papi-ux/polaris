// Jump Back In pins. They live in this browser, separately for each host, as a list of game UUIDs.
// Nothing here writes to the host, so the Library's saved order and every saved game field stay as
// they are. This follows Guided Setup's host-scoped browser storage (guided-setup.js).
const prefix = 'polaris.library-pins.v1.host.'
const limit = 64
const volatile = new Map()

export const pinStorageKey = host => prefix + encodeURIComponent(host)

function read(key) {
  try { return localStorage.getItem(key) } catch { return volatile.get(key) ?? null }
}
function write(key, value) {
  try {
    if (value === null) localStorage.removeItem(key)
    else localStorage.setItem(key, value)
  } catch {
    if (value === null) volatile.delete(key)
    else volatile.set(key, value)
  }
}

const validUuid = value => typeof value === 'string' && value.length > 0 && value.length <= 128 && !/[\s\u0000-\u001f]/.test(value)

// Older or damaged storage reads as no pins rather than as an error.
export function readPins(host) {
  if (!host) return []
  try {
    const saved = JSON.parse(read(pinStorageKey(host)) || '[]')
    return Array.isArray(saved) ? [...new Set(saved.filter(validUuid))].slice(0, limit) : []
  } catch {
    return []
  }
}

// Returns the list as saved. A host without an identity cannot keep pins, so nothing is written.
export function setPinned(host, uuid, pinned) {
  if (!host || !validUuid(uuid)) return readPins(host)
  const current = readPins(host).filter(entry => entry !== uuid)
  const next = pinned ? [...current, uuid].slice(-limit) : current
  write(pinStorageKey(host), next.length ? JSON.stringify(next) : null)
  return next
}
