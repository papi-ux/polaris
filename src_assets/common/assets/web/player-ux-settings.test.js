import { flushPromises, mount } from '@vue/test-utils'
import { afterEach, describe, expect, it, vi } from 'vitest'
import { nextTick } from 'vue'
import { createMemoryHistory, createRouter } from 'vue-router'
import { readFileSync } from 'node:fs'
import { join } from 'node:path'

import ConfigView from './views/ConfigView.vue'
import LibraryCatalog from './components/LibraryCatalog.vue'
import OnlineArtworkPicker from './components/OnlineArtworkPicker.vue'
import { requestHostRestart } from './restart-host.js'

const mockToast = vi.fn()
vi.mock('./composables/useToast', () => ({ useToast: () => ({ toast: mockToast }) }))
vi.mock('./composables/useToast.js', () => ({ useToast: () => ({ toast: mockToast }) }))
vi.mock('./restart-host.js', () => ({ requestHostRestart: vi.fn(() => Promise.resolve()) }))

const en = JSON.parse(readFileSync(join(__dirname, 'public/assets/locale/en.json'), 'utf8'))
const lookup = (key, params = {}) => {
  const value = key.split('.').reduce((node, part) => node?.[part], en)
  return typeof value === 'string' ? value.replace(/\{(\w+)\}/g, (_, name) => String(params[name] ?? '')) : key
}
const i18n = { t: lookup }
const reply = (body, status = 200) => ({ ok: status === 200, status, json: async () => body, headers: { get: () => null } })

const tabStubs = {
  Skeleton: { template: '<div />' },
  General: { props: ['config'], template: '<div><input id="sunshine_name" v-model="config.sunshine_name"><input id="steamgriddb_api_key" type="password" v-model="config.steamgriddb_api_key"></div>' },
  AudioVideo: { props: ['config'], template: '<div />' }, Inputs: { template: '<div />' }, Network: { template: '<div />' }, Files: { template: '<div />' },
  Recording: { template: '<div />' }, Advanced: { template: '<div />' }, AiOptimizer: { template: '<div />' }, ContainerEncoders: { template: '<div />' },
}

async function mountSettings(path = '/config', { saveStatus = 200, config = {} } = {}) {
  const posts = []
  global.fetch = vi.fn(async (url, options = {}) => {
    if (options.method === 'POST' && String(url).includes('./api/config')) {
      posts.push(JSON.parse(options.body))
      return saveStatus === 200 ? reply({ status: true, configuration_revision: 'b'.repeat(64) }) : reply({ status: false, error: 'Fixture host refused the save' }, saveStatus)
    }
    if (String(url).includes('./api/config')) {
      return reply({ status: true, platform: 'linux', version: 'test', vdisplayStatus: '1', sunshine_name: 'Old Host', has_steamgriddb_api_key: false,
        client_settings_live_fields: [], client_settings_restart_fields: ['sunshine_name'], beat_times_lookup: 'disabled', ...config })
    }
    return reply({ status: true })
  })
  const router = createRouter({ history: createMemoryHistory(), routes: [
    { path: '/config', component: ConfigView },
    { path: '/apps', component: { template: '<div data-apps-page />' } },
    { path: '/plugins', component: { template: '<div data-plugins-page />' } },
    { path: '/reconnecting', component: { template: '<div data-reconnecting />' } },
  ] })
  await router.push(path)
  await router.isReady()
  const wrapper = mount({ template: '<RouterView />' }, { attachTo: document.body, global: { plugins: [router], provide: { i18n }, mocks: { $t: lookup }, stubs: tabStubs } })
  await flushPromises()
  return { wrapper, router, posts, settings: () => wrapper.findComponent(ConfigView) }
}
const dialog = () => document.querySelector('[data-unsaved-dialog]')
const press = async selector => { document.querySelector(selector).click(); await flushPromises() }

afterEach(() => {
  document.body.innerHTML = ''
  delete global.fetch
  vi.clearAllMocks()
})

