import { flushPromises, mount } from '@vue/test-utils'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'

import { routerKey } from 'vue-router'
import english from '../public/assets/locale/en.json'
import SettingsUnreadableBanner from '../components/SettingsUnreadableBanner.vue'
import { saveSetupProgress, setupProgress } from '../guided-setup.js'
import WelcomeView from './WelcomeView.vue'
import { forgetSettingsRefusal, settingsUnreadable } from '../settings-unreadable.js'

function response(status, body = {}) {
  return {
    json: vi.fn(async () => body),
    ok: status >= 200 && status < 300,
    status,
  }
}

const router = { push: vi.fn(), replace: vi.fn() }
const t = (key, params) => {
  if (key.startsWith('guided.')) return english.guided[key.slice(7)]
  return params?.error ? key + ': ' + params.error : key
}
const globalOptions = {
  provide: { [routerKey]: router },
  mocks: { $t: t },
  stubs: { ResourceCard: true, RouterLink: { props: ['to'], template: '<a><slot /></a>' } },
}
function mountWelcome() {
  return mount(WelcomeView, { global: globalOptions })
}
function mountSecured() {
  // The protected setup route renders inside the same shell banner as Settings and Library.
  return mount({
    components: { WelcomeView, SettingsUnreadableBanner },
    template: '<div><SettingsUnreadableBanner /><WelcomeView secured /></div>',
  }, { global: globalOptions })
}

async function submitCredentials(wrapper) {
  await wrapper.get('#passwordInput').setValue('test-password')
  await wrapper.get('#confirmPasswordInput').setValue('test-password')
  await wrapper.get('form').trigger('submit')
  await flushPromises()
}

describe('WelcomeView credential setup', () => {
  beforeEach(() => {
    localStorage.clear()
    vi.clearAllMocks()
    vi.stubGlobal('fetch', vi.fn())
    window.history.replaceState(null, '', '/#/welcome')
  })

  afterEach(() => {
    vi.unstubAllGlobals()
  })

  it('routes a preserved-credential rejection to sign in', async () => {
    fetch.mockResolvedValueOnce(response(401, { status: false, error: 'Unauthorized' }))
    const wrapper = mountWelcome()

    await submitCredentials(wrapper)

    expect(window.location.hash).toBe('#/login')
    expect(wrapper.text()).not.toContain('Internal Server Error')
    wrapper.unmount()
  })

  it('shows the typed server error when first-run persistence fails', async () => {
    fetch.mockResolvedValueOnce(response(500, {
      status: false,
      error: 'Credentials could not be persisted',
    }))
    const wrapper = mountWelcome()

    await submitCredentials(wrapper)

    expect(wrapper.text()).toContain('Credentials could not be persisted')
    expect(wrapper.text()).not.toContain('Internal Server Error')
    wrapper.unmount()
  })

  it('distinguishes a connection failure from a server rejection', async () => {
    fetch.mockRejectedValueOnce(new TypeError('Failed to fetch'))
    const wrapper = mountWelcome()

    await submitCredentials(wrapper)

    expect(wrapper.text()).toContain('Could not reach Polaris')
    wrapper.unmount()
  })
})

