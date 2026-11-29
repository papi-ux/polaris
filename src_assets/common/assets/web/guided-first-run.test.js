import { enableAutoUnmount, flushPromises, mount } from '@vue/test-utils'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { routeLocationKey, routerKey } from 'vue-router'
import { beginSetupBootstrap, cancelSetupBootstrap, saveSetupProgress, setupProgress } from './guided-setup.js'
import { isPublishedDesktop } from './library-launch-priority.js'
import GuidedPlay from './components/GuidedPlay.vue'
import PinView from './views/PinView.vue'
import LibraryCatalog from './components/LibraryCatalog.vue'
import LibrarySourceReview from './components/LibrarySourceReview.vue'
import WelcomeView from './views/WelcomeView.vue'
import en from './public/assets/locale/en.json'

const translate = (key, params = {}) => (key.split('.').reduce((value, part) => value?.[part], en) || key)
  .replace(/\{(\w+)\}/g, (placeholder, name) => params[name] ?? placeholder)
const router = { replace: vi.fn(), push: vi.fn() }
const globalOptions = {
  mocks: { $t: translate },
  provide: { i18n: { t: translate }, [routerKey]: router, [routeLocationKey]: { path: '/setup', query: {} } },
  stubs: { ResourceCard: true, RouterLink: { props: ['to'], template: '<a :href="to"><slot /></a>' } },
}
const ok = body => ({ ok: true, status: 200, json: async () => body })
enableAutoUnmount(afterEach)
beforeEach(() => { localStorage.clear(); sessionStorage.clear(); vi.clearAllMocks() })
afterEach(() => { vi.unstubAllGlobals(); vi.restoreAllMocks() })

describe('Guided Setup entry', () => {
  it('shows four ordered steps before credentials and offers no signed-in action', () => {
    const wrapper = mount(WelcomeView, {
      global: { mocks: { $t: translate }, stubs: { ResourceCard: true, RouterLink: true } },
    })
    const steps = wrapper.get('ol[aria-label="Setup Progress"]').findAll('li')
    expect(steps.map(step => step.text().replace(/^\d+\.\s*/, ''))).toEqual([
      'Secure This PC', 'Check This PC', 'Choose How to Play', 'Choose What to Play',
    ])
    expect(steps[0].attributes('aria-current')).toBe('step')
    expect(wrapper.get('form button[type="submit"]').text()).toBe('Save Credentials')
    expect(wrapper.find('[data-setup-later]').exists()).toBe(false)
    wrapper.unmount()
  })
})

describe('host-bound setup progress', () => {
  it('binds an interrupted bootstrap once, expires abandoned intent, and keeps other hosts independent', () => {
    expect(setupProgress('configured')).toBeNull()
    beginSetupBootstrap(20)
    expect(setupProgress('', 21)).toBeNull()
    expect(setupProgress('first', 21)).toBe('check')
    saveSetupProgress('first', 'library')
    expect(setupProgress('second')).toBeNull()
    expect(setupProgress('first')).toBe('library')
    beginSetupBootstrap(80)
    expect(setupProgress('second', 80 + 86400000)).toBeNull()
    beginSetupBootstrap(90)
    cancelSetupBootstrap()
    expect(setupProgress('second', 91)).toBeNull()
    saveSetupProgress('first', 'done')
    saveSetupProgress('first', 'unrecognized')
    expect(setupProgress('first')).toBe('done')
    expect(Object.values(localStorage)).toEqual(['done'])
  })

  it('resumes a deliberately started pre-pair setup across a changed UUID and retires the old cue after Finish', () => {
    beginSetupBootstrap(10)
    expect(setupProgress('first-process', 11, 0)).toBe('check')
    saveSetupProgress('first-process', 'play')
    expect(setupProgress('after-restart', 12, null)).toBeNull()
    expect(setupProgress('after-restart', 13, 0)).toBe('play')
    expect(setupProgress('first-process', 14)).toBeNull()
    saveSetupProgress('after-restart', 'done')
    expect(setupProgress('third-process', 15, 0)).toBeNull()
    expect(setupProgress('after-restart', 16, 0)).toBe('done')
  })

  it('never transfers a manually opened, expired, paired or previously completed journey', () => {
    saveSetupProgress('established', 'library')
    expect(setupProgress('another', 12, 0)).toBeNull()
    for (const outcome of ['paired', 'expired', 'completed', 'unverified']) {
      localStorage.clear()
      beginSetupBootstrap(20)
      setupProgress('initial', 21, outcome === 'unverified' ? null : 0)
      saveSetupProgress('initial', 'play')
      if (outcome === 'completed') saveSetupProgress('other', 'done')
      const next = setupProgress('other', outcome === 'expired' ? 86400021 : 22, outcome === 'paired' ? 1 : 0)
      expect(next).toBe(outcome === 'completed' ? 'done' : null)
    }
  })

  it('hands accepted credentials to the protected route and never retains their values', async () => {
    vi.stubGlobal('fetch', vi.fn(async () => ok({ status: true })))
    const w = mount(WelcomeView, { global: globalOptions })
    await w.get('#passwordInput').setValue('disposable-secret')
    await w.get('#confirmPasswordInput').setValue('disposable-secret')
    await w.get('form').trigger('submit')
    await flushPromises()
    expect(fetch.mock.calls.map(([url, init]) => [url, init.method, init.credentials])).toEqual([['./api/password', 'POST', 'include']])
    expect(router.replace).toHaveBeenCalledWith('/setup')
    expect(w.get('#passwordInput').element.value).toBe('')
    expect(Object.values(localStorage)).toEqual([expect.stringMatching(/^\d+$/)])
    expect(setupProgress('host')).toBe('check')
  })
})

