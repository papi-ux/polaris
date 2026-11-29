import { shallowMount, flushPromises } from '@vue/test-utils'
import { readFileSync } from 'node:fs'
import { join } from 'node:path'
import { afterEach, describe, expect, it, vi } from 'vitest'
import { nextTick, ref } from 'vue'

import { forgetInstallJobs } from './composables/useRomSources'
import AppsView from './views/AppsView.vue'
import { markWebUiAuthenticated, markWebUiUnauthenticated } from './auth-state'
import { epicReply, epicSample } from './epic-setup-fixtures'

const scannerState = {
  scanning: ref(false),
  importing: ref(false),
  steamGames: ref([]),
  lutrisGames: ref([]),
  heroicGames: ref([]),
  emulatorGames: ref([]), epicGames: ref([]), epicWarnings: ref([]),
    switching: ref(false), switchEpicProvider: vi.fn(),
  librarySources: ref([]),
  error: ref(null),
  scan: vi.fn(),
  importSelected: vi.fn(() => Promise.resolve(0)),
  toggleAll: vi.fn((value, source) => {
    const lists = {
      steam: scannerState.steamGames,
      lutris: scannerState.lutrisGames,
      heroic: scannerState.heroicGames,
    }
    const targets = source ? [lists[source].value] : Object.values(lists).map((list) => list.value)
    targets.forEach((games) => games.forEach((game) => {
      if (!game.already_imported) game.selected = value
    }))
  }),
}

vi.mock('./composables/useGameScanner', () => ({
  useGameScanner: () => scannerState,
}))

// The console's English, so an assertion reads what a player sees and a missing key shows as itself.
const enLocale = JSON.parse(readFileSync(join(process.cwd(), 'src_assets/common/assets/web/public/assets/locale/en.json'), 'utf8'))
const i18n = {
  t(key, params = {}) {
    const message = key.split('.').reduce((node, part) => node?.[part], enLocale)
    if (typeof message !== 'string') return key
    return message.replace(/\{(\w+)\}/g, (whole, name) => (name in params ? String(params[name]) : whole))
  },
}

function flushAppsViewLoad() {
  return Promise.resolve().then(() => Promise.resolve()).then(() => nextTick())
}

function mountAppsView(route = () => null, realSetup = false) {
  global.fetch = vi.fn((url, options) => {
    const routed = route(String(url), options)
    if (routed) return routed
    if (String(url).includes('./api/apps')) {
      return Promise.resolve({
        json: () => Promise.resolve({ apps: [], current_app: '', host_name: 'Test Host', host_uuid: 'host-1' }),
      })
    }

    if (String(url).includes('./api/config')) {
      return Promise.resolve({
        json: () => Promise.resolve({ platform: 'linux' }),
      })
    }

    return Promise.resolve({ json: () => Promise.resolve({ status: true }) })
  })

  return shallowMount(AppsView, {
    global: {
      provide: { i18n },
      mocks: { $t: i18n.t.bind(i18n) },
      stubs: {
        EpicSetupChecklist: realSetup ? false : true,
        Button: { props: ['disabled'], emits: ['click'], template: '<button :disabled="disabled" @click="$emit(\'click\')"><slot /></button>' },
        InfoHint: { template: '<span><slot /></span>' },
        Checkbox: { template: '<label />' },
      },
    },
  })
}

function resetScannerState() {
  scannerState.scanning.value = false
  scannerState.importing.value = false
  scannerState.error.value = null
  scannerState.steamGames.value = [
    { name: 'ARC Raiders', source: 'steam', appid: '1808500', selected: true, already_imported: false },
    { name: 'Hades', source: 'steam', appid: '1145360', selected: false, already_imported: true },
  ]
  scannerState.lutrisGames.value = []
  scannerState.heroicGames.value = [
    { name: 'Alan Wake 2', source: 'heroic', slug: 'alan-wake-2', runner: 'legendary', selected: true, already_imported: false },
  ]
  scannerState.scan.mockClear()
  scannerState.importSelected.mockClear()
  scannerState.toggleAll.mockClear()
}

// The import review opens from Add games → Review Games. An empty Library opens Add games by itself.
async function openImport(wrapper) {
  if (!wrapper.find('[data-library-add-review]').exists()) {
    await wrapper.get('[data-library-add]').trigger('click')
    await flushPromises()
  }
  await wrapper.get('[data-library-add-review]').trigger('click')
}

