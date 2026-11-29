import english from './public/assets/locale/en.json'
import { flushPromises, mount, shallowMount } from '@vue/test-utils'
import { afterEach, expect, it, vi } from 'vitest'
import AppsView from './views/AppsView.vue'

const button = { template: '<button><slot /></button>' }
let view
afterEach(() => {
  view?.unmount()
  vi.unstubAllGlobals()
})
// A RouterLink stub that renders the location it would open, string or object.
const routerLink = { props: ['to'], computed: { href() { return typeof this.to === 'string' ? this.to : this.to.path + (this.to.query ? '?' + new URLSearchParams(this.to.query) : '') } }, template: '<a :href="href"><slot /></a>' }
it('opens Add games for the empty library: review, Connect a Source or one game by hand', async () => {
  vi.stubGlobal('fetch', vi.fn(async () => ({
    ok: true, json: async () => ({ apps: [], current_app: '', current_app_available: true, platform: 'linux' }),
  })))
  const i18n = { t: key => key }
  view = shallowMount(AppsView, {
    global: { provide: { i18n }, mocks: { $t: i18n.t }, stubs: { Button: button, RouterLink: routerLink } },
  })
  await flushPromises()
  const panel = view.get('[data-library-add-panel]')
  const addSource = view.findAll('[data-add-source]')
  expect(addSource.length).toBe(1)
  expect(addSource[0].text()).toContain('Connect a Source')
  // Connect a Source opens the Library's own Sources view (#758); Browse All Sources there keeps the Marketplace.
  expect(addSource[0].element.tagName).toBe('BUTTON')
  expect(view.find('[data-marketplace-return]').exists()).toBe(false)
  expect(view.findComponent({ name: 'LibraryCatalog' }).exists()).toBe(false)
  expect(panel.get('[data-library-add-review]').text()).toContain('Review Games')
  await panel.get('[data-library-add-one]').trigger('click')
  expect(view.find('#appName').exists()).toBe(true)
  expect(view.findAll('h2').map(item => item.text())).toEqual(expect.arrayContaining(['Information', 'Media', 'Launch']))
})

it('returns from the Marketplace to the named source review without discovering or changing anything', async () => {
  const calls = []
  vi.stubGlobal('fetch', vi.fn(async (url, opts = {}) => {
    calls.push({ url, body: opts.body ? JSON.parse(opts.body) : null })
    return { ok: true, json: async () => ({ apps: [], current_app: '', current_app_available: true, platform: 'linux' }) }
  }))
  const i18n = { t: key => key }
  view = shallowMount(AppsView, {
    props: { libraryImport: 'review', setupSource: 'steam' },
    global: { provide: { i18n }, mocks: { $t: i18n.t }, stubs: { Button: button, RouterLink: routerLink } },
  })
  await flushPromises()
  const back = view.get('[data-marketplace-return]')
  expect(back.text()).toBe('Back to Marketplace')
  expect(back.attributes('href')).toBe('/plugins?filter=source&from=library')
  expect(view.find('[data-setup-return]').exists()).toBe(false)
  const review = view.findComponent({ name: 'LibrarySourceReview' })
  expect(review.exists()).toBe(true)
  expect(review.props('reviewSource')).toBe('steam')
  expect(calls.map(c => c.body?.action).filter(Boolean).every(action => ['list', 'library-sources'].includes(action))).toBe(true)
})

