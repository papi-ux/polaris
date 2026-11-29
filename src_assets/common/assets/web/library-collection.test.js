import { flushPromises, mount, shallowMount } from '@vue/test-utils'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { nextTick, ref } from 'vue'

import AppsView from './views/AppsView.vue'
import LibrarySourceReview from './components/LibrarySourceReview.vue'
import linuxLibrary from '../../../linux/assets/apps.json'
import {
  collectionView, gameSource, groupRows, importReceipt, jumpBackIn, readScope, scopeStorageKey, sourceFacets, sourceText,
  windowFor, writeScope,
} from './library-collection.js'
import { collectionUuid, namesakes, recentImport, syntheticCollection } from '../../../../tests/e2e/fixtures/library-collection.js'

const scannerState = {
  scanning: ref(false), importing: ref(false), switching: ref(false), switchEpicProvider: vi.fn(),
  steamGames: ref([]), lutrisGames: ref([]), heroicGames: ref([]), emulatorGames: ref([]), epicGames: ref([]), epicWarnings: ref([]),
  librarySources: ref([]), error: ref(null), importedGames: ref([]), scan: vi.fn(), importSelected: vi.fn(() => Promise.resolve(0)), toggleAll: vi.fn(),
}
vi.mock('./composables/useGameScanner', () => ({ useGameScanner: () => scannerState }))

const label = app => sourceText(gameSource(app))
const lutrisShortcut = linuxLibrary.apps.find(app => app.source === 'lutris')

describe('Real source names', () => {
  it('distinguishes Steam Big Picture and Heroic shortcuts from individual games with the same name', () => {
    const steam = linuxLibrary.apps.find(app => app.name === 'Steam Big Picture')
    expect(gameSource(steam).launcher).toBe('steam')
    for (const cmd of ['setsid heroic', 'setsid flatpak run com.heroicgameslauncher.hgl']) {
      expect(label({ source: 'heroic', detached: [cmd] })).toBe('Heroic · Launcher Shortcut')
    }
    for (const app of [
      { ...steam, 'steam-appid': '42' },
      { source: 'steam', name: 'Steam Big Picture', cmd: 'steam steam://rungameid/42' },
      { source: 'heroic', name: 'Heroic', cmd: 'setsid heroic', 'heroic-app-name': 'a-real-game' },
      { name: 'Heroic', cmd: 'flatpak run com.heroicgameslauncher.hgl heroic://launch/a-game' },
    ]) expect(gameSource(app).launcher).toBeUndefined()
  })
  it('recognizes the packaged Lutris launcher by its command and keeps saved games distinct', () => {
    expect(label(lutrisShortcut)).toBe('Lutris · Launcher Shortcut')
    expect(gameSource({ ...lutrisShortcut, name: 'Living Room Launcher' }).launcher).toBe('lutris')
    expect(label({ source: 'manual', cmd: '/usr/bin/flatpak run net.lutris.Lutris' })).toBe('Added by You · Lutris Launcher Shortcut')
    for (const app of [
      { name: 'Lutris', cmd: 'setsid lutris lutris:rungameid/85' },
      { name: 'Lutris', detached: ['flatpak run net.lutris.Lutris lutris:rungameid/85'] },
      { ...lutrisShortcut, cmd: 'start-game' },
      { ...lutrisShortcut, 'catalog-source-id': 'lutris' },
      { ...lutrisShortcut, 'lutris-slug': 'lutris' },
    ]) expect(gameSource(app).launcher).toBeUndefined()
  })

  it('names every source by what a player knows, with the system or platform when it is known', () => {
    expect(label({ source: 'catalog', 'catalog-source-id': 'rom-folders', 'catalog-rom': { system: 'snes' } })).toBe('ROM Folders · SNES')
    expect(label({ source: 'catalog', 'catalog-source-id': 'rom-folders', 'catalog-rom': { system: 'unknown-system' } })).toBe('ROM Folders')
    expect(label({ source: 'catalog', 'catalog-source-id': 'eden' })).toBe('Eden · Switch')
    expect(label({ source: 'catalog', 'catalog-source-id': 'linux-game-shortcuts' })).toBe('Linux Game Shortcuts')
    expect(label({ source: 'catalog', 'catalog-source-id': 'mame-machines' })).toBe('MAME Machines · Arcade')
    expect(label({ source: 'catalog', 'catalog-source-id': 'workshop-shelf' })).toBe('Workshop Shelf')
    expect(label({ source: 'catalog', 'catalog-source-id': 'my-new-source' })).toBe('My New Source')
    expect(label({ source: 'catalog' })).toBe('Marketplace')
    expect(label({ source: 'heroic', 'heroic-platform': 'windows' })).toBe('Heroic · PC')
    expect(label({ source: 'heroic', 'heroic-platform': 'browser' })).toBe('Heroic')
    expect(label({ source: 'lutris' })).toBe('Lutris')
    expect(label({ source: 'steam' })).toBe('Steam')
    expect(label({ source: 'epic_launcher' })).toBe('Epic')
    expect(label({ cmd: 'x' })).toBe('Added by You')
    expect(label({ source: 'manual' })).toBe('Added by You')
    expect(label({ source: 'custom_thing' })).toBe('custom_thing')
    // Built-in ROM folders and the Marketplace's ROM Folders are one source to a player.
    expect(gameSource({ source: 'emulator', emulator: 'snes9x' }, id => id === 'snes9x' ? 'SNES' : '')).toEqual({ key: 'rom-folders', label: 'ROM Folders', detail: 'SNES' })
  })

  it('counts each source once, largest first', () => {
    const facets = sourceFacets(syntheticCollection(25))
    expect(facets.map(facet => [facet.label, facet.count])).toEqual([
      ['Steam', 4], ['Added by You', 3], ['Eden', 3], ['Heroic', 4], ['Lutris', 4], ['Linux Game Shortcuts', 3], ['ROM Folders', 4],
    ].sort((a, b) => b[1] - a[1] || a[0].localeCompare(b[0])))
    expect(facets.reduce((sum, facet) => sum + facet.count, 0)).toBe(25)
  })
})

