import { flushPromises, mount, shallowMount } from '@vue/test-utils'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { nextTick, ref } from 'vue'

import LibrarySourceReview from './components/LibrarySourceReview.vue'
import AppsView from './views/AppsView.vue'
import GameArtworkManager from './components/GameArtworkManager.vue'
import { pinStorageKey, readPins, setPinned } from './library-pins.js'
import { quickLaunchApps } from './library-launch-priority.js'
import { storeChangeLines } from './marketplace-store-changes.js'

const scannerState = {
  scanning: ref(false), importing: ref(false), switching: ref(false), switchEpicProvider: vi.fn(),
  steamGames: ref([]), lutrisGames: ref([]), heroicGames: ref([]), emulatorGames: ref([]), epicGames: ref([]), epicWarnings: ref([]),
  librarySources: ref([]), error: ref(null), importedGames: ref([]), scan: vi.fn(), importSelected: vi.fn(() => Promise.resolve(0)), toggleAll: vi.fn(),
}
vi.mock('./composables/useGameScanner', () => ({ useGameScanner: () => scannerState }))

const reply = (body, status = 200) => ({ ok: status === 200, status, json: async () => body })
const source = { id: 'fixture-source', name: 'Fixture Source', digest: 'f'.repeat(64), batch: false }
const game = (record_id, title, decision, extra = {}) => ({
  source_id: 'fixture-source', record_id, title, decision, review: 'review-' + record_id,
  launch: { action: 'desktop-id', target: `org.example.${record_id}.desktop` }, ...extra,
})
const records = [
  game('relay', 'Reed Relay', 'import'),
  game('relay-a', 'Reed Relay (Rev. A)', 'import'),
  game('namesake', 'Namesake', 'import'),
  game('saved', 'Saved Machine', 'link', { saved_uuid: 'U-SAVED', saved_name: 'Saved Machine', saved_routes: [] }),
  game('owned', 'Owned Machine', 'linked', { saved_uuid: 'U-OWNED', saved_name: 'Owned Machine' }),
  game('literal', '<b>Bold</b> & "Quotes"', 'unavailable'),
]

// A host that answers the catalog the way libraryCatalog does: one request at a time, each confirm checked
// against the revision and the record's own review token.
function catalogHost({ revision = 7, refuse = {}, revisionAfter = null } = {}) {
  const calls = []
  let current = revision
  const uuids = { relay: 'U-RELAY', 'relay-a': 'U-RELAY-A', namesake: 'U-NEW-NAMESAKE', saved: 'U-SAVED' }
  global.fetch = vi.fn(async (_url, options = {}) => {
    const body = options.body ? JSON.parse(options.body) : { action: 'list' }
    calls.push(body)
    if (body.action === 'list') return reply({ status: true, revision: current, packages: [{ id: 'fixture-source', kind: 'source', api: 2, name: 'Fixture Source' }] })
    if (body.action === 'library-sources') return reply({ status: true, connected: current === revision ? [source] : [], visibility: [], revision: current })
    if (body.action === 'discover') return reply({ status: true, records: records.map(row => ({ ...row })), input_state: 'available', warnings: [], revision: current })
    if (body.action === 'confirm-import' || body.action === 'link') {
      if (refuse[body.record_id]) {
        if (revisionAfter !== null) current = revisionAfter
        return reply({ status: false, error: refuse[body.record_id] }, 400)
      }
      if (body.revision !== current) return reply({ status: false, error: 'Source permissions changed. Review again.' }, 400)
      if (body.review !== 'review-' + body.record_id) return reply({ status: false, error: 'The game or saved match changed. Review again.' }, 400)
      return reply({ status: true, uuid: uuids[body.record_id], name: records.find(row => row.record_id === body.record_id).title })
    }
    return reply({ status: false, error: 'unexpected' }, 400)
  })
  return calls
}

