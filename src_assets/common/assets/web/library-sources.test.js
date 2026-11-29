import { enableAutoUnmount, flushPromises, mount, shallowMount } from '@vue/test-utils'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { routeLocationKey, routerKey } from 'vue-router'
import en from './public/assets/locale/en.json'
import LibrarySources from './components/LibrarySources.vue'
import AppsView from './views/AppsView.vue'
import { clearCachedConfig } from './config-cache.js'
import { readGamesPlace, saveGamesPlace } from './library-games-place.js'

// The Library's Sources view (#758). It reuses the Marketplace's verified offers, install-then-grant, access
// text and provider order, and the Library's source review. Visiting writes nothing; Connect installs and
// grants; Find runs one discovery; an address only shows the review.
const pin = '4'.repeat(64)
const first = fields => ({ kind: 'source', publisher: 'Polaris', version: '1.0.0', origin: 'repository', repository_kind: 'polaris', compatible: true,
  trust: 'repository-pinned', installations: ['native', 'flatpak'], ...fields })
const heroic = first({ id: 'heroic-epic', name: 'Heroic', version: '2.0.0', api: 5, stores: ['epic', 'gog', 'amazon', 'sideload'], digest: '5'.repeat(64),
  access: 'Read installed Epic, GOG, Amazon Games and sideloaded game lists in native or Flatpak Heroic.' })
const steam = first({ id: 'steam', name: 'Steam', version: '1.2.0', api: 14, store: 'steam', installations: ['native'], digest: 'a'.repeat(64),
  default_access: 'Read installed app manifests in the default native Steam library.', access: 'Read Steam app manifests in folders you approve.' })
const lutris = first({ id: 'lutris', name: 'Lutris', version: '2.1.0', api: 14, store: 'lutris', digest: '6'.repeat(64), access: 'Read installed games in the native or Flatpak Lutris database.' })
const rom = first({ id: 'rom-folders', name: 'ROM Folders', api: 9, store: 'rom-folders', digest: 'b'.repeat(64), access: 'Read the game folders you choose.' })
const shortcuts = first({ id: 'linux-game-shortcuts', name: 'Linux Game Shortcuts', api: 9, store: 'linux-game-shortcuts', digest: 'c'.repeat(64), access: 'Read game menu entries.' })
const wikimedia = first({ id: 'wikimedia', kind: 'artwork', name: 'Wikidata & Wikimedia Commons', api: 7, import_source: 'wikimedia', digest: '7'.repeat(64), access: 'Search Wikidata.' })
const steamgriddb = first({ id: 'steamgriddb', kind: 'artwork', name: 'SteamGridDB', api: 13, provider: 'steamgriddb', digest: 'd'.repeat(64), access: 'Search SteamGridDB.' })
const offers = [heroic, steam, lutris, rom, shortcuts, wikimedia, steamgriddb]
const installed = (row, fields = {}) => ({ ...row, installed: true, enabled: true, granted: true, state: 'enabled', ...fields })
const records = [{ source_id: 'heroic-epic', record_id: 'gog:harbor', title: 'Harbor Atlas', decision: 'import', review: 'r1', launch: { action: 'heroic', target: 'gog:harbor' } }]

const translate = key => key.split('.').reduce((value, part) => value?.[part], en) || key
const routerLink = { props: ['to'], computed: { href() { return typeof this.to === 'string' ? this.to : this.to.path + (this.to.query ? '?' + new URLSearchParams(this.to.query) : '') } },
  template: '<a :href="href"><slot /></a>' }
let router
const ok = body => ({ ok: true, status: 200, json: async () => body })
const reads = ['list', 'browse', 'inspect', 'library-sources', 'discover', 'rom-folders']