describe('View-only collection', () => {
  const apps = syntheticCollection(150)
  const frozen = JSON.stringify(apps)

  it('filters, searches and sorts without changing the published order or any game', () => {
    const roms = collectionView(apps, { source: 'rom-folders' })
    expect(roms).toHaveLength(21)
    expect(roms.every(row => row.source.label === 'ROM Folders')).toBe(true)
    expect(collectionView(apps, { query: 'genesis' }).every(row => row.source.detail === 'Genesis')).toBe(true)
    const named = collectionView([...apps].reverse(), { sort: 'name' }).map(row => row.app.uuid)
    expect(named).toEqual(apps.map(app => app.uuid))
    const recent = collectionView(apps.map((app, k) => k === 99 ? { ...app, 'last-launched': 1790000000 } : app), { sort: 'recent' })
    expect(recent[0].app.uuid).toBe(collectionUuid(100))
    expect(recent[1].app.uuid).toBe(collectionUuid(1))
    expect(JSON.stringify(apps)).toBe(frozen)
  })

  it('groups by source with every group named once', () => {
    const groups = groupRows(collectionView(syntheticCollection(25), { sort: 'source' }), 'source')
    const labels = groups.map(group => group.label)
    expect(new Set(labels).size).toBe(labels.length)
    expect(labels).toContain('ROM Folders · SNES')
    expect(groups.reduce((sum, group) => sum + group.rows.length, 0)).toBe(25)
    expect(groupRows([], 'client')).toEqual([{ key: 'all', label: '', rows: [] }])
  })

  it('renders a bounded window that grows on request', () => {
    expect(windowFor(25)).toBe(25)
    expect(windowFor(600)).toBe(60)
    expect(windowFor(600, 120)).toBe(120)
    expect(windowFor(600, 5000)).toBe(600)
  })

  it('shows only running, pinned, favorite or played games in Jump Back In', () => {
    const games = syntheticCollection(10)
    expect(jumpBackIn(games)).toEqual([])
    const played = games.map((app, k) => k === 4 ? { ...app, 'last-launched': 1780000000 } : k === 7 ? { ...app, favorite: true } : app)
    expect(jumpBackIn(played, { currentApp: collectionUuid(2), pinned: new Set([collectionUuid(9)]) }).map(app => app.uuid))
      .toEqual([collectionUuid(2), collectionUuid(8), collectionUuid(9), collectionUuid(5)])
  })

  it('keeps only receipt UUIDs, once each, new only where the receipt says so', () => {
    expect(importReceipt([{ uuid: 'a', isNew: true }, { uuid: 'b', isNew: false }, { uuid: 'a', isNew: false }, { uuid: '' }, null]))
      .toEqual({ uuids: ['a', 'b'], newIds: ['a'], existingIds: ['b'] })
  })
})

describe('Same-tab scope for a Marketplace trip', () => {
  beforeEach(() => sessionStorage.clear())

  it('keeps UUIDs and fixed keys per host, never titles or search text, for 30 minutes', () => {
    const now = 1_800_000_000_000
    writeScope('host-1', { scope: 'selected', selectedIds: ['u1', 'u2'], lastImport: ['u3'], lastImportNew: ['u3'], filter: { source: 'rom-folders', state: 'last-import' },
      sort: 'name', view: 'list', bulk: true, query: 'Secret Title' }, now)
    const raw = sessionStorage.getItem(scopeStorageKey('host-1'))
    expect(raw).not.toContain('Secret Title')
    expect(Object.keys(JSON.parse(raw)).sort()).toEqual(['at', 'bulk', 'filter', 'lastImport', 'lastImportNew', 'scope', 'selectedIds', 'sort', 'v', 'view'])
    expect(readScope('host-1', now + 1000)).toMatchObject({ scope: 'selected', selectedIds: ['u1', 'u2'], lastImport: ['u3'], bulk: true, sort: 'name', view: 'list',
      filter: { source: 'rom-folders', state: 'last-import' } })
    expect(readScope('host-2', now)).toBeNull()
    expect(readScope('host-1', now + 31 * 60 * 1000)).toBeNull()
    sessionStorage.setItem(scopeStorageKey('host-1'), '{not json')
    expect(readScope('host-1', now)).toBeNull()
  })
})

// ---------------------------------------------------------------------------------------------------
// The Library page

const i18n = { t: key => key }
let view, calls
function mountLibrary(apps, { props = {}, host = 'host-1', extra = {} } = {}) {
  calls = []
  let list = apps
  global.fetch = vi.fn(async (url, options = {}) => {
    const target = String(url)
    calls.push([target, options.method || 'GET', options.body])
    const reply = body => ({ ok: true, status: 200, json: async () => body })
    if (target === './api/apps' && (options.method || 'GET') === 'GET') {
      return reply({ apps: list.map(app => ({ ...app })), current_app: extra.currentApp || '', current_app_available: true,
        host_name: 'Fixture Host', host_uuid: host, ...(extra.missing ? { artwork_missing_poster: extra.missing } : {}) })
    }
    if (target === './api/config') return reply({ platform: 'linux' })
    return reply({ status: true })
  })
  view = shallowMount(AppsView, {
    props, attachTo: document.body,
    global: {
      provide: { i18n }, mocks: { $t: i18n.t },
      stubs: { Button: { props: ['disabled'], template: '<button :disabled="disabled"><slot /></button>' },
        Checkbox: { template: '<label />' }, RouterLink: { props: ['to'], template: '<a href="#"><slot /></a>' } },
    },
  })
  return { setList: next => { list = next } }
}
const flush = async () => { await flushPromises(); await nextTick(); await flushPromises() }
const shown = () => view.findAll('[data-library-uuid]').map(node => node.attributes('data-library-uuid'))
const writes = () => calls.filter(([, method]) => method !== 'GET')
const bulk = () => view.find('[data-library-bulk-host]')
const bulkProps = () => view.findComponent({ name: 'LibraryBulkArtwork' }).props()

