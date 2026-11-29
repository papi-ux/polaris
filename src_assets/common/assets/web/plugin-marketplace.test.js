import english from './public/assets/locale/en.json'
import { routerKey } from 'vue-router'
import { mount, flushPromises } from '@vue/test-utils'
import { afterEach, expect, it, vi } from 'vitest'
import LibraryCatalog from './components/LibraryCatalog.vue'
import LibrarySourceReview from './components/LibrarySourceReview.vue'
import { useToast } from './composables/useToast.js'

// Adversarial UI cases; library-catalog.test.js exercises the real native registry.
const digest = '1'.repeat(64), pin = '2'.repeat(64)
const offer = { id: 'art-fixture', kind: 'artwork', name: 'Museum collection', version: '1.0.0', api: 1, digest, origin: 'repository', compatible: true, trust: 'repository-pinned' }
const details = { ...offer, publisher: 'Museum', access: 'Match library titles and supply packaged pictures and game information' }
let view, mountPoint
const button = text => view.findAll('button').find(el => el.text() === text)
async function press(text) { const b = button(text); expect(b, text).toBeTruthy(); await b.trigger('click'); await flushPromises() }
function host({ skipRevision = false, ignoredGrant = false, failGrant = false, bad = false, blocked = false, wrongInstall = false, offline = false, installed = false, installWait, packageInfo = {}, hasKey = false } = {}) {
  const listed = { ...offer, ...packageInfo }
  const inspected = { ...details, ...packageInfo }
  const calls = []; let row = installed ? { ...inspected, installed: true, enabled: true, granted: false, state: 'denied' } : null, revision = 0
  const listing = () => ({ status: true, revision, packages: row ? [{ ...row }] : [], order: [], host_api: 2 })
  vi.stubGlobal('fetch', vi.fn(async (_url, opts = {}) => {
    if (_url === './api/config') return { ok: true, json: async () => ({ platform: 'linux', has_steamgriddb_api_key: hasKey, configuration_revision: 'fixture-revision' }) }
    if (_url === './api/browser-stream/status') return { ok: true, json: async () => ({ build_enabled: false }) }
    const q = opts.body ? JSON.parse(opts.body) : { action: 'list' }; calls.push(q)
    let out = listing(), ok = true
    if (q.action === 'browse') out = { ...listing(), available: offline && !listed.included ? [] : [listed], index_sha256: offline ? '' : pin, repository_error: offline ? 'Offline' : '' }
    else if (q.action === 'inspect') out = { status: true, candidate: { ...inspected, digest: bad ? '3'.repeat(64) : digest, compatible: !blocked } }
    else if (q.action === 'install') { if (installWait) await installWait; row = { ...inspected, digest: wrongInstall ? '4'.repeat(64) : digest, enabled: true, installed: true, state: 'denied', granted: false }; revision += skipRevision ? 2 : 1; out = listing() }
    else if (q.action === 'grant') { if (failGrant) { ok = false; out = { status: false, error: 'Catalog changed' } } else { row.granted = !ignoredGrant; row.state = row.granted ? 'enabled' : 'denied'; revision++; out = listing() } }
    else if (q.action === 'remove') { row = null; revision++; out = listing() }
    return { ok, json: async () => out }
  })); return calls
}
async function open(props = {}, attachTo, router) { view = mount(LibraryCatalog, { props, attachTo, global: { provide: router ? { [routerKey]: router } : {}, mocks: { $t: key => key.split('.').reduce((v, k) => v?.[k], english) ?? key }, stubs: { RouterLink: { template: '<a><slot /></a>' } } } }); await flushPromises() }
async function openAttached(props) {
  mountPoint = document.body.appendChild(document.createElement('div'))
  await open(props, mountPoint)
}
afterEach(() => { view?.unmount(); mountPoint?.remove(); mountPoint = undefined; vi.unstubAllGlobals() })
it('inspects and installs an included package offline and opens source grouping', async () => {
  const id = 'library-summary'
  const calls = host({ offline: true, packageInfo: {
    id, name: 'Library by Source', kind: 'tool', group_by: 'source', included: true, origin: 'bundled', trust: 'reviewed',
  } })
  await open()
  expect(view.get('[data-included]').text()).toContain('Included with Polaris')
  expect(view.find('[data-installed-mark]').exists()).toBe(false)
  expect(calls).toContainEqual({ action: 'inspect', bundled: id })
  await press('Install')
  expect(calls).toContainEqual({ action: 'install', bundled: id, id, confirmed: digest, revision: 0, grant: false })
  expect(calls).toContainEqual({ action: 'grant', id, revision: 1 })
  expect(view.get('[data-installed-mark]').text()).toContain('Installed')
  expect(view.get('[data-library-by-source]').text()).toBe('Browse Library by Source')
})
it('shows key setup on the SteamGridDB card immediately after a verified installation', async () => {
  const calls = host({ packageInfo: { id: 'steamgriddb', provider: 'steamgriddb', name: 'SteamGridDB' } })
  await openAttached()
  await press('Install')
  expect(calls.filter(c => ['install', 'grant'].includes(c.action)).map(c => c.action)).toEqual(['install', 'grant'])
  const card = view.get('[data-plugin="steamgriddb"]')
  expect(card.get('[data-key-input]').element).toBe(document.activeElement)
  await press('Skip for Now')
  expect(card.get('[data-artwork-key-setup]').element).toBe(document.activeElement)
  expect(card.get('[data-installed-mark]').text()).toContain('Installed')
})
it('continues a Library artwork selection after a ready source is installed and granted', async () => {
  const router = { push: vi.fn() }
  const calls = host({ packageInfo: { id: 'wikimedia', import_source: 'wikimedia' } })
  await open({ artworkFlow: true }, undefined, router)
  await press('Install & Review Artwork')
  expect(router.push).toHaveBeenCalledWith({ path: '/apps', query: { artworkSource: 'wikimedia' } })
  expect(calls.map(q => q.action)).toEqual(['browse','inspect','install','grant'])
})
it('keeps an unfinished artwork setup on the card until the player saves a key', async () => {
  const router = { push: vi.fn() }
  host({ packageInfo: { id: 'steamgriddb', provider: 'steamgriddb' } })
  await open({ artworkFlow: true }, undefined, router)
  await press('Install & Review Artwork')
  expect(view.find('[data-key-input]').exists()).toBe(true)
  expect(router.push).not.toHaveBeenCalled()
  await press('Skip for Now')
  expect(router.push).not.toHaveBeenCalled()
})
it('keeps the existing key accessible from an old Settings link when the catalog is offline', async () => {
  host({ offline: true, hasKey: true })
  await openAttached({ setupKey: true, initialFilter: 'artwork' })
  const fallback = view.get('[data-key-fallback]')
  expect(fallback.get('[data-key-input]').element.value).toBe('')
  await press('Cancel')
  const change = fallback.get('[data-artwork-key-setup]')
  expect(change.text()).toBe('Change Artwork Key')
  expect(document.activeElement).toBe(change.element)
  await change.trigger('click')
  await flushPromises()
  expect(fallback.get('[data-key-input]').element).toBe(document.activeElement)
})
it.each([false, true])('returns a keyboard install to the named card and its new status (setup=%s)', async setupMode => {
  host(); await openAttached({ setupMode })
  button('Install').element.focus(); await press('Install')
  const card = view.get('article').element
  expect(document.activeElement).toBe(card)
  expect(card.getAttribute('aria-label')).toBe(offer.name)
  expect(document.getElementById(card.getAttribute('aria-describedby'))?.textContent).toContain('Access granted.')
})
it('returns to the selected filter after keyboard removal of its last card', async () => {
  host({ installed: true }); await openAttached(); await view.get('[data-filter="installed"]').trigger('click'); await flushPromises()
  button('Uninstall').element.focus(); await press('Uninstall')
  expect(view.find('article').exists()).toBe(false)
  expect(document.activeElement).toBe(view.get('[data-filter="installed"]').element)
})
it('leaves focus where the player moved it while installation was pending', async () => {
  let finish
  host({ installWait: new Promise(resolve => { finish = resolve }) }); await openAttached()
  const install = button('Install'); install.element.focus(); await install.trigger('click')
  const search = view.get('[type="search"]').element; search.focus(); finish(); await flushPromises()
  expect(view.text()).toContain('Access granted.'); expect(document.activeElement).toBe(search)
})
it('does not give a pointer installation a keyboard focus destination', async () => {
  host(); await openAttached(); const install = button('Install'); install.element.focus()
  install.element.dispatchEvent(new MouseEvent('click', { detail: 1, bubbles: true })); await flushPromises()
  expect(view.text()).toContain('Access granted.'); expect(document.activeElement).toBe(document.body)
})
it('shows provider cards with icons and their real access without expanding anything; one click installs and grants the exact displayed package', async () => {
  const calls = host(); await open(); expect(view.text()).toContain(details.access); expect(view.get('article svg').exists()).toBe(true)
  expect(calls.every(q => ['list', 'browse', 'inspect'].includes(q.action))).toBe(true)
  await press('Install'); expect(calls.filter(q => ['install','grant'].includes(q.action))).toEqual([
    expect.objectContaining({ action: 'install', id: offer.id, index_sha256: pin, confirmed: digest, revision: 0, grant: false }),
    expect.objectContaining({ action: 'grant', id: offer.id, revision: 1 }),
  ]); expect(view.text()).toContain('Access granted'); await press('Uninstall'); expect(button('Install')).toBeTruthy()
})
it.each([{ bad: true }, { blocked: true }])('does not offer an installable changed or incompatible object: %o', async opts => {
  const calls = host(opts); await open(); const b = button('Install'); expect(!b || b.element.disabled).toBe(true); expect(calls.some(q => q.action === 'install')).toBe(false)
})
it('keeps a grant failure visible without retrying it on revisit', async () => {
  const calls = host({ failGrant: true }); await open(); await press('Install'); expect(view.get('[role="alert"]').text()).toMatch(/installed|access/i)
  expect(button('Grant Access')).toBeTruthy(); expect(button('Uninstall')).toBeTruthy(); view.unmount(); await open(); expect(calls.filter(q => q.action === 'grant')).toHaveLength(1)
})
it('never grants if the installed bytes differ from the displayed candidate', async () => {
  const calls = host({ wrongInstall: true }); await open(); await press('Install'); expect(view.get('[role="alert"]').exists()).toBe(true); expect(calls.some(q => q.action === 'grant')).toBe(false)
})
it('still allows uninstall offline; never re-grants on browse', async () => {
  const calls = host({ offline: true, installed: true }); await open(); expect(button('Grant Access')).toBeTruthy(); await press('Uninstall'); expect(calls.filter(q => q.action === 'remove')).toHaveLength(1); expect(calls.some(q => q.action === 'grant')).toBe(false)
})
it.each([
  { setupMode: true, installed: false, guidance: 'Skip this step and add plugins later.' },
  { setupMode: false, installed: true, guidance: 'You can still manage your installed plugins.' },
  { setupMode: false, installed: false, guidance: 'Try again to see which plugins are available.' },
])('gives actionable catalog guidance without displaying the host error (setup=$setupMode, installed=$installed)', async ({ setupMode, installed, guidance }) => {
  const calls = host({ offline: true, installed }); await open({ setupMode })
  const notice = view.get('[role="status"]')
  expect(notice.text()).toContain('Plugin catalog unavailable')
  expect(notice.text()).toContain(guidance)
  expect(view.text()).not.toContain('Offline')
  expect(view.text()).not.toContain('No plugins match this view.')
  expect(!!button('Uninstall')).toBe(installed)
  const beforeRetry = calls.length
  await press('Try Again')
  expect(calls.slice(beforeRetry).map(q => q.action)).toEqual(['browse'])
})
it('offers actual art providers in setup, not a mandatory API key or an invented service', async () => {
  const calls = host(); await open({ setupMode: true }); expect(view.text()).toContain(offer.name); expect(view.text()).not.toContain('SteamGridDB'); expect(view.find('input[type=password]').exists()).toBe(false); await press('Install'); expect(calls.at(-1).action).toBe('grant')
})