const english = { guided: { source_unavailable: 'Choose another source in the Marketplace.' } }
const globalOptions = { mocks: { $t: key => key.split('.').reduce((value, part) => value?.[part], english) ?? key }, stubs: { RouterLink: { template: '<a><slot /></a>' } } }
let view
function mountReview(reviewSource = 'fixture-source') {
  view = mount(LibrarySourceReview, { props: { reviewSource }, attachTo: document.body, global: globalOptions })
  return view
}
const row = id => view.get(`[data-source-record="${id}"]`)
const pressIn = async (scope, text) => {
  const button = scope.findAll('button').find(el => el.text() === text)
  expect(button, text).toBeTruthy()
  button.element.focus()
  await button.trigger('click')
  await flushPromises()
  return button
}
const confirms = calls => calls.filter(call => ['confirm-import', 'link'].includes(call.action))

afterEach(() => {
  view?.unmount()
  view = null
  delete global.fetch
  document.body.innerHTML = ''
  localStorage.clear()
})

describe('Import Games: several reviewed games at once', () => {
  it('reads sources only on landing, scoped or not, and discovers nothing until Review Games', async () => {
    for (const scope of ['fixture-source', null]) {
      const calls = catalogHost()
      mountReview(scope)
      await flushPromises()
      expect(calls.map(call => call.action).sort()).toEqual(['library-sources', 'list'])
      expect(view.find('[data-source-record]').exists()).toBe(false)
      expect(view.get('[data-source-coverage="fixture-source"]').text()).toContain('You review each game before it’s added.')
      view.unmount(); view = null
    }
  })

  it('offers selection only for games it can confirm, and shows every title literally', async () => {
    catalogHost(); mountReview(); await flushPromises()
    await pressIn(view, 'Review Games')
    expect(view.findAll('[data-record-select]').map(el => el.attributes('data-record-select'))).toEqual(['relay', 'relay-a', 'namesake', 'saved'])
    expect(row('owned').find('[data-record-select]').exists()).toBe(false)
    expect(row('literal').find('[data-record-select]').exists()).toBe(false)
    expect(row('literal').get('strong').text()).toBe('<b>Bold</b> & "Quotes"')
    expect(row('literal').find('b').exists()).toBe(false)
    expect(row('relay').get('[data-record-select]').attributes('aria-label')).toBe('Select Reed Relay')
    // Import Selected leads; each row's own action steps back to an outline button.
    expect(row('relay').get('[data-record-confirm]').classes()).toContain('border-storm')
    expect(row('relay').get('[data-record-confirm]').classes()).not.toContain('bg-ice')
    const batch = view.get('[data-review-confirm-selected]')
    expect(batch.attributes('disabled')).toBeDefined()
    await row('relay').get('[data-record-select]').setValue(true)
    await row('namesake').get('[data-record-select]').setValue(true)
    expect(batch.text()).toBe('Import Selected (2)')
    await row('saved').get('[data-record-select]').setValue(true)
    expect(batch.text()).toBe('Confirm Selected (3)')
    await view.get('[data-review-select-all]').trigger('click')
    expect(batch.text()).toBe('Confirm Selected (4)')
    expect(view.get('[data-review-select-all]').attributes('disabled')).toBeDefined()
    expect(view.get('[data-review-clear]').attributes('disabled')).toBeUndefined()
    await view.get('[data-review-clear]').trigger('click')
    expect(batch.text()).toBe('Import Selected (0)')
    expect(batch.attributes('disabled')).toBeDefined()
  })

  it('sends each selected game as its own reviewed confirmation and keeps a refused game with its reason', async () => {
    const calls = catalogHost({ refuse: { 'relay-a': 'The game or saved match changed. Review again.' } })
    mountReview(); await flushPromises()
    await pressIn(view, 'Review Games')
    for (const id of ['relay', 'relay-a', 'namesake']) await row(id).get('[data-record-select]').setValue(true)
    await view.get('[data-review-confirm-selected]').trigger('click')
    await flushPromises()
    // In list order, each with its own token and the revision the player reviewed; no new discovery.
    expect(confirms(calls).map(call => [call.action, call.record_id, call.review, call.revision])).toEqual([
      ['confirm-import', 'relay', 'review-relay', 7], ['confirm-import', 'relay-a', 'review-relay-a', 7], ['confirm-import', 'namesake', 'review-namesake', 7]])
    expect(calls.filter(call => call.action === 'discover')).toHaveLength(1)
    expect(row('relay').attributes('data-record-outcome')).toBe('imported')
    expect(row('relay-a').attributes('data-record-outcome')).toBe('failed')
    expect(row('relay-a').get('[data-record-error]').text()).toBe('The game or saved match changed. Review again. Review Games again to continue.')
    expect(row('namesake').attributes('data-record-outcome')).toBe('imported')
    // Unselected rows keep their own action; the list stays.
    expect(row('saved').get('[data-record-confirm]').text()).toBe('Confirm Link')
    const result = view.get('[data-review-result]')
    expect(result.attributes('role')).toBe('status')
    expect(result.text()).toContain('Imported 2 games. 1 game was not changed. The reason is shown with it.')
    expect(document.activeElement).toBe(result.element)
    expect(view.emitted('changed')).toHaveLength(1)
    // View in Library names the UUID the host returned, never the title a manual game may share.
    await row('namesake').get('[data-record-view]').trigger('click')
    expect(view.emitted('view')).toEqual([['U-NEW-NAMESAKE']])
    expect(row('namesake').get('[data-record-view]').attributes('aria-label')).toBe('View Namesake in Library')
  })

  it('stops the rest when the source access changed, without sending them', async () => {
    const calls = catalogHost({ refuse: { relay: 'Source permissions changed. Review again.' }, revisionAfter: 8 })
    mountReview(); await flushPromises()
    await pressIn(view, 'Review Games')
    await view.get('[data-review-select-all]').trigger('click')
    await view.get('[data-review-confirm-selected]').trigger('click')
    await flushPromises()
    expect(confirms(calls).map(call => call.record_id)).toEqual(['relay'])
    for (const id of ['relay-a', 'namesake', 'saved']) {
      expect(row(id).attributes('data-record-outcome')).toBe('stopped')
      expect(row(id).get('[data-record-error]').text()).toBe('Not tried because access to Fixture Source changed. Review Games again to continue.')
    }
    expect(view.get('[data-review-result]').text()).toContain('4 games were not changed.')
    expect(view.get('[data-review-again]').text()).toBe('Review Games Again')
    expect(view.emitted('changed')).toBeUndefined()
  })

  it('works the same from Library’s own Import Games, without a scoped source', async () => {
    const calls = catalogHost()
    mountReview(null); await flushPromises()
    await pressIn(view.get('[data-source-choice="fixture-source"]'), 'Review Games')
    await row('relay').get('[data-record-select]').setValue(true)
    await row('saved').get('[data-record-select]').setValue(true)
    await view.get('[data-review-confirm-selected]').trigger('click')
    await flushPromises()
    expect(confirms(calls).map(call => [call.action, call.record_id])).toEqual([['confirm-import', 'relay'], ['link', 'saved']])
    expect(view.get('[data-review-result] p').text()).toBe('Imported 1 game. Linked 1 game to saved games.')
    expect(row('saved').get('[data-record-view]').attributes('data-record-view')).toBe('U-SAVED')
  })

  it('reports the saved UUIDs it received, new versus already owned, and continues to their artwork', async () => {
    catalogHost({ refuse: { 'relay-a': 'The game or saved match changed. Review again.' } })
    mountReview(null); await flushPromises()
    await pressIn(view.get('[data-source-choice="fixture-source"]'), 'Review Games')
    for (const id of ['relay', 'relay-a', 'namesake', 'saved']) await row(id).get('[data-record-select]').setValue(true)
    await view.get('[data-review-confirm-selected]').trigger('click')
    await flushPromises()
    // Only what the host confirmed, by the UUID it returned: confirm-import is new, a link is already owned.
    expect(view.emitted('imported')).toEqual([[[{ uuid: 'U-RELAY', isNew: true }, { uuid: 'U-NEW-NAMESAKE', isNew: true },
      { uuid: 'U-SAVED', isNew: false }]]])
    const next = view.get('[data-review-artwork]')
    expect(next.text()).toBe('Import Artwork & Details for These 3 Games')
    await next.trigger('click')
    expect(view.emitted('artwork')).toEqual([[['U-RELAY', 'U-NEW-NAMESAKE', 'U-SAVED']]])
  })

  it('offers no artwork continuation when nothing was saved', async () => {
    catalogHost({ refuse: { relay: 'The game or saved match changed. Review again.' } })
    mountReview(); await flushPromises()
    await pressIn(view, 'Review Games')
    await row('relay').get('[data-record-confirm]').trigger('click')
    await flushPromises()
    expect(view.emitted('imported')).toBeUndefined()
    expect(view.find('[data-review-artwork]').exists()).toBe(false)
  })

  it('keeps the list after a single confirmation and moves focus to that game’s result', async () => {
    const calls = catalogHost()
    mountReview(); await flushPromises()
    await pressIn(view, 'Review Games')
    await pressIn(row('relay'), 'Confirm Import')
    expect(confirms(calls).map(call => call.record_id)).toEqual(['relay'])
    expect(row('relay').get('[data-record-outcome-text]').text()).toBe('Imported')
    expect(document.activeElement).toBe(row('relay').get('[data-record-view="U-RELAY"]').element)
    expect(row('relay-a').get('[data-record-confirm]').text()).toBe('Confirm Import')
    expect(view.findAll('[data-source-record]')).toHaveLength(records.length)
    expect(row('relay').find('[data-record-select]').exists()).toBe(false)
    await pressIn(row('saved'), 'Confirm Link')
    expect(row('saved').attributes('data-record-outcome')).toBe('linked')
    expect(calls.filter(call => call.action === 'discover')).toHaveLength(1)
  })
})

