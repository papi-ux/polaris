// The Library's Games view keeps its place in its own history entry (#758). When the player leaves Games for
// Sources, the search, filters, layout, selection, rendered window, scroll and focus anchor are written beside
// vue-router's own keys in history.state. Back to that entry restores them, even when the Marketplace or
// another page unmounted the Library in between. Only fixed keys, game UUIDs and a selector the page made
// itself are kept, and each is checked again when it is read back.
const KEY = 'polarisLibraryGames'
const SHORT = 200
const MAX_SELECTED = 5000
const text = (value, max = SHORT) => typeof value === 'string' && value.length <= max ? value : ''
const uuids = value => Array.isArray(value) ? value.filter(id => typeof id === 'string' && id.length > 0 && id.length <= 64).slice(0, MAX_SELECTED) : []
const count = value => Number.isSafeInteger(value) && value >= 0 ? value : 0

export function saveGamesPlace(place, win = window) {
  try { win.history.replaceState({ ...(win.history.state || {}), [KEY]: place }, '') } catch { /* The place lasts for this visit only. */ }
}

export function readGamesPlace(win = window) {
  const saved = win.history.state?.[KEY]
  if (!saved || typeof saved !== 'object') return null
  return {
    search: text(saved.search), source: text(saved.source, 64) || 'all', state: text(saved.state, 32) || 'all', sort: text(saved.sort, 32), layout: text(saved.layout, 16),
    selecting: saved.selecting === true, selected: uuids(saved.selected), window: count(saved.window), filters: saved.filters === true,
    scroll: Number.isFinite(saved.scroll) && saved.scroll >= 0 ? saved.scroll : 0, focus: text(saved.focus, 300),
  }
}
