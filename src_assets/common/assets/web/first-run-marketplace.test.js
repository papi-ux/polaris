import { enableAutoUnmount, flushPromises, mount } from '@vue/test-utils'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { routeLocationKey, routerKey } from 'vue-router'
import en from './public/assets/locale/en.json'
import LibraryCatalog from './components/LibraryCatalog.vue'
import LibrarySourceReview from './components/LibrarySourceReview.vue'
import WelcomeView from './views/WelcomeView.vue'
import { saveSetupProgress } from './guided-setup.js'
import { clearCachedConfig } from './config-cache.js'

// The first-run Marketplace (#743): a clean host offers the packaged Polaris Catalog. A launcher the host
// found explains a suggestion; it never installs, grants, discovers or imports anything by itself.
const pin = '4'.repeat(64)
const first = fields => ({ api: 4, kind: 'source', publisher: 'Polaris', version: '1.0.0', origin: 'repository', repository_kind: 'polaris',
  compatible: true, trust: 'repository-pinned', ...fields })
const heroic = first({ id: 'heroic-epic', name: 'Heroic', version: '2.0.0', api: 5, stores: ['epic', 'gog', 'amazon', 'sideload'],
  installations: ['native', 'flatpak'], digest: '5'.repeat(64), access: 'Read installed Epic, GOG, Amazon Games and sideloaded game lists in native or Flatpak Heroic.' })
const steam = first({ id: 'steam', name: 'Steam', version: '1.1.0', store: 'steam', installations: ['native'], library_folders: 'player-approved-registered-native',
  digest: 'a'.repeat(64), default_access: 'Read installed app manifests in the default native Steam library.', access: 'Read Steam app manifests in folders you approve.' })
const lutris = first({ id: 'lutris', name: 'Lutris', version: '2.0.0', api: 6, store: 'lutris', installations: ['native', 'flatpak'], digest: '6'.repeat(64),
  access: 'Read installed games in the native or Flatpak Lutris database.' })
const wikimedia = first({ id: 'wikimedia', kind: 'artwork', name: 'Wikidata & Wikimedia Commons', import_source: 'wikimedia', digest: '7'.repeat(64),
  access: 'Search Wikidata and Wikimedia Commons for the game you choose.' })
const icons = { id: 'launcher-icons', kind: 'artwork', name: 'Launcher Icons', version: '1.0.1', api: 1, publisher: 'Polaris', origin: 'bundled', included: true,
  compatible: true, trust: 'reviewed', digest: '9720f130e9dbe56653085cb2cc18df899e0bb3089cfe41accf2fe229931e7fe7', access: 'Supply packaged launcher icons.' }
const offers = [heroic, steam, lutris, wikimedia, icons]

const translate = (key, params = {}) => (key.split('.').reduce((value, part) => value?.[part], en) || key)
  .replace(/\{(\w+)\}/g, (placeholder, name) => params[name] ?? placeholder)
const routerLink = { props: ['to'], computed: { href() { return typeof this.to === 'string' ? this.to : this.to.path + (this.to.query ? '?' + new URLSearchParams(this.to.query) : '') } },
  template: '<a :href="href"><slot /></a>' }
const router = { replace: vi.fn(), push: vi.fn() }
const globalOptions = { mocks: { $t: translate }, provide: { i18n: { t: translate }, [routerKey]: router, [routeLocationKey]: { path: '/setup', query: {} } },
  stubs: { ResourceCard: true, RouterLink: routerLink } }
const ok = body => ({ ok: true, status: 200, json: async () => body })
const reads = ['list', 'browse', 'inspect', 'library-sources']
const writes = calls => calls.filter(q => !reads.includes(q.action))