describe('Import Games: same-titled Eden and Lutris records', () => {
  const eden = (record_id, folder, type, installation) => ({ source_id: 'eden', record_id, title: 'Hollow Fixture', decision: 'import', review: 'review-' + record_id,
    launch: { action: 'eden-game', target: 'opaque-' + record_id, installation }, legacy: { source: 'eden', file_type: type, folder_number: folder } })
  const lutris = (record_id, slug, game_id, installation) => ({ source_id: 'lutris', record_id, title: 'Hollow Fixture', decision: 'import', review: 'review-' + record_id,
    launch: { action: 'lutris-game', target: 'opaque-' + record_id, installation }, legacy: { source: 'lutris', slug, game_id } })
  const rows = {
    eden: [eden('e1', 1, 'nsp', 'flatpak'), eden('e2', 2, 'xci', 'native')],
    lutris: [lutris('l1', 'hollow-fixture', 41, 'native'), lutris('l2', 'hollow-fixture-goty', 42, 'flatpak')],
  }
  const uuids = { e1: 'U-EDEN-1', e2: 'U-EDEN-2', l1: 'U-LUTRIS-1', l2: 'U-LUTRIS-2' }
  for (const id of ['eden', 'lutris']) {
    it(`tells ${id} namesakes apart and views each saved game by its own UUID`, async () => {
      const calls = []
      global.fetch = vi.fn(async (_url, options = {}) => {
        const body = options.body ? JSON.parse(options.body) : { action: 'list' }
        calls.push(body)
        if (body.action === 'list') return reply({ status: true, packages: [] })
        if (body.action === 'library-sources') return reply({ status: true, connected: [{ id, name: id === 'eden' ? 'Eden' : 'Lutris', digest: 'a'.repeat(64) }], visibility: [], revision: 2 })
        if (body.action === 'discover') return reply({ status: true, records: rows[id], input_state: 'available', warnings: [], revision: 2 })
        return reply({ status: true, uuid: uuids[body.record_id], name: 'Hollow Fixture' })
      })
      view = mount(LibrarySourceReview, { props: { reviewSource: id }, attachTo: document.body, global: globalOptions })
      await flushPromises()
      await pressIn(view, 'Review Games')
      const [first, second] = rows[id]
      const facts = view.findAll('[data-record-facts]').map(el => el.text())
      expect(facts).toEqual(id === 'eden'
        ? ['Eden (Flatpak) · NSP file · Game folder 1', 'Eden (Native) · XCI file · Game folder 2']
        : ['Lutris (Native) · Slug hollow-fixture · Game ID 41', 'Lutris (Flatpak) · Slug hollow-fixture-goty · Game ID 42'])
      // Titles stay as the source gave them; opaque IDs and targets move into Technical Details.
      expect(view.findAll('strong').map(el => el.text())).toEqual(['Hollow Fixture', 'Hollow Fixture'])
      expect(row(first.record_id).get('[data-record-technical]').element.open).toBe(false)
      expect(row(first.record_id).get('[data-record-technical]').text()).toContain('opaque-' + first.record_id)
      expect(row(first.record_id).get('[data-record-select]').attributes('aria-label')).toBe(`Select Hollow Fixture (${facts[0]})`)
      await view.get('[data-review-select-all]').trigger('click')
      await view.get('[data-review-confirm-selected]').trigger('click')
      await flushPromises()
      expect(confirms(calls).map(call => [call.record_id, call.review])).toEqual([[first.record_id, first.review], [second.record_id, second.review]])
      await row(second.record_id).get('[data-record-view]').trigger('click')
      await row(first.record_id).get('[data-record-view]').trigger('click')
      expect(view.emitted('view')).toEqual([[uuids[second.record_id]], [uuids[first.record_id]]])
      expect(row(second.record_id).get('[data-record-view]').attributes('aria-label')).toBe(`View Hollow Fixture (${facts[1]}) in Library`)
    })
  }

  it('keeps the record ID and target line for every other source', async () => {
    catalogHost(); mountReview(); await flushPromises()
    await pressIn(view, 'Review Games')
    expect(view.find('[data-record-facts]').exists()).toBe(false)
    expect(row('relay').text()).toContain('relay · org.example.relay.desktop')
  })
})