afterEach(() => {
  view?.unmount()
  view = null
  delete global.fetch
  document.body.innerHTML = ''
  localStorage.clear()
  sessionStorage.clear()
  scannerState.importedGames.value = []
  scannerState.importSelected.mockReset()
  scannerState.importSelected.mockImplementation(() => Promise.resolve(0))
})

describe('Library collection', () => {
  it('opens a fresh collection directly on its games, with real source labels and counts', async () => {
    mountLibrary([...syntheticCollection(25), ...namesakes])
    await flush()
    expect(view.find('.library-quick-launch-rail').exists()).toBe(false)
    expect(view.get('[data-library-summary]').text()).toBe('27 games · 7 sources')
    expect(shown()).toHaveLength(27)
    expect(view.get(`[data-library-source-label="${namesakes[0].uuid}"]`).text()).toBe('ROM Folders · SNES')
    expect(view.get(`[data-library-source-label="${namesakes[1].uuid}"]`).text()).toBe('Heroic · PC')
    const rom = view.get('[data-library-source="rom-folders"]')
    expect(rom.text()).toBe('ROM Folders5')
    await rom.trigger('click')
    expect(rom.attributes('aria-pressed')).toBe('true')
    expect(shown()).toHaveLength(5)
    expect(view.get('[data-library-results]').text()).toBe('Showing 5 of 27 games.')
    expect(writes()).toEqual([])
  })

  it('tells same-titled games apart in selection and keeps the grid or list choice in this browser', async () => {
    mountLibrary(namesakes)
    await flush()
    expect(view.get('[data-library-layout-items]').attributes('data-library-layout-items')).toBe('grid')
    await view.get('[data-library-layout="list"]').trigger('click')
    expect(localStorage.getItem('polaris.library-view.v1')).toBe('list')
    expect(view.get('[data-library-layout-items]').classes()).toContain('is-list')
    await view.get('[data-library-select-toggle]').trigger('click')
    expect(view.findAll('[data-library-select]').map(box => box.attributes('aria-label')))
      .toEqual(['Select Namesake Quest (ROM Folders · SNES)', 'Select Namesake Quest (Heroic · PC)'])
    // While selecting, a click on the card selects that game instead of opening its artwork.
    await view.get(`[data-library-uuid="${namesakes[1].uuid}"] h3`).trigger('click')
    expect(view.vm.selectedIdsList).toEqual([namesakes[1].uuid])
    expect(view.findComponent({ name: 'GameArtworkManager' }).exists()).toBe(false)
    await view.get(`[data-library-select="${namesakes[1].uuid}"]`).setValue(false)
    expect(view.vm.selectedIdsList).toEqual([])
  })

  it('sorts and groups for this view only: the published order and saved games stay untouched', async () => {
    const apps = syntheticCollection(25)
    mountLibrary([...apps].reverse())
    await flush()
    const published = view.vm.apps.map(app => app.uuid)
    view.vm.librarySort = 'name'
    await nextTick()
    expect(shown()).toEqual(apps.map(app => app.uuid))
    view.vm.librarySort = 'source'
    await nextTick()
    expect(view.findAll('[data-library-group]').length).toBe(9)
    expect(view.findAll('[data-library-group] + ul h4').length).toBe(25)
    expect(view.vm.apps.map(app => app.uuid)).toEqual(published)
    expect(writes()).toEqual([])
  })

  it('renders 600 games in windows and grows the window to show a game asked for by UUID', async () => {
    mountLibrary(syntheticCollection(600))
    await flush()
    expect(shown()).toHaveLength(60)
    expect(view.get('[data-library-shown]').text()).toBe('Showing 60 of 600')
    await view.get('[data-library-show-more]').trigger('click')
    expect(shown()).toHaveLength(120)
    view.vm.librarySearch = 'Synthetic'
    await nextTick()
    expect(shown()).toHaveLength(60)
    await view.vm.viewInLibrary(collectionUuid(500))
    await flush()
    expect(shown()).toHaveLength(500)
    expect(document.activeElement).toBe(view.get(`[data-library-uuid="${collectionUuid(500)}"]`).element)
    await view.get('[data-library-show-all]').trigger('click')
    expect(shown()).toHaveLength(600)
    expect(view.find('[data-library-window]').exists()).toBe(false)
  })

  it('makes the overview actionable: missing artwork, running, pinned and played filters with real counts', async () => {
    const apps = syntheticCollection(25).map((app, k) => k === 3 ? { ...app, 'last-launched': 1780000000 } : app)
    localStorage.setItem('polaris.library-pins.v1.host.host-1', JSON.stringify([collectionUuid(7)]))
    mountLibrary(apps, { extra: { currentApp: collectionUuid(2), missing: [collectionUuid(1), collectionUuid(5), 'not-a-saved-game'] } })
    await flush()
    const facet = key => view.get(`[data-library-state="${key}"]`)
    expect(facet('missing-art').text()).toBe('Missing Artwork2')
    expect(facet('running').text()).toBe('Running1')
    expect(facet('pinned').text()).toBe('Pinned1')
    expect(facet('recent').text()).toBe('Recently Played1')
    expect(view.find('[data-library-state="last-import"]').exists()).toBe(false)
    expect(view.get('[data-library-summary]').text()).toBe('25 games · 7 sources · 1 running · 2 missing artwork')
    await facet('missing-art').trigger('click')
    expect(shown()).toEqual([collectionUuid(1), collectionUuid(5)])
    expect(view.get(`[data-library-uuid="${collectionUuid(5)}"] .library-item-status`).text()).toBe('No Cover')
    // Without the host's list nothing claims a game is missing artwork.
    view.unmount()
    mountLibrary(apps)
    await flush()
    expect(view.find('[data-library-state="missing-art"]').exists()).toBe(false)
  })
})