// A host that answers like the packaged catalog. `presence` is the host-bound hint the browse returns
// for a matched first-party offer. Inspect answers with the offer's own provenance and without the hint.
function host({ available = offers, installed = [], presence = {}, inspect = row => row, extra = {} } = {}) {
  const calls = []
  let rows = installed.map(row => ({ ...row })), revision = 3
  const listing = () => ({ status: true, revision, packages: rows.map(row => ({ ...row })), order: [], host_api: 12, error: '', repositories: [] })
  vi.stubGlobal('fetch', vi.fn(async (url, opts = {}) => {
    if (url === './api/config') return ok({ platform: 'linux', configuration_revision: 'r1' })
    if (url === './api/browser-stream/status') return ok({ build_enabled: true })
    if (url === './api/apps') return ok({ status: true, apps: [], host_uuid: 'fresh-host', desktop_allowed: true })
    if (url === './api/clients/list') return ok({ status: true, named_certs: [] })
    if (extra[url]) return ok(extra[url])
    if (url !== './api/library/catalog') return ok({ status: true })
    const q = opts.body ? JSON.parse(opts.body) : { action: 'list' }
    calls.push(q)
    if (q.action === 'browse') {
      return ok({ ...listing(), index_sha256: pin, repository_error: '', available: available.map(row => {
        const hint = q.launcher_presence === true && presence[row.id]
        return hint ? { ...row, launcher_presence: hint } : { ...row }
      }) })
    }
    if (q.action === 'inspect') {
      const { launcher_presence: _hint, ...candidate } = available.find(row => row.id === (q.repository || q.bundled)) || {}
      return ok({ status: true, candidate: inspect(candidate) })
    }
    if (q.action === 'install') {
      const offer = available.find(row => row.id === q.id)
      rows.push({ ...offer, installed: true, enabled: true, granted: false, state: 'denied' })
      revision++
    } else if (q.action === 'grant' || q.action === 'revoke') {
      rows = rows.map(row => row.id === q.id ? { ...row, granted: q.action === 'grant', state: q.action === 'grant' ? 'enabled' : 'denied' } : row)
      revision++
    } else if (q.action === 'remove') {
      rows = rows.filter(row => row.id !== q.id)
      revision++
    }
    return ok(listing())
  }))
  return calls
}

let view, mountPoint
enableAutoUnmount(afterEach)
beforeEach(() => { localStorage.clear(); sessionStorage.clear(); vi.clearAllMocks() })
afterEach(() => { mountPoint?.remove(); mountPoint = undefined; vi.unstubAllGlobals(); clearCachedConfig() })
async function settle() { for (let i = 0; i < 4; i++) { await flushPromises(); await new Promise(resolve => setTimeout(resolve)) } }
async function open(props = {}) {
  mountPoint = document.body.appendChild(document.createElement('div'))
  view = mount(LibraryCatalog, { props, attachTo: mountPoint, global: globalOptions })
  await settle()
  return view
}
const section = () => view.find('[data-first-run-suggestions]')
const suggested = () => view.findAll('[data-suggestion]').map(el => el.attributes('data-suggestion'))
const press = async el => { el.element.focus(); el.element.dispatchEvent(new MouseEvent('click', { bubbles: true, detail: 0 })); await settle() }