describe('published Desktop selection', () => {
  const mirror = { uuid: 'published', name: 'My TV', 'launch-as': 'desktop_display', detached: [], 'prep-cmd': [] }
  it('selects only command-free published mirror UUIDs', () => {
    expect(isPublishedDesktop(mirror)).toBe(true)
    expect(isPublishedDesktop({ uuid: 'legacy', name: 'My TV', 'desktop-mirror': true })).toBe(true)
    for (const replacement of [{ uuid: '' }, { 'launch-as': '', name: 'Desktop' }, { cmd: 'saved' },
      { detached: ['saved'] }, { 'prep-cmd': [{}] }, { 'state-cmd': [{}] }, { source: 'catalog' },
      { 'steam-appid': '42' }, { launch_allowed: false }, { hidden: true }, { 'rom-path': 'saved' }]) {
      expect(isPublishedDesktop({ ...mirror, ...replacement })).toBe(false)
    }
  })
})

function supportedBrowser() {
  vi.stubGlobal('isSecureContext', true)
  for (const api of ['WebTransport','VideoDecoder','AudioDecoder']) vi.stubGlobal(api, class {})
}
describe('Browser Stream choices', () => {
  it.each([
    ['not_built', { build_enabled: false }, 'lan', true, null],
    ['unsupported', { build_enabled: true }, 'lan', false, null],
    ['network_unknown', { build_enabled: true }, '', true, null],
    ['remote', { build_enabled: true }, 'vpn', true, null],
    ['unknown', {}, 'lan', true, null],
    ['disabled', { build_enabled: true, config_enabled: false, state: 'disabled' }, 'pc', true, 'Enable Browser Stream'],
    ['pending', { build_enabled: true, config_enabled: true, available: false, state: 'backend_pending' }, 'lan', true, 'Open Browser Stream'],
    ['ready', { build_enabled: true, config_enabled: true, available: true }, 'pc', true, 'Open Browser Stream'],
  ])('presents %s without enabling, pairing, or starting anything', async (state, status, classification, supported, action) => {
    supportedBrowser()
    if (!supported) vi.stubGlobal('WebTransport', undefined)
    vi.stubGlobal('fetch', vi.fn(async () => ok(status)))
    const patchConfig = vi.fn()
    const w = mount(GuidedPlay, { props: { config: { configuration_revision: 'r1' }, network: { classification }, patchConfig }, global: globalOptions })
    await flushPromises()
    const description = w.get('[data-setup-browser-status]').text()
    expect(description).toContain(en.guided['browser_' + state].split('{')[0].trim())
    const button = w.find('[data-setup-browser]')
    expect(button.exists()).toBe(Boolean(action))
    if (action) expect(button.text()).toBe(action)
    if (action === 'Open Browser Stream') expect(button.attributes('href')).toBe('/browser-stream')
    expect(fetch.mock.calls.map(([url]) => url)).toEqual(['./api/browser-stream/status'])
    expect(patchConfig).not.toHaveBeenCalled()
  })

  it('writes only the browser setting at the current revision, then offers the ordinary stream screen', async () => {
    supportedBrowser()
    let enabled = false
    saveSetupProgress('fixture-host', 'play')
    vi.stubGlobal('fetch', vi.fn(async (url, options) => {
      if (url === './api/apps') return ok({ host_uuid: 'fixture-host', apps: [] })
      if (url === './api/config' && options?.method === 'PATCH') {
        enabled = true
        return ok({ status: true, configuration_revision: 'next', restart_required: false })
      }
      if (url === './api/config') return ok({ configuration_revision: 'active', enable_pairing: false, platform: 'linux' })
      if (url.endsWith('network-path-probe')) return ok({ classification: 'lan' })
      if (url.endsWith('browser-stream/status')) return ok({ build_enabled: true, config_enabled: enabled, state: enabled ? 'ready' : 'disabled', available: enabled })
      return ok({})
    }))
    const w = mount(WelcomeView, { props: { secured: true }, global: globalOptions })
    await flushPromises()
    expect(w.find('[data-setup-nova]').exists()).toBe(false)
    expect(w.find('[data-setup-trusted]').exists()).toBe(false)
    expect(w.find('[data-trusted-network]').exists()).toBe(false)
    expect(w.get('[data-setup-browser]').text()).toBe('Enable Browser Stream')
    await w.get('[data-setup-browser]').trigger('click')
    await flushPromises()
    const changes = fetch.mock.calls.filter(([,opts]) => opts?.method && opts.method !== 'GET')
    expect(changes).toHaveLength(1)
    expect(changes[0][0]).toBe('./api/config')
    expect(changes[0][1]).toMatchObject({ method: 'PATCH', credentials: 'include', headers: { 'If-Match': '"active"' } })
    expect(JSON.parse(changes[0][1].body)).toEqual({ browser_streaming: true })
    expect(w.get('[data-setup-browser]').attributes('href')).toBe('/browser-stream')
    expect(fetch.mock.calls.some(([url]) => /session|\/start|\/launch/.test(url))).toBe(false)
  })
})