describe('Arrange for Devices', () => {
  it('moves by keyboard-reachable buttons, cancels back to the saved order and saves once', async () => {
    const apps = syntheticCollection(150)
    mountLibrary(apps)
    await flush()
    await view.get('[data-library-arrange-open]').trigger('click')
    await flush()
    expect(document.activeElement).toBe(view.get('#library-arrange-heading').element)
    expect(view.find('[data-library-body]').exists()).toBe(false)
    const top = view.get(`[data-move-top="${collectionUuid(150)}"]`)
    top.element.focus()
    await top.trigger('click')
    await flush()
    const order = () => view.findAll('[data-library-arrange] [data-library-app]').map(row => row.attributes('data-library-app')).filter(Boolean)
    expect(order()[0]).toBe(collectionUuid(150))
    expect(view.get('[data-reorder-status]').text()).toBe('Synthetic Game 150 moved to position 1 of 150. Save order to apply.')
    expect(document.activeElement.closest('[data-library-app]').getAttribute('data-library-app')).toBe(collectionUuid(150))
    await view.get('[data-arrange-cancel]').trigger('click')
    await flush()
    expect(view.vm.apps.map(app => app.uuid)).toEqual(apps.map(app => app.uuid))
    expect(writes()).toEqual([])
    expect(document.activeElement).toBe(view.get('[data-library-arrange-open]').element)

    await view.get('[data-library-arrange-open]').trigger('click')
    await flush()
    await view.get(`[data-move-bottom="${collectionUuid(1)}"]`).trigger('click')
    await view.get(`[data-move-up="${collectionUuid(3)}"]`).trigger('click')
    await view.get('[data-arrange-save]').trigger('click')
    await flush()
    const posted = writes().filter(([url]) => url === './api/apps/reorder')
    expect(posted).toHaveLength(1)
    const sent = JSON.parse(posted[0][2]).order
    expect(sent.at(-1)).toBe(collectionUuid(1))
    expect(sent.slice(0, 2)).toEqual([collectionUuid(3), collectionUuid(2)])
    expect(view.find('[data-library-arrange]').exists()).toBe(false)
  })
})

describe('Imports continue to artwork', () => {
  it('captures the 15 saved UUIDs from a source review, new versus already owned, and opens the review on them', async () => {
    const base = syntheticCollection(150)
    const imported = recentImport(base)
    const host = mountLibrary(base)
    await flush()
    view.vm.showImport = true
    await flush()
    host.setList([...base, ...imported.fresh])
    view.findComponent(LibrarySourceReview).vm.$emit('imported', imported.saved)
    await flush()
    const panel = view.get('[data-library-last-import]')
    expect(panel.get('h2').text()).toBe('15 Games Imported')
    expect(view.get('[data-library-last-import-copy]').text()).toBe('12 new, 3 already in your Library and now linked to the source.')
    expect(view.get('[data-library-state="last-import"]').text()).toBe('Last Import15')
    await view.get('[data-library-last-import-show]').trigger('click')
    expect(shown()).toEqual([...imported.owned, ...imported.fresh].map(game => game.uuid))
    await view.get('[data-library-last-import-artwork]').trigger('click')
    await flush()
    expect(bulk().exists()).toBe(true)
    expect(bulkProps()).toMatchObject({ initialScope: 'last', lastImport: imported.saved.map(entry => entry.uuid), preferredSource: '' })
    expect(bulkProps().games).toHaveLength(162)
    // The source review's own continuation opens the same scope.
    view.findComponent({ name: 'LibraryBulkArtwork' }).vm.$emit('close')
    await flush()
    expect(bulk().exists()).toBe(false)
    expect(document.activeElement).toBe(view.get('[data-library-last-import-artwork]').element)
  })

  it('takes the staged import’s receipt, all new, and moves focus to the continuation', async () => {
    mountLibrary(syntheticCollection(25))
    await flush()
    scannerState.importSelected.mockImplementation(async () => {
      scannerState.importedGames.value = [{ uuid: collectionUuid(1), name: 'Synthetic Game 001' }, { uuid: collectionUuid(2), name: 'Synthetic Game 002' }]
      return 2
    })
    await view.vm.doImport()
    await flush()
    expect(view.vm.lastImportIds).toEqual([collectionUuid(1), collectionUuid(2)])
    expect(view.get('[data-library-last-import-copy]').text()).toBe('They are new in your Library. Add artwork and details to them together.')
    expect(document.activeElement).toBe(view.get('[data-library-last-import]').element)
    await view.get('[data-library-last-import-dismiss]').trigger('click')
    await flush()
    expect(view.find('[data-library-last-import]').exists()).toBe(false)
  })
})

