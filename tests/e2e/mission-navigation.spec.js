import { test, expect } from './fixtures/mocked.js'
import { writeFileSync } from 'node:fs'

// Mission Control's recent posters open the Library page of the same saved game, and every page change
// in the console shares one short entrance. Against a mocked host on the real built console, with
// namesakes, keyboard, Back and Forward, rapid navigation, a cancelling guard and reduced motion.
// Each navigation samples the routed page container on every frame, so a blank first frame, a second
// container or a remount shows up as numbers in the attached evidence.

const cover = fill => `<svg xmlns="http://www.w3.org/2000/svg" width="400" height="600"><rect width="400" height="600" fill="${fill}"/></svg>`
const catalog = [
  { uuid: 'harbor', name: 'Harbor Atlas', cmd: 'harbor', source: 'steam', 'last-launched': 1760500000 },
  { uuid: 'twin-a', name: 'Twin Edition', cmd: 'twin-a', 'last-launched': 1760400000 },
  { uuid: 'twin-b', name: 'Twin Edition', cmd: 'twin-b', 'last-launched': 1760300000 },
  { uuid: 'skyline', name: 'Skyline FM', cmd: 'skyline', 'last-launched': 1760200000 },
]
const covers = { 'Harbor Atlas': cover('#2f5d7a'), 'Twin Edition': cover('#7a2f4f'), 'Skyline FM': cover('#4f7a2f') }