describe('AppsView staged import review', () => {
  afterEach(() => {
    markWebUiUnauthenticated()
    vi.restoreAllMocks()
    delete global.fetch
    document.body.innerHTML = ''
  })

  it('keeps unavailable official Epic discovery closed on Linux without reading setup or changing staging', async () => {
    resetScannerState()
    scannerState.epicGames.value = []
    markWebUiAuthenticated({ platform: 'linux' })
    const wrapper = mountAppsView(url => url.includes('/api/epic/setup') ? Promise.resolve(epicReply(epicSample())) : null, true)
    await flushPromises()
    expect(wrapper.find('[data-epic-private-setup]').exists()).toBe(false)
    await openImport(wrapper)
    await flushPromises()
    await vi.dynamicImportSettled()
    await flushPromises()
    expect(wrapper.find('[data-epic-private-setup]').exists()).toBe(false)
    expect(global.fetch.mock.calls.filter(([url]) => String(url).includes('/api/epic/setup'))).toHaveLength(0)
    const staged = scannerState.steamGames.value[0]
    expect(scannerState.steamGames.value[0]).toBe(staged)
    expect(staged.selected).toBe(true)
    expect(scannerState.scan).not.toHaveBeenCalled()
    wrapper.vm.showImport = false
    await flushPromises()
    expect(wrapper.find('[data-epic-private-setup]').exists()).toBe(false)
    wrapper.unmount()
  })

  it('keeps the setup entry off non-Linux hosts', async () => {
    resetScannerState()
    const wrapper = mountAppsView(url => url.includes('./api/config')
      ? Promise.resolve({ json: async () => ({ platform: 'windows' }) }) : null, true)
    await flushPromises()
    await openImport(wrapper)
    await vi.dynamicImportSettled(); await flushPromises()
    expect(wrapper.find('[data-epic-private-setup]').exists()).toBe(false)
    expect(scannerState.scan).not.toHaveBeenCalled()
    wrapper.unmount()
  })

  it('names an Epic title in the import card and the review row as the other sources are named', async () => {
    resetScannerState()
    scannerState.steamGames.value = []
    scannerState.heroicGames.value = []
    scannerState.epicGames.value = [
      { name: 'Alan Wake 2', source: 'epic_launcher', provider: 'official', installed_platform: 'windows', runtime: 'proton', namespace: 'n', item_id: 'i', artifact_id: 'a', selected: true, already_imported: false },
      { name: 'Rocket League', source: 'epic_launcher', provider: 'heroic', installed_platform: 'windows', runtime: 'wine', namespace: 'n', item_id: 'j', artifact_id: 'b', selected: true, already_imported: false },
    ]
    const wrapper = mountAppsView()
    await flushAppsViewLoad()
    await openImport(wrapper)
    await nextTick()

    const cards = wrapper.findAll('.library-import-game-card')
    const chips = (card) => card.findAll('.control-chip').map((chip) => chip.text())
    expect(chips(cards[0])).toEqual(['Staged', 'Epic', 'Windows via Proton'])
    expect(chips(cards[1])).toEqual(['Staged', 'Heroic', 'Windows via Wine'])

    wrapper.vm.showImportReview = true
    await nextTick()
    const rows = wrapper.findAll('.library-import-review-row')
    expect(rows[0].findAll('.control-chip')[0].text()).toBe('Epic')
    expect(rows[1].findAll('.control-chip')[0].text()).toBe('Heroic')
    for (const raw of ['epic_launcher', 'Epic Launcher', 'official', 'proton', 'windows']) {
      expect(wrapper.findAll('.control-chip').map((chip) => chip.text())).not.toContain(raw)
    }
    scannerState.epicGames.value = []
  })

  it('gives an imported Epic title a named source label in its own colour', async () => {
    resetScannerState()
    const wrapper = mountAppsView((url) => (url.includes('./api/apps') ? Promise.resolve({
      json: () => Promise.resolve({
        apps: [
          { uuid: 'a', name: 'Alan Wake 2', source: 'epic_launcher', cmd: 'x' },
          { uuid: 'b', name: 'Hades', source: 'steam', cmd: 'y' },
          { uuid: 'c', name: 'Old', source: 'custom_thing', cmd: 'z' },
        ],
        current_app: '',
        host_name: 'Test Host',
        host_uuid: 'host-1',
      }),
    }) : null))
    await flushAppsViewLoad()
    await flushAppsViewLoad()
    const badge = (uuid) => wrapper.find(`[data-library-source-label="${uuid}"]`)
    expect(badge('a').text()).toBe('Epic')
    expect(badge('a').classes()).toContain('text-ice')
    expect(badge('b').text()).toBe('Steam')
    expect(badge('b').classes()).toContain('text-info')
    // A source this build has no name for still shows what it is.
    expect(badge('c').text()).toBe('custom_thing')
  })

  it('keeps a sticky staged summary with source counts and primary import action', async () => {
    resetScannerState()
    const wrapper = mountAppsView()
    await flushAppsViewLoad()

    await openImport(wrapper)
    await nextTick()

    const summary = wrapper.find('.library-import-staged-summary')
    expect(summary.exists()).toBe(true)
    expect(summary.text()).toContain('2 games staged')
    expect(summary.text()).toContain('Steam 1')
    expect(summary.text()).toContain('Heroic 1')
    expect(summary.text()).toContain('Import 2 Staged Games')
  })

  it('reviews staged games and can remove one item or clear all staged entries', async () => {
    resetScannerState()
    const wrapper = mountAppsView()
    await flushAppsViewLoad()

    await openImport(wrapper)
    await nextTick()
    await wrapper.find('[data-import-review-open]').trigger('click')
    await nextTick()

    const drawer = wrapper.find('.library-import-review-drawer')
    expect(drawer.exists()).toBe(true)
    expect(drawer.text()).toContain('ARC Raiders')
    expect(drawer.text()).toContain('Alan Wake 2')
    expect(drawer.text()).toContain('Hades')
    expect(drawer.text()).toContain('Already imported')

    await wrapper.find('[data-import-stage-remove="1808500"]').trigger('click')
    await nextTick()
    expect(scannerState.steamGames.value[0].selected).toBe(false)
    expect(wrapper.find('.library-import-staged-summary').text()).toContain('Import 1 Staged Game')
    expect(wrapper.find('.library-import-staged-summary').text()).toContain('1 game staged')

    await wrapper.find('[data-import-stage-clear-all]').trigger('click')
    await nextTick()
    expect(scannerState.heroicGames.value[0].selected).toBe(false)
    expect(wrapper.find('.library-import-staged-summary').text()).toContain('No games staged')
    expect(wrapper.find('.library-import-staged-summary').text()).toContain('Import Staged Games')
  })
})

