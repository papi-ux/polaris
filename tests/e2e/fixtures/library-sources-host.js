// A scripted host for the Library's Sources view (#758) and the Hub's signed-in tours. It offers the packaged
// Polaris Catalog's game sources and artwork providers, and the launchers it "found" as the host's own browse
// hint. Its installed sources can be in any state, and its discovery and import answer like the real ones.
// Every write is recorded. Install, grant, enable, revoke and confirm-import succeed unless a case refuses them; any
// other write is refused. All names and games are fictional.
import { expect } from '@playwright/test'
import { syntheticCollection } from './library-collection.js'

export const pin = '4'.repeat(64)
const first = fields => ({ kind: 'source', publisher: 'Polaris', version: '1.0.0', origin: 'repository', repository_kind: 'polaris',
  compatible: true, trust: 'repository-pinned', installations: ['native', 'flatpak'], ...fields })
export const offers = {
  heroic: first({ id: 'heroic-epic', name: 'Heroic', version: '2.0.0', api: 5, stores: ['epic', 'gog', 'amazon', 'sideload'], digest: '5'.repeat(64),
    access: 'Read installed Epic, GOG, Amazon Games and sideloaded game lists in native or Flatpak Heroic.' }),
  steam: first({ id: 'steam', name: 'Steam', version: '1.2.0', api: 14, store: 'steam', installations: ['native'], library_folders: 'player-approved-registered-native',
    digest: 'a'.repeat(64), default_access: 'Read installed app manifests in the default native Steam library.', access: 'Read Steam app manifests in folders you approve.' }),
  lutris: first({ id: 'lutris', name: 'Lutris', version: '2.1.0', api: 14, store: 'lutris', digest: '6'.repeat(64),
    access: 'Read installed games in the native or Flatpak Lutris database.' }),
  rom: first({ id: 'rom-folders', name: 'ROM Folders', api: 9, store: 'rom-folders', digest: 'b'.repeat(64),
    access: 'Read the game folders you choose and check which emulators are installed.' }),
  shortcuts: first({ id: 'linux-game-shortcuts', name: 'Linux Game Shortcuts', api: 9, store: 'linux-game-shortcuts', digest: 'c'.repeat(64),
    access: 'Read game entries in your native and Flatpak application menus.' }),
  wikimedia: first({ id: 'wikimedia', kind: 'artwork', name: 'Wikidata & Wikimedia Commons', api: 7, import_source: 'wikimedia', digest: '7'.repeat(64),
    access: 'Search Wikidata and Wikimedia Commons for the game you choose.' }),
  steamgriddb: first({ id: 'steamgriddb', kind: 'artwork', name: 'SteamGridDB', api: 13, provider: 'steamgriddb', version: '1.1.0', digest: 'd'.repeat(64),
    access: 'Search SteamGridDB with your key for the games you choose.' }),
}
// Installed on this host: connected unless the case says otherwise.
export const installed = (offer, fields = {}) => ({ ...offer, installed: true, enabled: true, granted: true, state: 'enabled', ...fields })

export const heroicRecords = [
  { source_id: 'heroic-epic', record_id: 'gog:harbor', title: 'Harbor Atlas', decision: 'import', review: 'r-harbor', launch: { action: 'heroic', target: 'gog:harbor', installation: 'flatpak' } },
  { source_id: 'heroic-epic', record_id: 'epic:skyline', title: 'Skyline FM', decision: 'import', review: 'r-skyline', launch: { action: 'heroic', target: 'epic:skyline', installation: 'flatpak' } },
]
// A returning player's Heroic: one game already in the Library, one new.
export const returningRecords = [
  { ...heroicRecords[0], decision: 'linked', saved_uuid: 'c0110000-0000-4000-8000-000000000002', saved_name: 'Synthetic Game 002' },
  heroicRecords[1],
]
// A returning player: 24 games, six played recently.
export const returningApps = () => syntheticCollection(24).map((app, k) => k < 6 ? { ...app, 'last-launched': 1763900000 - k * 3600 } : app)

/**
 * presence: { [offer id]: 'native' | 'flatpak' }, the launchers the host found.
 * packages: installed rows, in any state. available: what the catalog offers (default: every offer).
 * order: the host's artwork priority, installed providers only. offline: the repository can't be read.
 * refuse: { [action]: message } for writes the host refuses. discover: { [source id]: { records, input_state } }.
 * romFolders: the ROM Folders source's saved folders.
 */
