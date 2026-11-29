import english from './public/assets/locale/en.json'
import { mount, flushPromises } from '@vue/test-utils'
import { afterEach, expect, it, vi } from 'vitest'
import LibraryCatalog from './components/LibraryCatalog.vue'
import { clearCachedConfig } from './config-cache.js'
import { purposeLine, searchText, sourceCapability } from './marketplace-capability.js'

// The Marketplace page: one heading, the mascot, categories, honest source lines and access before install.
const pin = '2'.repeat(64)

it('finds the offline gamelist and keyless Wikimedia options by the work a player wants to do', () => {
  const local = { id: 'es-de-library', kind: 'artwork', import_source: 'selected-gamelist' }
  const online = { id: 'wikimedia', kind: 'artwork', import_source: 'wikimedia' }
  expect(searchText(local)).toMatch(/gamelist.*offline/)
  expect(searchText(online)).toContain('no api key')
  expect(searchText({ id: 'heroic-epic', kind: 'source', store: 'epic' })).not.toContain('gog')
})

it.each([
  ['mame-machines', 'source', '3e3e0cf43f29756fede1d4d6eade300a71bb9142c5fa99380001056cf044cf40', 'MAME machine list'],
  ['launcher-icons', 'artwork', '9720f130e9dbe56653085cb2cc18df899e0bb3089cfe41accf2fe229931e7fe7', 'Steam Big Picture'],
  ['library-summary', 'tool', '9fc3d09edcde8aaa953f61349a3ba2af32c0a747eeb1d16b547610469df7a3ca', 'Counts the games'],
  ['workshop-shelf', 'source', '749195c96d0be5037f9295b8097eb0d326d27292f352c47ca0dae5b767102d73', 'Workshop Shelf file'],
  ['steamgriddb', 'artwork', '4038f5a5b7b43f73dd20cbc0ca2fda11de70ccddc63518bd6c6c33f4b56441bf', 'on SteamGridDB'],
])('describes the current catalog offer for %s', (id, kind, digest, description) => {
  expect(purposeLine({ id, kind, digest })).toContain(description)
  expect(purposeLine({ id, kind, digest: 'f'.repeat(64) })).not.toContain(description)
})

it('describes the declared reader even when a third party chooses a different package ID', () => {
  expect(sourceCapability({ id: 'heroic-tools', api: 4, kind: 'source', store: 'steam', library_folders: true })).toContain('Steam library')
  expect(sourceCapability({ id: 'community-collection', api: 1, kind: 'source', store: 'epic' })).toContain('in Heroic')
})
// The original Epic-only Heroic package bytes the helper recognizes, and a later compatible update.
const legacyHeroic = { id: 'heroic-epic', kind: 'source', name: 'Epic games in Heroic', version: '1.1.0', api: 1, publisher: 'Polaris',
  digest: '327fc989f9c9ec0fb227532b188e8df7cedbe6d45a261f0017b8eb22780e90e9', origin: 'repository', compatible: true, trust: 'repository-pinned',
  store: 'epic', installations: ['native', 'flatpak'], access: 'Read the Legendary installed list in Heroic' }
const heroicUpdate = { ...legacyHeroic, name: 'Heroic', version: '2.0.0', api: 5, digest: '5'.repeat(64), store: undefined,
  stores: ['epic', 'gog', 'amazon', 'sideload'], access: 'Read installed Epic, GOG, Amazon and sideloaded game lists in Heroic' }
const steam = { id: 'steam', kind: 'source', name: 'Steam', version: '1.0.0', api: 1, publisher: 'Polaris', digest: '6'.repeat(64), origin: 'repository',
  compatible: true, trust: 'repository-pinned', store: 'steam', installations: ['native'], access: 'Read installed Steam app manifests' }
const custom = { id: 'arcade-shelf', kind: 'artwork', name: 'mIxEd cAsE Arcade shelf', version: '0.3.1', api: 1, publisher: 'An Independent Author',
  digest: '7'.repeat(64), origin: 'repository', compatible: true, trust: 'repository-pinned', access: 'Match library titles and supply packaged pictures' }
