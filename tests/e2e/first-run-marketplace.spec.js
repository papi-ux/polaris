import { test, expect } from './fixtures/mocked.js'

// The first-run Marketplace (#743) on the real built console: a clean host is secured in this tab,
// Guided Setup reaches Choose What to Play, and the Polaris Catalog explains a launcher the host found.
// Nothing installs, grants, discovers or imports until the player presses the control that says so.
const pin = '4'.repeat(64)
const first = fields => ({ api: 4, kind: 'source', publisher: 'Polaris', version: '1.0.0', origin: 'repository', repository_kind: 'polaris',
  compatible: true, trust: 'repository-pinned', ...fields })
const heroic = first({ id: 'heroic-epic', name: 'Heroic', version: '2.0.0', api: 5, stores: ['epic', 'gog', 'amazon', 'sideload'],
  installations: ['native', 'flatpak'], digest: '5'.repeat(64), access: 'Read installed Epic, GOG, Amazon Games and sideloaded game lists in native or Flatpak Heroic.' })
const steam = first({ id: 'steam', name: 'Steam', version: '1.1.0', store: 'steam', installations: ['native'], library_folders: 'player-approved-registered-native',
  digest: 'a'.repeat(64), default_access: 'Read installed app manifests in the default native Steam library.', access: 'Read Steam app manifests in folders you approve.' })
const lutris = first({ id: 'lutris', name: 'Lutris', version: '2.0.0', api: 6, store: 'lutris', installations: ['native', 'flatpak'], digest: '6'.repeat(64),
  access: 'Read installed games in the native or Flatpak Lutris database.' })
const wikimedia = first({ id: 'wikimedia', kind: 'artwork', name: 'Wikidata & Wikimedia Commons', import_source: 'wikimedia', digest: '7'.repeat(64),
  access: 'Search Wikidata and Wikimedia Commons for the game you choose.' })
const offers = [heroic, steam, lutris, wikimedia]
const records = [
  { source_id: 'heroic-epic', record_id: 'gog:harbor', title: 'Harbor Atlas', decision: 'import', review: 'r-harbor', launch: { action: 'heroic', target: 'gog:harbor', installation: 'flatpak' } },
  { source_id: 'heroic-epic', record_id: 'epic:skyline', title: 'Skyline FM', decision: 'import', review: 'r-skyline', launch: { action: 'heroic', target: 'epic:skyline', installation: 'flatpak' } },
]