function host({ available = offers, packages = [], presence = {}, order, offline = false, refuse = {} } = {}) {
  const calls = []
  let rows = packages.map(row => ({ ...row })), revision = 3
  const listing = () => ({ status: true, revision, packages: rows.map(row => ({ ...row })), order: order || rows.filter(row => row.kind === 'artwork').map(row => row.id),
    host_api: 14, error: '', repositories: [] })
  vi.stubGlobal('fetch', vi.fn(async (url, opts = {}) => {
    if (url.endsWith('/api/library/emulators')) return ok({ status: true, runtimes: [{ id: 'mgba', name: 'mGBA', system: 'Game Boy Advance', state: 'available' }] })
    if (url === './api/config') return ok({ platform: 'linux' })
    if (url === './api/browser-stream/status') return ok({ build_enabled: true })
    if (url !== './api/library/catalog') return ok({ status: true })
    const q = opts.body ? JSON.parse(opts.body) : { action: 'list' }
    calls.push(q)
    if (q.action === 'list') return ok(listing())
    if (q.action === 'browse') {
      if (offline) return ok({ ...listing(), index_sha256: '', repository_error: 'Could not read the plugin repository.', available: [] })
      return ok({ ...listing(), index_sha256: pin, repository_error: '', available: available.map(row => presence[row.id] ? { ...row, launcher_presence: presence[row.id] } : { ...row }) })
    }
    if (q.action === 'inspect') return ok({ status: true, candidate: { ...available.find(row => row.id === q.repository) } })
    if (q.action === 'library-sources') {
      return ok({ status: true, revision, visibility: [], connected: rows.filter(row => row.kind === 'source' && row.enabled && row.granted).map(row => ({ id: row.id, name: row.name, digest: row.digest })) })
    }
    if (q.action === 'discover') return ok({ status: true, revision, input_state: 'available', warnings: [], records })
    if (q.action === 'rom-folders') return ok({ status: true, revision, presets: [], folders: [] })
    if (refuse[q.action]) return { ok: false, status: 409, json: async () => ({ status: false, error: refuse[q.action] }) }
    if (q.action === 'install') { rows.push(installed(available.find(row => row.id === q.id), { granted: false, state: 'denied' })); revision++ }
    if (q.action === 'grant') { rows = rows.map(row => row.id === q.id ? { ...row, granted: true, state: 'enabled' } : row); revision++ }
    return ok(listing())
  }))
  return calls
}
const writes = calls => calls.filter(q => !reads.includes(q.action)).map(q => q.action)

let view, mountPoint
enableAutoUnmount(afterEach)
beforeEach(() => { localStorage.clear(); router = { push: vi.fn(async () => {}), replace: vi.fn(async () => {}), back: vi.fn() } })
afterEach(() => { mountPoint?.remove(); mountPoint = undefined; vi.unstubAllGlobals(); clearCachedConfig() })
async function settle() { for (let i = 0; i < 5; i++) { await flushPromises(); await new Promise(resolve => setTimeout(resolve)) } }
async function open(props = {}) {
  mountPoint = document.body.appendChild(document.createElement('div'))
  view = mount(LibrarySources, { props, attachTo: mountPoint, global: { mocks: { $t: translate }, provide: { i18n: { t: translate }, [routerKey]: router,
    [routeLocationKey]: { path: '/apps', query: { view: 'sources' } } }, stubs: { RouterLink: routerLink } } })
  await settle()
  return view
}
const card = id => view.get(`[data-source-card="${id}"]`)
const group = key => view.findAll(`[data-source-group="${key}"] [data-source-card]`).map(el => el.attributes('data-source-card'))
const press = async el => { el.element.focus(); el.element.dispatchEvent(new MouseEvent('click', { bubbles: true, detail: 0 })); await settle() }

