// The Library collection: what each saved game is called by its real source, the view-only filters and
// sorts, the incremental window and the transient scope that survives a same-tab Marketplace trip.
// Nothing here writes to the host. The published order that paired devices see changes only through
// Arrange for Devices in AppsView.
import { appLastLaunched, isFavoriteApp, isLaunchReadyApp } from './library-launch-priority'
import { sourceLabel } from './library-source-names'

// Marketplace sources by package ID, as players know them. A source the console does not know keeps a
// readable form of its own ID rather than the generic "Marketplace".
const CATALOG_SOURCES = {
  'rom-folders': 'ROM Folders', eden: 'Eden', lutris: 'Lutris', 'linux-game-shortcuts': 'Linux Game Shortcuts',
  'mame-machines': 'MAME Machines', 'workshop-shelf': 'Workshop Shelf', steam: 'Steam', 'heroic-epic': 'Heroic',
}
// ROM systems the host records with a reviewed ROM Folders edition (catalog-rom.system).
const SYSTEMS = {
  snes: 'SNES', genesis: 'Genesis', gba: 'Game Boy Advance', gb: 'Game Boy', gbc: 'Game Boy Color',
  gc: 'GameCube', wii: 'Wii', wiiu: 'Wii U', psx: 'PlayStation', ps2: 'PlayStation 2', psp: 'PSP',
  switch: 'Switch', nes: 'NES', n64: 'Nintendo 64',
}
const PC_PLATFORMS = new Set(['windows', 'linux', 'mac', 'macos', 'osx'])
const text = value => typeof value === 'string' ? value.trim() : ''
const readable = id => id.split(/[-_]+/).filter(Boolean).map(word => word[0].toUpperCase() + word.slice(1)).join(' ')

export const LAUNCHER_SHORTCUTS = {
  lutris: { name: 'Lutris', sourceName: 'Lutris', packageId: 'lutris' },
  heroic: { name: 'Heroic', sourceName: 'Heroic', packageId: 'heroic-epic' },
  steam: { name: 'Steam Big Picture', sourceName: 'Steam', packageId: 'steam' },
}
const LAUNCHER_COMMANDS = new Map([
  ['lutris', 'lutris'], ['flatpak run net.lutris.Lutris', 'lutris'],
  ['heroic', 'heroic'], ['flatpak run com.heroicgameslauncher.hgl', 'heroic'],
  ['steam -gamepadui', 'steam'], ['steam steam://open/bigpicture', 'steam'],
  ['flatpak run com.valvesoftware.Steam -gamepadui', 'steam'],
  ['flatpak run com.valvesoftware.Steam steam://open/bigpicture', 'steam'],
])