describe('Bulk artwork entry and scope', () => {
  it('hands the review exactly the selected, filtered or whole-library games, and stays open on applied', async () => {
    mountLibrary(syntheticCollection(150))
    await flush()
    await view.get('[data-library-source="eden"]').trigger('click')
    await view.get('[data-library-artwork-open]').trigger('click')
    await flush()
    expect(bulkProps().initialScope).toBe('filtered')
    expect(bulkProps().visibleIds).toEqual(syntheticCollection(150).filter((_, k) => k % 7 === 4).map(app => app.uuid))
    const component = view.findComponent({ name: 'LibraryBulkArtwork' })
    const reads = calls.filter(([url, method]) => url === './api/apps' && method === 'GET').length
    component.vm.$emit('applied')
    await flush()
    expect(calls.filter(([url, method]) => url === './api/apps' && method === 'GET').length).toBe(reads + 1)
    expect(bulk().exists()).toBe(true)
    component.vm.$emit('close')
    await flush()
    await view.get('[data-library-select-toggle]').trigger('click')
    await view.get(`[data-library-select="${collectionUuid(5)}"]`).setValue(true)
    await view.get(`[data-library-select="${collectionUuid(12)}"]`).setValue(true)
    expect(view.get('[data-library-selection-count]').text()).toBe('2 selected')
    await view.get('[data-library-selection-artwork]').trigger('click')
    await flush()
    expect(bulkProps()).toMatchObject({ initialScope: 'selected', selectedIds: [collectionUuid(5), collectionUuid(12)] })
    expect(writes()).toEqual([])
  })

  it('opens the review for a Marketplace artwork provider, but a returned game role still opens that game', async () => {
    mountLibrary(syntheticCollection(25), { props: { artworkSource: 'libretro-artwork' } })
    await flush()
    expect(bulkProps()).toMatchObject({ preferredSource: 'libretro-artwork', initialScope: 'all' })
    view.unmount()
    mountLibrary(syntheticCollection(25), { props: { artworkSource: 'steamgriddb', mediaTarget: collectionUuid(3), mediaRole: 'poster' } })
    await flush()
    expect(bulk().exists()).toBe(false)
    expect(view.findComponent({ name: 'GameArtworkManager' }).props('app').uuid).toBe(collectionUuid(3))
  })

  it('returns from a shared artwork link to its game even if a collection review was open', async () => {
    mountLibrary(syntheticCollection(25), { props: { artworkSource: 'steamgriddb' } })
    await flush()
    expect(bulk().exists()).toBe(true)
    const uuid = collectionUuid(3)
    await view.setProps({ artworkSource: undefined, gameTarget: uuid, mediaTarget: uuid, mediaRole: 'logo' })
    await flush()
    const media = () => view.findComponent({ name: 'GameArtworkManager' })
    expect(media().props('initialRole')).toBe('logo')
    await view.vm.closeMedia()
    await view.setProps({ mediaTarget: undefined, mediaRole: undefined })
    await flush()
    expect(bulk().exists()).toBe(false)
    expect(view.findComponent({ name: 'LibraryGamePage' }).props('app').uuid).toBe(uuid)

    await view.setProps({ mediaTarget: uuid, mediaRole: 'hero' })
    await flush()
    expect(media().props('initialRole')).toBe('hero')
    expect(writes()).toEqual([])
  })

  it('keeps the filtered UUIDs when returning from Marketplace without storing the search text', async () => {
    const collection = syntheticCollection(25)
    mountLibrary(collection)
    await flush()
    const title = collection[13].name
    await view.get('[data-library-search]').setValue(title)
    await view.get('[data-library-artwork-open]').trigger('click')
    await flush()
    const shown = bulkProps().visibleIds
    expect(shown.length).toBeGreaterThan(0)
    expect(shown.length).toBeLessThan(collection.length)
    expect(sessionStorage.getItem(scopeStorageKey('host-1'))).not.toContain(title)
    view.unmount()
    mountLibrary(collection, { props: { artworkSource: 'wikimedia' } })
    await flush()
    expect(bulkProps()).toMatchObject({ initialScope: 'filtered', visibleIds: shown })
  })

  it('brings the selection and filters back after a same-tab trip to the Marketplace', async () => {
    mountLibrary(syntheticCollection(25))
    await flush()
    await view.get('[data-library-source="rom-folders"]').trigger('click')
    await view.get('[data-library-select-toggle]').trigger('click')
    await view.get(`[data-library-select="${collectionUuid(4)}"]`).setValue(true)
    await view.get('[data-library-selection-artwork]').trigger('click')
    await flush()
    const saved = sessionStorage.getItem(scopeStorageKey('host-1'))
    expect(saved).not.toContain('Synthetic Game')
    view.unmount()
    mountLibrary(syntheticCollection(25), { props: { artworkSource: 'wikimedia' } })
    await flush()
    expect(bulkProps()).toMatchObject({ initialScope: 'selected', selectedIds: [collectionUuid(4)], preferredSource: 'wikimedia' })
    view.findComponent({ name: 'LibraryBulkArtwork' }).vm.$emit('close')
    await flush()
    expect(view.get('[data-library-source="rom-folders"]').attributes('aria-pressed')).toBe('true')
    expect(view.get(`[data-library-select="${collectionUuid(4)}"]`).element.checked).toBe(true)

    // A later plain visit keeps the last import only and does not reopen the review.
    view.unmount()
    mountLibrary(syntheticCollection(25))
    await flush()
    expect(bulk().exists()).toBe(false)
    expect(view.get('[data-library-source="all"]').attributes('aria-pressed')).toBe('true')
  })

  it('opens Library by Source grouped, with the Source filter focused', async () => {
    mountLibrary(syntheticCollection(25), { props: { libraryGroup: 'source' } })
    await flush()
    expect(view.vm.librarySort).toBe('source')
    expect(view.findAll('[data-library-group]').length).toBeGreaterThan(1)
    expect(document.activeElement).toBe(view.get('[data-library-source-filter]').element)
  })
})