describe('what Sources shows', () => {
  it('leads with the launchers the host found, always offers ROM Folders and shortcuts, and writes nothing', async () => {
    const calls = host({ presence: { 'heroic-epic': 'flatpak', steam: 'native' } })
    await open()
    expect(calls.find(q => q.action === 'browse')).toEqual({ action: 'browse', launcher_presence: true })
    expect(group('found')).toEqual(['heroic-epic', 'steam'])
    expect(group('more')).toEqual(['rom-folders', 'linux-game-shortcuts'])
    expect(view.find('[data-source-card="lutris"]').exists()).toBe(false)
    const found = card('heroic-epic')
    expect(found.attributes('data-source-state')).toBe('found')
    expect(found.get('[data-source-reason]').text()).toBe('Launcher found on this PC · Flatpak')
    expect(found.get('[data-source-access]').text()).toContain(heroic.access)
    expect(found.get('[data-plugin-meta]').text()).toBe('Polaris · v2.0.0 · Polaris Catalog · Compatible')
    expect(found.get('[data-source-details]').text()).toContain('Catalog API 5. This host supports 14.')
    expect(found.get('[data-source-details]').text()).toContain(heroic.digest)
    const connect = found.get('[data-source-connect="heroic-epic"]')
    expect(connect.text()).toBe('Connect Heroic games')
    expect(connect.attributes('aria-describedby')).toContain(found.get('[data-source-access]').attributes('id'))
    expect(card('steam').get('[data-source-access]').text()).toContain(steam.default_access)
    expect(card('rom-folders').attributes('data-source-state')).toBe('available')
    expect(card('rom-folders').get('[data-source-connect="rom-folders"]').text()).toBe('Connect ROM Folders')
    expect(card('rom-folders').get('[data-source-reason]').text()).toContain('Choose a game folder and an installed emulator')
    expect(view.get('[data-source-browse]').attributes('href')).toBe('/plugins?filter=source&from=library')
    expect(writes(calls)).toEqual([])
  })

  it('says when no launcher was found and keeps the sources that need none', async () => {
    host()
    await open()
    expect(view.find('[data-source-group="found"]').exists()).toBe(false)
    expect(view.get('[data-source-none]').text()).toContain('didn’t find Steam, Heroic or Lutris')
    expect(group('more')).toEqual(['rom-folders', 'linux-game-shortcuts'])
  })

  it('shows each installed source in its own state, with an update beside Find', async () => {
    host({ packages: [installed(heroic), installed(lutris, { granted: false, state: 'denied' }), installed(rom, { enabled: false, state: 'disabled' })],
      available: [{ ...heroic, version: '2.1.0', digest: 'e'.repeat(64) }, rom, shortcuts] })
    await open()
    expect(group('yours')).toEqual(['heroic-epic', 'lutris', 'rom-folders'])
    expect(card('heroic-epic').attributes('data-source-state')).toBe('connected')
    expect(card('heroic-epic').get('[data-source-find="heroic-epic"]').text()).toBe('Find Heroic Games')
    expect(card('heroic-epic').get('[data-plugin-update]').text()).toBe('Update Available · v2.1.0')
    expect(card('heroic-epic').get('[data-source-update="heroic-epic"]').attributes('href')).toBe('/plugins?filter=source&from=library&focus=heroic-epic')
    expect(card('lutris').attributes('data-source-state')).toBe('installed')
    expect(card('lutris').get('[data-source-status]').text()).toBe('Lutris games disconnected. Access off.')
    expect(card('lutris').get('[data-source-grant="lutris"]').text()).toBe('Grant Access')
    expect(card('rom-folders').get('[data-source-enable="rom-folders"]').text()).toBe('Connect Source')
    // An installed source is never offered again as new.
    expect(group('more')).toEqual(['linux-game-shortcuts'])
  })

  it('keeps installed sources usable when the catalog cannot be read', async () => {
    const calls = host({ packages: [installed(heroic)], offline: true })
    await open()
    expect(view.get('[data-source-offline]').text()).toContain('Your connected sources still work.')
    expect(card('heroic-epic').find('[data-source-find="heroic-epic"]').exists()).toBe(true)
    expect(view.find('[data-source-card="rom-folders"]').exists()).toBe(false)
    const browses = calls.filter(q => q.action === 'browse').length
    await press(view.get('[data-source-retry]'))
    expect(calls.filter(q => q.action === 'browse').length).toBe(browses + 1)
    expect(writes(calls)).toEqual([])
  })

  it('lists connected artwork providers in the host’s order with the Marketplace edit route', async () => {
    host({ packages: [installed(steamgriddb), installed(wikimedia)], order: ['wikimedia', 'steamgriddb'] })
    await open()
    expect(view.findAll('[data-source-artwork-order] [data-source-artwork]').map(el => el.attributes('data-source-artwork'))).toEqual(['wikimedia', 'steamgriddb'])
    expect(view.get('[data-source-artwork-order]').text()).toContain('Wikidata & Wikimedia Commons')
    expect(view.get('[data-source-artwork-edit]').attributes('href')).toBe('/plugins?filter=artwork&from=library')
  })
})