it('does not grant from an intervening catalog revision', async () => {
  const calls = host({ skipRevision: true }); await open(); await press('Install')
  expect(view.get('[role="alert"]').text()).toMatch(/installed|grant/i); expect(calls.some(q => q.action === 'grant')).toBe(false)
})
it('reports an unconfirmed grant and does not retry it', async () => {
  const calls = host({ ignoredGrant: true }); await open(); await press('Install')
  expect(view.get('[role="alert"]').text()).toMatch(/access/i); expect(calls.filter(q => q.action === 'grant')).toHaveLength(1)
})

// The host saves the change but its reply is lost; with the readback lost too it stays unreachable until restored.
const steam = { id: 'steam', kind: 'source', name: 'Steam', version: '1.0.0', api: 1, digest, origin: 'repository', compatible: true, trust: 'repository-pinned', publisher: 'Polaris', access: 'Read installed Steam app manifests' }
const writes = calls => calls.map(q => q.action).filter(a => !['list', 'browse', 'inspect'].includes(a))
const statusLine = () => view.get(`[id="${view.get('article').attributes('aria-describedby')}"]`).text()
const packageControls = ['Install', 'Uninstall', 'Grant Access', 'Revoke Access', 'Disconnect Source', 'Connect Source', 'Check Source Files']
function lossy({ lose, granted, readback = false }) {
  const net = { calls: [], down: false, mirror: 'up' }
  let row = granted === undefined ? null : { ...steam, installed: true, enabled: true, granted, state: granted ? 'enabled' : 'denied' }, revision = row ? 2 : 0
  const listing = () => ({ status: true, revision, packages: row ? [{ ...row }] : [], order: [], host_api: 2 })
  vi.stubGlobal('fetch', vi.fn(async (_url, opts = {}) => {
    const q = opts.body ? JSON.parse(opts.body) : { action: 'list' }; net.calls.push(q)
    if (net.down) throw new TypeError('Failed to fetch')
    let out = listing(), ok = true
    if (q.action === 'browse' && net.mirror === 'refused') { ok = false; out = { status: false, error: 'Repository unavailable' } }
    else if (q.action === 'browse') out = { ...listing(), available: net.mirror === 'up' ? [steam] : [], index_sha256: pin, repository_error: net.mirror === 'up' ? '' : 'Repository unavailable' }
    else if (q.action === 'inspect') out = { status: true, candidate: { ...steam } }
    else if (q.action === 'install') { row = { ...steam, installed: true, enabled: true, granted: false, state: 'denied' }; revision++; out = listing() }
    else if (q.action === 'grant' || q.action === 'revoke') { row.granted = q.action === 'grant'; row.state = row.granted ? 'enabled' : 'denied'; revision++; out = listing() }
    if (q.action === lose) { lose = ''; net.down = !readback; throw new TypeError('Failed to fetch') }
    return { ok, json: async () => out }
  })); return net
}
const outcomes = [
  { mode: 'grant', granted: undefined, label: 'Install', sent: ['install', 'grant'], saved: 'Connected. Access granted.', next: 'Revoke Access', stale: 'Access denied.' },
  { mode: 'revoke', granted: true, label: 'Revoke Access', sent: ['revoke'], saved: 'Connection enabled; access required. Access denied.', next: 'Grant Access', stale: 'Access granted.' },
]
it.each(outcomes)('keeps a saved $mode unknown when its reply and readback are lost, until a read-only refresh shows it', async ({ mode, granted, label, sent, saved, next, stale }) => {
  const net = lossy({ lose: mode, granted }); await openAttached()
  button(label).element.focus(); await press(label)
  expect(writes(net.calls)).toEqual(sent); expect(view.get('[role="alert"]').text()).not.toBe('')
  expect(statusLine()).toBe('Status unknown.'); expect(view.text()).not.toContain(stale); expect(packageControls.filter(button)).toEqual([])
  expect(button('Refresh Status').element.disabled).toBe(false); expect(document.activeElement).toBe(button('Refresh Status').element)

  let before = net.calls.length; await press('Refresh Status')
  expect(net.calls.slice(before).map(q => q.action)).toEqual(['browse', 'list'])
  expect(statusLine()).toBe('Status unknown.'); expect(packageControls.filter(button)).toEqual([]); expect(button('Try Again')).toBeUndefined()
  expect(document.activeElement).toBe(button('Refresh Status').element)

  net.down = false; before = net.calls.length; await press('Refresh Status')
  expect(net.calls.slice(before).map(q => q.action)).toEqual(['browse', 'inspect']); expect(writes(net.calls)).toEqual(sent)
  expect(statusLine()).toBe(saved); expect(button(next).element.disabled).toBe(false)
  expect(button('Refresh Status')).toBeUndefined(); expect(view.find('[role="alert"]').exists()).toBe(false)
  expect(document.activeElement).toBe(view.get('article').element)
})
it.each(outcomes)('shows the saved $mode at once when only its reply is lost', async ({ mode, granted, label, sent, saved, next }) => {
  const net = lossy({ lose: mode, granted, readback: true }); await open(); await press(label)
  expect(view.get('[role="alert"]').exists()).toBe(true); expect(statusLine()).toBe(saved); expect(button(next).element.disabled).toBe(false)
  expect(button('Refresh Status')).toBeUndefined(); expect(writes(net.calls)).toEqual(sent)
})
it.each(['reported', 'refused'])('recovers the readable installed inventory when the package mirror is %s', async mirror => {
  const net = lossy({ lose: 'revoke', granted: true }); await open(); await press('Revoke Access')
  net.down = false; net.mirror = mirror; const before = net.calls.length; await press('Refresh Status')
  expect(net.calls.slice(before).map(q => q.action)).toEqual(mirror === 'refused' ? ['browse', 'list'] : ['browse'])
  expect(statusLine()).toBe('Connection enabled; access required. Access denied.'); expect(button('Grant Access').element.disabled).toBe(false)
  expect(view.get('[role="status"]').text()).toContain('You can still manage your installed plugins.')
  expect(button('Refresh Status')).toBeUndefined(); expect(writes(net.calls)).toEqual(['revoke'])
})
it('releases setup navigation once a lost change settles; refreshing its status never holds it', async () => {
  const net = lossy({ lose: 'grant' }); await open({ setupMode: true }); await press('Game Sources'); await press('Install')
  expect(view.emitted('busy-change')).toEqual([[true], [false]]); expect(statusLine()).toBe('Status unknown.')
  await press('Refresh Status'); net.down = false; await press('Refresh Status')
  expect(statusLine()).toBe('Connected. Access granted.'); expect(view.emitted('busy-change')).toEqual([[true], [false]])
  expect(writes(net.calls)).toEqual(['install', 'grant'])
})