describe('Offered-versus-installed store lines', () => {
  const heroic = { id: 'heroic-epic', kind: 'source', api: 1, store: 'epic' }
  it('says only what both declarations show', () => {
    expect(storeChangeLines(heroic, { ...heroic, api: 5, store: undefined, stores: ['epic', 'gog', 'amazon', 'sideload'] }))
      .toEqual(['The update adds GOG, Amazon Games and sideloaded games.'])
    expect(storeChangeLines({ ...heroic, stores: ['epic', 'gog'] }, { ...heroic, store: 'epic' }))
      .toEqual(['The update stops finding GOG. Games you already imported stay in your Library.'])
    expect(storeChangeLines(heroic, { ...heroic, store: undefined })).toEqual([])
    expect(storeChangeLines(heroic, { ...heroic, id: 'other', stores: ['gog'] })).toEqual([])
    expect(storeChangeLines({ ...heroic, kind: 'artwork' }, { ...heroic, stores: ['gog'] })).toEqual([])
  })
})

describe('Artwork / Media opened on a returned role', () => {
  for (const [initialRole, expected] of [['hero', 'hero'], ['icon', 'icon'], ['', 'poster'], ['not-a-role', 'poster']]) {
    it(`selects ${expected} for initialRole "${initialRole}" and keeps it once loaded`, async () => {
      global.fetch = vi.fn(async () => reply({ status: true, media_version: 1, revision: 1, media_revision: 'm', assets: {}, candidates: {}, online_providers: [] }))
      view = mount(GameArtworkManager, { props: { app: { uuid: 'U-GAME', name: 'Fixture Game' }, initialRole }, attachTo: document.body,
        global: { stubs: { RouterLink: true } } })
      await flushPromises()
      expect(view.get(`[data-media-role="${expected}"]`).attributes('aria-pressed')).toBe('true')
      expect(view.findAll('[data-media-role][aria-pressed="true"]')).toHaveLength(1)
    })
  }
})