describe('one detected launcher', () => {
  it('names the suggested package and why, shows the exact access before Connect, and visiting changes nothing', async () => {
    const calls = host({ presence: { 'heroic-epic': 'flatpak' } })
    await open()
    expect(calls.find(q => q.action === 'browse')).toEqual({ action: 'browse', launcher_presence: true })
    expect(section().get('h2').text()).toBe('Suggested for This PC')
    expect(suggested()).toEqual(['heroic-epic'])
    const card = view.get('[data-suggestion="heroic-epic"]')
    expect(card.attributes('data-launcher-presence')).toBe('flatpak')
    expect(card.get('[data-suggestion-reason]').text()).toBe('Launcher found on this PC · Flatpak')
    // The capability line would repeat the access, so on a suggestion it sits in Details.
    expect(card.get('[data-suggestion-details] [data-suggestion-capability]').text()).toContain('Finds installed games from Epic, GOG and Amazon Games, plus games you sideloaded in Heroic')
    expect(card.findAll('.market-capability').filter(el => !el.element.closest('details'))).toEqual([])
    const access = card.get('[data-suggestion-access]')
    expect(access.text()).toContain(heroic.access)
    const connect = card.get('[data-suggestion-connect]')
    expect(connect.text()).toBe('Connect Heroic games')
    // The access is in the same view, before the button, and the button's description names it.
    expect(access.element.compareDocumentPosition(connect.element) & Node.DOCUMENT_POSITION_FOLLOWING).toBeTruthy()
    expect(connect.attributes('aria-describedby')).toContain(access.attributes('id'))
    expect(card.get('[data-plugin-meta]').text()).toBe('Polaris · v2.0.0 · Polaris Catalog')
    const details = card.get('[data-suggestion-details]').text()
    expect(details).toContain('heroic-epic')
    expect(details).toContain(heroic.digest)
    expect(section().get('[data-suggestion-intro]').text()).toBe('Connect a game source, then choose which games to add.')
    // Keyboard order: Connect, then Not Now, then Details.
    const order = [...card.element.querySelectorAll('button, summary')].map(el => el.matches('[data-suggestion-connect]') ? 'connect' : el.matches('[data-suggestion-dismiss]') ? 'dismiss' : 'details')
    expect(order).toEqual(['connect', 'dismiss', 'details'])
    expect(card.get('[data-suggestion-dismiss]').text()).toBe('Not Now')
    // Browse All stays below: every offer keeps its card, and the host's hint shows on Heroic's.
    expect(view.get('article[data-plugin="heroic-epic"] [data-launcher-presence-mark]').text()).toBe('Launcher found on this PC · Flatpak')
    expect(view.get('article[data-plugin="steam"]').find('[data-launcher-presence-mark]').exists()).toBe(false)
    expect(view.get('article[data-plugin="steam"] [data-plugin-meta]').text()).toBe('Polaris · v1.1.0 · Polaris Catalog')
    expect(view.get('article[data-plugin="launcher-icons"] [data-plugin-meta]').text()).toBe('Polaris · v1.0.1 · Host-Reviewed Bytes')
    expect(writes(calls)).toEqual([])
  })

  it.each([
    ['Marketplace', {}, '/apps?import=review&source=heroic-epic'],
    ['Library Add a Source', { libraryFlow: true, initialFilter: 'source' }, '/apps?import=review&source=heroic-epic'],
    ['Guided Setup source step', { sourceSetup: true }, '/apps?setup=review&source=heroic-epic'],
  ])('connects only on the press, then offers Review Games in the same place (%s)', async (_entry, props, review) => {
    const calls = host({ presence: { 'heroic-epic': 'flatpak' } })
    await open(props)
    expect(writes(calls)).toEqual([])
    await press(view.get('[data-suggestion-connect]'))
    expect(writes(calls)).toEqual([
      { action: 'install', repository: 'heroic-epic', index_sha256: pin, id: 'heroic-epic', confirmed: heroic.digest, revision: 3, grant: false },
      { action: 'grant', id: 'heroic-epic', revision: 4 },
    ])
    const done = view.get('[data-suggestion-connected="heroic-epic"]')
    expect(done.text()).toContain('Heroic games connected')
    const link = done.get('[data-suggestion-review]')
    expect(link.text()).toBe('Review Heroic Games')
    expect(link.attributes('href')).toBe(review)
    expect(document.activeElement).toBe(link.element)
    // Nothing was discovered or imported: the review waits in the Library for the player.
    expect(calls.some(q => ['discover', 'confirm-import', 'link'].includes(q.action))).toBe(false)
  })
})