describe('Settings: leaving with unsaved edits', () => {
  it('asks nothing when nothing changed, including after visiting every category', async () => {
    const { router, settings } = await mountSettings()
    for (const tab of settings().vm.tabs) { settings().vm.currentTab = tab.id; await nextTick() }
    expect(settings().vm.hasUnsavedChanges).toBe(false)
    await router.push('/apps')
    await flushPromises()
    expect(dialog()).toBeNull()
    expect(router.currentRoute.value.path).toBe('/apps')
  })

  it('Keep Editing stays with the edits and focus back where the player was', async () => {
    const { router, settings } = await mountSettings()
    settings().vm.config.sunshine_name = 'New Host'
    await nextTick()
    const field = document.querySelector('#sunshine_name')
    field.focus()
    router.push('/apps')
    await flushPromises()
    expect(dialog()).not.toBeNull()
    expect(dialog().getAttribute('role')).toBe('dialog')
    expect(document.activeElement).toBe(document.querySelector('[data-unsaved-keep]'))
    expect(document.querySelector('[data-unsaved-list]').textContent).toContain(en.config.sunshine_name)
    await press('[data-unsaved-keep]')
    expect(dialog()).toBeNull()
    expect(router.currentRoute.value.path).toBe('/config')
    expect(settings().vm.config.sunshine_name).toBe('New Host')
    expect(document.activeElement).toBe(field)
  })

  it('Escape keeps editing; Discard Changes restores the saved values and leaves without a request', async () => {
    const { router, settings, posts } = await mountSettings()
    settings().vm.config.sunshine_name = 'New Host'
    router.push('/apps'); await flushPromises()
    dialog().dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape', bubbles: true }))
    await flushPromises()
    expect(dialog()).toBeNull()
    expect(router.currentRoute.value.path).toBe('/config')
    router.push('/apps'); await flushPromises()
    await press('[data-unsaved-discard]')
    expect(router.currentRoute.value.path).toBe('/apps')
    expect(posts).toEqual([])
  })

  it('Save and Leave leaves only after the host confirms, and never restarts Polaris', async () => {
    const { router, settings, posts } = await mountSettings()
    settings().vm.config.sunshine_name = 'New Host'
    router.push('/apps'); await flushPromises()
    await press('[data-unsaved-save]')
    expect(posts).toHaveLength(1)
    expect(posts[0].sunshine_name).toBe('New Host')
    expect(router.currentRoute.value.path).toBe('/apps')
    expect(requestHostRestart).not.toHaveBeenCalled()
    // sunshine_name needs a restart: the toast says so but offers no restart button from a page that is closing.
    expect(mockToast).toHaveBeenCalledWith(en.config.saved_restart_later_note, 'success', 8000)
  })

  it('stays with the edits and the reason when the save is refused', async () => {
    const { router, settings, posts } = await mountSettings('/config', { saveStatus: 500 })
    settings().vm.config.sunshine_name = 'New Host'
    router.push('/apps'); await flushPromises()
    await press('[data-unsaved-save]')
    expect(posts).toHaveLength(1)
    expect(router.currentRoute.value.path).toBe('/config')
    expect(document.querySelector('[data-unsaved-error]').textContent).toBe(en.config.leave_save_failed)
    expect(dialog().contains(document.activeElement)).toBe(true)
    expect(settings().vm.config.sunshine_name).toBe('New Host')
    expect(requestHostRestart).not.toHaveBeenCalled()
  })

  it('lets the console reconnect without asking', async () => {
    const { router, settings } = await mountSettings()
    settings().vm.config.sunshine_name = 'New Host'
    await router.push('/reconnecting'); await flushPromises()
    expect(dialog()).toBeNull()
    expect(router.currentRoute.value.path).toBe('/reconnecting')
  })

  it('keeps the legacy completion-estimate preference and drops its Settings section', async () => {
    const { settings, posts, router } = await mountSettings()
    expect(settings().vm.config.beat_times_lookup).toBe('disabled')
    expect(settings().vm.hasUnsavedChanges).toBe(false)
    const general = readFileSync(join(__dirname, 'configs/tabs/General.vue'), 'utf8')
    expect(general).not.toContain('completion_estimates')
    expect(en.config.general_section_completion_estimates).toBeUndefined()
    settings().vm.config.sunshine_name = 'New Host'
    expect(await settings().vm.save()).toBe(true)
    expect(posts[0].beat_times_lookup).toBe('disabled')
    expect(router.currentRoute.value.path).toBe('/config')
  })
})

