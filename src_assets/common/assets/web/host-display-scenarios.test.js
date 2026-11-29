import { readFileSync } from 'node:fs'
import { cwd } from 'node:process'
import { enableAutoUnmount, flushPromises, mount } from '@vue/test-utils'
import { afterEach, describe, expect, it, vi } from 'vitest'
import ConfigView from './views/ConfigView.vue'

const english = JSON.parse(readFileSync(cwd() + '/src_assets/common/assets/web/public/assets/locale/en.json', 'utf8'))
const i18n = {
  t(key, params = {}) {
    const message = key.split('.').reduce((node, part) => node?.[part], english)
    return typeof message === 'string' ? message.replace(/\{(\w+)\}/g, (match, name) => params[name] ?? match) : key
  },
}

const modes = [
  'desktop_display', 'headless_stream', 'windowed_stream', 'gamescope_stream',
  'host_virtual_display', 'desktop_takeover', 'headless_dongle',
].map(value => ({ value, available: true }))
const metadata = {
  status: true, version: 1, fields: {}, modes,
  stream_display: {
    configured: 'desktop_display', configured_label: 'Mirror Desktop',
    effective: 'windowed_stream', effective_label: 'Private Stream (GPU-native)', relaunch_required: true,
  },
}

function button(wrapper, label) {
  const control = wrapper.findAll('button').find(item => item.text() === label)
  expect(control, label).toBeDefined()
  return control
}

function card(wrapper, label) {
  return wrapper.get('[data-stream-display-mode-picker]').findAll('article > button')
    .find(item => item.findAll('span').some(span => span.text() === label))
}

function outcome(wrapper, who) {
  const preview = wrapper.get('[aria-label="Display preview"]')
  const label = preview.findAll('dt').find(term => term.text() === who)
  expect(label, who).toBeDefined()
  return label.element.nextElementSibling.textContent.trim()
}

async function openSettings(config = {}, projection = metadata) {
  const savedConfig = {
    platform: 'linux', status: true, configuration_revision: 'fixture-revision',
    linux_stream_mode: 'desktop_display', capture: 'portal', max_sessions: '2', max_bitrate: 42000,
    stream_display_mode_options: modes, ...config,
  }
  const replies = {
    '/api/config': savedConfig,
    '/api/settings/metadata': projection,
    '/api/stats/system': { displays: [] },
    '/api/stats/stream': { streaming: projection?.stream_display?.relaunch_required === true },
    '/api/vdisplay/status': { available: true, backend_detected: true, backend: savedConfig.vdisplayBackend },
    '/api/vdisplay/backends': { backends: [] },
    '/api/linux/display-outputs': { status: true, outputs: [] },
  }
  vi.stubGlobal('EventSource', undefined)
  const fetchFixture = vi.fn(async (url, options = {}) => {
    const path = String(url).replace(/^\./, '')
    const method = options.method || 'GET'
    if (method === 'POST' && path === '/api/config') {
      return { ok: true, status: 200, json: async () => ({ configuration_revision: 'fixture-saved', restart_required: true }) }
    }
    if (method !== 'GET') return { ok: false, status: 405, json: async () => ({}) }
    const body = replies[path]
    return {
      ok: Boolean(body), status: body ? 200 : 404,
      json: async () => structuredClone(body),
    }
  })
  vi.stubGlobal('fetch', fetchFixture)
  const wrapper = mount(ConfigView, {
    attachTo: document.body,
    global: { provide: { i18n }, mocks: { $t: i18n.t }, stubs: { General: true } },
  })
  await flushPromises()
  await button(wrapper.get('.settings-sidebar'), 'Audio/Video').trigger('click')
  await flushPromises()
  expect(wrapper.get('#audio-video').exists()).toBe(true)
  const savedSnapshot = wrapper.vm.initialSerialized
  function expectNoSave() {
    expect(wrapper.vm.initialSerialized).toBe(savedSnapshot)
    expect(fetchFixture).toHaveBeenCalledWith('./api/config', { credentials: 'include' })
    for (const [url, options] of fetchFixture.mock.calls) {
      expect(options?.method || 'GET').toBe('GET')
      expect(replies).toHaveProperty(String(url).replace(/^\./, ''))
    }
  }
  return { wrapper, fetchFixture, expectNoSave }
}