describe('Jump Back In pins', () => {
  beforeEach(() => localStorage.clear())

  it('keeps pins per host in this browser and ignores damaged storage', () => {
    expect(setPinned('host-1', 'app-b', true)).toEqual(['app-b'])
    expect(localStorage.getItem(pinStorageKey('host-1'))).toBe('["app-b"]')
    expect(readPins('host-2')).toEqual([])
    expect(setPinned('', 'app-b', true)).toEqual([])
    localStorage.setItem(pinStorageKey('host-3'), '{not json')
    expect(readPins('host-3')).toEqual([])
    expect(setPinned('host-1', 'app-b', false)).toEqual([])
    expect(localStorage.getItem(pinStorageKey('host-1'))).toBeNull()
  })

  it('ranks a pinned game like a favorite without touching the entry', () => {
    const apps = Array.from({ length: 8 }, (_, i) => ({ uuid: `app-${i}`, name: `Game ${i}`, cmd: 'run' }))
    const frozen = JSON.stringify(apps)
    expect(quickLaunchApps(apps, { limit: 3 }).map(app => app.uuid)).toEqual(['app-0', 'app-1', 'app-2'])
    expect(quickLaunchApps(apps, { limit: 3, pinned: new Set(['app-7']) }).map(app => app.uuid)).toEqual(['app-7', 'app-0', 'app-1'])
    expect(JSON.stringify(apps)).toBe(frozen)
  })
})

