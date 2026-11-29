import { flushPromises, mount, shallowMount } from '@vue/test-utils'
import { expect, it, vi } from 'vitest'
import { spawnSync } from 'node:child_process'
import { mkdtempSync, mkdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { join } from 'node:path'
import LibraryCatalog from './components/LibraryCatalog.vue'
import english from './public/assets/locale/en.json'
import AppsView from './views/AppsView.vue'

const fixture = process.env.POLARIS_CATALOG_FIXTURE
const before = process.env.POLARIS_CATALOG_STEAM_PREVIOUS_REF
const after = process.env.POLARIS_CATALOG_STEAM_FOLDERS_REF

it.runIf(fixture && before && after)('manages two registered folders through the ordinary Steam card and the persisted native catalog', async () => {
  const root = mkdtempSync(join(tmpdir(), 'steam-folders-ui-'))
  const reference = join(root, 'apps.json.repository-v1.json')
  const apps = join(root, 'apps.json')
  const saved = JSON.stringify({ apps: [{ uuid: 'a0481949-cecd-4850-8f82-2f39439d2466', name: 'Saved fixture', source: 'manual' }] })
  writeFileSync(apps, saved)
  const native = join(root, 'launcher-home/.local/share/Steam')
  const north = join(root, 'launcher-home/North/SteamLibrary'), south = join(root, 'South/SteamLibrary')
  for (const dir of [native, north, south]) mkdirSync(join(dir, 'steamapps'), { recursive: true })
  for (const [folder, id] of [[north, 50401], [south, 50402]]) {
    writeFileSync(join(folder, 'steamapps', `appmanifest_${id}.acf`), `"AppState" { "appid" "${id}" "name" "Folder game ${id}" "StateFlags" "4" }`)
  }
  writeFileSync(join(native, 'steamapps/libraryfolders.vdf'), `"libraryfolders" { "0" { "path" "${native}" } "1" { "path" "${north}" } "2" { "path" "${south}" } }`)
  const calls = []
  let view, library
  const backend = body => {
    const proc = spawnSync(fixture, [root], { input: JSON.stringify(body), encoding: 'utf8' })
    expect(proc.status, proc.stderr || proc.error?.message).toBe(0)
    const result = JSON.parse(proc.stdout)
    calls.push({ action: body.action, result })
    return result
  }
  const card = () => view.get('[data-plugin="steam"]')
  const press = async (target, text) => {
    const control = target.findAll('button').find(btn => btn.text() === text)
    expect(control, text).toBeDefined()
    await control.trigger('click')
    await flushPromises()
  }
  const open = async () => {
    view = mount(LibraryCatalog, { global: { mocks: { $t: key => key.split('.').reduce((v, k) => v?.[k], english) ?? key }, stubs: { RouterLink: { template: '<a><slot /></a>' } } } })
    await flushPromises()
  }
  try {
    vi.stubGlobal('fetch', vi.fn(async (url, options) => {
      if (url === './api/browser-stream/status') return { ok: true, json: () => ({ build_enabled: false }) }
      if (url === './api/apps') return { ok: true, json: () => backend({ action: 'published' }) }
      if (url === './api/config') return { ok: true, json: () => ({ status: true, platform: 'linux' }) }
      if (url === './api/covers/sweep' && !options?.method) return { ok: true, json: () => ({ status: true, sweep: null }) }
      if (url === './api/games/scan') return { ok: true, json: () => backend({ action: 'scan' }) }
      expect(url).toBe('./api/library/catalog')
      const data = backend(options.body ? JSON.parse(options.body) : { action: 'list' })
      return { ok: data.status, json: async () => data }
    }))
    writeFileSync(reference, readFileSync(before))
    await open()
    await press(card(), 'Connect Steam games')
    expect(card().find('[data-steam-folders]').exists()).toBe(false)
    view.unmount()
    writeFileSync(reference, readFileSync(after))
    await open()
    await press(card(), 'Review Update')
    expect(view.text()).toContain('Steam 1.0.0 → 1.1.0')
    expect(view.text()).toContain('All additional folders start off.')
    await press(view, 'Update Package')
    expect(card().find('[data-steam-folders]').exists()).toBe(false)
    await press(card(), 'Grant Access')
    expect(calls.every(call => !call.result.fixture_launcher_access?.length)).toBe(true)
    await press(card(), 'Manage Steam Folders')
    const rows = () => card().findAll('[data-steam-folder]')
    const southRow = () => rows().find(r => r.get('[data-steam-folder-location]').text().includes(south))
    expect(rows().map(r => r.attributes('data-state'))).toEqual(['available', 'available'])
    expect(rows().map(r => r.get('[data-steam-folder-location] bdi').text())).toEqual(['~/North/SteamLibrary', south])
    await press(southRow(), 'Allow Folder')
    expect(rows().map(r => r.attributes('data-state'))).toEqual(['available', 'approved'])
    expect(southRow().text()).toContain('SteamLibrary (Steam folder 2)')
    view.unmount()
    view = null
    const i18n = { t: key => key }
    library = shallowMount(AppsView, { global: { provide: { i18n }, mocks: { $t: i18n.t },
      stubs: { LibrarySourceReview: false, Button: false, RouterLink: { template: '<a><slot /></a>' } } } })
    await flushPromises()
    if (!library.find('[data-library-add-panel]').exists()) {
      await library.get('[data-library-add]').trigger('click')
    }
    await library.get('[data-library-add-review]').trigger('click')
    await flushPromises()
    const sources = calls.findLast(call => call.action === 'library-sources').result.connected
    const stage = library.findAll('button').find(button => button.text() === 'Stage Multiple Launcher Games')
    expect({ sources: sources.map(({ id, batch }) => ({ id, batch })), stageVisible: stage?.isVisible() ?? false })
      .toEqual({ sources: [{ id: 'steam', batch: true }], stageVisible: true })
    await press(library, 'Stage Multiple Launcher Games')
    expect(calls.findLast(call => call.action === 'scan').result.steam_games.map(game => game.appid)).toEqual(['50402'])
    await press(library, 'Review Staged')
    expect(library.get('.library-import-review-drawer').text()).toContain('Folder game 50402')
    expect(library.get('.library-import-review-drawer').text()).not.toContain('Folder game 50401')
    expect(readFileSync(apps, 'utf8')).toBe(saved)
    library.unmount()
    library = null
    await open()
    await press(card(), 'Disconnect Source')
    expect(card().find('[data-steam-folders]').exists()).toBe(false)
    await press(card(), 'Connect Source')
    await press(card(), 'Manage Steam Folders')
    expect(rows()[1].attributes('data-state')).toBe('approved')
    await press(southRow(), 'Remove Access')
    expect(rows().map(r => r.attributes('data-state'))).toEqual(['available', 'available'])
    await press(card(), 'Revoke Access')
    await press(card(), 'Grant Access')
    await press(card(), 'Manage Steam Folders')
    expect(rows().every(r => r.attributes('data-state') === 'available')).toBe(true)
    expect(readFileSync(apps, 'utf8')).toBe(saved)
    expect(calls.filter(c => c.action === 'approve-steam-folder')).toHaveLength(1)
  } finally {
    library?.unmount()
    view?.unmount()
    vi.unstubAllGlobals()
    rmSync(root, { recursive: true, force: true })
  }
})