describe('WelcomeView signed-in readiness and completion', () => {
  const modeOptions = [
    { value: 'headless_stream', available: true },
    { value: 'windowed_stream', available: true },
    { value: 'gamescope_stream', available: false, unavailable_reason: 'gamescope is not installed.' },
    { value: 'headless_dongle', available: true },
    { value: 'desktop_display', available: true },
  ]

  const nvidiaHardware = {
    status: true,
    platform: 'linux',
    gpus: [{
      render_node: '/dev/dri/renderD128',
      vendor: 'nvidia',
      model: 'NVIDIA GeForce RTX 4090',
      driver: 'nvidia',
      driver_version: '610.57.04',
      selected: true,
      vaapi: null,
    }],
    build: { cuda: true, vaapi: true },
    encoder: { configured: '', policy: 'nvidia_nvenc', planned: 'nvenc', active: '', expected: 'nvenc' },
    encoder_choices: ['nvenc'],
    nvenc_min_driver: '570',
    advice: [{ code: 'encoder_confirmed_at_first_stream', severity: 'info', render_node: '', commands: [], params: {} }],
  }

  function baseRoutes(config = {}) {
    return {
      'POST ./api/password': () => response(200, { status: true }),
      'GET ./api/config': () => response(200, {
        configuration_revision: 'r1',
        has_steamgriddb_api_key: false,
        has_ai_api_key: false,
        port: 47989,
        platform: 'linux',
        encoder: '',
        linux_stream_mode: 'headless_stream',
        stream_display_mode_options: modeOptions,
        trusted_subnets: '',
        trusted_subnet_auto_pairing: 'disabled',
        ...config,
      }),
      'GET ./api/setup/hardware': () => response(200, nvidiaHardware),
      'GET ./api/setup/networks': () => response(200, {
        status: true,
        supported: true,
        networks: [{ interface: 'eno2', interfaces: ['eno2'], cidr: '10.0.0.0/24', address: '10.0.0.232' }],
      }),
      'GET ./api/apps': () => response(200, { host_uuid: 'setup-test-host', apps: [] }),
      'GET ./api/support/network-path-probe': () => response(200, { classification: 'lan' }),
    }
  }

  function routeFetch(routes) {
    fetch.mockImplementation(async (url, init = {}) => {
      const method = init.method || 'GET'
      const handler = routes[`${method} ${url}`]
      if (!handler) return response(404, { status: false, error: `unrouted ${method} ${url}` })
      return handler(init)
    })
  }

  function calls() {
    return fetch.mock.calls.map(([url, init = {}]) => ({
      url,
      method: init.method || 'GET',
      headers: init.headers || {},
      body: init.body ? JSON.parse(init.body) : null,
    }))
  }

  function button(wrapper, text) {
    return wrapper.findAll('button').find(candidate => candidate.text() === text)
  }

  async function settle() {
    await flushPromises()
    await flushPromises()
    await flushPromises()
  }

  async function reachLast(wrapper) {
    while (button(wrapper, 'Next')) {
      await button(wrapper, 'Next').trigger('click')
      await settle()
    }
  }

  beforeEach(() => {
    localStorage.clear()
    vi.clearAllMocks()
    vi.stubGlobal('fetch', vi.fn())
    window.history.replaceState(null, '', '/#/welcome')
  })

  afterEach(() => {
    vi.unstubAllGlobals()
  })

  describe('on a settings file the host refuses (#782)', () => {
    const refused = {
      status: false,
      error: 'config_unreadable',
      path: '/srv/polaris/polaris.conf',
      reason: 'It is writable by its group (mode 0664), and the settings store refuses a file another user can change.',
      fix: 'Restrict it with "chmod go-w /srv/polaris/polaris.conf".',
    }

    afterEach(() => {
      forgetSettingsRefusal()
    })

    it('says the reason and the fix where a step save failed, and shows the banner', async () => {
      // Every step saves through PATCH ./api/config, which answers a refused file with 503 and
      // config_unreadable. The step put that code into its sentence, and first-time setup renders
      // outside the signed-in shell, so no banner said which file or what to run.
      const routes = baseRoutes()
      routes['PATCH ./api/config'] = () => response(503, refused)
      routeFetch(routes)
      const wrapper = mountSecured()
      await settle()
      expect(wrapper.find('[data-settings-unreadable-banner]').exists()).toBe(false)

      await wrapper.get('#welcomeEncoder').setValue('nvenc')
      await button(wrapper, 'welcome.gpu_choice_save').trigger('click')
      await settle()

      const text = wrapper.text()
      expect(text).toContain(`welcome.gpu_choice_save_failed: welcome.settings_unreadable ${refused.reason} ${refused.fix}`)
      expect(text).not.toContain('config_unreadable')
      expect(settingsUnreadable.value).toEqual({ path: refused.path, reason: refused.reason, fix: refused.fix })
      expect(wrapper.get('[data-settings-unreadable-banner-path]').text()).toBe(refused.path)
      expect(wrapper.get('[data-settings-unreadable-banner-fix]').text()).toBe(refused.fix)
      wrapper.unmount()
    })

    it('shows the banner when the first read of the settings is refused', async () => {
      const routes = baseRoutes()
      routes['GET ./api/config'] = () => response(503, refused)
      routeFetch(routes)
      const wrapper = mountSecured()
      await settle()

      expect(wrapper.get('[aria-current="step"]').text()).toContain('Check This PC')
      expect(wrapper.get('[data-settings-unreadable-banner-reason]').text()).toBe(refused.reason)
      wrapper.unmount()
    })
  })

  it('leaves Launch Mode out on a host that is not Linux', async () => {
    routeFetch(baseRoutes({ platform: 'windows' }))
    const wrapper = mountSecured()
    await settle()

    const text = wrapper.text()
    expect(wrapper.get('[aria-current="step"]').text()).toContain('Check This PC')
    expect(wrapper.find('[data-mode]').exists()).toBe(false)
    expect(text).toContain('Open Settings')
    wrapper.unmount()
  })

  it('shows the GPU, the encoder and why, and saves an encoder choice', async () => {
    const routes = baseRoutes()
    routes['PATCH ./api/config'] = () => response(200, { status: true, configuration_revision: 'r2', restart_required: true })
    routeFetch(routes)
    const wrapper = mountSecured()
    await settle()

    let text = wrapper.text()
    expect(wrapper.get('[aria-current="step"]').text()).toContain('Check This PC')
    expect(wrapper.get('[data-setup-encoder-value]').text()).toBe('welcome.encoder_nvenc')
    expect(text).toContain('NVIDIA GeForce RTX 4090')
    expect(text).toContain('welcome.gpu_nvidia_floor')
    expect(text).toContain('welcome.gpu_cuda_yes')
    expect(text).toContain('welcome.encoder_nvenc')
    expect(text).toContain('welcome.gpu_reason_nvidia')
    expect(text).toContain('welcome.gpu_encoder_state_expected')
    expect(wrapper.find('[data-advice="encoder_confirmed_at_first_stream"]').exists()).toBe(false)
    const options = wrapper.findAll('#welcomeEncoder option').map(option => option.element.value)
    expect(options).toEqual(['', 'nvenc'])
    expect(button(wrapper, 'welcome.gpu_choice_save').attributes('disabled')).toBeDefined()

    await wrapper.get('#welcomeEncoder').setValue('nvenc')
    await button(wrapper, 'welcome.gpu_choice_save').trigger('click')
    await settle()

    const patch = calls().find(call => call.method === 'PATCH' && call.url === './api/config')
    expect(patch.body).toEqual({ encoder: 'nvenc' })
    expect(patch.headers['If-Match']).toBe('"r1"')
    text = wrapper.text()
    expect(text).toContain('welcome.gpu_choice_saved_restart')

    await reachLast(wrapper)
    expect(wrapper.text()).toContain(english.guided.restart_needed)
    wrapper.unmount()
  })

  it('names the Gamescope Stream rule on an AMD host that Auto puts on Vulkan Video', async () => {
    // #635: Auto tries Vulkan Video first on AMD Gamescope Stream, and says what that costs.
    const routes = baseRoutes()
    routes['GET ./api/setup/hardware'] = () => response(200, {
      status: true,
      gpus: [{
        render_node: '/dev/dri/renderD128',
        vendor: 'amd',
        model: 'Navi 48 [Radeon RX 9070 XT]',
        driver: 'amdgpu',
        driver_version: '',
        selected: true,
        vaapi: { driver_loaded: true, driver_vendor: 'Mesa Gallium driver 26.1.6 for AMD Radeon RX 9070 XT', h264: true, hevc: true, av1: true },
      }],
      build: { cuda: true, vaapi: true },
      encoder: { configured: '', policy: 'amd_gamescope_vulkan_ram', planned: 'vulkan', active: '', expected: 'vulkan' },
      encoder_choices: [],
      nvenc_min_driver: '570',
      advice: [],
    })
    routeFetch(routes)
    const wrapper = mountSecured()
    await settle()

    const text = wrapper.text()
    expect(text).toContain('welcome.encoder_vulkan')
    expect(text).toContain('welcome.gpu_reason_amd_gamescope_vulkan')
    expect(text).not.toContain('welcome.gpu_reason_amd_vulkan')
    wrapper.unmount()
  })

  it('names VA-API on an AMD Gamescope Stream host whose codec settings keep it', async () => {
    // AV1 Support or HEVC Support asking for AV1 or HDR keeps VA-API on Gamescope Stream. The step
    // says VA-API, as it does for AMD, and not the generic probe sentence or the Vulkan Video one.
    const routes = baseRoutes()
    routes['GET ./api/setup/hardware'] = () => response(200, {
      status: true,
      gpus: [{
        render_node: '/dev/dri/renderD128',
        vendor: 'amd',
        model: 'Navi 48 [Radeon RX 9070 XT]',
        driver: 'amdgpu',
        driver_version: '',
        selected: true,
        vaapi: { driver_loaded: true, driver_vendor: 'Mesa Gallium driver 26.1.6 for AMD Radeon RX 9070 XT', h264: true, hevc: true, av1: true },
      }],
      build: { cuda: true, vaapi: true },
      encoder: { configured: '', policy: 'amd_gamescope_vaapi_codec_setting', planned: 'vaapi', active: '', expected: 'vaapi' },
      encoder_choices: [],
      nvenc_min_driver: '570',
      advice: [],
    })
    routeFetch(routes)
    const wrapper = mountSecured()
    await settle()

    const text = wrapper.text()
    expect(text).toContain('welcome.encoder_vaapi')
    expect(text).toContain('welcome.gpu_reason_amd')
    expect(text).not.toContain('welcome.gpu_reason_amd_gamescope_vulkan')
    expect(text).not.toContain('welcome.gpu_reason_probe')
    wrapper.unmount()
  })

  it('tells an AMD host on stock Fedora Mesa what is missing and how to fix it', async () => {
    const routes = baseRoutes()
    routes['GET ./api/setup/hardware'] = () => response(200, {
      status: true,
      gpus: [{
        render_node: '/dev/dri/renderD128',
        vendor: 'amd',
        model: 'Navi 31 [Radeon RX 7900 XT/7900 XTX/7900 GRE/7900M]',
        driver: 'amdgpu',
        driver_version: '',
        selected: true,
        vaapi: { driver_loaded: true, driver_vendor: 'Mesa Gallium driver 25.1.9 for AMD Radeon RX 7900 XTX', h264: false, hevc: false, av1: true },
      }],
      build: { cuda: true, vaapi: true },
      encoder: { configured: '', policy: 'amd_established_desktop', planned: 'vaapi', active: '', expected: 'software' },
      encoder_choices: [],
      nvenc_min_driver: '570',
      advice: [
        {
          code: 'amd_vaapi_encode_missing_fedora',
          severity: 'fail',
          render_node: '/dev/dri/renderD128',
          commands: [
            'sudo dnf install https://mirrors.rpmfusion.org/free/fedora/rpmfusion-free-release-$(rpm -E %fedora).noarch.rpm',
            'sudo dnf swap mesa-va-drivers mesa-va-drivers-freeworld',
          ],
          params: {},
        },
        { code: 'vaapi_av1_only', severity: 'info', render_node: '/dev/dri/renderD128', commands: [], params: {} },
        { code: 'encoder_confirmed_at_first_stream', severity: 'info', render_node: '', commands: [], params: {} },
      ],
    })
    routeFetch(routes)
    const wrapper = mountSecured()
    await settle()

    const advice = wrapper.get('[data-advice="amd_vaapi_encode_missing_fedora"]')
    expect(wrapper.get('[data-setup-encoder]').element.open).toBe(true)
    expect(advice.text()).toContain('welcome.gpu_advice_amd_vaapi_encode_missing_fedora')
    expect(advice.get('pre').text()).toBe(
      'sudo dnf install https://mirrors.rpmfusion.org/free/fedora/rpmfusion-free-release-$(rpm -E %fedora).noarch.rpm\n'
      + 'sudo dnf swap mesa-va-drivers mesa-va-drivers-freeworld'
    )
    expect(wrapper.find('[data-advice="vaapi_av1_only"]').exists()).toBe(true)
    expect(wrapper.find('[data-codec="h264"]').text()).toBe('welcome.gpu_codec_no')
    expect(wrapper.find('[data-codec="av1"]').text()).toBe('welcome.gpu_codec_yes')
    expect(wrapper.text()).toContain('welcome.encoder_software')
    expect(wrapper.text()).toContain('welcome.gpu_reason_software')
    expect(wrapper.findAll('#welcomeEncoder option').map(option => option.element.value)).toEqual([''])
    wrapper.unmount()
  })

  it('preselects the current launch mode and saves a new one with the keys Settings writes', async () => {
    const routes = baseRoutes()
    routes['PATCH ./api/config'] = () => response(200, { status: true, configuration_revision: 'r2', restart_required: true })
    routeFetch(routes)
    const wrapper = mountSecured()
    await settle()

    const text = wrapper.text()
    expect(wrapper.get('[aria-current="step"]').text()).toContain('Check This PC')
    expect(text).toContain('welcome.launch_mode_per_game')
    expect(text).toContain('welcome.launch_mode_nvidia_hint')
    const private_stream = wrapper.get('[data-mode="headless_stream"]')
    expect(private_stream.attributes('aria-checked')).toBe('true')
    expect(private_stream.text()).toContain('welcome.launch_mode_recommended')
    expect(private_stream.text()).toContain('welcome.launch_mode_current')
    expect(wrapper.get('[data-mode="gamescope_stream"]').attributes('disabled')).toBeDefined()
    expect(wrapper.get('[data-mode="headless_dongle"]').attributes('disabled')).toBeDefined()
    expect(button(wrapper, 'welcome.launch_mode_save').attributes('disabled')).toBeDefined()

    await wrapper.get('[data-mode="windowed_stream"]').trigger('click')
    await button(wrapper, 'welcome.launch_mode_save').trigger('click')
    await settle()

    const patch = calls().find(call => call.method === 'PATCH' && call.url === './api/config')
    expect(patch.body).toEqual({
      linux_stream_mode: 'windowed_stream',
      linux_private_runtime: 'labwc',
      capture: 'wlr',
      linux_auto_manage_displays: 'disabled',
      headless_swap_mode: '',
      headless_mode: 'enabled',
      linux_use_cage_compositor: 'enabled',
      linux_prefer_gpu_native_capture: 'enabled',
    })
    expect(patch.headers['If-Match']).toBe('"r1"')
    expect(wrapper.text()).toContain('welcome.launch_mode_saved_restart')
    expect(wrapper.get('[data-mode="windowed_stream"]').text()).toContain('welcome.launch_mode_current')

    await reachLast(wrapper)
    expect(wrapper.text()).toContain(english.guided.restart_needed)
    expect(button(wrapper, 'welcome.restart_now')).toBeTruthy()
    wrapper.unmount()
  })

  it.each([
    { name: 'the configured default', port: 47989, tcp: 'HTTP 47989, HTTPS 47984, RTSP 48010', udp: '47998-48000', consolePort: 47990 },
    { name: 'a custom base returned as text', port: '50000', tcp: 'HTTP 50000, HTTPS 49995, RTSP 50021', udp: '50009-50011', consolePort: 50001 },
    { name: 'a missing base', port: undefined, tcp: 'HTTP 47989, HTTPS 47984, RTSP 48010', udp: '47998-48000', consolePort: 47990 },
  ])('renders the client port map for $name without changing settings', async ({ port, tcp, udp, consolePort }) => {
    routeFetch(baseRoutes({ port }))
    const wrapper = mountSecured()
    await settle()

    const card = wrapper.findAll('.surface-subtle').find(candidate => candidate.text().includes('Streaming Ports'))
    expect(card.text()).toContain(`TCP: ${tcp}`)
    expect(card.text()).toContain(`UDP: ${udp} (video, control, audio)`)
    expect(card.text()).toContain(`Web Console (TCP): ${consolePort}`)
    expect(calls().filter(call => call.method === 'PATCH')).toHaveLength(0)
    wrapper.unmount()
  })

  it('withholds port details until the host configuration loads', async () => {
    const routes = baseRoutes({ port: 50000 })
    const configResponse = routes['GET ./api/config']()
    let resolveConfig
    routes['GET ./api/config'] = () => new Promise(resolve => { resolveConfig = resolve })
    routeFetch(routes)
    const wrapper = mountSecured()
    await settle()
    const card = () => wrapper.findAll('.surface-subtle').find(candidate => candidate.text().includes('Streaming Ports'))

    expect(card()).toBeUndefined()
    expect(wrapper.get('[data-setup-checks] [role="status"]').text()).toBe(english.guided.checking)

    resolveConfig(configResponse)
    await settle()

    expect(card().text()).toContain('TCP: HTTP 50000, HTTPS 49995, RTSP 50021')
    expect(card().text()).toContain('UDP: 50009-50011 (video, control, audio)')
    expect(card().text()).toContain('Web Console (TCP): 50001')
    expect(card().text()).not.toContain('47989')
    expect(calls().filter(call => call.method === 'PATCH')).toHaveLength(0)
    wrapper.unmount()
  })

  it('trusts the detected network and a typed one, keeping what was trusted before', async () => {
    const routes = baseRoutes({ trusted_subnets: '["192.168.50.0/24"]', trusted_subnet_auto_pairing: 'disabled' })
    let revision = 1
    routes['PATCH ./api/config'] = () => {
      revision += 1
      return response(200, { status: true, configuration_revision: `r${revision}`, restart_required: false })
    }
    routeFetch(routes)
    const wrapper = mountSecured()
    await settle()

    expect(wrapper.get('[aria-current="step"]').text()).toContain('Check This PC')
    expect(wrapper.text()).toContain('UDP: 47998-48000 (video, control, audio)')
    expect(wrapper.text()).toContain('welcome.network_trusted_warning')
    const detected = wrapper.get('[data-network="10.0.0.0/24"]')
    expect(detected.text()).toContain('welcome.network_on_interface')

    await detected.get('button').trigger('click')
    await settle()
    let patches = calls().filter(call => call.method === 'PATCH' && call.url === './api/config')
    expect(patches).toHaveLength(1)
    expect(patches[0].body).toEqual({
      trusted_subnets: '192.168.50.0/24,10.0.0.0/24',
      trusted_subnet_auto_pairing: 'enabled',
    })
    expect(patches[0].headers['If-Match']).toBe('"r1"')
    expect(wrapper.text()).toContain('welcome.network_trust_saved')
    expect(wrapper.get('[data-network="10.0.0.0/24"] button').text()).toBe('welcome.network_already_trusted')

    await wrapper.get('#welcomeTrustedCidr').setValue('0.0.0.0/0')
    await button(wrapper, 'welcome.network_manual_save').trigger('click')
    await settle()
    expect(wrapper.text()).toContain('welcome.network_manual_too_broad')
    await wrapper.get('#welcomeTrustedCidr').setValue('192.168.7.300/24')
    await button(wrapper, 'welcome.network_manual_save').trigger('click')
    await settle()
    expect(wrapper.text()).toContain('welcome.network_manual_invalid')
    expect(calls().filter(call => call.method === 'PATCH')).toHaveLength(1)

    await wrapper.get('#welcomeTrustedCidr').setValue('172.16.4.20/24')
    await button(wrapper, 'welcome.network_manual_save').trigger('click')
    await settle()
    patches = calls().filter(call => call.method === 'PATCH' && call.url === './api/config')
    expect(patches).toHaveLength(2)
    expect(patches[1].body).toEqual({
      trusted_subnets: '192.168.50.0/24,10.0.0.0/24,172.16.4.0/24',
      trusted_subnet_auto_pairing: 'enabled',
    })
    expect(patches[1].headers['If-Match']).toBe('"r2"')
    expect(wrapper.get('#welcomeTrustedCidr').element.value).toBe('')
    expect(wrapper.text()).not.toContain('welcome.network_manual_invalid')

    // Both saves applied live, so nothing waits for a restart at the end.
    await reachLast(wrapper)
    expect(button(wrapper, 'welcome.restart_now')).toBeFalsy()
    wrapper.unmount()
  })

  it('offers Trusted Pair alongside QR and PIN and only enables it for an explicit network choice', async () => {
    saveSetupProgress('setup-test-host', 'play')
    const routes = baseRoutes({ trusted_subnets: '192.168.50.0/24' })
    routes['PATCH ./api/config'] = () => response(200, {
      status: true, configuration_revision: 'r2', restart_required: false,
    })
    routeFetch(routes)
    const wrapper = mountSecured()
    await settle()

    expect(wrapper.get('[aria-current="step"]').text()).toContain('Choose How to Play')
    expect(wrapper.get('[data-setup-nova]').text()).toMatch(/QR/)
    expect(wrapper.get('[data-setup-moonlight]').text()).toMatch(/PIN/)
    const trustedPair = wrapper.get('[data-setup-trusted]')
    expect(trustedPair.text()).toMatch(/Trusted Pair/)
    expect(trustedPair.attributes('aria-pressed')).toBe('false')
    expect(wrapper.find('[data-trusted-network]').exists()).toBe(false)
    expect(calls().some(call => call.url === './api/setup/networks')).toBe(false)

    await trustedPair.trigger('click')
    await settle()
    expect(trustedPair.attributes('aria-pressed')).toBe('true')
    expect(wrapper.get('[data-trusted-network]').text()).toContain('welcome.network_auto_pairing_off')
    expect(calls().filter(call => call.method !== 'GET')).toEqual([])
    expect(calls().some(call => /\/api\/(otp|pin)$/.test(call.url))).toBe(false)

    const networkButton = wrapper.get('[data-network="10.0.0.0/24"] button')
    await networkButton.trigger('click')
    await settle()
    expect(calls().filter(call => call.method !== 'GET')).toEqual([expect.objectContaining({
      method: 'PATCH', url: './api/config', headers: expect.objectContaining({ 'If-Match': '"r1"' }),
      body: { trusted_subnets: '192.168.50.0/24,10.0.0.0/24', trusted_subnet_auto_pairing: 'enabled' },
    })])
    expect(networkButton.element.disabled).toBe(true)
    expect(wrapper.get('[data-trusted-now]').text()).toContain('welcome.network_trusted_now')
    expect(wrapper.get('[data-trusted-network]').text()).toContain('welcome.network_trusted_ready')

    await wrapper.get('[data-setup-next]').trigger('click')
    await settle()
    expect(wrapper.get('[aria-current="step"]').text()).toContain('Choose What to Play')
    expect(setupProgress('setup-test-host')).toBe('library')
    wrapper.unmount()
  })

  it('can pause without pairing or a plugin and finish on a later visit', async () => {
    routeFetch(baseRoutes())
    const first = mountSecured()
    await settle()
    await first.get('[data-setup-next]').trigger('click')
    await first.get('[data-setup-later]').trigger('click')
    await settle()
    expect(router.push).toHaveBeenCalledWith('/')
    expect(setupProgress('setup-test-host')).toBe('play')
    first.unmount()

    const resumed = mountSecured()
    await settle()
    expect(resumed.get('[aria-current="step"]').text()).toContain('Choose How to Play')
    await resumed.get('[data-setup-next]').trigger('click')
    await settle()
    expect(resumed.get('[data-setup-manual]').text()).toBe('Add a Game Manually')
    expect(resumed.get('[data-setup-source]').text()).toBe('Connect a Game Source')
    expect(resumed.find('[data-setup-desktop]').exists()).toBe(false)
    expect(resumed.get('[data-guided-step="library"]').text()).toContain('Once you pair a device, open Nova or Moonlight and choose what to play from your Library.')
    expect(resumed.get('[data-guided-step="library"]').text()).not.toContain('published Desktop')
    await resumed.get('[data-setup-finish]').trigger('click')
    expect(setupProgress('setup-test-host')).toBe('done')
    // Choose What to Play reads the catalog for suggestions; those reads are POSTs that change nothing.
    const reads = call => call.method === 'GET' || (call.method === 'POST' && call.url === './api/library/catalog' && ['browse', 'inspect'].includes(call.body?.action))
    expect(calls().filter(call => !reads(call))).toEqual([])
    resumed.unmount()
  })
})