describe('AppsView ROM folder emulator install', () => {
  afterEach(() => {
    forgetInstallJobs()
    vi.useRealTimers()
    vi.restoreAllMocks()
    delete global.fetch
    document.body.innerHTML = ''
  })

  it('installs a missing emulator from Flathub, shows it running, then what the emulator needs next', async () => {
    resetScannerState()
    const wrapper = mountAppsView()
    await flushAppsViewLoad()

    const hostFetch = global.fetch
    let job = null
    let installed = false
    const installRequests = []
    global.fetch = vi.fn((url, options = {}) => {
      if (url === './api/library/sources') {
        const install = installed ? { kind: 'flatpak', location: 'dev.eden_emu.eden' } : { kind: 'missing', location: '' }
        const prerequisites = installed
          ? [{ id: 'eden_keys_missing', severity: 'warning', message: 'Eden has no prod.keys, so no game will boot.', action: 'Copy prod.keys into the keys folder' }]
          : []
        return Promise.resolve({
          ok: true,
          json: () => Promise.resolve({
            status: true,
            presets: [{ id: 'eden', label: 'Eden', platform: 'Nintendo Switch', install, installable: true, install_job: job, prerequisites }],
            sources: [{
              id: 'folder-1',
              emulator: 'eden',
              label: 'Eden',
              path: '/roms/switch',
              install,
              installable: true,
              install_job: job,
              warning: installed ? '' : 'Eden is not installed on this host, so games from this folder will not start until it is.',
              prerequisites,
            }],
          }),
        })
      }
      if (url === './api/library/emulators/install') {
        installRequests.push({ method: options.method, body: JSON.parse(options.body) })
        job = { state: 'installing', message: 'Installing Eden from Flathub.', started_at: 1, finished_at: 0 }
        return Promise.resolve({ ok: true, status: 202, json: () => Promise.resolve({ status: true, install_job: job }) })
      }
      return hostFetch(url, options)
    })
    vi.useFakeTimers({ toFake: ['setTimeout', 'clearTimeout'] })

    await openImport(wrapper)
    await flushAppsViewLoad()
    await flushAppsViewLoad()

    const card = () => wrapper.find('[data-rom-folder]')
    expect(card().text()).toContain('Eden not found')
    expect(card().text()).toContain('will not start until it is')
    expect(wrapper.find('[data-rom-folder-install]').text()).toBe('Install from Flathub')

    await wrapper.find('[data-rom-folder-install]').trigger('click')
    await flushAppsViewLoad()
    await flushAppsViewLoad()
    expect(installRequests).toEqual([{ method: 'POST', body: { emulator: 'eden' } }])
    expect(wrapper.find('[data-rom-folder-installing]').text()).toContain('Installing Eden from Flathub.')
    expect(wrapper.find('[data-rom-folder-install]').text()).toBe('Installing')
    expect(wrapper.find('[data-rom-folder-install]').attributes('disabled')).toBeDefined()

    const scansBefore = scannerState.scan.mock.calls.length
    job = { state: 'installed', message: 'Eden is installed.', started_at: 1, finished_at: 2 }
    installed = true
    await vi.advanceTimersByTimeAsync(2000)
    await flushAppsViewLoad()
    await flushAppsViewLoad()

    expect(card().text()).toContain('Eden via Flatpak')
    expect(wrapper.find('[data-rom-folder-install]').exists()).toBe(false)
    expect(wrapper.find('[data-rom-folder-installing]').exists()).toBe(false)
    expect(wrapper.find('[data-rom-folder-check]').text()).toContain('prod.keys')
    expect(scannerState.scan.mock.calls.length).toBe(scansBefore + 1)
  })

  it('reports an install that finished on another page as soon as the player is back on Apps', async () => {
    resetScannerState()
    let job = { state: 'installing', message: 'Installing Eden from Flathub.', started_at: 1, finished_at: 0 }
    const sources = (url) => url !== './api/library/sources' ? null : Promise.resolve({
      ok: true,
      json: () => Promise.resolve({
        status: true,
        presets: [{
          id: 'eden', label: 'Eden', platform: 'Nintendo Switch', installable: true, install_job: job, prerequisites: [],
          install: job.state === 'installed' ? { kind: 'flatpak', location: 'dev.eden_emu.eden' } : { kind: 'missing', location: '' },
        }],
        sources: [],
      }),
    })

    // Review Games reads the folder list and sees the install running; then the player leaves.
    const first = mountAppsView(sources)
    await flushAppsViewLoad()
    await openImport(first)
    await flushAppsViewLoad()
    await flushAppsViewLoad()
    first.unmount()

    job = { state: 'installed', message: 'Eden is installed.', started_at: 1, finished_at: 2 }
    const scansBefore = scannerState.scan.mock.calls.length
    const second = mountAppsView(sources)
    await flushAppsViewLoad()
    await flushAppsViewLoad()

    // Without opening the review: the list is read again and the finish rescans once.
    expect(global.fetch.mock.calls.filter(([url]) => url === './api/library/sources')).toHaveLength(1)
    expect(scannerState.scan.mock.calls.length).toBe(scansBefore + 1)
    second.unmount()
  })

  it('keeps Flatpak\'s reason on the card when an install fails', async () => {
    resetScannerState()
    const wrapper = mountAppsView()
    await flushAppsViewLoad()

    const hostFetch = global.fetch
    global.fetch = vi.fn((url, options) => {
      if (url === './api/library/sources') {
        const failed = { state: 'failed', message: 'Installing DuckStation from Flathub failed: Nothing matches org.duckstation.DuckStation in remote flathub', started_at: 1, finished_at: 2 }
        return Promise.resolve({
          ok: true,
          json: () => Promise.resolve({
            status: true,
            presets: [{ id: 'duckstation', label: 'DuckStation', platform: 'PlayStation', install: { kind: 'missing', location: '' }, installable: true, install_job: failed }],
            sources: [{ id: 'folder-2', emulator: 'duckstation', label: 'DuckStation', path: '/roms/psx', install: { kind: 'missing', location: '' }, installable: true, install_job: failed, prerequisites: [] }],
          }),
        })
      }
      return hostFetch(url, options)
    })

    await openImport(wrapper)
    await flushAppsViewLoad()
    await flushAppsViewLoad()

    expect(wrapper.find('[data-rom-folder-install-failed]').text()).toBe('Installing DuckStation from Flathub failed: Nothing matches org.duckstation.DuckStation in remote flathub')
    expect(wrapper.find('[data-rom-folder-install]').text()).toBe('Install from Flathub')
  })
})
