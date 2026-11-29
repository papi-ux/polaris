const FAVORITE_KEYS = ['favorite', 'favourite', 'is_favorite', 'is-favorite', 'starred', 'pinned']
const RECENT_KEYS = ['last-launched', 'last_launched', 'lastLaunch', 'lastLaunchTime']

function normalizeText(value = '') {
  return String(value || '').trim()
}

function truthyFlag(value) {
  if (value === true || value === 1) return true
  if (typeof value === 'string') return ['1', 'true', 'yes', 'favorite', 'favourite', 'starred', 'pinned'].includes(value.toLowerCase())
  return false
}

function numericTimestamp(value) {
  if (value instanceof Date) return value.getTime()
  const parsed = Number(value)
  return Number.isFinite(parsed) && parsed > 0 ? parsed : 0
}

export function isFavoriteApp(app = {}) {
  return FAVORITE_KEYS.some((key) => truthyFlag(app?.[key]))
}

export function appLastLaunched(app = {}) {
  return RECENT_KEYS.reduce((latest, key) => Math.max(latest, numericTimestamp(app?.[key])), 0)
}

// A command that starts the entry: its own cmd, or a detached one, which is how
// launcher entries such as Heroic and Lutris start.
export function hasLaunchCommand(app = {}) {
  if (normalizeText(app?.cmd)) return true
  return Array.isArray(app?.detached) && app.detached.some((command) => normalizeText(command))
}

const disallows = value => [false, 'false', 'disabled', 0].includes(value)
const nonempty = value => typeof value === 'string' ? Boolean(value.trim()) : Boolean(value)
export function isPublishedDesktop(app) {
  if (typeof app?.uuid !== 'string' || !app.uuid.trim() || disallows(app.enabled) || disallows(app.launch_allowed) || disallows(app.desktop_allowed) ||
      [true, 'true', 1].includes(app.hidden) || [true, 'true', 1].includes(app.disabled)) return false
  if (!(app['launch-as'] === 'desktop_display' || (!app['launch-as'] && [true, 'true'].includes(app['desktop-mirror'])))) return false
  if (app.source && app.source !== 'manual') return false
  if (['cmd', 'steam-appid', 'emulator', 'rom-path', 'catalog-source-id', 'catalog-record-id', 'store-id', 'launch-target', 'epic-identity'].some(key => nonempty(app[key]))) return false
  return ['detached', 'prep-cmd', 'state-cmd'].every(key => app[key] == null || app[key] === '' || (Array.isArray(app[key]) && app[key].length === 0))
}

export function isLaunchReadyApp(app = {}) {
  if (!app?.uuid) return false
  if (hasLaunchCommand(app)) return true
  if (Array.isArray(app['prep-cmd']) && app['prep-cmd'].length > 0) return true
  if (Array.isArray(app['state-cmd']) && app['state-cmd'].length > 0) return true
  // The ordinary host can stream the current session for legacy command-free Desktop entries.
  return isPublishedDesktop(app) || normalizeText(app.name).toLowerCase() === 'desktop'
}

// pinned: game UUIDs this browser pinned to Jump Back In (library-pins.js). A pin counts as a favorite
// for ordering only; it never changes the saved entry.
export function launchPriorityDetails(app = {}, { currentApp = '', index = 0, pinned = null } = {}) {
  const savedFavorite = isFavoriteApp(app)
  const pinnedHere = Boolean(app?.uuid) && Boolean(pinned?.has?.(app.uuid))
  const favorite = savedFavorite || pinnedHere
  const lastLaunched = appLastLaunched(app)
  const recent = lastLaunched > 0
  const launchReady = isLaunchReadyApp(app)
  const running = Boolean(currentApp) && app?.uuid === currentApp
  const broken = Boolean(app?.uuid) && !launchReady
  const score =
    (running ? 9000 : 0) +
    (launchReady ? 5000 : -5000) +
    (favorite ? 3000 : 0) +
    (recent ? 2500 : 0) +
    Math.min(lastLaunched / 1000000000, 999) -
    index / 1000

  return { favorite, savedFavorite, pinned: pinnedHere, recent, launchReady, running, broken, lastLaunched, score }
}

export function sortAppsByLaunchPriority(apps = [], options = {}) {
  return apps
    .filter((app) => app?.uuid)
    .map((app, index) => ({ app, index, details: launchPriorityDetails(app, { ...options, index }) }))
    .sort((a, b) => {
      if (b.details.score !== a.details.score) return b.details.score - a.details.score
      return a.index - b.index
    })
    .map(({ app }) => app)
}

export function quickLaunchApps(apps = [], { limit = 6, currentApp = '', pinned = null } = {}) {
  return sortAppsByLaunchPriority(apps, { currentApp, pinned }).slice(0, limit)
}