describe('Game page', () => {
  const game = { uuid: collectionUuid(4), name: 'Synthetic Game 004', source: 'catalog', 'catalog-source-id': 'rom-folders',
    'catalog-rom': { system: 'snes' }, cmd: 'rom-run 4', 'last-launched': 1780000000, 'game-category': 'fast_action' }
  const pageProps = extra => ({ app: game, source: gameSource(game), currentAppAvailable: true, launchHref: 'art://launch', canPin: true,
    position: 4, total: 25, platform: 'linux', ...extra })

  it.each([
    ['Heroic', { source: 'heroic', cmd: 'setsid heroic' }, 'heroic-epic', ['epic', 'gog'], 'Heroic'],
    ['Steam Big Picture', linuxLibrary.apps.find(app => app.name === 'Steam Big Picture'), 'steam', ['steam'], 'Steam'],
  ])('takes %s shortcut owners to games from the corresponding source', async (name, shortcut, packageId, stores, brand) => {
    const GamePage = (await import('./components/LibraryGamePage.vue')).default
    const packages = [{ id: packageId, kind: 'source', stores, state: 'enabled', enabled: true, granted: true }]
    global.fetch = vi.fn(async () => ({ ok: true, json: async () => ({ status: true, packages }) }))
    const app = { ...shortcut, uuid: game.uuid, name }
    const stubs = { GameSaveBackups: true, PosterImage: true, RouterLink: { props: ['to'], template: '<a href="#"><slot /></a>' } }
    view = mount(GamePage, { props: pageProps({ app, source: gameSource(app) }), global: { stubs } })
    await flushPromises()
    expect(view.get('[data-game-page-launch]').text()).toBe('Open ' + name)
    const link = view.getComponent('[data-game-page-launcher-source]')
    expect(link.text()).toBe('Review ' + brand + ' Games')
    expect(link.props('to')).toEqual({ path: '/apps', query: { import: 'review', source: packageId } })
    expect(view.get('[data-game-page-launcher-connected]').text()).toBe(brand + ' games connected')
    // Removing the shortcut lives at the end of Edit, not on this page.
    expect(view.find('[data-game-page-delete]').exists()).toBe(false)
  })

  it.each([
    [[], false],
    [[{ state: 'enabled', enabled: true, granted: true }], true],
    [[{ state: 'denied', enabled: true, granted: false }], false],
    [[{ state: 'disabled', enabled: false, granted: true }], false],
  ])('keeps opening the launcher separate from connecting or reviewing its games', async (states, connected) => {
    const GamePage = (await import('./components/LibraryGamePage.vue')).default
    const packages = states.map(state => ({ id: 'lutris', kind: 'source', store: 'lutris', ...state }))
    global.fetch = vi.fn(async () => ({ ok: true, json: async () => ({ status: true, packages }) }))
    const app = { ...lutrisShortcut, uuid: game.uuid }
    const props = pageProps({ app, source: gameSource(app) })
    const stubs = { GameSaveBackups: true, PosterImage: true, RouterLink: { props: ['to'], template: '<a :href="to.path"><slot /></a>' } }
    view = mount(GamePage, { props, global: { stubs } })
    await flushPromises()
    expect(view.get('[data-game-page-launch]').text()).toBe('Open Lutris')
    expect(view.find('[data-game-page-delete]').exists()).toBe(false)
    // Connected only on the host's guarded answer; a saved shortcut alone says nothing about the source.
    expect(view.find('[data-game-page-launcher-connected]').exists()).toBe(connected)
    if (connected) expect(view.get('[data-game-page-launcher-connected]').text()).toBe('Lutris games connected')
    const link = view.getComponent('[data-game-page-lutris-source]')
    expect(link.text()).toBe(connected ? 'Review Lutris Games' : 'Connect Lutris games')
    expect(link.props('to')).toEqual(connected ? { path: '/apps', query: { import: 'review', source: 'lutris' } }
      : { path: '/plugins', query: { filter: 'source', from: 'library', focus: 'lutris' } })
    expect(global.fetch.mock.calls).toEqual([['./api/library/catalog', { credentials: 'include' }]])
    const savedGame = { uuid: game.uuid, name: 'Lutris', source: 'lutris', cmd: 'lutris lutris:rungameid/85' }
    await view.setProps({ app: savedGame, source: gameSource(savedGame) })
    expect(view.get('[data-game-page-launch]').text()).toBe('Launch')
    expect(view.find('[data-game-page-lutris-source]').exists()).toBe(false)
    expect(view.find('[data-game-page-launcher-connected]').exists()).toBe(false)
  })

  it('leads with Launch, names the source, and offers every other action, leaving removal to Edit', async () => {
    const LibraryGamePage = (await import('./components/LibraryGamePage.vue')).default
    view = mount(LibraryGamePage, { props: pageProps(), attachTo: document.body, global: { stubs: { GameSaveBackups: true, PosterImage: true } } })
    await flushPromises()
    expect(document.activeElement).toBe(view.get('[data-game-page-title]').element)
    expect(view.get('[data-game-page-source]').text()).toBe('ROM Folders · SNES')
    expect(view.get('[data-game-page-status]').text()).toBe('Ready to launch on your paired devices.')
    expect(view.get('[data-game-page-launch]').attributes('href')).toBe('art://launch')
    // The source and system head the page; the facts add only what is new.
    expect(view.findAll('[data-game-page-facts] dt').map(dt => dt.text())).toEqual(['Last Played', 'Order on Devices', 'Category'])
    expect(view.get('[data-game-page-facts]').text()).not.toContain('ROM Folders')
    expect(view.get('[data-game-page-facts]').text()).toContain('4 of 25')
    expect(view.get('[data-game-page-facts]').text()).toContain('Fast Action')
    for (const [selector, event] of [['[data-game-page-back]', 'back'], ['[data-game-page-artwork]', 'artwork'], ['[data-game-page-edit]', 'edit'],
      ['[data-game-page-history]', 'history'], ['[data-game-page-pin]', 'pin'], ['[data-game-page-launch]', 'launch']]) {
      await view.get(selector).trigger('click')
      expect(view.emitted(event), event).toHaveLength(1)
    }
    expect(view.find('[data-game-page-delete]').exists()).toBe(false)
    expect(view.findAll('h2').map(h2 => h2.text())).not.toContain('Remove from Library')
    view.unmount()
    view = mount(LibraryGamePage, { props: pageProps({ app: { ...game, cmd: '' }, canPin: false }), global: { stubs: { GameSaveBackups: true, PosterImage: true } } })
    expect(view.find('[data-game-page-launch]').exists()).toBe(false)
    expect(view.get('[data-game-page-fix]').text()).toBe('Add a Launch Command')
    expect(view.find('[data-game-page-pin]').exists()).toBe(false)
    view.unmount()
    view = mount(LibraryGamePage, { props: pageProps({ running: true, pendingStop: true }), global: { stubs: { GameSaveBackups: true, PosterImage: true } } })
    expect(view.get('[data-game-page-stop]').text()).toBe('Confirm Stop')
    expect(view.get('[data-game-page-status]').text()).toBe('Live for connected devices.')
  })

  it('shows Save Backups only when its Marketplace tool is installed', async () => {
    const LibraryGamePage = (await import('./components/LibraryGamePage.vue')).default
    const stubs = { GameSaveBackups: { name: 'GameSaveBackups', props: ['uuid', 'name'], template: '<section data-save-backups-stub />' }, PosterImage: true }
    for (const [packages, shown] of [[[{ id: 'game-save-backups', kind: 'tool', tool: 'ludusavi-save-backups' }], true], [[{ id: 'mangohud', kind: 'tool' }], false]]) {
      global.fetch = vi.fn(async () => ({ ok: true, status: 200, json: async () => ({ status: true, packages }) }))
      view = mount(LibraryGamePage, { props: pageProps(), global: { stubs } })
      await flushPromises()
      expect(view.find('[data-save-backups-stub]').exists()).toBe(shown)
      view.unmount()
    }
    view = mount(LibraryGamePage, { props: pageProps({ platform: 'windows' }), global: { stubs } })
    await flushPromises()
    expect(view.find('[data-save-backups-stub]').exists()).toBe(false)
  })

  it('checks installed backups when the host platform arrives after the game', async () => {
    const GamePage = (await import('./components/LibraryGamePage.vue')).default
    global.fetch = vi.fn(async () => ({ ok: true, json: async () => ({ status: true, packages: [{ id: 'game-save-backups' }] }) }))
    view = mount(GamePage, { props: pageProps({ platform: '' }), global: { stubs: { GameSaveBackups: true, PosterImage: true } } })
    expect(global.fetch).not.toHaveBeenCalled()
    await view.setProps({ platform: 'linux' })
    await flushPromises()
    expect(global.fetch).toHaveBeenCalledWith('./api/library/catalog', { credentials: 'include' })
    expect(view.findComponent({ name: 'GameSaveBackups' }).exists()).toBe(true)
  })

  it('opens from a card, returns focus to that card, and comes back after Edit, Artwork or History', async () => {
    mountLibrary(syntheticCollection(25))
    await flush()
    const open = view.get(`[data-library-open="${collectionUuid(4)}"]`)
    open.element.focus()
    await open.trigger('click')
    await flush()
    const page = () => view.findComponent({ name: 'LibraryGamePage' })
    expect(page().props()).toMatchObject({ position: 4, total: 25, source: { key: 'rom-folders', label: 'ROM Folders', detail: 'Genesis' } })
    expect(view.find('[data-library-body]').isVisible()).toBe(false)
    page().vm.$emit('back')
    await flush()
    expect(page().exists()).toBe(false)
    expect(document.activeElement).toBe(view.get(`[data-library-open="${collectionUuid(4)}"]`).element)
    // Edit returns to the game page on Cancel.
    await view.get(`[data-library-app="${collectionUuid(4)}"] h3`).trigger('click')
    await flush()
    page().vm.$emit('edit')
    await flush()
    expect(view.vm.showEditForm).toBe(true)
    expect(page().exists()).toBe(false)
    view.vm.showEditForm = false
    await flush()
    expect(page().props('app').uuid).toBe(collectionUuid(4))
    // Artwork / Media and Play History return to the page too.
    page().vm.$emit('artwork')
    await flush()
    expect(view.findComponent({ name: 'GameArtworkManager' }).exists()).toBe(true)
    await view.vm.closeMedia()
    await flush()
    expect(page().exists()).toBe(true)
    page().vm.$emit('history')
    await flush()
    expect(view.findComponent({ name: 'GamePlayHistory' }).exists()).toBe(true)
    await view.vm.closeHistory()
    await flush()
    expect(page().exists()).toBe(true)
    expect(writes()).toEqual([])
  })

  it('closes onto the collection when its game is deleted, and opens from a deep link', async () => {
    const apps = syntheticCollection(25)
    const host = mountLibrary(apps, { props: { gameTarget: collectionUuid(9) } })
    await flush()
    const page = () => view.findComponent({ name: 'LibraryGamePage' })
    expect(page().props('app').uuid).toBe(collectionUuid(9))
    host.setList(apps.filter(app => app.uuid !== collectionUuid(9)))
    await view.vm.loadApps()
    await flush()
    expect(page().exists()).toBe(false)
    expect(view.find('[data-library-body]').isVisible()).toBe(true)
  })
})