describe('explicit device and game choices', () => {
  it('uses the ordinary access selection and explains a generated code with no host address', async () => {
    vi.stubGlobal('fetch', vi.fn(async url => url.endsWith('/otp') ? ok({ status: true, otp: 'fixture-only', ip: '', name: 'fixture' }) : ok({})))
    const w = mount(PinView, { props: { setupMethod: 'OTP' }, global: globalOptions })
    await flushPromises()
    const grants = w.get('[role="radiogroup"]').findAll('[role="radio"]')
    const prior = grants.find(r => r.attributes('aria-checked') === 'true')
    const alternate = grants.find(r => r.attributes('aria-checked') === 'false')
    expect(prior).toBeTruthy()
    await alternate.trigger('click')
    expect(alternate.attributes('aria-checked')).toBe('true')
    const temporary = w.get('input[type="checkbox"]')
    await temporary.setValue(true)
    await w.get('#otp-passphrase').setValue('temporary')
    expect(fetch.mock.calls.some(([url]) => url.endsWith('/otp'))).toBe(false)
    await w.get('#otp-passphrase').element.form.dispatchEvent(new Event('submit', { bubbles: true, cancelable: true }))
    await flushPromises()
    const requests = fetch.mock.calls.filter(([url]) => url.endsWith('/otp'))
    expect(requests).toHaveLength(1)
    expect(JSON.parse(requests[0][1].body)).toMatchObject({ access_preset: w.vm.selectedAccessPreset, temporary_authorization: true })
    const recovery = w.get('[data-qr-needs-host]')
    expect(recovery.text()).toContain('did not find a reachable host address')
    expect(w.find('#qrRef').exists()).toBe(false)
    await recovery.get('button').trigger('click')
    expect(w.get('#otp-host').element.value).toBe('')
    expect(fetch.mock.calls.filter(([url]) => url.endsWith('/otp'))).toHaveLength(1)
    expect(JSON.stringify(sessionStorage)).not.toContain('temporary')
  })

  it('sends the selected pending Moonlight request and both ordinary permission fields on approval only', async () => {
    vi.stubGlobal('fetch', vi.fn(async (url, opts = {}) => url.endsWith('/pin') && opts.method !== 'POST'
      ? ok({ pairings: [{ id: 'pending-fixture', name: 'Player', address: 'fixture' }] }) : ok({ status: true })))
    const w = mount(PinView, { props: { setupMethod: 'PIN' }, global: globalOptions })
    await flushPromises()
    await w.get('#pairing-request').setValue('pending-fixture')
    await w.get('#pin-input').setValue('1234')
    await w.get('#name-input').setValue('Fixture')
    await w.get('input[type="checkbox"]').setValue(true)
    expect(fetch.mock.calls.filter(([,opt]) => opt?.method === 'POST')).toHaveLength(0)
    await w.get('#pairing-request').element.form.dispatchEvent(new Event('submit', { bubbles: true, cancelable: true }))
    await flushPromises()
    const posts = fetch.mock.calls.filter(([,opt]) => opt?.method === 'POST')
    expect(posts).toHaveLength(1)
    expect(posts[0][0]).toBe('./api/pin')
    expect(JSON.parse(posts[0][1].body)).toEqual({ pairing_id: 'pending-fixture', pin: '1234', name: 'Fixture', access_preset: 'game_control', temporary_authorization: true })
  })

  it('preselects Game Sources and lets the player browse all without granting, importing or discovering', async () => {
    const actions = []
    const packages = [
      { id: 'fixture-source', kind: 'source', name: 'Source', installed: true, enabled: true, granted: true, state: 'enabled' },
      { id: 'fixture-art', kind: 'artwork', name: 'Art', installed: true, enabled: true, granted: true, state: 'enabled' },
    ]
    vi.stubGlobal('fetch', vi.fn(async (_url, opts = {}) => {
      const action = opts.body ? JSON.parse(opts.body).action : 'list'
      actions.push(action)
      return ok({ status: true, revision: 1, packages, available: [], order: [] })
    }))
    const w = mount(LibraryCatalog, { props: { sourceSetup: true }, global: globalOptions })
    await flushPromises()
    const buttons = w.get('[aria-label="Filter Plugins"]').findAll('button')
    expect(buttons.find(b => b.text() === 'Game Sources').attributes('aria-pressed')).toBe('true')
    expect(w.find('[data-plugin="fixture-art"]').exists()).toBe(false)
    await buttons.find(b => b.text() === 'All Plugins').trigger('click')
    expect(w.get('[data-plugin="fixture-art"]').text()).toContain('Art')
    expect(w.get('[data-plugin="fixture-source"]').get('[data-setup-review]').text()).toBe('Review Games')
    expect(w.get('[data-plugin="fixture-art"]').find('[data-setup-review]').exists()).toBe(false)
    expect(w.get('[data-setup-return]').attributes('href')).toBe('/setup')
    expect(actions).toEqual(['browse'])
  })

  it('never discovers a source just because a return URL selects it, including a stale grant', async () => {
    const connected = [{ id: 'current', name: 'Current Source' }]
    const actions = []
    vi.stubGlobal('fetch', vi.fn(async (_url, opts) => {
      const body = JSON.parse(opts.body); actions.push(body.action)
      return ok({ status: true, connected, visibility: [] })
    }))
    const w = mount(LibrarySourceReview, { props: { reviewSource: 'revoked' }, global: globalOptions })
    await flushPromises()
    expect(w.get('[role="status"]').text()).toBe(en.guided.source_unavailable)
    expect(w.find('button').exists()).toBe(false)
    await w.setProps({ reviewSource: 'current' })
    expect(w.get('button').text()).toBe('Review Games')
    expect(actions).toEqual(['library-sources'])
  })
})