describe('Connect and Find', () => {
  it('connects on the press with the verified install then grant, and moves focus to Find', async () => {
    const calls = host({ presence: { 'heroic-epic': 'native' } })
    await open()
    await press(card('heroic-epic').get('[data-source-connect="heroic-epic"]'))
    expect(writes(calls)).toEqual(['install', 'grant'])
    expect(calls.find(q => q.action === 'install')).toMatchObject({ id: 'heroic-epic', repository: 'heroic-epic', index_sha256: pin, confirmed: heroic.digest, grant: false })
    expect(card('heroic-epic').attributes('data-source-state')).toBe('connected')
    expect(document.activeElement).toBe(card('heroic-epic').get('[data-source-find="heroic-epic"]').element)
    expect(calls.some(q => q.action === 'discover')).toBe(false)
  })

  it('keeps a refused Connect with its card and its reason', async () => {
    const calls = host({ presence: { 'heroic-epic': 'native' }, refuse: { install: 'Fixture host refuses this change' } })
    await open()
    const connect = card('heroic-epic').get('[data-source-connect="heroic-epic"]')
    await press(connect)
    expect(card('heroic-epic').get('[data-source-error="heroic-epic"]').text()).toContain('Fixture host refuses this change')
    expect(card('heroic-epic').attributes('data-source-state')).toBe('found')
    // The refused index is not reused: Browse Again, read-only, comes first.
    expect(document.activeElement).toBe(view.get('[data-source-recheck] button').element)
    expect(writes(calls)).toEqual(['install'])
  })

  it('Find opens that source’s review in place and discovers once; Back to Sources returns to Find', async () => {
    const calls = host({ packages: [installed(heroic)] })
    await open()
    await press(card('heroic-epic').get('[data-source-find="heroic-epic"]'))
    expect(router.push).toHaveBeenCalledWith({ path: '/apps', query: { view: 'sources', find: 'heroic-epic' } })
    const review = view.get('[data-library-source-review="heroic-epic"]')
    expect(review.get('#library-source-review-title').text()).toBe('Heroic Games')
    expect(document.activeElement).toBe(review.get('#library-source-review-title').element)
    expect(calls.filter(q => q.action === 'discover')).toEqual([{ action: 'discover', id: 'heroic-epic' }])
    expect(review.findAll('[data-source-record]').length).toBe(1)
    expect(view.get('[data-library-sources-list]').element.style.display).toBe('none')
    await press(review.get('[data-library-source-review-close]'))
    expect(view.find('[data-library-source-review]').exists()).toBe(false)
    expect(document.activeElement).toBe(card('heroic-epic').get('[data-source-find="heroic-epic"]').element)
    expect(writes(calls)).toEqual([])
  })

  it('an address shows the review but never discovers', async () => {
    const calls = host({ packages: [installed(heroic)] })
    await open({ findSource: 'heroic-epic' })
    expect(view.get('[data-library-source-review="heroic-epic"]').find('[data-review-games="heroic-epic"]').exists()).toBe(true)
    expect(calls.some(q => q.action === 'discover')).toBe(false)
    await view.setProps({ findSource: '' })
    await settle()
    expect(view.find('[data-library-source-review]').exists()).toBe(false)
    await view.setProps({ findSource: 'heroic-epic' })
    await settle()
    expect(calls.some(q => q.action === 'discover')).toBe(false)
  })
})

describe('emulators on the Sources page', () => {
  it('shows one runtime section between game sources and artwork without starting an install', async () => {
    const calls = host()
    await open()
    const sections = view.findAll('[data-source-card], [data-library-runtimes], [data-source-artwork-order], [data-source-artwork-none]')
      .map(node => node.element)
    const runtimes = view.findAll('[data-library-runtimes]')
    expect(runtimes).toHaveLength(1)
    expect(runtimes[0].get('[data-runtime-id="mgba"]').text()).toContain('Game Boy Advance')
    const position = sections.indexOf(runtimes[0].element)
    expect(position).toBeGreaterThan(0)
    expect(position).toBe(sections.length - 2)
    expect(writes(calls)).toEqual([])
  })
})