describe('Add games', () => {
  it('stays folded behind its button for a returning Library and keeps its original choices alongside Library Sources', async () => {
    mountLibrary(syntheticCollection(25))
    await flush()
    const add = view.get('[data-library-add]')
    expect(add.attributes('aria-expanded')).toBe('false')
    expect(view.find('[data-library-add-panel]').exists()).toBe(false)
    expect(view.find('[data-library-import-toggle]').exists()).toBe(false)
    await add.trigger('click')
    await flush()
    const panel = view.get('[data-library-add-panel]')
    expect(add.attributes('aria-expanded')).toBe('true')
    expect(panel.get('[data-library-add-review]').text()).toContain('Review Games')
    expect(panel.get('[data-add-source]').text()).toContain('Connect a Source')
    expect(panel.get('[data-library-add-one]').text()).toContain('Add a Game Manually')
    // Opening it reads which sources are connected; nothing else is sent.
    expect(calls.filter(([url, method]) => url === './api/library/catalog' && method === 'POST').map(([, , body]) => JSON.parse(body).action)).toEqual(['library-sources'])
    expect(writes().filter(([url]) => url !== './api/library/catalog')).toEqual([])
    await panel.get('[data-library-add-review]').trigger('click')
    await flush()
    expect(view.findComponent(LibrarySourceReview).exists()).toBe(true)
    expect(view.find('[data-library-add-panel]').exists()).toBe(false)
    await view.get('[data-library-review-close]').trigger('click')
    expect(view.findComponent(LibrarySourceReview).exists()).toBe(false)
  })

  it('opens the Library Sources destination with keyboard focus and keeps the existing collection on return', async () => {
    mountLibrary(syntheticCollection(25))
    await flush()
    expect(view.get('[data-library-body]').isVisible()).toBe(true)
    expect(shown()).toHaveLength(25)
    expect(view.find('[data-library-sources]').exists()).toBe(false)
    await view.get('[data-library-add]').trigger('click')
    const sources = view.getComponent('[data-library-open-sources]')
    expect(sources.props('to')).toEqual({ path: '/apps', query: { view: 'emulators' } })
    const previous = shown()
    await view.setProps({ emulatorManagement: true })
    await flush()
    expect(view.get('[data-library-sources-heading]').text()).toBe('Library Sources')
    expect(view.get('[data-sources-back]').text()).toContain('Back to Add Games')
    expect(view.find('[data-library-body]').exists()).toBe(false)
    expect(view.get('[data-library-sources-heading]').element).toBe(document.activeElement)
    expect(view.findComponent({ name: 'LibraryEmulatorRuntimes' }).exists()).toBe(true)
    expect(view.get('[data-sources-review]').text()).toContain('Review Games')
    expect(view.getComponent('[data-sources-connect]').props('to')).toEqual({ path: '/plugins', query: { filter: 'source', from: 'library' } })
    expect(writes().filter(([url]) => url !== './api/library/catalog')).toEqual([])
    await view.setProps({ emulatorManagement: false })
    await flush()
    expect(view.get('[data-library-open-sources]').element).toBe(document.activeElement)
    expect(view.find('[data-library-sources]').exists()).toBe(false)
    expect(view.get('[data-library-body]').isVisible()).toBe(true)
    expect(shown()).toEqual(previous)
  })

  it('opens for an empty Library, without a second empty collection, and Add a Game Manually opens the editor', async () => {
    mountLibrary([])
    await flush()
    expect(view.get('[data-library-add]').attributes('aria-expanded')).toBe('true')
    expect(view.find('[data-library-body]').exists()).toBe(false)
    await view.get('[data-library-add-one]').trigger('click')
    await flush()
    expect(view.find('#appName').exists()).toBe(true)
    // A draft has nothing to remove.
    expect(view.find('[data-editor-remove]').exists()).toBe(false)
  })
})