describe('launcher presence and connected games', () => {
  it('names the detected launcher and connects its games only after the player chooses it', async () => {
    const calls = host({ available: [lutris], presence: { lutris: 'native' } })
    await open()
    const card = () => view.get('article[data-plugin="lutris"]')
    expect(card().get('[data-launcher-presence-mark]').text()).toBe('Launcher found on this PC · Native')
    expect(card().find('[data-installed-mark]').exists()).toBe(false)
    expect(view.get('[data-suggestion-connect]').text()).toBe('Connect Lutris games')
    expect(writes(calls)).toEqual([])

    await press(view.get('[data-suggestion-connect]'))
    expect(card().get('.market-status').text()).toContain('Lutris games connected')
    expect(card().get('[data-library-review]').text()).toBe('Review Lutris Games')
    expect(view.get('[data-suggestion-connected="lutris"] h3').text()).toBe('Lutris games connected')

    const manage = card().get('[data-plugin-manage]')
    await press(manage.findAll('button').find(b => b.text() === 'Revoke Access'))
    expect(view.find('[data-suggestion-connected="lutris"]').exists()).toBe(false)
    expect(card().get('.market-status').text()).toContain('Lutris games disconnected')
    expect(card().find('[data-library-review]').exists()).toBe(false)
    expect(card().get('[data-plugin-manage]').findAll('button').some(b => b.text() === 'Grant Access')).toBe(true)
    expect(writes(calls).map(q => q.action)).toEqual(['install', 'grant', 'revoke'])
  })

  it('keeps a disabled source and its available update in Installed with optional controls under Manage', async () => {
    const installed = [{ ...lutris, installed: true, enabled: false, granted: true, state: 'disabled', version: '1.0.0' }]
    const calls = host({ available: [lutris], presence: { lutris: 'flatpak' }, installed })
    await open({ libraryFlow: true })
    const card = view.get('article[data-plugin="lutris"]')
    expect(card.find('[data-installed-mark]').exists()).toBe(true)
    expect(card.get('.market-status').text()).toContain('Lutris games disconnected')
    expect(view.find('[data-first-run-suggestions]').exists()).toBe(false)
    expect(card.find('.market-actions button').exists()).toBe(false)
    expect(card.get('[data-review-update]').element.closest('[data-plugin-manage]')).toBeTruthy()
    expect(writes(calls)).toEqual([])
  })
})

describe('no suggestion without verified first-party bytes', () => {
  it.each([
    ['no launcher found', { presence: {} }],
    ['a value the console does not know', { presence: { 'heroic-epic': 'portable' } }],
    ['a community copy with a familiar ID', { available: [{ ...heroic, origin: 'community', repository_kind: undefined, source_id: 'c1', index_sha256: '8'.repeat(64), repository_url: 'https://example.invalid/index.json' }], presence: { 'heroic-epic': 'flatpak' } }],
    ['a separately authored mirror', { available: [{ ...heroic, repository_kind: 'mirror' }], presence: { 'heroic-epic': 'flatpak' } }],
    ['bytes inspect could not match', { presence: { 'heroic-epic': 'flatpak' }, inspect: row => ({ ...row, digest: '0'.repeat(64) }) }],
    ['an incompatible offer', { available: [{ ...heroic, compatible: false }], presence: { 'heroic-epic': 'flatpak' } }],
  ])('keeps Browse All and Skip only: %s', async (_case, options) => {
    const calls = host(options)
    await open({ sourceSetup: true })
    expect(section().exists()).toBe(false)
    expect(view.find('[data-setup-return]').attributes('href')).toBe('/setup')
    expect(view.findAll('article[data-plugin]').length).toBeGreaterThan(0)
    if (options.available?.[0]?.repository_kind !== undefined || options.available?.[0]?.origin === 'community') {
      expect(view.find('[data-launcher-presence-mark]').exists()).toBe(false)
    }
    expect(writes(calls)).toEqual([])
  })

  it('never suggests a launcher whose source is already installed, including one installed without access', async () => {
    const calls = host({ presence: { 'heroic-epic': 'native' }, installed: [{ ...heroic, installed: true, enabled: true, granted: false, state: 'denied' }] })
    await open({ libraryFlow: true, initialFilter: 'source' })
    expect(section().exists()).toBe(false)
    // The returning player's own controls are where they were.
    const card = view.get('article[data-plugin="heroic-epic"]')
    expect(card.get('[data-installed-mark]').text()).toContain('Installed')
    expect(card.findAll('button').some(button => button.text() === 'Grant Access')).toBe(true)
    expect(writes(calls)).toEqual([])
  })
})