const tool = { id: 'summary', kind: 'tool', name: 'Counts', version: '1.0.0', api: 1, publisher: 'Polaris', digest: '8'.repeat(64), origin: 'repository',
  compatible: true, trust: 'repository-pinned', access: 'Read saved game sources' }

let view, mountPoint
afterEach(() => { view?.unmount(); mountPoint?.remove(); mountPoint = undefined; vi.unstubAllGlobals(); clearCachedConfig() })
const routerLink = { props: ['to'], computed: { href() { return typeof this.to === 'string' ? this.to : this.to.path + (this.to.query ? '?' + new URLSearchParams(this.to.query) : '') } }, template: '<a :href="href"><slot /></a>' }
const $t = key => key.split('.').reduce((v, k) => v?.[k], english) ?? key

function host({ installed = [], offers = [legacyHeroic, steam, custom, tool], platform = 'linux' } = {}) {
  const calls = []
  let rows = installed.map(row => ({ ...row })), revision = 3
  const listing = () => ({ status: true, revision, packages: rows.map(row => ({ ...row })), order: [], host_api: 5 })
  vi.stubGlobal('fetch', vi.fn(async (url, opts = {}) => {
    if (url === './api/config') return { ok: true, json: async () => ({ platform }) }
    if (url === './api/browser-stream/status') return { ok: true, json: async () => ({ build_enabled: true }) }
    const q = opts.body ? JSON.parse(opts.body) : { action: 'list' }
    calls.push(q)
    let out = listing()
    if (q.action === 'browse') out = { ...listing(), available: offers.map(row => ({ ...row })), index_sha256: pin, repository_error: '' }
    else if (q.action === 'inspect') out = { status: true, candidate: { ...offers.find(row => row.id === q.repository) } }
    else if (q.action === 'update') {
      const next = offers.find(row => row.id === q.id)
      rows = rows.map(row => row.id === q.id ? { ...next, installed: true, enabled: row.enabled, granted: false, state: 'denied' } : row)
      revision++
      out = listing()
    } else if (q.action === 'grant') {
      rows = rows.map(row => row.id === q.id ? { ...row, granted: true, state: 'enabled' } : row)
      revision++
      out = listing()
    }
    return { ok: true, json: async () => out }
  }))
  return calls
}
async function open(props = {}) {
  mountPoint = document.body.appendChild(document.createElement('div'))
  view = mount(LibraryCatalog, { props, attachTo: mountPoint, global: { mocks: { $t }, stubs: { RouterLink: routerLink } } })
  await flushPromises()
}
const card = id => view.get(`article[data-plugin="${id}"]`)
const titles = () => view.findAll('article [data-plugin-title]').map(el => el.text())
const filter = label => view.findAll('[aria-label="Filter Plugins"] button').find(el => el.text() === label)
const writes = calls => calls.filter(q => !['list', 'browse', 'inspect'].includes(q.action))

it.each([['available', false], ['connected', true], ['revoked', true]])('names the Lutris source action when %s', async (state, installed) => {
  const lutris = { ...steam, id: 'lutris', name: 'Lutris', store: 'lutris', version: '2.0.0', api: 6,
    installations: ['native', 'flatpak'], access: 'Read installed games in the Lutris database' }
  const granted = state === 'connected'
  const calls = host({ offers: [lutris], installed: installed ? [{ ...lutris, enabled: true, installed: true, granted, state: granted ? 'enabled' : 'denied' }] : [] })
  await open({ libraryFlow: true })
  const row = card('lutris')
  expect(row.get('[data-plugin-title]').text()).toBe('Lutris')
  expect(row.find('[data-installed-mark]').exists()).toBe(installed)
  if (installed) expect(row.get('[data-installed-mark]').text()).toContain('Source Installed')
  else {
    const action = row.findAll('button').find(button => button.text() === 'Connect Lutris games')
    expect(action).toBeDefined()
    expect(row.get('[data-plugin-access]').element.compareDocumentPosition(action.element) & Node.DOCUMENT_POSITION_FOLLOWING).toBeTruthy()
  }
  if (granted) expect(row.get('[data-library-review]').attributes('href')).toContain('source=lutris')
  if (state === 'revoked') expect(row.findAll('button').some(button => button.text() === 'Grant Access')).toBe(true)
  expect(writes(calls)).toEqual([])
})