describe('Games keeps its place in its own history entry', () => {
  it('writes beside the router’s own keys and reads back only checked values', () => {
    const state = { back: '/', current: '/apps', forward: null, position: 4, replaced: false, scroll: null }
    const win = { history: { state, replaceState: vi.fn((next) => { win.history.state = next }) } }
    saveGamesPlace({ search: 'Synthetic', source: 'steam', state: 'all', sort: 'name', layout: 'list', selecting: true, selected: ['a', 'b'], window: 48,
      filters: true, scroll: 320, focus: 'input[data-library-select="b"]' }, win)
    expect(win.history.state).toMatchObject({ position: 4, current: '/apps' })
    expect(readGamesPlace(win)).toEqual({ search: 'Synthetic', source: 'steam', state: 'all', sort: 'name', layout: 'list', selecting: true, selected: ['a', 'b'],
      window: 48, filters: true, scroll: 320, focus: 'input[data-library-select="b"]' })
    win.history.state = { ...state, polarisLibraryGames: { search: 7, selected: ['ok', 5, ''], window: -1, scroll: 'x', focus: 'y'.repeat(400), selecting: 'yes' } }
    expect(readGamesPlace(win)).toMatchObject({ search: '', selected: ['ok'], window: 0, scroll: 0, focus: '', selecting: false, source: 'all', state: 'all' })
    win.history.state = state
    expect(readGamesPlace(win)).toBeNull()
  })
})

describe('Games and Sources in the Library', () => {
  const button = { template: '<button><slot /></button>' }
  const empty = () => vi.stubGlobal('fetch', vi.fn(async () => ok({ apps: [], current_app: '', current_app_available: true, platform: 'linux' })))
  const library = props => shallowMount(AppsView, { props, global: { provide: { i18n: { t: key => key }, [routerKey]: router }, mocks: { $t: key => key },
    stubs: { Button: button, RouterLink: routerLink, LibraryViewTabs: false } } })

  it('opens on Games, with Sources as the second tab of one tab stop', async () => {
    empty()
    view = library({})
    await flushPromises()
    const tabs = view.findAll('[role="tablist"][aria-label="Library"] [role="tab"]')
    expect(tabs.map(tab => [tab.attributes('data-library-view-tab'), tab.attributes('aria-selected'), tab.attributes('tabindex')]))
      .toEqual([['games', 'true', '0'], ['sources', 'false', '-1']])
    expect(view.findComponent(LibrarySources).exists()).toBe(false)
    // Add games' Connect a Source opens the same view.
    const connect = view.get('[data-library-add-panel] [data-add-source]')
    expect(connect.element.tagName).toBe('BUTTON')
    await connect.trigger('click')
    expect(router.push).toHaveBeenCalledWith({ path: '/apps', query: { view: 'sources' } })
    router.push.mockClear()
    await tabs[1].trigger('click')
    expect(router.push).toHaveBeenCalledWith({ path: '/apps', query: { view: 'sources' } })
    router.push.mockClear()
    await view.get('[data-library-view-tab="games"]').trigger('click')
    expect(router.push).not.toHaveBeenCalled()
  })

  it('shows Sources for ?view=sources and keeps Games mounted behind it', async () => {
    empty()
    view = library({ libraryView: 'sources', findSource: 'heroic-epic' })
    await flushPromises()
    expect(view.get('[data-library-view-tab="sources"]').attributes('aria-selected')).toBe('true')
    const sources = view.findComponent(LibrarySources)
    expect(sources.exists()).toBe(true)
    expect(sources.props('findSource')).toBe('heroic-epic')
    expect(view.get('#library-games-panel').element.style.display).toBe('none')
    expect(view.get('#library-sources-tabpanel').attributes('aria-labelledby')).toBe('library-tab-sources')
  })
})