// A host whose repository index can change under an open page, and whose package checks can fail for a while.
const freshPin = '5'.repeat(64)
function repo({ offline = false, inspectFails = 0, outdated = false } = {}) {
  const net = { calls: [], index: pin, offline, inspectFails, wait: null }
  let row = outdated ? { ...details, version: '0.9.0', installed: true, enabled: true, granted: true, state: 'enabled' } : null, revision = row ? 1 : 0
  const listing = () => ({ status: true, revision, packages: row ? [{ ...row }] : [], order: [], host_api: 2 })
  const changed = { ok: false, json: async () => ({ status: false, error: 'The repository changed. Browse again.' }) }
  vi.stubGlobal('fetch', vi.fn(async (_url, opts = {}) => {
    const q = opts.body ? JSON.parse(opts.body) : { action: 'list' }; net.calls.push(q)
    let out = listing()
    if (q.action === 'browse') { if (net.wait) await net.wait; out = { ...listing(), available: net.offline ? [] : [offer], index_sha256: net.offline ? undefined : net.index, repository_error: net.offline ? 'Offline' : '' } }
    else if (q.action === 'inspect') {
      if (net.inspectFails > 0) { net.inspectFails--; throw new TypeError('Failed to fetch') }
      if (q.index_sha256 !== net.index) return changed
      out = { status: true, candidate: { ...details } }
    } else if (q.action === 'install') {
      if (q.index_sha256 !== net.index) return changed
      row = { ...details, installed: true, enabled: true, granted: false, state: 'denied' }; revision++; out = listing()
    } else if (q.action === 'grant') { row.granted = true; row.state = 'enabled'; revision++; out = listing() }
    return { ok: true, json: async () => out }
  })); return net
}
it('offers a read-only Browse again after the host rejects a stale repository index, then installs with the fresh one', async () => {
  const net = repo(); await openAttached(); net.index = freshPin
  button('Install').element.focus(); await press('Install')
  expect(view.get('[role="alert"]').text()).toContain('The repository changed. Browse again.'); expect(writes(net.calls)).toEqual(['install'])
  expect(view.text()).toContain('Plugin check incomplete'); expect(document.activeElement).toBe(button('Browse Again').element)
  const before = net.calls.length; await press('Browse Again')
  expect(net.calls.slice(before).map(q => q.action)).toEqual(['browse', 'inspect']); expect(writes(net.calls)).toEqual(['install'])
  expect(button('Browse Again')).toBeUndefined(); expect(document.activeElement).toBe(view.get('article').element)
  await press('Install')
  expect(net.calls.filter(q => q.action === 'install').map(q => q.index_sha256)).toEqual([pin, freshPin]); expect(view.text()).toContain('Access granted.')
})
it('offers Browse again when Review update meets a changed repository, then reviews the current package', async () => {
  const net = repo({ outdated: true }); await openAttached(); net.index = freshPin
  button('Review Update').element.focus(); await press('Review Update')
  expect(view.get('[role="alert"]').text()).toContain('The repository changed.'); expect(document.activeElement).toBe(button('Browse Again').element)
  await press('Browse Again'); await press('Review Update')
  expect(view.text()).toContain(`Review Update · ${details.name}`); expect(writes(net.calls)).toEqual([])
})
it('checks a card again in place after its check failed, keeping focus on Browse again until it succeeds', async () => {
  const net = repo({ inspectFails: 2 }); await openAttached()
  expect(view.text()).toContain('Could not check this plugin.'); expect(button('Install').element.disabled).toBe(true)
  button('Browse Again').element.focus()
  let before = net.calls.length; await press('Browse Again')
  expect(net.calls.slice(before).map(q => q.action)).toEqual(['browse', 'inspect'])
  expect(view.text()).toContain('Could not check this plugin.'); expect(document.activeElement).toBe(button('Browse Again').element)
  before = net.calls.length; await press('Browse Again')
  expect(net.calls.slice(before).map(q => q.action)).toEqual(['browse', 'inspect']); expect(writes(net.calls)).toEqual([])
  expect(button('Install').element.disabled).toBe(false); expect(button('Browse Again')).toBeUndefined()
  expect(document.activeElement).toBe(view.get('article').element)
})
it('leaves focus where the player moved it while Browse again was pending', async () => {
  const net = repo({ inspectFails: 1 }); await openAttached()
  let finish; net.wait = new Promise(resolve => { finish = resolve })
  const again = button('Browse Again'); again.element.focus(); await again.trigger('click')
  const search = view.get('[type="search"]').element; search.focus(); finish(); await flushPromises()
  expect(button('Install').element.disabled).toBe(false); expect(document.activeElement).toBe(search)
})
it.each([false, true])('keeps keyboard focus on Try again while offline, then moves it to the selected filter (setup=%s)', async setupMode => {
  const net = repo({ offline: true }); await openAttached({ setupMode })
  button('Try Again').element.focus(); await press('Try Again')
  expect(view.text()).toContain('Plugin catalog unavailable'); expect(document.activeElement).toBe(button('Try Again').element)
  net.offline = false; await press('Try Again')
  expect(button('Try Again')).toBeUndefined(); expect(document.activeElement).toBe(view.get('[aria-pressed="true"]').element)
  expect(view.emitted('busy-change')).toBeUndefined(); expect(writes(net.calls)).toEqual([])
})