describe('SteamGridDB key round trip', () => {
  it('returns to the same game and artwork role after a key save, and keeps the key out of the address', async () => {
    const { router, settings, posts } = await mountSettings('/config?return=media&game=U-GAME&role=hero#steamgriddb_api_key')
    const banner = document.querySelector('[data-settings-return]')
    expect(banner.getAttribute('data-settings-return-kind')).toBe('media')
    expect(banner.textContent).toContain(en.config.key_return_media)
    settings().vm.config.steamgriddb_api_key = 'fixture-secret-key'
    expect(await settings().vm.save()).toBe(true)
    await flushPromises()
    expect(posts[0].steamgriddb_api_key).toBe('fixture-secret-key')
    expect(router.currentRoute.value.fullPath).toBe('/apps?media=U-GAME&role=hero')
    expect(router.currentRoute.value.fullPath).not.toContain('fixture-secret-key')
    expect(JSON.stringify(mockToast.mock.calls)).not.toContain('fixture-secret-key')
    expect(JSON.stringify(localStorage)).not.toContain('fixture-secret-key')
  })

  it('returns to the Marketplace card, and stays put when the save had no key', async () => {
    let { router, settings } = await mountSettings('/config?return=marketplace&plugin=steamgriddb#steamgriddb_api_key')
    settings().vm.config.sunshine_name = 'New Host'
    expect(await settings().vm.save()).toBe(true)
    await flushPromises()
    expect(router.currentRoute.value.path).toBe('/config')
    settings().vm.config.steamgriddb_api_key = 'fixture-secret-key'
    expect(await settings().vm.save()).toBe(true)
    await flushPromises()
    expect(router.currentRoute.value.fullPath).toBe('/plugins?filter=artwork&focus=steamgriddb')
  })

  it('ignores return targets it does not recognise', async () => {
    const { settings } = await mountSettings('/config?return=media&game=../../etc&role=poster')
    expect(document.querySelector('[data-settings-return]')).toBeNull()
    expect(settings().vm.returnTarget).toBeNull()
  })
})