describe('Removing a game from Edit', () => {
  const dialog = () => view.findComponent({ name: 'ConfirmActionDialog' })
  async function editSaved(apps, uuid) {
    const host = mountLibrary(apps, { props: { gameTarget: uuid } })
    await flush()
    view.findComponent({ name: 'LibraryGamePage' }).vm.$emit('edit')
    await flush()
    return host
  }

  it('asks once, with Cancel first, and sends the existing delete for exactly that game', async () => {
    const apps = syntheticCollection(25)
    const host = await editSaved(apps, collectionUuid(9))
    const section = view.get('[data-editor-remove]')
    expect(section.get('h2').text()).toBe('Remove from Library')
    expect(section.text()).toContain('The installed game stays.')
    const button = section.get('[data-editor-delete]')
    expect(button.text()).toBe('Delete Game')
    expect(dialog().props('modelValue')).toBe(false)
    await button.trigger('click')
    expect(dialog().props()).toMatchObject({ modelValue: true, title: 'Delete Synthetic Game 009?', confirmLabel: 'Delete Game', eyebrow: 'Remove from Library' })
    expect(dialog().props('message')).toContain('play history')
    expect(dialog().props('message')).toContain('stays installed')
    expect(writes()).toEqual([])
    // Cancel closes it and sends nothing.
    dialog().vm.$emit('update:modelValue', false)
    dialog().vm.$emit('cancel')
    await flush()
    expect(dialog().props('modelValue')).toBe(false)
    expect(writes()).toEqual([])
    await button.trigger('click')
    host.setList(apps.filter(app => app.uuid !== collectionUuid(9)))
    dialog().vm.$emit('confirm')
    await flush()
    expect(writes()).toEqual([['./api/apps/delete', 'POST', JSON.stringify({ uuid: collectionUuid(9), clear_play_history: true })]])
    expect(view.find('#appName').exists()).toBe(false)
    expect(view.findComponent({ name: 'LibraryGamePage' }).exists()).toBe(false)
  })

  it('names a launcher shortcut as a shortcut, and keeps the dialog with the host refusal', async () => {
    const shortcut = { ...lutrisShortcut, uuid: collectionUuid(9100) }
    await editSaved([...syntheticCollection(5), shortcut], shortcut.uuid)
    expect(view.get('[data-editor-delete]').text()).toBe('Remove Shortcut')
    expect(view.get('[data-editor-remove]').text()).toContain('Lutris stays installed.')
    const refuse = global.fetch
    global.fetch = vi.fn(async (url, options = {}) => url === './api/apps/delete'
      ? (calls.push([url, options.method, options.body]), { ok: true, json: async () => ({ status: false, error: 'Fixture refusal' }) })
      : refuse(url, options))
    await view.get('[data-editor-delete]').trigger('click')
    expect(dialog().props('title')).toBe('Remove the Lutris shortcut?')
    expect(dialog().props('message')).toContain('Lutris and its games stay installed.')
    dialog().vm.$emit('confirm')
    await flush()
    expect(dialog().props()).toMatchObject({ modelValue: true, pending: false, error: 'Polaris kept Lutris: Fixture refusal' })
    expect(view.find('#appName').exists()).toBe(true)
  })

  it('removes the delete action from each card\'s More menu', async () => {
    mountLibrary(syntheticCollection(5))
    await flush()
    const menu = view.get(`[data-library-more="${collectionUuid(2)}"]`)
    expect(menu.findAll('button').map(button => button.text()).join(' ')).not.toMatch(/Delete|Remove/)
    expect(menu.text()).toContain('Edit')
  })
})