async function mockHost(page, { theme = 'polaris' } = {}) {
  await page.addInitScript(skin => {
    localStorage.setItem('polaris-theme', skin)
    window.EventSource = class { constructor() { this.timer = setInterval(() => { this.onopen?.({}); this.onmessage?.({ data: '{"streaming":false}' }) }, 250) } close() { clearInterval(this.timer) } }
  }, theme)
  const host = { writes: [] }
  let config = { status: true, platform: 'linux', version: '1.5.1', sunshine_name: 'Fixture Host', configuration_revision: 'a'.repeat(64),
    linux_stream_mode: 'headless_stream', enable_pairing: 'enabled', enable_discovery: 'enabled', client_settings_restart_fields: ['sunshine_name'] }
  await page.route('**/api/**', async route => {
    const request = route.request(), url = new URL(request.url()), path = url.pathname
    if (path === '/api/apps/launch' && request.method() === 'POST') {
      host.writes.push(`POST ${path} ${request.postDataJSON().uuid}`)
      return route.fulfill({ json: { status: true } })
    }
    if (path === '/api/library/catalog') {
      return route.fulfill({ json: { status: true, revision: 1, packages: [], available: [], order: [], host_api: 12, error: '', repositories: [], connected: [], visibility: [] } })
    }
    if (request.method() !== 'GET') { host.writes.push(`${request.method()} ${path}`); return route.fulfill({ status: 403, json: { status: false } }) }
    if (path === '/api/configLocale') return route.fulfill({ json: { locale: 'en' } })
    if (path === '/api/config') return route.fulfill({ json: config })
    if (path === '/api/settings/metadata') return route.fulfill({ status: 404, json: { status: false } })
    if (path === '/api/apps') return route.fulfill({ json: { status: true, apps: catalog, current_app: '', current_app_available: true, host_name: 'Fixture Host', host_uuid: 'fixture' } })
    if (path === '/api/clients/list') return route.fulfill({ json: { status: true, platform: 'linux', named_certs: [{ uuid: 'device', name: 'Fixture handheld', client_family: 'nova' }] } })
    if (path === '/api/stats/stream') return route.fulfill({ json: { streaming: false } })
    if (path === '/api/multiseat/profiles') return route.fulfill({ json: { enabled: false, available: true, changing: false, failed: false, profiles: [], activity: [] } })
    if (path === '/api/covers/image') {
      const svg = covers[url.searchParams.get('name')]
      return svg ? route.fulfill({ contentType: 'image/svg+xml', body: svg }) : route.fulfill({ status: 404, body: '' })
    }
    if (/\/artwork\//.test(path)) return route.fulfill({ status: 404, body: '' })
    if (path === '/api/logs') return route.fulfill({ body: '' })
    if (path === '/api/ai/history' || path === '/api/ai/cache') return route.fulfill({ json: [] })
    return route.fulfill({ json: { status: true } })
  })
  return host
}

// Watch the routed page container on every frame for 600 ms: how many there are, how visible the
// shown one is, and whether its element changed (a remount).
async function sampleRoute(page) {
  await page.evaluate(() => {
    const started = performance.now(), samples = []
    window.__routeSamples = samples
    const ids = new WeakMap(); let next = 0
    const id = el => { if (!ids.has(el)) ids.set(el, ++next); return ids.get(el) }
    const tick = () => {
      const all = [...document.querySelectorAll('[data-route-stage], .page-enter')]
      const shown = all.at(-1)
      samples.push({ t: Math.round(performance.now() - started), count: all.length, id: shown ? id(shown) : 0,
        opacity: shown ? Number(getComputedStyle(shown).opacity) : 0, animation: shown ? getComputedStyle(shown).animationName : '',
        direction: shown?.dataset.routeDirection || '' })
      if (performance.now() - started < 600) requestAnimationFrame(tick)
    }
    requestAnimationFrame(tick)
  })
}
const routeSamples = page => page.waitForFunction(() => window.__routeSamples?.at(-1)?.t >= 590, null, { timeout: 5000 }).then(() => page.evaluate(() => window.__routeSamples))
async function noSideways(page, label) {
  const [scroll, client] = await page.evaluate(() => [document.documentElement.scrollWidth, document.documentElement.clientWidth])
  expect(scroll, `page overflow ${label}`).toBeLessThanOrEqual(client)
}
const stage = page => page.locator('[data-mission-stage]')

for (const width of [390, 1280]) {
  test(`a recent poster opens that saved game's page, and Back returns to the same poster at ${width}px`, async ({ page }, testInfo) => {
    await page.setViewportSize({ width, height: 900 })
    const host = await mockHost(page)
    const evidence = { width }
    await page.goto('/#/')
    await expect(stage(page)).toHaveAttribute('data-stage-mode', 'idle', { timeout: 15000 })
    const shelf = page.locator('[data-dashboard-play-rail]')
    await expect(shelf.locator('[data-dashboard-launch-app]')).toHaveCount(4)
    await shelf.locator('.mc-film').evaluate(node => node.scrollTo({ left: node.scrollWidth }))
    await page.screenshot({ path: testInfo.outputPath(`mission-shelf-${width}.png`) })
    // The second of two namesakes, by pointer on its poster.
    const poster = page.locator('[data-dashboard-open-app="twin-b"], [data-dashboard-feature-app="twin-b"]')
    await poster.scrollIntoViewIfNeeded()
    await sampleRoute(page)
    await poster.click()
    await page.waitForTimeout(400)
    await page.screenshot({ path: testInfo.outputPath(`poster-click-result-${width}.png`) })
    evidence.afterPosterClick = { url: page.url().replace(/^.*#/, '#'),
      stageTitle: await page.evaluate(() => document.querySelector('[data-dashboard-idle-hero] .mc-stage-title')?.textContent?.trim() || null) }
    evidence.posterNavigation = await routeSamples(page)
    writeFileSync(testInfo.outputPath('navigation-evidence.json'), JSON.stringify(evidence, null, 2))
    await expect(page).toHaveURL(/#\/apps\?game=twin-b$/)
    const game = page.locator('[data-game-page="twin-b"]')
    await expect(game).toBeVisible()
    await expect(game.locator('[data-game-page-title]')).toHaveText('Twin Edition')
    await expect(game.locator('[data-game-page-title]')).toBeFocused()
    await expect(game.locator('[data-game-page-launch]')).toBeVisible()
    const back = game.locator('[data-game-page-back]')
    await expect(back).toHaveText('Back to Mission Control')
    // One page container the whole way, never blank, entering with the shared motion.
    expect(Math.max(...evidence.posterNavigation.map(sample => sample.count))).toBe(1)
    expect(Math.min(...evidence.posterNavigation.map(sample => sample.opacity))).toBeGreaterThanOrEqual(0.39)
    expect(evidence.posterNavigation.some(sample => sample.animation === 'route-enter-forward')).toBe(true)
    expect(new Set(evidence.posterNavigation.map(sample => sample.id)).size).toBeLessThanOrEqual(2)
    await noSideways(page, `game page ${width}`)
    await page.screenshot({ path: testInfo.outputPath(`game-page-from-mission-${width}.png`) })

    // Back by keyboard: Mission Control again, with focus on the same poster.
    await back.focus()
    await page.keyboard.press('Enter')
    await expect(page).toHaveURL(/#\/$/)
    const returned = page.locator('[data-dashboard-open-app="twin-b"]')
    await expect(returned).toBeFocused()
    await expect(returned).toBeInViewport()
    expect(await page.locator('[data-route-stage]').getAttribute('data-route-direction')).toBe('back')
    await page.screenshot({ path: testInfo.outputPath(`returned-to-poster-${width}.png`) })
    // Forward and Back in the browser keep the same pairing.
    await page.goForward()
    await expect(page.locator('[data-game-page="twin-b"]')).toBeVisible()
    await page.goBack()
    await expect(page.locator('[data-dashboard-open-app="twin-b"]')).toBeFocused()

    // The name under a poster opens the same page; the namesake keeps its own.
    await page.locator('[data-dashboard-open-title="twin-a"]').click()
    await expect(page).toHaveURL(/#\/apps\?game=twin-a$/)
    await expect(page.locator('[data-game-page="twin-a"]')).toBeVisible()
    await page.goBack()
    await expect(stage(page)).toHaveAttribute('data-stage-mode', 'idle')
    expect(host.writes).toEqual([])
  })

  test(`Play launches from the shelf by pointer and keyboard and stays on Mission Control at ${width}px`, async ({ page }) => {
    await page.setViewportSize({ width, height: 900 })
    const host = await mockHost(page)
    await page.goto('/#/')
    await expect(stage(page)).toHaveAttribute('data-stage-mode', 'idle', { timeout: 15000 })
    const poster = page.locator('[data-dashboard-open-app="skyline"]')
    await poster.scrollIntoViewIfNeeded()
    await poster.hover()
    const skylinePlay = page.locator('[data-dashboard-launch-app="skyline"]')
    await skylinePlay.click()
    await expect.poll(() => host.writes).toEqual(['POST /api/apps/launch skyline'])
    // Both inputs start a separate launch. Wait for the host status refresh after the pointer launch.
    await expect(skylinePlay).toBeEnabled()
    await expect(page).toHaveURL(/#\/$/)
    // Keyboard: the poster, then Tab to its Play, then Enter.
    await page.locator('[data-dashboard-open-app="harbor"]').focus()
    await page.keyboard.press('Tab')
    await expect(page.locator('[data-dashboard-launch-app="harbor"]')).toBeFocused()
    await page.keyboard.press('Enter')
    await expect.poll(() => host.writes).toEqual(['POST /api/apps/launch skyline', 'POST /api/apps/launch harbor'])
    await expect(page).toHaveURL(/#\/$/)
  })
}

test('the shared entrance across real screens: rapid clicks, live controls, query changes and Back', async ({ page }, testInfo) => {
  await page.setViewportSize({ width: 1280, height: 900 })
  const host = await mockHost(page)
  const evidence = {}
  await page.goto('/#/')
  await expect(stage(page)).toHaveAttribute('data-stage-mode', 'idle', { timeout: 15000 })
  const nav = name => page.locator('#polaris-sidebar').getByRole('link', { name, exact: true })
  // Library, then Doctor & Support before the Library's entrance has finished.
  await sampleRoute(page)
  await nav('Library').click()
  await nav('Doctor & Support').click()
  await expect(page).toHaveURL(/#\/troubleshooting$/)
  evidence.rapid = await routeSamples(page)
  const record = () => writeFileSync(testInfo.outputPath('shared-entrance-evidence.json'), JSON.stringify(evidence, null, 2))
  record()
  expect(Math.max(...evidence.rapid.map(sample => sample.count))).toBe(1)
  expect(Math.min(...evidence.rapid.map(sample => sample.opacity))).toBeGreaterThanOrEqual(0.39)
  expect(evidence.rapid.at(-1)).toMatchObject({ opacity: 1, animation: 'route-enter-forward' })
  await expect(page.locator('[data-route-stage]')).toHaveCount(1)
  // A control on a page that is still entering takes the click.
  await sampleRoute(page)
  await nav('Library').click()
  await page.locator('[data-library-view-tab="sources"]').click({ timeout: 2000 })
  await page.locator('[data-source-browse]').click()
  await expect(page).toHaveURL(/#\/plugins/)
  evidence.liveControl = await routeSamples(page)
  record()
  // A query change on the same page keeps its container: the game page opens in place.
  await nav('Library').click()
  await expect(page.locator('[data-library-uuid]').first()).toBeVisible()
  await page.locator('[data-route-stage]').evaluate(node => { node.dataset.marked = 'library' })
  await page.locator('[data-library-open="harbor"]').click()
  await expect(page.locator('[data-game-page="harbor"]')).toBeVisible()
  await expect(page.locator('[data-route-stage][data-marked="library"]')).toHaveCount(1)
  await expect(page.locator('[data-game-page-back]')).toHaveText('Back to Library')
  await page.locator('[data-game-page-back]').click()
  await expect(page).toHaveURL(/#\/apps$/)
  await expect(page.locator('[data-game-page]')).toHaveCount(0)
  await expect(page.locator('[data-route-stage][data-marked="library"]')).toHaveCount(1)
  // Back to a page enters from the other side.
  await sampleRoute(page)
  await page.goBack()
  await expect(page).toHaveURL(/#\/plugins/)
  evidence.back = await routeSamples(page)
  await expect(page.locator('[data-route-stage]')).toHaveAttribute('data-route-direction', 'back')
  record()
  expect(evidence.back.some(sample => sample.animation === 'route-enter-back' && sample.direction === 'back')).toBe(true)
  expect(host.writes).toEqual([])
})

test('a leave guard that keeps editing leaves the page, its container and the address alone', async ({ page }) => {
  await page.setViewportSize({ width: 1280, height: 900 })
  const host = await mockHost(page)
  await page.goto('/#/config')
  const name = page.locator('#sunshine_name')
  await name.fill('Living Room')
  await page.locator('[data-route-stage]').evaluate(node => { node.dataset.marked = 'settings' })
  await page.locator('#polaris-sidebar').getByRole('link', { name: 'Library', exact: true }).click()
  const dialog = page.getByRole('dialog', { name: 'You Have Unsaved Settings' })
  await expect(dialog).toBeVisible()
  await dialog.locator('[data-unsaved-keep]').click()
  await expect(dialog).toBeHidden()
  await expect(page).toHaveURL(/#\/config$/)
  await expect(page.locator('[data-route-stage][data-marked="settings"]')).toHaveCount(1)
  await expect(name).toHaveValue('Living Room')
  expect(host.writes).toEqual([])
})

for (const width of [390, 1280]) {
  test(`reduced motion shows each page at once and keeps the poster round trip at ${width}px`, async ({ page }, testInfo) => {
    await page.setViewportSize({ width, height: 900 })
    await page.emulateMedia({ reducedMotion: 'reduce' })
    const host = await mockHost(page)
    await page.goto('/#/')
    await expect(stage(page)).toHaveAttribute('data-stage-mode', 'idle', { timeout: 15000 })
    await sampleRoute(page)
    await page.locator('[data-dashboard-open-app="harbor"]').click()
    await expect(page.locator('[data-game-page="harbor"]')).toBeVisible()
    const samples = await routeSamples(page)
    writeFileSync(testInfo.outputPath('reduced-motion-evidence.json'), JSON.stringify(samples, null, 2))
    expect(samples.filter(sample => sample.count).every(sample => sample.animation === 'none')).toBe(true)
    expect(samples.filter(sample => sample.count).every(sample => sample.opacity === 1)).toBe(true)
    await page.goBack()
    await expect(page.locator('[data-dashboard-open-app="harbor"]')).toBeFocused()
    expect(host.writes).toEqual([])
  })
}