describe('SteamGridDB card and picker', () => {
  const sgdb = { id: 'steamgriddb', kind: 'artwork', name: 'SteamGridDB', version: '1.0.0', api: 3, publisher: 'Polaris', provider: 'steamgriddb',
    digest: '4038f5a5b7b43f73dd20cbc0ca2fda11de70ccddc63518bd6c6c33f4b56441bf', origin: 'repository', compatible: true, trust: 'repository-pinned',
    access: 'Send a selected game title or search to SteamGridDB and read artwork you choose' }
  const esde = { id: 'es-de', kind: 'artwork', name: 'ES-DE Gamelist', version: '1.0.0', api: 7, publisher: 'Polaris', digest: 'e'.repeat(64),
    origin: 'repository', compatible: true, trust: 'repository-pinned', access: 'Read the gamelist you choose' }
  async function mountMarket({ hasKey, installed = true, focusPlugin = '' }) {
    const packages = installed ? [{ ...sgdb, installed: true, enabled: true, granted: true, state: 'enabled' }, { ...esde, installed: true, enabled: true, granted: true, state: 'enabled' }] : []
    global.fetch = vi.fn(async (url, options = {}) => {
      if (String(url).includes('./api/config')) return reply({ status: true, platform: 'linux', has_steamgriddb_api_key: hasKey })
      if (String(url).includes('browser-stream')) return reply({ build_enabled: true })
      const body = options.body ? JSON.parse(options.body) : { action: 'list' }
      if (body.action === 'browse') return reply({ status: true, revision: 3, packages, order: ['steamgriddb', 'es-de'], host_api: 7, available: installed ? [] : [sgdb, esde], index_sha256: 'c'.repeat(64), repository_error: '' })
      if (body.action === 'inspect') return reply({ status: true, candidate: { ...[sgdb, esde].find(row => row.id === body.repository) } })
      return reply({ status: true, revision: 3, packages, order: [] })
    })
    const wrapper = mount(LibraryCatalog, { props: { focusPlugin }, attachTo: document.body,
      global: { mocks: { $t: lookup }, stubs: { RouterLink: { props: ['to'], template: '<a :data-to="JSON.stringify(to)"><slot /></a>' }, SteamLibraryFolders: true } } })
    await flushPromises()
    return wrapper
  }

  it('says a key is needed before install, and offers Set Up Artwork Key once installed without one', async () => {
    let wrapper = await mountMarket({ hasKey: false, installed: false })
    expect(wrapper.get('[data-plugin="steamgriddb"] [data-artwork-key-state]').text()).toBe('Requires a free SteamGridDB API key. Add it here after installation.')
    expect(wrapper.find('[data-plugin="es-de"] [data-artwork-key-state]').exists()).toBe(false)
    wrapper.unmount()
    wrapper = await mountMarket({ hasKey: false })
    const card = wrapper.get('[data-plugin="steamgriddb"]')
    expect(card.get('[data-artwork-key-state]').text()).toContain('Needs Key')
    const setup = card.get('[data-artwork-key-setup]')
    expect(setup.text()).toBe('Set Up Artwork Key')
    await setup.trigger('click')
    await flushPromises()
    expect(card.get('[data-key-input]').element).toBe(document.activeElement)
    expect(card.get('[data-installed-mark]').text()).toContain('Installed')
    expect(wrapper.find('[data-plugin="es-de"] [data-artwork-key-setup]').exists()).toBe(false)
    wrapper.unmount()
    wrapper = await mountMarket({ hasKey: true, focusPlugin: 'steamgriddb' })
    expect(wrapper.get('[data-plugin="steamgriddb"] [data-artwork-key-state]').text()).toBe('A SteamGridDB key is saved on this host.')
    expect(wrapper.find('[data-plugin="steamgriddb"] [data-artwork-key-setup]').exists()).toBe(false)
    expect(document.activeElement).toBe(wrapper.get('[data-plugin="steamgriddb"]').element)
    wrapper.unmount()
  })

  it('links the picker to the key setting only for SteamGridDB, with the game and role', () => {
    const props = { uuid: 'U-GAME', title: 'Fixture Game', role: 'logo', revision: 1, mediaRevision: 'm' }
    const stubs = { RouterLink: { props: ['to'], template: '<a :data-to="JSON.stringify(to)"><slot /></a>' } }
    let picker = mount(OnlineArtworkPicker, { props: { ...props, provider: { id: 'steamgriddb', name: 'SteamGridDB', digest: sgdb.digest, configured: false } }, global: { stubs } })
    const link = picker.get('[data-artwork-key-link]')
    expect(link.text()).toBe('Set Up Artwork Key')
    expect(JSON.parse(link.attributes('data-to'))).toEqual({ path: '/plugins', query: { filter: 'artwork', focus: 'steamgriddb', key: 'setup', return: 'media', game: 'U-GAME', role: 'logo' } })
    expect(picker.get('[data-artwork-key-missing]').text()).toContain('Marketplace to return to this logo')
    picker.unmount()
    picker = mount(OnlineArtworkPicker, { props: { ...props, provider: { id: 'other-provider', name: 'Other', digest: 'd'.repeat(64), configured: false } }, global: { stubs } })
    expect(picker.find('[data-artwork-key-link]').exists()).toBe(false)
    picker.unmount()
  })
})