it('leads with one Marketplace heading and the original Polaris mascot, and opening it changes nothing', async () => {
  const calls = host(); await open()
  expect(view.findAll('h1').map(h => h.text())).toEqual(['Marketplace'])
  expect(view.find('.market-hero').text()).not.toContain('Plugins')
  // The shared .polaris-mascot paints the original vector in the active theme's ink; it carries no text or image role.
  const mascot = view.get('.market-hero .polaris-mascot.market-mascot')
  expect(mascot.element.tagName).toBe('SPAN')
  expect(mascot.attributes('aria-hidden')).toBe('true')
  expect(mascot.text()).toBe('')
  expect(view.find('.market-hero img').exists()).toBe(false)
  expect(view.find('.market-hero-art').exists()).toBe(false)
  expect(view.get('[data-marketplace-library]').attributes('href')).toBe('/apps')
  expect(writes(calls)).toEqual([])
  expect(view.findAll('[data-market-expectation]')).toHaveLength(1)
})

it('names packages by their curated title and keeps every author-entered name literal', async () => {
  host(); await open()
  expect(titles()).toEqual(['Heroic', 'Steam', 'mIxEd cAsE Arcade shelf', 'Counts'])
  expect(card('heroic-epic').attributes('aria-label')).toBe('Heroic')
  expect(card('arcade-shelf').attributes('aria-label')).toBe(custom.name)
  // The declared historical name, version, digest and publisher remain available, unchanged.
  const details = card('heroic-epic').get('[data-plugin-details]').text()
  expect(details).toContain('Epic games in Heroic')
  expect(details).toContain(legacyHeroic.digest)
  expect(card('heroic-epic').get('[data-plugin-meta]').text()).toBe('Polaris · v1.1.0 · Verified against the configured repository')
  expect(card('arcade-shelf').get('[data-plugin-details]').text()).not.toContain('Package Name')
})

it('says honestly that the original Heroic package finds Epic games only, and lists every store the update declares', async () => {
  // The host may list installation types in any order; the line reads Native before Flatpak.
  host({ offers: [{ ...legacyHeroic, installations: ['flatpak', 'native'] }] }); await open()
  expect(card('heroic-epic').get('[data-plugin-capability]').text())
    .toBe('Finds installed games from Epic in Heroic (Native or Flatpak). Not included: GOG, Amazon Games and sideloaded games.')
  view.unmount(); mountPoint.remove()
  host({ offers: [heroicUpdate] }); await open()
  expect(card('heroic-epic').get('[data-plugin-title]').text()).toBe('Heroic')
  expect(card('heroic-epic').get('[data-plugin-capability]').text())
    .toBe('Finds installed games from Epic, GOG and Amazon Games, plus games you sideloaded in Heroic (Native or Flatpak).')
  expect(card('heroic-epic').get('[data-plugin-details]').text()).toContain('Epic Games Store, GOG, Amazon Games, Sideloaded')
})

it('shows access before the install action on every card', async () => {
  host(); await open()
  for (const [row, label] of [[legacyHeroic, 'Connect Heroic games'], [steam, 'Connect Steam games'], [custom, 'Install'], [tool, 'Install']]) {
    const el = card(row.id).element
    const access = el.querySelector('[data-plugin-access]'), install = Array.from(el.querySelectorAll('button')).find(b => b.textContent.trim() === label)
    expect(access.textContent).toContain(row.access)
    expect(access.compareDocumentPosition(install) & Node.DOCUMENT_POSITION_FOLLOWING).toBeTruthy()
  }
})