describe('inspect provenance decides', () => {
  const unlabel = ({ repository_kind: _kind, ...rest }) => rest
  it.each([
    ['an unlabelled candidate', unlabel],
    ['a candidate that names a mirror', row => ({ ...row, repository_kind: 'mirror' })],
  ])('a packaged browse followed by %s is neither suggested nor called the Polaris Catalog', async (_case, inspect) => {
    const calls = host({ presence: { 'heroic-epic': 'flatpak' }, inspect })
    await open()
    expect(section().exists()).toBe(false)
    const card = view.get('article[data-plugin="heroic-epic"]')
    expect(card.find('[data-launcher-presence-mark]').exists()).toBe(false)
    expect(card.get('[data-plugin-meta]').text()).toBe('Polaris · v2.0.0 · Verified against the configured repository')
    expect(card.findAll('button').some(button => button.text() === 'Connect Heroic games')).toBe(true)
    expect(writes(calls)).toEqual([])
  })

  it.each([
    ['labelled', row => row, 'Polaris Catalog', 'Configured Repository'],
    ['unlabelled', unlabel, 'Configured Repository', 'Polaris Catalog'],
  ])('the update review names the catalog only from the %s candidate', async (_case, inspect, shown, hidden) => {
    const installed = { ...heroic, version: '1.1.0', digest: '3'.repeat(64), installed: true, enabled: true, granted: true, state: 'enabled' }
    const calls = host({ available: [heroic], installed: [installed], inspect })
    await open()
    await press(view.get('article[data-plugin="heroic-epic"] [data-review-update]'))
    const facts = view.get('[data-package-review] [data-package-provenance]').text()
    expect(facts).toContain(shown)
    expect(facts).not.toContain(hidden)
    expect(writes(calls)).toEqual([])
  })
})

describe('several detected launchers', () => {
  it('lists each found launcher with its own access and preselects none', async () => {
    const calls = host({ presence: { steam: 'native', 'heroic-epic': 'flatpak' } })
    await open({ sourceSetup: true })
    expect(suggested().sort()).toEqual(['heroic-epic', 'steam'])
    expect(section().get('[data-suggestion-intro]').text()).toContain('Polaris found 2 launchers')
    expect(view.get('[data-suggestion="steam"] [data-suggestion-reason]').text()).toBe('Launcher found on this PC · Native')
    const steamAccess = view.get('[data-suggestion="steam"] [data-suggestion-access]').text()
    expect(steamAccess).toContain(steam.default_access)
    expect(steamAccess).toContain(steam.access)
    expect(view.findAll('[data-suggestion-connect]').map(button => button.text()).sort()).toEqual(['Connect Heroic games', 'Connect Steam games'])
    expect(view.findAll('input[type="checkbox"], input[type="radio"]').filter(el => el.element.closest('[data-first-run-suggestions]'))).toEqual([])
    expect(document.activeElement?.closest?.('[data-first-run-suggestions]')).toBeFalsy()
    expect(writes(calls)).toEqual([])
  })
})