it.runIf(process.env.POLARIS_CATALOG_FIXTURE && process.env.POLARIS_CATALOG_REPOSITORY_REF)('reviews, installs and operates packages against the host catalog on disk', async () => {
  const { spawnSync } = await import('node:child_process')
  const { mkdtempSync, writeFileSync, readFileSync, rmSync } = await import('node:fs')
  const { tmpdir } = await import('node:os')
  const { join } = await import('node:path')
  const { default: LibraryCatalog } = await import('./components/LibraryCatalog.vue')
  const root = mkdtempSync(join(tmpdir(), 'polaris-catalog-view-'))
  const path = join(root, 'apps.json')
  const saved = JSON.stringify({ apps: [{ uuid: '5aae5426-a1e0-4819-8bbf-b33e0c89648f', name: 'Local game', source: 'manual' }] })
  writeFileSync(path, saved)
  writeFileSync(join(root, "apps.json.repository-v1.json"), readFileSync(process.env.POLARIS_CATALOG_REPOSITORY_REF))
  const calls = []
  try {
    vi.stubGlobal('fetch', vi.fn(async (url, options) => {
      if (url === './api/config') return { ok: true, json: async () => ({ platform: 'linux' }) }
      if (url === './api/browser-stream/status') return { ok: true, json: async () => ({ build_enabled: false }) }
      expect(url).toBe('./api/library/catalog')
      const body = options.body ? JSON.parse(options.body) : { action: 'list' }
      const result = spawnSync(process.env.POLARIS_CATALOG_FIXTURE, [root], { input: JSON.stringify(body), encoding: 'utf8' })
      expect(result.status, result.stderr || result.error?.message).toBe(0)
      const data = JSON.parse(result.stdout)
      calls.push({ body, data })
      return { ok: data.status, json: async () => data }
    }))
    view = shallowMount(LibraryCatalog, { global: { mocks: { $t: key => key.split('.').reduce((v, k) => v?.[k], english) ?? key }, stubs: { Button: button, PluginMark: true, RouterLink: routerLink } } })
    await flushPromises()
    const find = (parent, text) => parent.findAll('button').find(n => n.text() === text)
    // The real repository keeps its historical declared names; cards show the curated titles.
    const tool = () => view.find('article[data-plugin="library-summary"]')
    const click = async (parent, name) => {
      const control = find(parent, name)
      expect(control, name).toBeDefined()
      await control.trigger('click')
      await flushPromises()
    }
    const steam = () => view.find('article[data-plugin="steam"]')
    expect(steam().exists()).toBe(true)
    expect(tool().get('[data-plugin-title]').text()).toBe('Library by Source')
    expect(tool().get('[data-plugin-details]').text()).toContain('Library by source')
    expect(view.get('article[data-plugin="heroic-epic"]').attributes('aria-label')).toBe('Heroic')
    expect(view.get('article[data-plugin="heroic-epic"] [data-plugin-capability]').text())
      .toBe('Finds installed games from Epic in Heroic (Native or Flatpak). Not included: GOG, Amazon Games and sideloaded games.')
    expect(calls.every(c => ['browse','inspect'].includes(c.body.action))).toBe(true)
    const viewed = calls.find(c => c.body.action === 'inspect' && c.body.repository === 'steam').data.candidate
    expect(steam().text()).toContain(viewed.access)
    expect(steam().text()).toContain('Verified against the configured repository')
    expect(view.find('input[type="checkbox"]').exists()).toBe(false)
    await click(steam(), 'Connect Steam games')
    expect(steam().text()).toContain('Access granted.')
    await click(steam(), 'Disconnect Source'); expect(steam().text()).toContain('Access granted.')
    await click(steam(), 'Connect Source')
    await click(steam(), 'Uninstall')
    expect(find(steam(), 'Connect Steam games')).toBeDefined()
    expect(tool().text()).toContain('Host-Reviewed Bytes')
    await click(tool(), 'Install')
    expect(tool().text()).toContain('Access granted.')
    await click(tool(), 'Show Summary')
    expect(tool().text()).toContain('Total Published1')
    await click(tool(), 'Disable')
    expect(find(tool(), 'Show Summary').attributes('disabled')).toBeDefined()
    await click(tool(), 'Enable')
    await click(tool(), 'Revoke Access')
    await click(tool(), 'Uninstall')
    expect(find(tool(), 'Install')).toBeDefined()
    expect(calls.map(c => c.body.action).filter(a => !['browse','inspect'].includes(a))).toEqual(['install','grant','disable','enable','remove','install','grant','run','disable','enable','revoke','remove'])
    expect(calls.find(c => c.body.action === 'run').data.result).toEqual({ total: 1, groups: { manual: 1 } })
    const source = () => view.find('article[data-plugin="heroic-epic"]')
    await click(source(), 'Connect Heroic games')
    await click(source(), 'Check Source Files')
    expect(source().text()).toContain('Launcher metadata is missing')
    await click(source(), 'Revoke Access')
    expect(source().text()).toContain('Heroic games disconnected. Access off.')
    await click(source(), 'Uninstall')
    expect(calls.at(-1).data.packages.some(p => p.id === 'heroic-epic')).toBe(false)

    const { File } = await import('node:buffer')
    const { createHash } = await import('node:crypto')
    const pack = JSON.parse(readFileSync(join(process.cwd(), 'tests/catalog/fixtures/packages/launcher-icons.json'), 'utf8'))
    pack.id = 'local-collection'
    pack.name = 'Local collection'
    pack.records[0].title = 'Local game'
    pack.records[0].credit = 'Local collection editor'
    pack.records[0].metadata = { tags: ['Local archive'] }
    const upload = async () => {
      const raw = JSON.stringify(pack)
      const sha = createHash('sha256').update(raw).digest('hex')
      const picker = view.get('input[type="file"]')
      Object.defineProperty(picker.element, 'files', { value: [new File([raw], 'collection.json')], configurable: true })
      await picker.trigger('change')
      await view.get('input[maxlength="64"]').setValue(sha)
      await click(view, 'Review Package')
      expect(view.text()).toContain('Matches your external SHA-256 pin')
      expect(view.find('input[type="checkbox"]').exists()).toBe(false)
    }
    await upload()
    await click(view, 'Install Package')
    pack.version = '1.1.0'
    await upload()
    await click(view, 'Update Package')
    expect(calls.at(-1).data.packages.find(p => p.id === pack.id).granted).toBe(false)
    const local = view.get(`article[data-plugin="${pack.id}"]`)
    expect(local.get('[data-plugin-title]').text()).toBe(pack.name)
    await click(local, 'Grant Access')
    const response = calls.at(-1).data.packages.find(p => p.id === pack.id)
    expect(response).toMatchObject({ version: '1.1.0', trust: 'pinned', origin: 'file', granted: true })

    view.unmount()
    const { default: CatalogArtwork } = await import('./components/CatalogArtwork.vue')
    view = shallowMount(CatalogArtwork, { props: { app: { uuid: '5aae5426-a1e0-4819-8bbf-b33e0c89648f', name: 'Local game' } } })
    view.element.open = true
    await view.trigger('toggle')
    await flushPromises()
    expect(view.text()).toContain('Local collection editor')
    expect(view.emitted('metadata').at(-1)[0].tags.value).toEqual(['Local archive'])
    await view.get('select').setValue('lutris')
    await flushPromises()
    expect(view.text()).toContain('Polaris bundled lutris artwork')
    await view.get('select').setValue('')
    await flushPromises()
    expect(view.text()).toContain('Local collection editor')
    expect(readFileSync(path, 'utf8')).toBe(saved)
    if (process.env.POLARIS_CATALOG_VIEW_RECEIPT) writeFileSync(process.env.POLARIS_CATALOG_VIEW_RECEIPT, JSON.stringify(calls, null, 2))
  } finally { rmSync(root, { recursive: true, force: true }) }
})