enableAutoUnmount(afterEach)
afterEach(() => vi.unstubAllGlobals())

describe('Audio/Video display preview before Save', () => {
  it('changes all three predictions on the mode cards and restores the saved choice with Reset Local Changes', async () => {
    const { wrapper, expectNoSave } = await openSettings()
    const preview = () => wrapper.get('[aria-label="Display preview"]')
    expect(card(wrapper, 'Mirror Desktop').attributes('aria-pressed')).toBe('true')
    expect(wrapper.find('[aria-label="Display preview"]').exists(), 'Display preview on the Audio/Video settings screen').toBe(true)
    const mirror = preview().text()
    expect(button(wrapper, 'Save').element.disabled).toBe(true)
    expect(wrapper.get('[data-stream-display-runtime-notice]').text()).toMatch(/pending relaunch/i)
    expect(outcome(wrapper, 'Local monitor')).toMatch(/existing desktop/i)
    expect(outcome(wrapper, 'First remote player')).toMatch(/desktop.*notifications/i)
    expect(outcome(wrapper, 'Second player')).toMatch(/watch.*same desktop/i)
    await card(wrapper, 'Private Stream').trigger('click')
    expect(preview().text()).toMatch(/draft/i)
    expect(outcome(wrapper, 'Local monitor')).toMatch(/keep using your desktop/i)
    expect(outcome(wrapper, 'First remote player')).toMatch(/private.*game|game.*private/i)
    expect(outcome(wrapper, 'Second player')).toMatch(/watch.*same (game|stream)/i)
    const report = wrapper.get('[data-stream-display-runtime-notice]').text()
    expect(report).toContain('Mirror Desktop')
    expect(report).toContain('Private Stream (GPU-native)')
    expect(report).not.toMatch(/relaunch to apply Mirror Desktop/i)
    expect(button(wrapper, 'Save').element.disabled).toBe(false)
    expect(wrapper.get('[data-pending-change="linux_stream_mode"]').text()).toMatch(/desktop_display.*headless_stream/)
    expectNoSave()
    await button(wrapper, 'Reset Local Changes').trigger('click')
    expect(card(wrapper, 'Mirror Desktop').attributes('aria-pressed')).toBe('true')
    expect(preview().text()).toBe(mirror)
    expect(button(wrapper, 'Save').element.disabled).toBe(true)
    expectNoSave()
  })

  it('uses the host session limit even when the first player has a private display', async () => {
    const { wrapper, expectNoSave } = await openSettings({ max_sessions: '1' })
    await card(wrapper, 'Private Stream (GPU-Native)').trigger('click')
    expect(outcome(wrapper, 'Local monitor')).toMatch(/window/i)
    expect(outcome(wrapper, 'Second player')).toMatch(/one (stream|session)|one at a time/i)
    expectNoSave()
  })

  it('distinguishes adding an output from borrowing a physical monitor', async () => {
    const { wrapper, expectNoSave } = await openSettings({ vdisplayBackend: 'kscreen-doctor', linux_streaming_output: 'DP-2' })
    await card(wrapper, 'Host Virtual Display').trigger('click')
    expect(outcome(wrapper, 'Local monitor')).toMatch(/take.s? over|takeover/i)
    expect(outcome(wrapper, 'First remote player')).toContain('DP-2')
    expect(outcome(wrapper, 'Second player')).toMatch(/watch.*same/i)
    expectNoSave()
  })

  it('shows an extra screen on the host desktop for an available KWin provider', async () => {
    const { wrapper, expectNoSave } = await openSettings({ vdisplayBackend: 'KWin virtual output' })
    await card(wrapper, 'Host Virtual Display').trigger('click')
    expect(outcome(wrapper, 'Local monitor')).toMatch(/desktop|monitors/i)
    expect(outcome(wrapper, 'First remote player')).toMatch(/(extra|added|new|virtual) (screen|display|output)/i)
    expect(outcome(wrapper, 'Second player')).toMatch(/watch.*same/i)
    await wrapper.get('[data-vdisplay-backend-select]').setValue('kscreen')
    expect(outcome(wrapper, 'First remote player')).toMatch(/unknown/i)
    expectNoSave()
  })

  it('retains the projected refusal and lets the owner preview an advertised fallback', async () => {
    const { wrapper, expectNoSave } = await openSettings({ linux_stream_mode: 'host_virtual_display' }, {
      ...metadata, modes: [{ value: 'host_virtual_display', available: false, unavailable_reason: 'Choose a spare connector first.' }],
    })
    expect(card(wrapper, 'Host Virtual Display').element.disabled).toBe(true)
    expect(outcome(wrapper, 'First remote player')).toContain('Choose a spare connector first.')
    expect(outcome(wrapper, 'Second player')).not.toMatch(/can watch/i)
    await wrapper.get('[data-launch-mode-alternative="host_virtual_display"]').trigger('click')
    expect(outcome(wrapper, 'First remote player')).toMatch(/private.*game|game.*private/i)
    expectNoSave()
  })

  it('keeps missing capabilities, session capacity and runtime reports unknown on an older host', async () => {
    const { wrapper, expectNoSave } = await openSettings({
      linux_stream_mode: 'host_virtual_display', stream_display_mode_options: undefined, max_sessions: undefined,
    }, null)
    expect(card(wrapper, 'Host Virtual Display').element.disabled).toBe(true)
    expect(outcome(wrapper, 'First remote player')).toMatch(/did not report|not reported/i)
    await card(wrapper, 'Mirror Desktop').trigger('click')
    expect(wrapper.get('[data-selected-stream-path]').text()).toContain('Unsaved draft')
    expect(outcome(wrapper, 'Second player')).toMatch(/unknown|not reported|did not report/i)
    expect(wrapper.get('[data-stream-display-runtime-notice]').text()).toMatch(/not reported|unknown/i)
    expectNoSave()
  })

  it('reads legacy headless flags without guessing which monitor an unreported provider would use', async () => {
    const { wrapper, expectNoSave } = await openSettings({
      linux_stream_mode: '', headless_mode: 'enabled', linux_use_cage_compositor: 'disabled', max_sessions: '',
    }, null)
    expect(card(wrapper, 'Host Virtual Display').attributes('aria-pressed')).toBe('true')
    expect(outcome(wrapper, 'Local monitor')).toMatch(/not confirmed/i)
    expect(outcome(wrapper, 'First remote player')).toMatch(/unknown/i)
    expect(outcome(wrapper, 'Second player')).toMatch(/unknown/i)
    expectNoSave()
  })

  it('previews the dongle privacy choice and cancels it without a display operation', async () => {
    const { wrapper, expectNoSave } = await openSettings({ linux_streaming_output: 'HDMI-2', linux_primary_output: 'DP-1' })
    await card(wrapper, 'Headless Dongle').trigger('click')
    await flushPromises()
    expect(outcome(wrapper, 'Local monitor')).toMatch(/on.*approval.*dark/i)
    const outputs = wrapper.get('[data-dongle-outputs]')
    expect(outcome(wrapper, 'First remote player')).toContain('HDMI-2')
    await outputs.get('input[placeholder="or type e.g. HDMI-A-2"]').setValue('DP-1')
    expect(outcome(wrapper, 'Local monitor')).toMatch(/unknown/i)
    expect(outcome(wrapper, 'First remote player')).toMatch(/two different outputs/i)
    await outputs.get('input[placeholder="or type e.g. HDMI-A-2"]').setValue('HDMI-2')
    const policy = outputs.findAll('select')
      .find(select => select.find('option[value="privacy"]').exists())
    await policy.setValue('off')
    expect(outcome(wrapper, 'Local monitor')).toMatch(/stays active/i)
    await button(wrapper, 'Reset Local Changes').trigger('click')
    expect(card(wrapper, 'Mirror Desktop').attributes('aria-pressed')).toBe('true')
    expect(button(wrapper, 'Save').element.disabled).toBe(true)
    expectNoSave()
  })

  it('distinguishes a Gamescope session from moving the actual desktop and switching off physical monitors', async () => {
    const { wrapper, expectNoSave } = await openSettings({ max_sessions: 0 })
    await card(wrapper, 'Gamescope Stream').trigger('click')
    expect(outcome(wrapper, 'Local monitor')).toMatch(/depend.*Gamescope/i)
    expect(outcome(wrapper, 'First remote player')).toMatch(/game.*Gamescope/i)
    expect(outcome(wrapper, 'Second player')).toMatch(/watch.*same stream/i)
    await card(wrapper, 'Desktop Takeover').trigger('click')
    expect(outcome(wrapper, 'Local monitor')).toMatch(/power-off/i)
    expect(outcome(wrapper, 'First remote player')).toMatch(/desktop.*streaming display/i)
    expect(outcome(wrapper, 'Second player')).toMatch(/watch.*same desktop/i)
    expectNoSave()
  })

  it('keeps an unrecognized saved mode visible when the running host reports a different mode', async () => {
    const { wrapper, expectNoSave } = await openSettings({
      linux_stream_mode: 'future_mode', client_settings_available: true,
      client_settings_stream_display_mode: 'desktop_display',
    }, null)
    expect(wrapper.get('[aria-label="Display preview"] h4').text()).toContain('future_mode')
    expect(outcome(wrapper, 'First remote player')).toMatch(/not recognize/i)
    expect(wrapper.get('[data-display-saved]').text()).toBe('future_mode')
    expect(wrapper.get('[data-display-effective]').text()).toBe('Not reported')
    await card(wrapper, 'Private Stream').trigger('click')
    expect(wrapper.get('[data-display-saved]').text()).toBe('future_mode')
    expect(wrapper.get('[data-display-effective]').text()).toBe('Not reported')
    expectNoSave()
  })

  it('uses an older host’s explicit report when its saved config has no mode field', async () => {
    const { wrapper, expectNoSave } = await openSettings({
      linux_stream_mode: '', client_settings_available: true,
      client_settings_stream_display_mode: 'desktop_takeover',
    }, null)
    expect(wrapper.get('[data-display-saved]').text()).toBe('Desktop Takeover')
    expect(wrapper.get('[data-display-effective]').text()).toBe('Not reported')
    expectNoSave()
  })

  it('keeps the original saved snapshot until the owner clicks Save', async () => {
    const { wrapper, fetchFixture, expectNoSave } = await openSettings()
    await card(wrapper, 'Private Stream').trigger('click')
    expect(JSON.parse(wrapper.vm.initialSerialized).linux_stream_mode).toBe('desktop_display')
    expect(wrapper.get('[data-display-saved]').text()).toBe('Mirror Desktop')
    expectNoSave()
    await button(wrapper, 'Save').trigger('click')
    await flushPromises()
    expect(wrapper.get('[data-display-saved]').text()).toBe('Private Stream')
    expect(wrapper.get('[data-display-effective]').text()).toBe('Private Stream (GPU-native)')
    const writes = fetchFixture.mock.calls.filter(([, options]) => (options?.method || 'GET') !== 'GET')
    expect(writes).toHaveLength(1)
    const [url, options] = writes[0]
    expect(url).toBe('./api/config')
    expect(options.method).toBe('POST')
    expect(options.headers['If-Match']).toBe('"fixture-revision"')
    const payload = JSON.parse(options.body)
    expect(payload).toMatchObject({ linux_stream_mode: 'headless_stream', capture: 'wlr', max_bitrate: 42000 })
    expect(payload).not.toHaveProperty('stream_display_mode_options')
    expect(JSON.parse(wrapper.vm.initialSerialized).linux_stream_mode).toBe('headless_stream')
    expect(button(wrapper, 'Save').element.disabled).toBe(true)
    expect(wrapper.get('[data-display-effective]').text()).toBe('Private Stream (GPU-native)')
    expect(wrapper.get('[data-stream-display-runtime-notice]').text()).not.toMatch(/relaunch to apply Mirror Desktop/i)
  })
})