describe('the player’s choice is kept', () => {
  it('Not Now hides the suggestion in this browser, writes nothing to the host and leaves the card in Browse All', async () => {
    const calls = host({ presence: { 'heroic-epic': 'flatpak' } })
    await open()
    await press(view.get('[data-suggestion-dismiss]'))
    expect(section().exists()).toBe(false)
    expect(document.activeElement).toBe(view.get('[aria-label="Filter Plugins"] button[aria-pressed="true"]').element)
    expect(view.get('article[data-plugin="heroic-epic"] [data-launcher-presence-mark]').exists()).toBe(true)
    view.unmount(); mountPoint.remove()
    await open({ sourceSetup: true })
    expect(section().exists()).toBe(false)
    expect(writes(calls)).toEqual([])
  })

  it('a returning player with a connected source sees no suggestion on an ordinary visit', async () => {
    const calls = host({ presence: { 'heroic-epic': 'flatpak' }, installed: [{ ...steam, installed: true, enabled: true, granted: true, state: 'enabled' }] })
    await open()
    expect(section().exists()).toBe(false)
    expect(view.get('article[data-plugin="heroic-epic"] [data-launcher-presence-mark]').exists()).toBe(true)
    view.unmount(); mountPoint.remove()
    await open({ libraryFlow: true, initialFilter: 'source' })
    expect(suggested()).toEqual(['heroic-epic'])
    expect(writes(calls)).toEqual([])
  })

  it('uninstalling a suggested source is remembered, so the suggestion does not return', async () => {
    const calls = host({ presence: { 'heroic-epic': 'flatpak' }, installed: [{ ...heroic, installed: true, enabled: true, granted: true, state: 'enabled' }] })
    await open({ libraryFlow: true, initialFilter: 'source' })
    const card = view.get('article[data-plugin="heroic-epic"]')
    await press(card.findAll('button').find(button => button.text() === 'Uninstall'))
    expect(writes(calls).map(q => q.action)).toEqual(['remove'])
    await view.get('[data-filter="source"]').trigger('click')
    await settle()
    expect(view.find('article[data-plugin="heroic-epic"]').exists()).toBe(true)
    expect(section().exists()).toBe(false)
  })

  it('keeps the host hint through a Plugin Repositories readback only for the same bytes', async () => {
    host({ presence: { 'heroic-epic': 'flatpak' } })
    await open()
    expect(suggested()).toEqual(['heroic-epic'])
    const accept = view.findComponent({ name: 'MarketplaceRepositories' })
    expect(accept.exists()).toBe(false)
    await view.get('[data-repository-manager]').trigger('click')
    const readback = { status: true, revision: 3, packages: [], order: [], host_api: 12, repositories: [], index_sha256: pin, repository_error: '' }
    await view.findComponent({ name: 'MarketplaceRepositories' }).props('acceptBrowse')({ ...readback, available: [{ ...heroic }] })
    await settle()
    expect(suggested()).toEqual(['heroic-epic'])
    await view.findComponent({ name: 'MarketplaceRepositories' }).props('acceptBrowse')({ ...readback, available: [{ ...heroic, digest: '1'.repeat(64) }] })
    await settle()
    expect(suggested()).toEqual([])
  })

  it.each([
    ['an explicit mirror', { repository_kind: 'mirror' }],
    ['a repository that does not name its catalog', { repository_kind: undefined }],
  ])('after a packaged read, %s with the same bytes keeps its card but never inherits the suggestion', async (_case, kind) => {
    const mirror = { ...heroic, ...kind }
    const calls = host({ presence: { 'heroic-epic': 'flatpak' } })
    await open()
    expect(suggested()).toEqual(['heroic-epic'])
    await view.get('[data-repository-manager]').trigger('click')
    const readback = { status: true, revision: 3, packages: [], order: [], host_api: 12, repositories: [], index_sha256: pin, repository_error: '' }
    // The same digest from a configured mirror, read back without hints; inspect answers for the mirror too.
    vi.mocked(fetch).mockImplementation(async (_url, opts = {}) => {
      const q = opts.body ? JSON.parse(opts.body) : { action: 'list' }
      calls.push(q)
      if (q.action === 'inspect') return ok({ status: true, candidate: { ...mirror } })
      return ok({ ...readback })
    })
    await view.findComponent({ name: 'MarketplaceRepositories' }).props('acceptBrowse')({ ...readback, available: [{ ...mirror }] })
    await settle()
    expect(suggested()).toEqual([])
    const card = view.get('article[data-plugin="heroic-epic"]')
    expect(card.find('[data-launcher-presence-mark]').exists()).toBe(false)
    expect(card.get('[data-plugin-meta]').text()).toBe('Polaris · v2.0.0 · Verified against the configured repository')
    expect(card.findAll('button').some(button => button.text() === 'Connect Heroic games')).toBe(true)
    expect(writes(calls)).toEqual([])
  })
})