async function cleanHost(page, { presence = { 'heroic-epic': 'flatpak' }, secured = false } = {}) {
  await page.addInitScript(() => { window.EventSource = class { close() {} } })
  const state = { secured, writes: [], packages: [], revision: 3, apps: [] }
  const listing = () => ({ status: true, revision: state.revision, packages: state.packages.map(p => ({ ...p })), order: [], host_api: 12, error: '', repositories: [] })
  await page.route('**/api/**', async route => {
    const request = route.request(), path = new URL(request.url()).pathname
    if (path === '/api/configLocale') return route.fulfill({ json: { locale: 'en' } })
    if (path === '/api/password') { state.writes.push({ path }); state.secured = true; return route.fulfill({ json: { status: true } }) }
    if (path === '/api/config') {
      if (!state.secured) return route.fulfill({ status: 302, headers: { location: '/welcome' } })
      return route.fulfill({ json: { status: true, configuration_revision: 'fixture', platform: 'linux', version: '1.5.1', enable_pairing: true, sunshine_name: 'Fresh Host' } })
    }
    if (path === '/api/apps') return route.fulfill({ json: { status: true, platform: 'linux', host_uuid: 'fresh-host', apps: state.apps, env: {}, current_app: '', current_app_available: true, desktop_allowed: true } })
    if (path === '/api/clients/list') return route.fulfill({ json: { status: true, named_certs: [] } })
    if (path === '/api/support/network-path-probe') return route.fulfill({ json: { classification: 'lan' } })
    if (path === '/api/browser-stream/status') return route.fulfill({ json: { build_enabled: false } })
    if (path === '/api/library/catalog') {
      const body = request.method() === 'POST' ? request.postDataJSON() : { action: 'list' }
      if (body.action === 'list') return route.fulfill({ json: listing() })
      if (body.action === 'browse') {
        expect(body).toEqual({ action: 'browse', launcher_presence: true })
        return route.fulfill({ json: { ...listing(), index_sha256: pin, repository_error: '',
          available: offers.map(row => presence[row.id] ? { ...row, launcher_presence: presence[row.id] } : { ...row }) } })
      }
      if (body.action === 'inspect') {
        const { launcher_presence: _hint, ...candidate } = offers.find(row => row.id === body.repository)
        return route.fulfill({ json: { status: true, candidate } })
      }
      if (body.action === 'library-sources') {
        const connected = state.packages.filter(p => p.kind === 'source' && p.enabled && p.granted).map(p => ({ id: p.id, name: p.name, digest: p.digest, batch: false }))
        return route.fulfill({ json: { status: true, connected, visibility: [], revision: state.revision } })
      }
      if (body.action === 'discover') return route.fulfill({ json: { status: true, records, input_state: 'available', warnings: [], revision: state.revision } })
      state.writes.push(body)
      if (body.action === 'install') {
        expect(body.revision).toBe(state.revision)
        state.packages.push({ ...offers.find(row => row.id === body.id), installed: true, enabled: true, granted: false, state: 'denied' })
        state.revision++
        return route.fulfill({ json: listing() })
      }
      if (body.action === 'grant') {
        state.packages = state.packages.map(p => p.id === body.id ? { ...p, granted: true, state: 'enabled' } : p)
        state.revision++
        return route.fulfill({ json: listing() })
      }
      if (body.action === 'confirm-import') {
        const row = records.find(item => item.record_id === body.record_id)
        if (!row || body.review !== row.review || body.revision !== state.revision) return route.fulfill({ status: 400, json: { status: false, error: 'Review again.' } })
        const uuid = 'U-' + row.record_id.replace(/\W/g, '-').toUpperCase()
        state.apps.push({ uuid, name: row.title, source: 'catalog', 'catalog-source-id': row.source_id, 'catalog-record-id': row.record_id })
        return route.fulfill({ json: { status: true, uuid, name: row.title } })
      }
      return route.fulfill({ status: 409, json: { status: false, error: 'Fixture host refuses this change' } })
    }
    if (path === '/api/logs') return route.fulfill({ body: '' })
    if (!['GET', 'HEAD'].includes(request.method())) { state.writes.push({ path, method: request.method() }); return route.fulfill({ status: 409, json: { status: false } }) }
    return route.fulfill({ status: 404, json: { status: false } })
  })
  return state
}

async function noSideways(page, width) {
  const [scroll, client] = await page.evaluate(() => [document.documentElement.scrollWidth, document.documentElement.clientWidth])
  expect(scroll, `page overflow at ${width}`).toBeLessThanOrEqual(client)
}
async function reachChooseWhatToPlay(page) {
  await page.goto('/#/welcome')
  await page.getByLabel('Password', { exact: true }).fill('first-run-password')
  await page.getByLabel('Confirm Password', { exact: true }).fill('first-run-password')
  await page.getByRole('button', { name: 'Save Credentials', exact: true }).click()
  await expect(page.locator('[data-guided-step="check"]')).toBeVisible()
  await page.getByRole('button', { name: 'Next', exact: true }).click()
  await expect(page.locator('[data-guided-step="play"]')).toBeVisible()
  await page.getByRole('button', { name: 'Next', exact: true }).click()
  await expect(page.locator('[data-guided-step="library"]')).toBeVisible()
}
const shots = process.env.FIRST_RUN_SHOTS