it('filters by category, searches curated and declared names and stores, and resets an empty view', async () => {
  host({ offers: [heroicUpdate, steam, custom, tool] }); await open()
  expect(view.findAll('[aria-label="Filter Plugins"] button').map(b => b.attributes('aria-label'))).toEqual(['All Plugins', 'Installed', 'Game Sources', 'Art & Metadata', 'Tools', 'Built-In'])
  expect(view.get('[data-filter="installed"] .market-filter-count').text()).toBe('(0)')
  await filter('Game Sources').trigger('click')
  expect(titles()).toEqual(['Heroic', 'Steam'])
  await filter('Art & Metadata').trigger('click'); expect(titles()).toEqual([custom.name])
  await filter('Tools').trigger('click'); expect(titles()).toEqual(['Counts'])
  await filter('All Plugins').trigger('click')
  const search = view.get('input[type="search"]')
  await search.setValue('gog'); expect(titles()).toEqual(['Heroic'])
  await search.setValue('MIXED case'); expect(titles()).toEqual([custom.name])
  await search.setValue('independent author'); expect(titles()).toEqual([custom.name])
  await filter('Tools').trigger('click')
  await search.setValue('nothing like this')
  expect(view.get('[data-market-empty]').text()).toContain('No plugins match this view.')
  await view.get('[data-market-show-all]').trigger('click'); await flushPromises()
  expect(filter('All Plugins').attributes('aria-pressed')).toBe('true')
  expect(document.activeElement).toBe(filter('All Plugins').element)
  await view.get('[data-market-empty] button').trigger('click'); await flushPromises()
  expect(search.element.value).toBe('')
  expect(document.activeElement).toBe(search.element)
  expect(titles()).toHaveLength(4)
})

it('lists built-in features with their own pages and nothing to install', async () => {
  host(); await open()
  await filter('Built-In').trigger('click')
  expect(view.findAll('article')).toHaveLength(0)
  const builtIns = view.get('[data-built-in-features]')
  expect(builtIns.findAll('[data-built-in]').map(el => el.attributes('data-built-in'))).toEqual(['browser-stream', 'spaces'])
  expect(builtIns.findAll('a').map(a => a.attributes('href'))).toEqual(['/browser-stream', '/spaces'])
  expect(builtIns.findAll('button')).toHaveLength(0)
  view.unmount(); mountPoint.remove(); clearCachedConfig()
  host({ platform: 'windows' }); await open()
  expect(view.findAll('[data-built-in]').map(el => el.attributes('data-built-in'))).toEqual(['browser-stream'])
})

it('opens on the category a link names and returns a connected source to its Library review', async () => {
  const connected = { ...steam, installed: true, enabled: true, granted: true, state: 'enabled' }
  const calls = host({ installed: [connected], offers: [steam, legacyHeroic] }); await open({ libraryFlow: true, initialFilter: 'source' })
  expect(filter('Game Sources').attributes('aria-pressed')).toBe('true')
  expect(view.get('[data-marketplace-library]').text()).toBe('Back to Library')
  const review = card('steam').get('[data-library-review]')
  expect(review.text()).toBe('Review Steam Games')
  expect(review.attributes('href')).toBe('/apps?import=review&source=steam')
  expect(card('heroic-epic').find('[data-library-review]').exists()).toBe(false)
  // The next step stays visible; removing and other changes are under Manage Plugin.
  const manage = card('steam').get('[data-plugin-manage]')
  expect(manage.element.contains(review.element)).toBe(false)
  expect(manage.findAll('button').map(b => b.text())).toEqual(['Disconnect Source', 'Revoke Access', 'Check Source Files', 'Uninstall'])
  expect(card('steam').get('.market-actions').findAll('button')).toHaveLength(0)
  expect(view.find('[data-setup-review]').exists()).toBe(false)
  expect(writes(calls)).toEqual([])
})