it('ranks installed art providers by the host order and updates the rank in place after Move up', async () => {
  const { default: LibraryCatalog } = await import('./components/LibraryCatalog.vue')
  const pin = 'f'.repeat(64)
  const plugin = (id, kind, name, digest) => ({ id, kind, name, digest, publisher: 'Fixture', version: '1.0.0', api: 1,
    origin: 'repository', trust: 'repository-pinned', compatible: true, access: `${name} access` })
  // Listed by ID, as the host's package map is.
  const installed = [
    plugin('icons', 'artwork', 'Launcher icons', 'a'.repeat(64)),
    plugin('museum', 'artwork', 'Museum collection', 'b'.repeat(64)),
    plugin('steam', 'source', 'Steam', 'c'.repeat(64)),
    plugin('summary', 'tool', 'Library by source', 'd'.repeat(64)),
  ].map(p => ({ ...p, installed: true, enabled: true, granted: true, state: 'enabled' }))
  const offer = plugin('posters', 'artwork', 'Poster shelf', 'e'.repeat(64))
  const order = ['icons', 'museum'], calls = []
  let revision = 0
  const listing = () => ({ status: true, revision, packages: installed.map(p => ({ ...p })), order: [...order], host_api: 2, error: '' })
  vi.stubGlobal('fetch', vi.fn(async (url, options = {}) => {
    expect(url).toBe('./api/library/catalog')
    const q = options.body ? JSON.parse(options.body) : { action: 'list' }
    calls.push(q)
    let out = { status: false, error: `Unexpected ${q.action}` }
    if (q.action === 'list') out = listing()
    else if (q.action === 'browse') out = { ...listing(), available: [{ ...offer }], index_sha256: pin }
    else if (q.action === 'inspect' && q.repository === offer.id && q.index_sha256 === pin) out = { status: true, candidate: { ...offer } }
    else if (q.action === 'priority' && q.revision === revision && order.indexOf(q.id) > 0) {
      // The host swaps the provider with the one before it and advances the revision.
      const at = order.indexOf(q.id)
      order.splice(at - 1, 2, order[at], order[at - 1])
      revision++
      out = listing()
    }
    return { ok: out.status, json: async () => out }
  }))
  const mountPoint = document.body.appendChild(document.createElement('div'))
  try {
    view = mount(LibraryCatalog, { attachTo: mountPoint, global: { mocks: { $t: key => key.split('.').reduce((v, k) => v?.[k], english) ?? key }, stubs: { RouterLink: { template: '<a><slot /></a>' } } } })
    await flushPromises()
    const card = id => view.get(`article[data-plugin="${id}"]`)
    // What a screen reader announces with the focused card.
    const described = id => document.getElementById(card(id).attributes('aria-describedby'))?.textContent
    const moveUp = id => card(id).findAll('button').find(b => b.text() === 'Move Up')
    const shown = () => view.findAll('article').map(a => a.attributes('data-plugin'))
    const explained = () => view.text().includes('checks connected artwork sources in priority order')
    const unranked = () => { for (const id of ['steam', 'summary', 'posters']) expect(card(id).text(), id).not.toContain('Priority') }
    const before = shown()
    expect(described('icons')).toBe('Enabled. Access granted. Priority 1 of 2.')
    expect(described('museum')).toBe('Enabled. Access granted. Priority 2 of 2.')
    expect(described('steam')).toBe('Connected. Access granted.')
    expect(described('summary')).toBe('Enabled. Access granted.')
    expect(card('posters').attributes('aria-describedby')).toBeUndefined()
    unranked()
    expect(explained()).toBe(true)
    expect(moveUp('icons')).toBeUndefined()

    const control = moveUp('museum')
    control.element.focus()
    await control.trigger('click')
    await flushPromises()

    expect(calls.filter(q => !['list', 'browse', 'inspect'].includes(q.action))).toEqual([{ action: 'priority', id: 'museum', revision: 0 }])
    expect(described('museum')).toBe('Enabled. Access granted. Priority 1 of 2.')
    expect(described('icons')).toBe('Enabled. Access granted. Priority 2 of 2.')
    expect(document.activeElement).toBe(card('museum').element)
    expect(moveUp('museum')).toBeUndefined()
    expect(moveUp('icons')).toBeDefined()
    expect(shown()).toEqual(before)
    expect(described('steam')).toBe('Connected. Access granted.')
    expect(described('summary')).toBe('Enabled. Access granted.')
    unranked()

    const filterTo = label => view.findAll('[aria-label="Filter Plugins"] button').find(b => b.text() === label).trigger('click')
    for (const [label, ids] of [['Game Sources', ['steam']], ['Tools', ['summary']]]) {
      await filterTo(label)
      expect(shown(), label).toEqual(ids)
      expect(view.text(), label).not.toContain('Priority')
      expect(explained(), label).toBe(false)
    }
    await filterTo('Art & Metadata')
    expect(shown()).toEqual(before.filter(id => ['icons', 'museum', 'posters'].includes(id)))
    expect(explained()).toBe(true)
  } finally {
    view?.unmount()
    view = undefined
    mountPoint.remove()
  }
})