describe('Library page: View in Library, pins and estimate help', () => {
  const i18n = { t: key => key }
  function mountLibrary(apps, props = {}, host = 'host-1') {
    const calls = []
    global.fetch = vi.fn(async (url, options = {}) => {
      calls.push([String(url), options.method || 'GET'])
      if (String(url).includes('./api/apps')) return reply({ apps, current_app: '', current_app_available: true, host_name: 'Fixture Host', host_uuid: host })
      if (String(url).includes('./api/config')) return reply({ platform: 'linux' })
      return reply({ status: true })
    })
    const wrapper = shallowMount(AppsView, {
      props, attachTo: document.body,
      global: {
        provide: { i18n }, mocks: { $t: i18n.t },
        stubs: { Button: { props: ['disabled'], emits: ['click'], template: '<button :disabled="disabled" @click="$emit(\'click\', $event)"><slot /></button>' },
          Checkbox: { template: '<label />' }, RouterLink: { template: '<a><slot /></a>' } },
      },
    })
    return { wrapper, calls }
  }
  const flush = async () => { await flushPromises(); await nextTick() }
  const apps = [
    { uuid: 'U-MANUAL', name: 'Namesake', cmd: 'manual-run', source: 'manual' },
    { uuid: 'app-b', name: 'Second Game', cmd: 'run-b' },
    { uuid: 'U-NEW-NAMESAKE', name: 'Namesake', detached: ['run-new'], source: 'catalog', 'catalog-source-id': 'fixture-source', 'catalog-record-id': 'namesake' },
    { uuid: 'fav', name: 'Saved Favorite', cmd: 'run-fav', favorite: true },
  ]

  it('brings the exact saved game into view by UUID, clearing a filter that hid it', async () => {
    const { wrapper } = mountLibrary(apps)
    await flush()
    wrapper.vm.librarySearch = 'Second'
    await nextTick()
    expect(wrapper.find('[data-library-uuid="U-NEW-NAMESAKE"]').exists()).toBe(false)
    await wrapper.vm.viewInLibrary('U-NEW-NAMESAKE')
    await flush()
    expect(wrapper.vm.librarySearch).toBe('')
    const target = wrapper.get('[data-library-uuid="U-NEW-NAMESAKE"]')
    expect(document.activeElement).toBe(target.element)
    expect(target.attributes('data-library-focus-target')).toBe('')
    expect(wrapper.get('[data-library-uuid="U-MANUAL"]').attributes('data-library-focus-target')).toBeUndefined()
    wrapper.unmount()
  })

  it('pins and unpins from the More menu for this host only, with no save or reorder', async () => {
    let { wrapper, calls } = mountLibrary(apps)
    await flush()
    expect(wrapper.find('[data-library-pin="fav"]').exists()).toBe(false)
    const pin = wrapper.get('[data-library-pin="app-b"]')
    expect(pin.text()).toBe('Pin to Jump Back In')
    const before = calls.length
    await pin.trigger('click')
    await nextTick()
    expect(JSON.parse(localStorage.getItem(pinStorageKey('host-1')))).toEqual(['app-b'])
    expect(wrapper.get('[data-quick-launch-app="app-b"] [data-quick-pinned]').text()).toBe('Pinned')
    expect(wrapper.get('[data-pin-scope]').text()).toBe('Pins stay in this browser.')
    expect(wrapper.get('[data-pin-status]').text()).toBe('Pinned Second Game to Jump Back In.')
    expect(wrapper.get('[data-library-pin="app-b"]').text()).toBe('Unpin from Jump Back In')
    expect(calls.slice(before)).toEqual([])
    wrapper.unmount()
    ;({ wrapper, calls } = mountLibrary(apps))
    await flush()
    expect(wrapper.get('[data-quick-launch-app="app-b"] [data-quick-pinned]').exists()).toBe(true)
    await wrapper.get('[data-library-pin="app-b"]').trigger('click')
    await nextTick()
    expect(localStorage.getItem(pinStorageKey('host-1'))).toBeNull()
    wrapper.unmount()
    setPinned('host-1', 'app-b', true)
    ;({ wrapper } = mountLibrary(apps, {}, 'host-2'))
    await flush()
    expect(wrapper.find('[data-quick-pinned]').exists()).toBe(false)
    expect(wrapper.find('[data-pin-scope]').exists()).toBe(false)
    wrapper.unmount()
  })

  it('follows consecutive artwork links in the same tab and closes the linked editor on Back', async () => {
    const { wrapper } = mountLibrary(apps, { gameTarget: apps[0].uuid, mediaTarget: apps[0].uuid, mediaRole: 'hero' })
    await flush()
    const editor = () => wrapper.findComponent({ name: 'GameArtworkManager' })
    expect(editor().props('app').uuid).toBe(apps[0].uuid)
    const firstEditor = editor().vm
    await wrapper.setProps({ gameTarget: apps[2].uuid, mediaTarget: apps[2].uuid, mediaRole: 'poster' })
    await flush()
    expect(editor().vm).not.toBe(firstEditor)
    expect(editor().props('app').uuid).toBe(apps[2].uuid)
    expect(editor().props('initialRole')).toBe('poster')
    await wrapper.setProps({ mediaTarget: undefined })
    await flush()
    expect(editor().exists()).toBe(false)
    expect(wrapper.vm.gameUuid).toBe(apps[2].uuid)
    wrapper.unmount()
  })

  it('hides the previous artwork editor when a link names a missing game', async () => {
    const { wrapper } = mountLibrary(apps, { mediaTarget: apps[0].uuid })
    await flush()
    expect(wrapper.findComponent({ name: 'GameArtworkManager' }).exists()).toBe(true)
    await wrapper.setProps({ mediaTarget: 'unknown-game' })
    await flush()
    expect(wrapper.findComponent({ name: 'GameArtworkManager' }).exists()).toBe(false)
    wrapper.unmount()
  })

  it('shows completion-estimate help in the game details and reopens a game’s artwork role after a key save', async () => {
    let { wrapper } = mountLibrary(apps)
    await flush()
    wrapper.vm.editApp(apps[1])
    await flush()
    expect(wrapper.get('[data-completion-estimate-help]').text()).toContain('already saved on this host')
    wrapper.unmount()
    ;({ wrapper } = mountLibrary(apps, { mediaTarget: 'app-b', mediaRole: 'hero' }))
    await flush()
    const manager = wrapper.findComponent({ name: 'GameArtworkManager' })
    expect(manager.exists()).toBe(true)
    expect(manager.props('app').uuid).toBe('app-b')
    expect(manager.props('initialRole')).toBe('hero')
    // Back to Library clears the returned role and puts focus on that game's own card.
    await wrapper.vm.closeMedia()
    await flush()
    expect(wrapper.vm.mediaInitialRole).toBe('')
    expect(document.activeElement).toBe(wrapper.get('[data-library-open="app-b"]').element)
    wrapper.vm.openMedia(apps[0])
    await flush()
    expect(wrapper.findComponent({ name: 'GameArtworkManager' }).props('initialRole')).toBe('')
    wrapper.unmount()
  })
})