it('keeps guided and first-run setup on their own flows', async () => {
  const connected = { ...steam, installed: true, enabled: true, granted: true, state: 'enabled' }
  host({ installed: [connected] }); await open({ sourceSetup: true })
  expect(card('steam').find('[data-library-review]').exists()).toBe(false)
  expect(card('steam').get('[data-setup-review]').attributes('href')).toBe('/apps?setup=review&source=steam')
  expect(view.findAll('[aria-label="Filter Plugins"] button').map(b => b.text())).not.toContain('Built-In')
  view.unmount(); mountPoint.remove()
  host(); await open({ setupMode: true })
  expect(view.find('h1').exists()).toBe(false)
  expect(view.find('.market-hero').exists()).toBe(false)
  expect(view.find('[data-built-in-features]').exists()).toBe(false)
})

it('reviews a broader update with the current and new scope, needs a separate grant afterwards, and keeps access on cancel', async () => {
  const installed = { ...legacyHeroic, installed: true, enabled: true, granted: true, state: 'enabled' }
  const calls = host({ installed: [installed], offers: [heroicUpdate] }); await open()
  // The installed package hides the newer offer by ID; the card still says an update is available.
  expect(card('heroic-epic').get('[data-plugin-update]').text()).toBe('Update Available · v2.0.0')
  const press = async (text, scope = view) => {
    const button = scope.findAll('button').find(el => el.text() === text)
    expect(button, text).toBeTruthy()
    button.element.focus()
    await button.trigger('click')
    await flushPromises()
    return button.element
  }
  const opener = await press('Review Update', card('heroic-epic'))
  expect(document.activeElement).toBe(view.get('section[aria-live="polite"] h3').element)
  expect(view.get('[data-update-versions]').text()).toBe('Heroic 1.1.0 → 2.0.0')
  const compare = view.get('[data-update-compare]').text()
  expect(compare).toContain('Finds installed games from Epic in Heroic (Native or Flatpak). Not included: GOG, Amazon Games and sideloaded games.')
  expect(compare).toContain('Finds installed games from Epic, GOG and Amazon Games, plus games you sideloaded in Heroic (Native or Flatpak).')
  // The stores the update adds, from both declarations, and the access decision before package facts.
  expect(card('heroic-epic').get('[data-store-changes]').text()).toBe('The update adds GOG, Amazon Games and sideloaded games.')
  expect(view.get('[data-package-review] [data-store-changes]').text()).toBe('The update adds GOG, Amazon Games and sideloaded games.')
  const access = view.get('[data-update-access]').text()
  expect(access).toContain(`Current Access${legacyHeroic.access}`)
  expect(access).toContain(`Requested Access${heroicUpdate.access}`)
  const order = Array.from(view.get('[data-package-review]').element.querySelectorAll('[data-update-access],[data-update-package-details]'), el => 'updateAccess' in el.dataset ? 'access' : 'details')
  expect(order).toEqual(['access', 'details'])
  expect(view.get('[data-update-package-details]').element.open).toBe(false)
  expect(view.get('[data-update-package-details]').text()).toContain('SHA-256')
  expect(view.get('[data-update-grant]').text()).toContain('Grant access again separately')
  await press('Cancel')
  expect(document.activeElement).toBe(opener)
  expect(writes(calls)).toEqual([])
  expect(card('heroic-epic').text()).toContain('Access granted.')
  // Cancelling keeps the original source in use: Review Games is still offered, as a route only.
  const keep = card('heroic-epic').get('[data-library-review]')
  expect(keep.text()).toBe('Review Heroic Games')
  expect(keep.attributes('href')).toBe('/apps?import=review&source=heroic-epic')
  expect(card('heroic-epic').get('.market-actions').findAll('button').map(b => b.text())).toEqual(['Review Update'])
  await press('Review Update', card('heroic-epic'))
  await press('Update Package')
  expect(document.activeElement).toBe(card('heroic-epic').element)
  expect(writes(calls)).toEqual([expect.objectContaining({ action: 'update', id: 'heroic-epic', confirmed: heroicUpdate.digest, grant: false })])
  expect(card('heroic-epic').text()).toContain('Access off.')
  expect(card('heroic-epic').get('[data-plugin-title]').text()).toBe('Heroic')
  await press('Grant Access', card('heroic-epic'))
  expect(writes(calls).map(q => q.action)).toEqual(['update', 'grant'])
})