function launcherShortcut(app) {
  if (app['catalog-source-id'] || app['catalog-record-id'] || app['lutris-game-id'] || app['lutris-slug'] ||
      app['steam-appid'] || app['heroic-app-name']) return
  const detached = Array.isArray(app.detached) ? app.detached : []
  const commands = [app.cmd, ...detached].map(text).filter(Boolean)
  if (commands.length !== 1) return
  const command = commands[0].replace(/[ \t]+/g, ' ').replace(/^(?:\/usr\/bin\/)?setsid /, '').replace(/^\/usr\/bin\//, '')
  return LAUNCHER_COMMANDS.get(command)
}

/**
 * Where a saved game came from, as a filter key, a label and an optional detail such as the system.
 * Built-in ROM folders (source "emulator") and the Marketplace's ROM Folders are one source to a player.
 * @param {object} app Saved game from GET /api/apps.
 * @param {(id: string) => string} [presetPlatform] Built-in ROM folder preset ID to its platform name.
 */
export function gameSource(app = {}, presetPlatform = () => '') {
  const source = text(app.source)
  const catalogId = text(app['catalog-source-id'])
  const launcher = launcherShortcut(app)
  if (launcher && (!source || source === 'manual' || source === launcher)) {
    const { name, sourceName } = LAUNCHER_SHORTCUTS[launcher]
    return source === launcher
      ? { key: source, label: sourceName, detail: 'Launcher Shortcut', launcher }
      : { key: 'manual', label: 'Added by You', detail: `${name} Launcher Shortcut`, launcher }
  }
  if (source === 'catalog' || (catalogId && !source)) {
    const key = catalogId === 'heroic-epic' ? 'heroic' : catalogId === 'steam' ? 'steam' : catalogId || 'catalog'
    const label = CATALOG_SOURCES[catalogId] || (catalogId ? readable(catalogId) : 'Marketplace')
    let detail = ''
    if (catalogId === 'rom-folders') detail = SYSTEMS[text(app['catalog-rom']?.system)] || ''
    else if (catalogId === 'eden') detail = 'Switch'
    else if (catalogId === 'mame-machines') detail = 'Arcade'
    return { key, label, detail }
  }
  if (source === 'emulator') return { key: 'rom-folders', label: 'ROM Folders', detail: text(presetPlatform(text(app.emulator))) }
  if (source === 'heroic') return { key: 'heroic', label: 'Heroic', detail: PC_PLATFORMS.has(text(app['heroic-platform']).toLowerCase()) ? 'PC' : '' }
  if (source === 'steam' || source === 'lutris' || source === 'epic_launcher') return { key: source, label: sourceLabel(source), detail: '' }
  if (!source || source === 'manual') return { key: 'manual', label: 'Added by You', detail: '' }
  return { key: source, label: sourceLabel(source), detail: '' }
}

export const sourceText = source => source.detail ? `${source.label} · ${source.detail}` : source.label

/** One chip per source present, with counts; the largest first, then by name. */
export function sourceFacets(apps = [], presetPlatform) {
  const counts = new Map()
  for (const app of apps) {
    if (!app?.uuid) continue
    const { key, label } = gameSource(app, presetPlatform)
    const entry = counts.get(key) || { key, label, count: 0 }
    entry.count += 1
    counts.set(key, entry)
  }
  return [...counts.values()].sort((a, b) => b.count - a.count || a.label.localeCompare(b.label))
}

export const STATE_FILTERS = ['all', 'missing-art', 'last-import', 'running', 'pinned', 'recent', 'needs-fix']
export const SORTS = { client: 'Client Order', name: 'Name', recent: 'Recently Played', source: 'Source' }

/**
 * The games the collection shows, in view order. Never mutates or reorders `apps` itself.
 * @param {object[]} apps Saved games in published order.
 * @param {object} view {query, source, state, sort, currentApp, pinned:Set, lastImport:Set, missingArt:Set|null}
 */
export function collectionView(apps = [], view = {}, presetPlatform) {
  const query = text(view.query).toLocaleLowerCase()
  const pinned = view.pinned || new Set()
  const last = view.lastImport || new Set()
  const missing = view.missingArt || null
  const rows = []
  apps.forEach((app, index) => {
    if (!app?.uuid) return
    const source = gameSource(app, presetPlatform)
    if (view.source && view.source !== 'all' && source.key !== view.source) return
    switch (view.state) {
      case 'missing-art': if (!missing?.has(app.uuid)) return; break
      case 'last-import': if (!last.has(app.uuid)) return; break
      case 'running': if (!view.currentApp || app.uuid !== view.currentApp) return; break
      case 'pinned': if (!pinned.has(app.uuid) && !isFavoriteApp(app)) return; break
      case 'recent': if (!appLastLaunched(app)) return; break
      case 'needs-fix': if (isLaunchReadyApp(app)) return; break
      default: break
    }
    if (query) {
      const haystack = [app.name, source.label, source.detail, app['game-category'], app.cmd, app.emulator]
        .map(value => text(value).toLocaleLowerCase()).join(' ')
      if (!haystack.includes(query)) return
    }
    rows.push({ app, index, source })
  })
  const byName = (a, b) => text(a.app.name).localeCompare(text(b.app.name), undefined, { numeric: true, sensitivity: 'base' }) || a.index - b.index
  if (view.sort === 'name') rows.sort(byName)
  else if (view.sort === 'recent') rows.sort((a, b) => appLastLaunched(b.app) - appLastLaunched(a.app) || a.index - b.index)
  else if (view.sort === 'source') rows.sort((a, b) => sourceText(a.source).localeCompare(sourceText(b.source)) || byName(a, b))
  return rows
}

/** Rows split into labelled groups when sorting by source; one unlabelled group otherwise. */
export function groupRows(rows, sort) {
  if (sort !== 'source') return [{ key: 'all', label: '', rows }]
  const groups = []
  for (const row of rows) {
    const label = sourceText(row.source)
    const last = groups.at(-1)
    if (last?.label === label) last.rows.push(row)
    else groups.push({ key: label, label, rows: [row] })
  }
  return groups
}

// Incremental rendering: a first window that fills a large screen, then fixed steps. The window always
// grows to include a game the player asked to see.
export const WINDOW_START = 60
export const WINDOW_STEP = 60
export function windowFor(count, requested = WINDOW_START) {
  return Math.min(count, Math.max(WINDOW_START, requested))
}

/** Jump Back In: only games with a real reason to be there, most relevant first, at most six. */
export function jumpBackIn(apps = [], { currentApp = '', pinned = new Set(), limit = 6 } = {}) {
  return apps
    .map((app, index) => ({ app, index }))
    .filter(({ app }) => app?.uuid && ((currentApp && app.uuid === currentApp) || pinned.has(app.uuid) || isFavoriteApp(app) || appLastLaunched(app) > 0))
    .map(entry => ({ ...entry, score: (entry.app.uuid === currentApp ? 4 : 0) + (pinned.has(entry.app.uuid) || isFavoriteApp(entry.app) ? 2 : 0) + (isLaunchReadyApp(entry.app) ? 1 : -8) }))
    .sort((a, b) => b.score - a.score || appLastLaunched(b.app) - appLastLaunched(a.app) || a.index - b.index)
    .slice(0, limit)
    .map(({ app }) => app)
}

// Same-tab, per-host scope for a trip to the Marketplace and back: which games were selected or last
// imported, the filters and the open artwork review. UUIDs and fixed keys only: no titles, search text
// or secrets. It expires after 30 minutes and is ignored for another host.
const SCOPE_PREFIX = 'polaris-library-scope:'
const SCOPE_TTL = 30 * 60 * 1000
const SCOPES = ['selected', 'last', 'filtered', 'all']
const VIEWS = ['grid', 'list']
const validId = value => typeof value === 'string' && value.length > 0 && value.length <= 128 && !/[\s\u0000-\u001f]/.test(value)
const ids = value => Array.isArray(value) ? [...new Set(value.filter(validId))].slice(0, 2000) : []
export const scopeStorageKey = host => SCOPE_PREFIX + encodeURIComponent(host)

export function readScope(host, now = Date.now()) {
  if (!host) return null
  let saved
  try { saved = JSON.parse(sessionStorage.getItem(scopeStorageKey(host)) || 'null') } catch { return null }
  if (!saved || saved.v !== 1 || typeof saved.at !== 'number' || now - saved.at > SCOPE_TTL || saved.at > now + 60000) return null
  return {
    scope: SCOPES.includes(saved.scope) ? saved.scope : 'all',
    filteredIds: Array.isArray(saved.filteredIds) ? ids(saved.filteredIds) : null,
    selectedIds: ids(saved.selectedIds), lastImport: ids(saved.lastImport), lastImportNew: ids(saved.lastImportNew),
    filter: { source: typeof saved.filter?.source === 'string' && saved.filter.source.length <= 64 ? saved.filter.source : 'all',
      state: STATE_FILTERS.includes(saved.filter?.state) ? saved.filter.state : 'all' },
    sort: Object.hasOwn(SORTS, saved.sort) ? saved.sort : 'client',
    view: VIEWS.includes(saved.view) ? saved.view : 'grid',
    bulk: saved.bulk === true,
  }
}

export function writeScope(host, scope, now = Date.now()) {
  if (!host) return
  const value = {
    v: 1, at: now, scope: SCOPES.includes(scope.scope) ? scope.scope : 'all',
    ...(scope.bulk && Array.isArray(scope.filteredIds) ? { filteredIds: ids(scope.filteredIds) } : {}),
    selectedIds: ids(scope.selectedIds), lastImport: ids(scope.lastImport), lastImportNew: ids(scope.lastImportNew),
    filter: { source: scope.filter?.source || 'all', state: STATE_FILTERS.includes(scope.filter?.state) ? scope.filter.state : 'all' },
    sort: Object.hasOwn(SORTS, scope.sort) ? scope.sort : 'client', view: VIEWS.includes(scope.view) ? scope.view : 'grid',
    bulk: scope.bulk === true,
  }
  try { sessionStorage.setItem(scopeStorageKey(host), JSON.stringify(value)) } catch { /* Private mode: the scope lasts for this page only. */ }
}

export function clearScope(host) {
  if (!host) return
  try { sessionStorage.removeItem(scopeStorageKey(host)) } catch { /* Nothing was saved. */ }
}

// The collection's own layout choice, kept in this browser like pins.
const VIEW_KEY = 'polaris.library-view.v1'
export function readLayout() {
  try { return VIEWS.includes(localStorage.getItem(VIEW_KEY)) ? localStorage.getItem(VIEW_KEY) : 'grid' } catch { return 'grid' }
}
export function writeLayout(view) {
  try { if (VIEWS.includes(view)) localStorage.setItem(VIEW_KEY, view) } catch { /* Kept for this page only. */ }
}

/**
 * What the last import changed, from the host's own receipts: confirm-import and the staged import create
 * new games; link and platform saves update a game already in the Library.
 * @param {Array<{uuid:string, isNew:boolean}>} saved
 */
export function importReceipt(saved = []) {
  const seen = new Map()
  for (const entry of saved) if (validId(entry?.uuid)) seen.set(entry.uuid, seen.get(entry.uuid) || entry.isNew === true)
  const uuids = [...seen.keys()]
  return { uuids, newIds: uuids.filter(uuid => seen.get(uuid)), existingIds: uuids.filter(uuid => !seen.get(uuid)) }
}