export async function sourcesHost(page, { presence = {}, packages = [], available = Object.values(offers), order, offline = false,
  refuse = {}, discover = {}, apps = [], romFolders = [] } = {}) {
  await page.addInitScript(() => {
    localStorage.setItem('polaris-theme', 'polaris')
    window.EventSource = class { close() {} }
  })
  const state = { packages: packages.map(row => ({ ...row })), revision: 3, apps: apps.map(app => ({ ...app })), writes: [], reads: {} }
  const artworkOrder = () => order || state.packages.filter(row => row.kind === 'artwork').map(row => row.id)
  const listing = () => ({ status: true, revision: state.revision, packages: state.packages.map(row => ({ ...row })), order: artworkOrder(), host_api: 14,
    error: '', repositories: [], sources: {} })
  const count = action => { state.reads[action] = (state.reads[action] || 0) + 1 }
  await page.route('**/api/**', async route => {
    const request = route.request(), path = new URL(request.url()).pathname
    const json = (body, status = 200) => route.fulfill({ status, json: body })
    if (path === '/api/configLocale') return json({ locale: 'en' })
    if (path === '/api/config') return json({ status: true, platform: 'linux', version: '1.5.1', has_steamgriddb_api_key: false })
    if (path === '/api/browser-stream/status') return json({ build_enabled: false })
    if (path === '/api/apps' && request.method() === 'GET') {
      return json({ status: true, apps: state.apps, current_app: '', current_app_available: true, host_name: 'Fixture Host', host_uuid: 'fixture-host' })
    }
    if (path === '/api/library/catalog') {
      const body = request.method() === 'POST' ? request.postDataJSON() : { action: 'list' }
      const action = body.action || 'list'
      if (action === 'list') { count(action); return json(listing()) }
      if (action === 'browse') {
        count(action)
        expect(body).toEqual({ action: 'browse', launcher_presence: true })
        if (offline) return json({ ...listing(), index_sha256: '', repository_error: 'Could not read the plugin repository.', available: [] })
        return json({ ...listing(), index_sha256: pin, repository_error: '',
          available: available.map(row => presence[row.id] ? { ...row, launcher_presence: presence[row.id] } : { ...row }) })
      }
      if (action === 'inspect') {
        count(action)
        const offer = available.find(row => row.id === (body.repository || body.bundled))
        if (!offer) return json({ status: false, error: 'No such package.' }, 404)
        expect(body.index_sha256).toBe(pin)
        return json({ status: true, candidate: { ...offer } })
      }
      if (action === 'library-sources') {
        count(action)
        const connected = state.packages.filter(row => row.kind === 'source' && row.enabled && row.granted && row.state === 'enabled')
          .map(row => ({ id: row.id, name: row.name, digest: row.digest, batch: false }))
        return json({ status: true, connected, visibility: [], revision: state.revision })
      }
      if (action === 'discover') {
        count(action)
        const answer = discover[body.id] || { records: body.id === 'heroic-epic' ? heroicRecords : [], input_state: 'available' }
        return json({ status: true, warnings: [], revision: state.revision, ...answer })
      }
      if (action === 'rom-folders') { count(action); return json({ status: true, revision: state.revision, host_name: 'Fixture Host', presets: [], folders: romFolders }) }
      if (action === 'media') return json({ status: true, media_version: 1, revision: state.revision, media_revision: 'observed', assets: {}, candidates: {} })
      state.writes.push(body)
      if (refuse[action]) return json({ status: false, error: refuse[action] }, 409)
      if (action === 'install') {
        expect(body.revision).toBe(state.revision)
        expect(body.grant).toBe(false)
        const offer = available.find(row => row.id === body.id)
        state.packages.push(installed(offer, { granted: false, state: 'denied' }))
        state.revision++
        return json(listing())
      }
      if (action === 'grant' || action === 'enable' || action === 'revoke') {
        state.packages = state.packages.map(row => row.id !== body.id ? row
          : action === 'revoke' ? { ...row, granted: false, state: 'denied' }
          : { ...row, ...(action === 'grant' ? { granted: true } : { enabled: true }), state: 'enabled' })
        state.revision++
        return json(listing())
      }
      if (action === 'confirm-import') {
        const row = Object.values(discover).flatMap(item => item.records || []).concat(heroicRecords).find(item => item.record_id === body.record_id)
        if (!row || body.review !== row.review || body.revision !== state.revision) return json({ status: false, error: 'Review again.' }, 400)
        const uuid = 'U-' + row.record_id.replace(/\W/g, '-').toUpperCase()
        state.apps.push({ uuid, name: row.title, source: 'catalog', 'catalog-source-id': row.source_id, 'catalog-record-id': row.record_id })
        return json({ status: true, uuid, name: row.title })
      }
      return json({ status: false, error: 'Fixture host refuses this change' }, 409)
    }
    const poster = path.match(/^\/api\/apps\/c0110000-0000-4000-8000-(\d{12})\/artwork\/poster$/)
    if (poster) {
      const hue = (Number(poster[1]) * 47) % 360
      return route.fulfill({ contentType: 'image/svg+xml', body: `<svg xmlns="http://www.w3.org/2000/svg" width="300" height="450"><rect width="300" height="450" fill="hsl(${hue} 55% 36%)"/></svg>` })
    }
    if (path.startsWith('/api/apps/')) return route.fulfill({ status: 404, body: '' })
    if (path === '/api/logs') return route.fulfill({ body: '' })
    if (request.method() !== 'GET') { state.writes.push({ path, method: request.method() }); return json({ status: false }, 409) }
    return json({ status: true, streaming: false })
  })
  return state
}