it('leads with Review Games when the player came from Library or Guided Setup, even with an update offered', async () => {
  const installed = { ...legacyHeroic, installed: true, enabled: true, granted: true, state: 'enabled' }
  for (const [props, selector, href] of [[{ libraryFlow: true }, '[data-library-review]', '/apps?import=review&source=heroic-epic'],
    [{ sourceSetup: true }, '[data-setup-review]', '/apps?setup=review&source=heroic-epic']]) {
    const calls = host({ installed: [installed], offers: [heroicUpdate] }); await open(props)
    const actions = card('heroic-epic').get('.market-actions')
    const first = actions.element.firstElementChild
    expect(first.matches(selector), JSON.stringify(props)).toBe(true)
    expect(first.getAttribute('href')).toBe(href)
    expect(actions.findAll('button').map(b => b.text())).toEqual(['Review Update'])
    await actions.get('button').trigger('click')
    await flushPromises()
    expect(document.activeElement).toBe(view.get('section[aria-live="polite"] h3').element)
    await view.findAll('button').find(b => b.text() === 'Cancel').trigger('click')
    await flushPromises()
    expect(document.activeElement).toBe(actions.get('button').element)
    expect(writes(calls)).toEqual([])
    view.unmount(); mountPoint.remove(); mountPoint = undefined; view = undefined; vi.unstubAllGlobals(); clearCachedConfig()
  }
})

it('describes exact reviewed packages specifically and keeps a general line for any other package', async () => {
  const known = [
    { id: 'mame-machines', kind: 'source', name: 'MAME machines', api: 2, digest: 'eb41b7f912e45957e6f54ca5eace2ee2e0a6f765fd799faeb4ad96d27105531c' },
    { id: 'launcher-icons', kind: 'artwork', name: 'Launcher icons', digest: '7645cc4f3e1ecedb1931043e2ac566fc29ee1421f7803ef0ee992f992969361e' },
    { id: 'library-summary', kind: 'tool', name: 'Library by source', digest: '9bb91776af707b8e472035a34061fd68b974f9d9e55502128e3af168e39f9971' },
  ].map(row => ({ version: '1.0.0', api: 1, publisher: 'Polaris', origin: 'repository', compatible: true, trust: 'repository-pinned', access: 'Declared access', ...row }))
  // The same names and IDs under different bytes are someone else's packages.
  const copies = known.map(row => ({ ...row, id: `${row.id}-copy`, digest: 'f'.repeat(64) }))
  host({ offers: [...known, ...copies] }); await open()
  expect(card('mame-machines').get('[data-plugin-capability]').text()).toBe('Offers machines from your MAME machine list for you to review and add.')
  expect(card('launcher-icons').get('[data-plugin-capability]').text()).toBe('Adds icons to the Heroic, Lutris and Steam Big Picture launcher tiles.')
  expect(card('library-summary').get('[data-plugin-capability]').text()).toBe('Counts the games in your Library by where they came from.')
  expect(card('mame-machines-copy').get('[data-plugin-capability]').text()).toBe('Offers games from the files listed under Access. You review each game before it’s added.')
  expect(card('launcher-icons-copy').get('[data-plugin-capability]').text()).toBe('Adds pictures and game details to games in your Library.')
  expect(card('library-summary-copy').get('[data-plugin-capability]').text()).toBe('Works with your saved Library. It doesn’t add or change games.')
  expect(titles()).toEqual(['MAME Machines', 'Launcher Icons', 'Library by Source', 'MAME machines', 'Launcher icons', 'Library by source'])
})