for (const width of [390, 1280]) {
  test(`a new owner connects the one detected launcher, imports one game and returns to setup at ${width}px`, async ({ page }, testInfo) => {
    await page.setViewportSize({ width, height: 900 })
    await page.emulateMedia({ reducedMotion: 'reduce' })
    const state = await cleanHost(page)
    await reachChooseWhatToPlay(page)
    const step = page.locator('[data-guided-step="library"]')
    const card = step.locator('[data-suggestion="heroic-epic"]')
    await expect(card.locator('[data-suggestion-reason]')).toHaveText('Launcher found on this PC · Flatpak')
    await expect(step.locator('[data-suggestion]')).toHaveCount(1)
    await expect(step.locator('[data-setup-source]')).toHaveText('Browse All Sources')
    await expect(step.locator('[data-setup-manual]')).toBeVisible()
    await expect(page.getByRole('button', { name: 'Finish Setup' })).toBeVisible()
    // The access the button grants is on screen with the button, before it is pressed.
    const connect = card.locator('[data-suggestion-connect]')
    await connect.focus()
    await expect(connect).toBeFocused()
    await expect(card.locator('[data-suggestion-access]')).toBeInViewport()
    await expect(connect).toHaveAccessibleDescription(new RegExp(heroic.access.replace(/[.*+?^${}()|[\]\\]/g, '\\$&')))
    expect((await connect.boundingBox()).height).toBeGreaterThanOrEqual(44)
    await noSideways(page, width)
    if (shots) await page.screenshot({ path: `${shots}/setup-suggestion-${width}.png`, fullPage: true })
    await page.screenshot({ path: testInfo.outputPath(`setup-suggestion-${width}.png`), fullPage: true })
    expect(state.writes).toEqual([{ path: '/api/password' }])

    await page.keyboard.press('Enter')
    const review = step.locator('[data-suggestion-connected="heroic-epic"] [data-suggestion-review]')
    await expect(review).toBeFocused()
    await expect(review).toHaveText('Review Heroic Games')
    expect(state.writes.map(write => write.action || write.path)).toEqual(['/api/password', 'install', 'grant'])
    expect(state.writes[1]).toMatchObject({ id: 'heroic-epic', repository: 'heroic-epic', index_sha256: pin, confirmed: heroic.digest, grant: false })
    if (shots) await page.screenshot({ path: `${shots}/setup-connected-${width}.png`, fullPage: true })

    await page.keyboard.press('Enter')
    await expect(page).toHaveURL(/#\/apps\?setup=review&source=heroic-epic$/)
    const games = page.locator('[data-source-choice="heroic-epic"] [data-review-games="heroic-epic"]')
    await expect(games).toBeFocused()
    await expect(page.locator('[data-source-record]')).toHaveCount(0)
    await page.keyboard.press('Enter')
    await expect(page.locator('[data-source-record]')).toHaveCount(2)
    await page.locator('[data-record-select="gog:harbor"]').check()
    await page.locator('[data-review-confirm-selected]').click()
    await expect(page.locator('[data-review-result]')).toContainText('Imported 1 game.')
    expect(state.writes.filter(write => write.action === 'confirm-import').map(write => write.record_id)).toEqual(['gog:harbor'])
    await noSideways(page, width)
    if (shots) await page.screenshot({ path: `${shots}/library-review-${width}.png`, fullPage: true })

    await page.locator('[data-setup-return]').click()
    await expect(page.locator('[data-guided-step="library"]')).toBeVisible()
    await expect(page.locator('[data-suggestion-connected="heroic-epic"] [data-suggestion-review]')).toHaveAttribute('href', '#/apps?setup=review&source=heroic-epic')
    await expect(page.locator('[data-suggestion-connect]')).toHaveCount(0)
    await expect(step.locator('[data-setup-source]')).toHaveText('Browse All Sources')
    await noSideways(page, width)
    if (shots) await page.screenshot({ path: `${shots}/setup-returned-${width}.png`, fullPage: true })
    await page.getByRole('button', { name: 'Finish Setup' }).click()
    await expect(page).toHaveURL(/#\/$/)
    expect(state.writes.map(write => write.action || write.path)).toEqual(['/api/password', 'install', 'grant', 'confirm-import'])
  })
}

for (const width of [390, 1280]) test(`several launchers in the Marketplace: each explained, Not Now kept, Browse All intact at ${width}px`, async ({ page }) => {
  await page.setViewportSize({ width, height: 900 })
  await page.emulateMedia({ reducedMotion: 'reduce' })
  const state = await cleanHost(page, { secured: true, presence: { steam: 'native', 'heroic-epic': 'flatpak' } })
  await page.goto('/#/plugins?filter=source&from=library')
  const panel = page.locator('[data-first-run-suggestions]')
  await expect(panel.getByRole('heading', { name: 'Suggested for This PC' })).toBeVisible()
  await expect(panel.locator('[data-suggestion-intro]')).toContainText('Polaris found 2 launchers')
  await expect(panel.locator('[data-suggestion]')).toHaveCount(2)
  await expect(panel.locator('[data-suggestion="steam"] [data-suggestion-access]')).toContainText(steam.default_access)
  await expect(page.locator('article[data-plugin="lutris"]')).toBeVisible()
  await expect(page.locator('article[data-plugin="steam"] [data-launcher-presence-mark]')).toHaveText('Launcher found on this PC · Native')
  await noSideways(page, width)
  if (shots) await page.screenshot({ path: `${shots}/marketplace-two-launchers-${width}.png`, fullPage: true })
  await panel.locator('[data-suggestion="steam"] [data-suggestion-dismiss]').focus()
  await page.keyboard.press('Enter')
  await expect(panel.locator('[data-suggestion]')).toHaveCount(1)
  await expect(panel.locator('[data-suggestion="heroic-epic"] [data-suggestion-connect]')).toBeFocused()
  await page.reload()
  await expect(page.locator('[data-first-run-suggestions] [data-suggestion]')).toHaveCount(1)
  await expect(page.locator('article[data-plugin="steam"] [data-launcher-presence-mark]')).toBeVisible()
  expect(state.writes).toEqual([])
})

test('no supported launcher: the general choices lead, and Finish writes nothing to the catalog', async ({ page }) => {
  await page.setViewportSize({ width: 390, height: 900 })
  const state = await cleanHost(page, { presence: {} })
  await reachChooseWhatToPlay(page)
  const step = page.locator('[data-guided-step="library"]')
  await expect(step.locator('[data-setup-source]')).toHaveText('Connect a Game Source')
  await expect(step.locator('[data-first-run-suggestions]')).toHaveCount(0)
  await expect(step.locator('[data-setup-manual]')).toBeVisible()
  await step.locator('[data-setup-source]').click()
  await expect(page).toHaveURL(/#\/plugins\?setup=source$/)
  await expect(page.locator('[data-filter="source"]')).toHaveAttribute('aria-pressed', 'true')
  await expect(page.locator('article[data-plugin="heroic-epic"]')).toBeVisible()
  await expect(page.locator('[data-launcher-presence-mark]')).toHaveCount(0)
  await page.locator('[data-setup-return]').click()
  await page.getByRole('button', { name: 'Finish Setup' }).click()
  expect(state.writes).toEqual([{ path: '/api/password' }])
})

test('the suggestion keeps its controls and focus visible in forced colors at 390px', async ({ page }) => {
  await page.setViewportSize({ width: 390, height: 900 })
  await page.emulateMedia({ forcedColors: 'active', reducedMotion: 'reduce' })
  const state = await cleanHost(page, { secured: true })
  await page.goto('/#/plugins')
  const connect = page.locator('[data-suggestion="heroic-epic"] [data-suggestion-connect]')
  await connect.focus()
  const outline = await connect.evaluate(el => getComputedStyle(el).outlineStyle)
  expect(outline).not.toBe('none')
  await expect(page.locator('[data-suggestion="heroic-epic"] [data-suggestion-access]')).toBeInViewport()
  await noSideways(page, 390)
  if (shots) await page.screenshot({ path: `${shots}/marketplace-forced-390.png`, fullPage: true })
  expect(state.writes).toEqual([])
})