function deferred() {
  let resolve
  const promise = new Promise(done => { resolve = done })
  return { promise, resolve }
}

function pendingInstall({ refuseGrant = false, holdSourceRead = false } = {}) {
  lossy({})
  const serve = globalThis.fetch
  const installed = deferred(), firstRead = deferred()
  const sent = []
  let connected = false, reads = 0
  vi.stubGlobal('fetch', vi.fn(async (url, options = {}) => {
    const action = options.body ? JSON.parse(options.body).action : 'list'
    sent.push(action)
    if (action === 'library-sources') {
      const sources = connected ? [{ id: steam.id, name: steam.name }] : []
      if (++reads === 1 && holdSourceRead) await firstRead.promise
      return { ok: true, json: async () => ({ status: true, connected: sources, visibility: [] }) }
    }
    if (action === 'grant' && refuseGrant) throw new TypeError('Failed to fetch')
    const response = await serve(url, options)
    if (action === 'install') await installed.promise
    if (action === 'grant') connected = true
    return response
  }))
  return { installed, firstRead, sent }
}

async function leaveDuringInstall() {
  await open()
  await button('Install').trigger('click')
  await flushPromises()
  view.unmount()
}

it.each([false, true])('refreshes the open Library after a background install settles, including an overlapping read (held=%s)', async held => {
  const net = pendingInstall({ holdSourceRead: held })
  await leaveDuringInstall()
  view = mount(LibrarySourceReview, { global: { mocks: { $t: key => key.split('.').reduce((v, k) => v?.[k], english) ?? key }, stubs: { RouterLink: true } } })
  await flushPromises()
  expect(view.find('[data-source-choice="steam"]').exists()).toBe(false)
  net.installed.resolve()
  await flushPromises()
  net.firstRead.resolve()
  await flushPromises()
  expect(view.get('[data-source-choice="steam"]').text()).toContain('Steam')
  expect(net.sent.filter(a => a === 'library-sources')).toHaveLength(2)
  expect(net.sent.filter(a => ['install', 'grant'].includes(a))).toEqual(['install', 'grant'])
})