describe('Guided Setup: Choose What to Play', () => {
  async function setupStep(options) {
    const calls = host({ ...options, extra: { './api/setup/hardware': { status: true }, './api/support/network-path-probe': { status: true } } })
    saveSetupProgress('fresh-host', 'library')
    mountPoint = document.body.appendChild(document.createElement('div'))
    view = mount(WelcomeView, { props: { secured: true }, attachTo: mountPoint, global: globalOptions })
    await settle(); await settle()
    return calls
  }

  it('shows the suggestion inside the step, keeps Browse All, manual and Finish, and changes nothing on arrival', async () => {
    const calls = await setupStep({ presence: { 'heroic-epic': 'flatpak' } })
    const step = view.get('[data-guided-step="library"]')
    expect(step.get('[data-first-run-suggestions] [data-suggestion="heroic-epic"] [data-suggestion-reason]').text()).toBe('Launcher found on this PC · Flatpak')
    // The step's heading is the h2; the suggestion sits below it.
    expect(step.get('[data-first-run-suggestions] h3').text()).toBe('Suggested for This PC')
    expect(step.get('[data-suggestion="heroic-epic"] h4').text()).toBe('Heroic')
    // The step is not a second Marketplace: no shelf, filters or Marketplace heading.
    expect(step.find('article[data-plugin]').exists()).toBe(false)
    expect(step.find('[aria-label="Filter Plugins"]').exists()).toBe(false)
    expect(view.findAll('h1').map(h => h.text())).toEqual(['Guided Setup'])
    const browse = step.get('[data-setup-source]')
    expect(browse.text()).toBe('Browse All Sources')
    expect(browse.attributes('href')).toBe('/plugins?setup=source')
    expect(step.get('[data-setup-manual]').text()).toBe('Add a Game Manually')
    expect(step.text()).toContain(en.guided.skip_library)
    expect(view.get('[data-setup-finish]').text()).toBe('Finish Setup')
    expect(writes(calls)).toEqual([])
  })

  it('connects in place and sends Review Games to the Library review that returns to setup', async () => {
    const calls = await setupStep({ presence: { 'heroic-epic': 'flatpak' } })
    await press(view.get('[data-suggestion-connect]'))
    expect(writes(calls).map(q => q.action)).toEqual(['install', 'grant'])
    const link = view.get('[data-suggestion-connected="heroic-epic"] [data-suggestion-review]')
    expect(link.attributes('href')).toBe('/apps?setup=review&source=heroic-epic')
    expect(document.activeElement).toBe(link.element)
    expect(router.push).not.toHaveBeenCalled()
  })

  it('shows a connected source again on return, and keeps the general choice when nothing was found', async () => {
    await setupStep({ installed: [{ ...heroic, installed: true, enabled: true, granted: true, state: 'enabled' }] })
    const done = view.get('[data-suggestion-connected="heroic-epic"]')
    expect(done.get('h4').text()).toBe('Heroic games connected')
    expect(done.text()).toContain('Access granted. Choose which games to import.')
    expect(done.get('[data-suggestion-review]').attributes('href')).toBe('/apps?setup=review&source=heroic-epic')
    // The connected source leads; the general link steps back to Browse All.
    expect(view.get('[data-setup-source]').text()).toBe('Browse All Sources')
    expect(view.get('[data-setup-source]').classes()).toContain('settings-action-button-secondary')
    view.unmount(); mountPoint.remove(); localStorage.clear()
    const calls = await setupStep({ presence: {} })
    expect(view.find('[data-first-run-suggestions]').exists()).toBe(false)
    expect(view.get('[data-setup-source]').text()).toBe('Connect a Game Source')
    expect(writes(calls)).toEqual([])
  })
})

describe('arriving at the Library review', () => {
  it('puts focus on Review Games for the named source without discovering it', async () => {
    const actions = []
    vi.stubGlobal('fetch', vi.fn(async (_url, opts) => {
      const body = opts?.body ? JSON.parse(opts.body) : { action: 'list' }
      actions.push(body.action)
      return ok(body.action === 'list' ? { status: true, packages: [] } : { status: true, connected: [{ id: 'heroic-epic', name: 'Heroic' }], visibility: [] })
    }))
    mountPoint = document.body.appendChild(document.createElement('div'))
    view = mount(LibrarySourceReview, { props: { reviewSource: 'heroic-epic' }, attachTo: mountPoint, global: globalOptions })
    await settle()
    expect(document.activeElement).toBe(view.get('[data-review-games="heroic-epic"]').element)
    expect(actions).not.toContain('discover')
  })

  it('does not take focus the player already moved', async () => {
    vi.stubGlobal('fetch', vi.fn(async () => ok({ status: true, connected: [{ id: 'heroic-epic', name: 'Heroic' }], visibility: [], packages: [] })))
    const elsewhere = document.body.appendChild(document.createElement('button'))
    elsewhere.focus()
    mountPoint = document.body.appendChild(document.createElement('div'))
    view = mount(LibrarySourceReview, { props: { reviewSource: 'heroic-epic' }, attachTo: mountPoint, global: globalOptions })
    await settle()
    expect(document.activeElement).toBe(elsewhere)
    elsewhere.remove()
  })
})
