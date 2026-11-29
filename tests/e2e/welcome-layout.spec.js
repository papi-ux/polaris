import { test, expect } from './fixtures/mocked.js'

const viewports = [
  { width: 320, height: 900 },
  { width: 768, height: 1024 },
  { width: 1207, height: 1443 },
  { width: 1280, height: 900 },
  { width: 1440, height: 900 },
  { width: 1920, height: 1080 },
]

// The longest copy each new step can show: an AMD card on stock Fedora Mesa with the fix
// commands, every launch mode, and a detected network.
const hardware = {
  status: true,
  platform: 'linux',
  gpus: [{
    render_node: '/dev/dri/renderD128',
    vendor: 'amd',
    model: 'Navi 31 [Radeon RX 7900 XT/7900 XTX/7900 GRE/7900M]',
    driver: 'amdgpu',
    driver_version: '',
    selected: true,
    vaapi: {
      driver_loaded: true,
      driver_vendor: 'Mesa Gallium driver 25.1.9 for AMD Radeon RX 7900 XTX (radeonsi, navi31, LLVM 20.1.8, DRM 3.61, 6.16.7-200.fc42.x86_64)',
      h264: false,
      hevc: false,
      av1: true,
    },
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
}

const streamModes = ['headless_stream', 'windowed_stream', 'gamescope_stream', 'host_virtual_display', 'desktop_takeover', 'headless_dongle', 'desktop_display']
  .map((value) => ({ value, available: value !== 'desktop_takeover', unavailable_reason: 'Desktop Takeover needs a Hyprland session.' }))


const fixtureByPage = new WeakMap()
const desktop = { uuid: 'published-mirror', name: 'Living Room', 'launch-as': 'desktop_display' }
const namesake = { uuid: 'game', name: 'Desktop', cmd: 'fixture-only', 'launch-as': 'desktop_display' }
test.beforeEach(async ({ page }) => {
  const state = { secured: false, browserBuilt: false, browserEnabled: false, writes: [], host: 'fixture-host', clients: [] }
  fixtureByPage.set(page, state)
  await page.route('**/api/**', async route => {
    const req = route.request(), path = new URL(req.url()).pathname
    // Choose What to Play reads the catalog for suggestions. These reads are POSTs that change nothing; this host found no launcher.
    if (path === '/api/library/catalog' && ['list', 'browse', 'inspect'].includes(req.method() === 'POST' ? req.postDataJSON()?.action : 'list')) {
      return route.fulfill({ json: { status: true, revision: 1, packages: [], available: [], order: [], host_api: 12, error: '', repositories: [], index_sha256: 'c'.repeat(64), repository_error: '' } })
    }
    if (!['GET','HEAD'].includes(req.method())) state.writes.push([req.method(), path])
    if (path === '/api/configLocale') return route.fulfill({ json: { locale: 'en' } })
    if (path === '/api/password') { state.secured = true; return route.fulfill({ json: { status: true } }) }
    if (path === '/api/config') {
      if (!state.secured) return route.fulfill({ status: 302, headers: { location: '/welcome' } })
      if (req.method() === 'PATCH') {
        expect(req.postDataJSON()).toEqual({ browser_streaming: true })
        expect(req.headers()['if-match']).toBe('"fixture-revision"')
        state.browserEnabled = true
        return route.fulfill({ json: { status: true, configuration_revision: 'next', restart_required: false } })
      }
      return route.fulfill({ json: { status: true, configuration_revision: 'fixture-revision', platform: 'linux', encoder: '', enable_pairing: true,
        browser_streaming: state.browserEnabled, linux_stream_mode: 'headless_stream', stream_display_mode_options: streamModes,
        trusted_subnets: '192.168.50.0/24', trusted_subnet_auto_pairing: 'enabled' } })
    }
    if (path === '/api/apps') return route.fulfill({ json: { status: true, platform: 'linux', host_uuid: state.host, apps: [namesake, desktop], env: {}, current_app: '', current_app_available: true } })
    if (path === '/api/clients/list') return route.fulfill({ json: { status: true, named_certs: state.clients } })
    if (path === '/api/setup/hardware') return route.fulfill({ json: hardware })
    if (path === '/api/setup/networks') return route.fulfill({ json: { status: true, supported: true, networks: [{ interface: 'enp5s0', interfaces: ['enp5s0','wlp4s0'], cidr: '192.168.1.0/24', address: '192.168.1.20' }] } })
    if (path === '/api/support/network-path-probe') return route.fulfill({ json: { classification: 'lan' } })
    if (path === '/api/browser-stream/status') return route.fulfill({ json: { build_enabled: state.browserBuilt, config_enabled: state.browserEnabled,
      available: state.browserEnabled, state: state.browserEnabled ? 'ready' : 'disabled', transport: { lan_only: true } } })
    if (path === '/api/pin') return route.fulfill({ json: { status: true, pairings: [] } })
    return route.fulfill({ status: 404, json: { status: false } })
  })
})

async function enterSetup(page) {
  await page.goto('/#/welcome')
  await page.getByLabel('Password', { exact: true }).fill('layout-test-password')
  await page.getByLabel('Confirm Password', { exact: true }).fill('layout-test-password')
  await page.getByRole('button', { name: 'Save Credentials', exact: true }).click()
  await expect(page.locator('[data-guided-step="check"]')).toBeVisible()
}
async function withinViewport(panel, width) {
  const clipped = await panel.locator('summary,input,button,a,img,h1,h2,p,pre').evaluateAll((els, w) =>
    els.filter(el => {
      const box = el.getBoundingClientRect()
      return box.width > 0 && (box.left < -1 || box.right > w + 1 ||
        (!['INPUT','PRE'].includes(el.tagName) && el.scrollWidth > el.clientWidth + 3 && el.clientWidth > 0))
    }).map(el => el.tagName), width)
  expect(clipped, 'visible copy and controls fit; long preformatted advice scrolls inside its box').toEqual([])
}

for (const viewport of viewports) {
  test(`welcome stays readable at ${viewport.width}px`, async ({ page }, testInfo) => {
    await page.setViewportSize(viewport)
    await page.goto('/#/welcome')
    const panel = page.locator('[data-guided-setup]')
    const logo = await panel.getByRole('img', { name: 'Polaris', exact: true }).boundingBox()
    const heading = await panel.getByRole('heading', { level: 1 }).boundingBox()
    expect(logo.width).toBeLessThanOrEqual(240)
    expect(logo.y + logo.height).toBeLessThanOrEqual(heading.y)
    await withinViewport(panel, viewport.width)
    await enterSetup(page)
    await expect(panel.locator('[data-setup-encoder]')).toHaveJSProperty('open', true)
    await expect(panel.locator('[data-setup-encoder-value]')).toContainText(/Software/i)
    for (const check of ['display','network']) {
      const details = panel.locator('[data-setup-' + check + ']')
      if (!await details.evaluate(el => el.open)) await details.locator('summary').click()
    }
    await expect(panel.locator('[data-trusted-network]')).toBeVisible()
    await withinViewport(panel, viewport.width)
    await page.screenshot({ path: testInfo.outputPath('check-this-pc.png'), fullPage: true, animations: 'disabled' })
    await panel.getByRole('button', { name: 'Next', exact: true }).click()
    await expect(panel.getByRole('button', { name: 'Pair Moonlight with a PIN' })).toBeVisible()
    await expect(panel.locator('[data-setup-browser-status]')).toContainText('built without')
    await withinViewport(panel, viewport.width)
    await panel.getByRole('button', { name: 'Next', exact: true }).click()
    await expect(panel.getByRole('link', { name: 'Open Desktop in Library' })).toHaveCount(1)
    await expect(panel.locator('[data-setup-desktop]')).toHaveAttribute('href', /target=published-mirror/)
    await expect(panel.getByRole('link', { name: 'Add a Game Manually' })).toBeVisible()
    await expect(panel.getByRole('button', { name: 'Finish Setup' })).toBeVisible()
    await withinViewport(panel, viewport.width)
    await page.screenshot({ path: testInfo.outputPath('choose-what-to-play.png'), fullPage: true, animations: 'disabled' })
    for (const step of ['play','check']) {
      await panel.getByRole('button', { name: 'Back', exact: true }).click()
      await expect(panel.locator('[data-guided-step="' + step + '"] h2').first()).toBeFocused()
    }
    expect(fixtureByPage.get(page).writes).toEqual([['POST','/api/password']])
  })
}
test('guided action geometry, keyboard pairing choice and progress follow the current step', async ({ page }) => {
  await page.setViewportSize({ width: 390, height: 900 })
  await page.goto('/#/welcome')
  const panel = page.locator('[data-guided-setup]'), progress = panel.getByRole('list', { name: 'Setup Progress' })
  await expect(panel.getByRole('button', { name: 'Save Credentials' })).toHaveCSS('border-top-left-radius', '8px')
  await expect(progress.getByRole('listitem')).toHaveCount(4)
  await expect(progress.locator('[aria-current="step"]')).toContainText('Secure This PC')
  await expect(progress.locator('button,a,[tabindex]')).toHaveCount(0)
  await enterSetup(page)
  await panel.getByRole('button', { name: 'Next' }).click()
  await expect(progress.locator('[aria-current="step"]')).toContainText('Choose How to Play')
  const pin = panel.getByRole('button', { name: 'Pair Moonlight with a PIN' })
  await pin.focus()
  await page.keyboard.press('Space')
  await expect(pin).toBeFocused()
  await expect(pin).toHaveAttribute('aria-pressed','true')
  await expect(panel.getByRole('radiogroup')).toBeVisible()
  await expect(pin).toHaveCSS('border-top-left-radius','8px')
  expect((await pin.boundingBox()).height).toBeGreaterThanOrEqual(44)
  expect(fixtureByPage.get(page).writes).toEqual([['POST','/api/password']])
})
test('a supported LAN browser explicitly enables, opens Browser Stream and spends no Start', async ({ page }) => {
  const state = fixtureByPage.get(page)
  state.browserBuilt = true
  await page.addInitScript(() => {
    // Deterministic capability presentation. No transport or decoder is instantiated.
    for (const key of ['WebTransport','VideoDecoder','AudioDecoder']) if (typeof window[key] !== 'function') {
      Object.defineProperty(window, key, { configurable: true, value: class {} })
    }
  })
  await enterSetup(page)
  await page.getByRole('button', { name: 'Next', exact: true }).click()
  await page.getByRole('button', { name: 'Enable Browser Stream' }).click()
  await page.getByRole('link', { name: 'Open Browser Stream', exact: true }).click()
  await expect(page).toHaveURL(/#\/browser-stream$/)
  await expect(page.getByRole('heading', { name: 'Browser Stream', exact: true }).first()).toBeVisible()
  expect(state.writes).toEqual([['POST','/api/password'],['PATCH','/api/config']])
})

test('Continue Setup survives a pre-pair restart and Finish clears the cue', async ({ page }) => {
  const state = fixtureByPage.get(page)
  await enterSetup(page)
  await page.getByRole('button', { name: 'Next', exact: true }).click()
  await page.getByRole('button', { name: 'Finish Later' }).click()
  await expect(page.locator('[data-continue-setup]')).toBeVisible()
  state.host = 'rotated-before-first-pairing'
  await page.reload()
  await page.locator('[data-continue-setup]').click()
  await expect(page.locator('[data-guided-step="play"]')).toBeVisible()
  await page.getByRole('button', { name: 'Next', exact: true }).click()
  await page.getByRole('button', { name: 'Finish Setup' }).click()
  await expect(page.locator('[data-continue-setup]')).toHaveCount(0)
  state.host = 'later-process'
  await page.reload()
  await expect(page.getByRole('link', { name: 'Open Guided Setup' })).toBeVisible()
  expect(state.writes).toEqual([['POST','/api/password']])
})