it('reads the saved grant in a Plugins page reopened before the original install completed', async () => {
  const net = pendingInstall()
  await leaveDuringInstall()
  await open()
  expect(button('Grant Access')).toBeTruthy()
  net.installed.resolve()
  await flushPromises()
  expect(statusLine()).toContain('Access granted.')
  expect(net.sent.filter(a => ['install', 'grant'].includes(a))).toEqual(['install', 'grant'])
})

it('announces a failed background grant on the new page and leaves access denied', async () => {
  const { toasts, dismiss } = useToast()
  const net = pendingInstall({ refuseGrant: true })
  await leaveDuringInstall()
  view = mount(LibrarySourceReview, { global: { mocks: { $t: key => key.split('.').reduce((v, k) => v?.[k], english) ?? key }, stubs: { RouterLink: true } } })
  try {
    net.installed.resolve()
    await flushPromises()
    expect(view.text()).toContain('No game sources connected.')
    expect(toasts.value).toContainEqual(expect.objectContaining({ type: 'error', message: expect.stringMatching(/Steam was installed.*access was not confirmed/) }))
    expect(net.sent.filter(a => ['install', 'grant'].includes(a))).toEqual(['install', 'grant'])
  } finally { for (const t of [...toasts.value]) dismiss(t.id) }
})

it('explains a saved installation when only its reply was lost and offers a deliberate grant', async () => {
  const net = lossy({ lose: 'install', readback: true })
  await open()
  await press('Install')
  expect(view.get('[role="alert"]').text()).toMatch(/Steam is installed without access.*grant access in the Marketplace/)
  expect(button('Grant Access')).toBeTruthy()
  expect(button('Browse Again')).toBeUndefined()
  expect(writes(net.calls)).toEqual(['install'])
})

it('keeps the result unknown when the install and its readback both lose their replies', async () => {
  const net = lossy({ lose: 'install' })
  await open()
  await press('Install')
  expect(statusLine()).toBe('Status unknown.')
  expect(view.get('[role="alert"]').text()).not.toContain('is installed')
  expect(button('Refresh Status')).toBeTruthy()
  expect(writes(net.calls)).toEqual(['install'])
})
