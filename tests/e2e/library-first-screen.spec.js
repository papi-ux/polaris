import { test, expect } from './fixtures/mocked.js'
import { writeFileSync } from 'node:fs'
import { syntheticCollection } from './fixtures/library-collection.js'

// The Library's first screen (approved phone sketch, #739) and removing a game from its editor, on the real
// built console against a scripted host with synthetic games. Every write the page sends is recorded.
// A returning player: 24 games, six of them played recently, so Jump Back In has six covers.
const returning = () => syntheticCollection(24).map((app, k) => k < 6 ? { ...app, 'last-launched': 1763900000 - k * 3600 } : app)
// The packaged Lutris launcher shortcut, as apps.json ships it.
const lutrisShortcut = { uuid: 'c0110000-0000-4000-8000-000000009100', name: 'Lutris', detached: ['setsid lutris'], source: 'lutris', 'launch-as': 'host_default' }

async function mockHost(page, apps, { connected = [], deleteRefusal = '' } = {}) {
  await page.addInitScript(() => {
    localStorage.setItem('polaris-theme', 'polaris')
    window.EventSource = class { close() {} }
  })
  const state = { apps: apps.map(app => ({ ...app })), writes: [] }
  await page.route('**/api/**', async route => {
    const request = route.request(), path = new URL(request.url()).pathname
    const json = body => route.fulfill({ json: body })
    if (path === '/api/configLocale') return json({ locale: 'en' })
    if (path === '/api/config') return json({ status: true, platform: 'linux', version: '1.5.1' })
    if (path === '/api/apps' && request.method() === 'GET') {
      return json({ status: true, apps: state.apps, current_app: '', current_app_available: true, host_name: 'Fixture Host', host_uuid: 'fixture-host' })
    }
    if (path === '/api/apps/delete') {
      const body = request.postDataJSON()
      state.writes.push({ path, body })
      if (deleteRefusal) return json({ status: false, error: deleteRefusal })
      state.apps = state.apps.filter(app => app.uuid !== body.uuid)
      return json({ status: true })
    }
    if (path === '/api/library/catalog' && request.method() === 'POST') {
      const body = request.postDataJSON()
      if (body.action === 'library-sources') return json({ status: true, revision: 3, visibility: [], connected })
      if (body.action === 'rom-folders') return json({ status: true, revision: 3, presets: [], folders: [] })
      if (body.action === 'media') return json({ status: true, media_version: 1, revision: 3, media_revision: 'observed', assets: {}, candidates: {} })
      if (!body.action) return json({ status: true, revision: 3, packages: [], order: [] })
      return route.fulfill({ status: 400, json: { status: false, error: 'unexpected ' + body.action } })
    }
    if (path === '/api/library/catalog') return json({ status: true, revision: 3, packages: [], order: [] })
    const poster = path.match(/^\/api\/apps\/c0110000-0000-4000-8000-(\d{12})\/artwork\/poster$/)
    if (poster) {
      const hue = (Number(poster[1]) * 47) % 360
      return route.fulfill({ contentType: 'image/svg+xml', body: `<svg xmlns="http://www.w3.org/2000/svg" width="300" height="450"><rect width="300" height="450" fill="hsl(${hue} 55% 36%)"/><circle cx="150" cy="190" r="78" fill="hsl(${hue} 70% 72%)" opacity=".55"/></svg>` })
    }
    if (path.startsWith('/api/apps/')) return route.fulfill({ status: 404, body: '' })
    if (request.method() !== 'GET') { state.writes.push({ path, method: request.method() }); return route.fulfill({ status: 409, json: { status: false } }) }
    return json({ status: true, streaming: false })
  })
  return state
}

const shots = process.env.LIBRARY_SHOTS
async function shoot(page, testInfo, name) {
  await page.screenshot({ path: testInfo.outputPath(`${name}.png`) })
  if (shots) await page.screenshot({ path: `${shots}/${name}.png` })
}
async function noSideways(page, label) {
  const [scroll, client] = await page.evaluate(() => [document.documentElement.scrollWidth, document.documentElement.clientWidth])
  expect(scroll, `page overflow ${label}`).toBeLessThanOrEqual(client)
  const main = await page.locator('#polaris-main').evaluate(node => [node.scrollWidth, node.clientWidth])
  expect(main[0], `main overflow ${label}`).toBeLessThanOrEqual(main[1] + 1)
}
// A control a finger can take: at least 44px in both directions.
async function target(locator, label) {
  const box = await locator.boundingBox()
  expect(box, `${label} shown`).not.toBeNull()
  expect(box.height, `${label} height`).toBeGreaterThanOrEqual(43.5)
  expect(box.width, `${label} width`).toBeGreaterThanOrEqual(43.5)
}
const games = page => page.locator('[data-library-body] [data-library-uuid]')

for (const view of [{ width: 390, height: 844 }, { width: 1280, height: 900 }]) {
  test(`a returning Library opens on Add games, Jump Back In and a full first row of games at ${view.width}px`, async ({ page }, testInfo) => {
    await page.setViewportSize(view)
    await page.emulateMedia({ reducedMotion: 'reduce' })
    const host = await mockHost(page, returning())
    await page.goto('/#/apps')
    await expect(games(page)).toHaveCount(24)
    await expect(page.locator('[data-library-shelf] [data-quick-launch-app]')).toHaveCount(6)
    await page.waitForTimeout(300)
    await shoot(page, testInfo, `returning-${view.width}`)
    const evidence = { view }
    // The page's own management rows are gone; Add games sits beside the title.
    const add = page.locator('[data-library-add]')
    await expect(add).toHaveText(/Add games/)
    await expect(add).toHaveAttribute('aria-expanded', 'false')
    await target(add, 'Add games')
    // A phone gives the title's place in that row to the Games and Sources tabs (#758); the top bar names the page.
    await expect(page.getByRole('heading', { level: 1, name: 'Library' })).toHaveCount(1)
    const lead = view.width < 640 ? page.locator('[role="tablist"][aria-label="Library"]') : page.getByRole('heading', { level: 1, name: 'Library' })
    const [title, addBox] = [await lead.boundingBox(), await add.boundingBox()]
    evidence.header = { [view.width < 640 ? 'tabs' : 'title']: title, add: addBox }
    expect(Math.abs((title.y + title.height / 2) - (addBox.y + addBox.height / 2)), 'Add games beside the title').toBeLessThanOrEqual(12)
    await expect(page.locator('[data-library-import-toggle]')).toHaveCount(0)
    // Games: the count, then obvious Search, Filters and View, with Select, Arrange and Artwork as actions.
    await expect(page.locator('#library-collection-heading')).toContainText('Games')
    await expect(page.locator('[data-library-count]')).toHaveText('24')
    for (const [selector, name] of [['[data-library-select-toggle]', 'Select'], ['[data-library-arrange-open]', 'Arrange'],
      ['[data-library-artwork-open]', 'Artwork'], ['[data-library-filters-summary]', 'Filters'], ['[data-library-search]', 'Search']]) {
      await target(page.locator(selector), name)
    }
    if (view.width < 640) {
      await target(page.locator('[data-library-view-toggle]'), 'View')
      await expect(page.locator('[data-library-view-toggle]')).toHaveText(/View/)
    }
    await expect(page.locator('[data-library-search]')).toHaveAttribute('placeholder', 'Search games')
    // The first row: two covers, each with its name and source, inside the first screen.
    const first = await games(page).evaluateAll(nodes => nodes.slice(0, 2).map(node => {
      const box = el => { const r = el.getBoundingClientRect(); return { top: Math.round(r.top), bottom: Math.round(r.bottom), left: Math.round(r.left), width: Math.round(r.width) } }
      return { cover: box(node.querySelector('.library-item-poster')), name: box(node.querySelector('.library-item-title')), source: box(node.querySelector('.library-item-source')) }
    }))
    evidence.firstRow = first
    writeFileSync(testInfo.outputPath('first-screen.json'), JSON.stringify(evidence, null, 2))
    expect(first[0].cover.top, 'two covers share the first row').toBe(first[1].cover.top)
    // The approved phone sketch: the whole first row on a 390x844 first screen. A desktop keeps its filters open.
    if (view.width < 640) for (const card of first) for (const part of ['cover', 'name', 'source']) {
      expect(card[part].bottom, `${part} inside the first screen`).toBeLessThanOrEqual(view.height)
    }
    await noSideways(page, `${view.width}`)
    expect(host.writes).toEqual([])
  })
}

test('Filters follow the viewport until the player opens or closes them', async ({ page }) => {
  await page.setViewportSize({ width: 1280, height: 900 })
  await mockHost(page, returning())
  await page.goto('/#/apps')
  const filters = page.locator('[data-library-filters-summary]')
  await expect(filters).toHaveAttribute('aria-expanded', 'true')
  await page.setViewportSize({ width: 390, height: 844 })
  await expect(filters).toHaveAttribute('aria-expanded', 'false')
  await filters.click()
  await expect(filters).toHaveAttribute('aria-expanded', 'true')
  await page.setViewportSize({ width: 1280, height: 900 })
  await page.setViewportSize({ width: 390, height: 844 })
  await expect(filters).toHaveAttribute('aria-expanded', 'true')
})

test('the phone Library reflows at 200% text and keeps every control reachable', async ({ page }, testInfo) => {
  await page.setViewportSize({ width: 390, height: 844 })
  await page.addInitScript(() => document.addEventListener('DOMContentLoaded', () => { document.documentElement.style.fontSize = '32px' }))
  const host = await mockHost(page, returning())
  await page.goto('/#/apps')
  await expect(games(page)).toHaveCount(24)
  await noSideways(page, '390 at 200% text')
  for (const selector of ['[data-library-add]', '[data-library-search]', '[data-library-filters-summary]', '[data-library-view-toggle]', '[data-library-select-toggle]']) {
    const control = page.locator(selector)
    await control.scrollIntoViewIfNeeded()
    await expect(control).toBeInViewport()
  }
  // One readable column of covers.
  const lefts = await games(page).evaluateAll(nodes => nodes.slice(0, 3).map(node => Math.round(node.getBoundingClientRect().left)))
  expect(new Set(lefts).size).toBe(1)
  await page.locator('#polaris-main').evaluate(node => node.scrollTo(0, 0))
  const titleBox = await page.getByRole('heading', { name: 'Library', level: 1 }).boundingBox()
  expect(titleBox.width).toBeGreaterThan(80)
  expect(titleBox.height).toBeGreaterThan(32)
  await shoot(page, testInfo, 'returning-390-text-200')
  expect(host.writes).toEqual([])
})

for (const width of [390, 1280]) {
  test(`a fresh Library leads with Add games and its three ways in at ${width}px`, async ({ page }, testInfo) => {
    await page.setViewportSize({ width, height: 844 })
    await page.emulateMedia({ reducedMotion: 'reduce' })
    const host = await mockHost(page, [], { connected: [{ id: 'rom-folders', name: 'ROM Folders', digest: 'f'.repeat(64), batch: false }] })
    await page.goto('/#/apps')
    const panel = page.locator('[data-library-add-panel]')
    await expect(panel).toBeVisible()
    await expect(page.locator('[data-library-add]')).toHaveAttribute('aria-expanded', 'true')
    // An empty Library with Add games open shows no second, empty collection, and no cover search.
    await expect(page.locator('[data-library-body]')).toHaveCount(0)
    await expect(page.locator('.library-cover-sweep-summary')).toHaveCount(0)
    const review = panel.locator('[data-library-add-review]')
    await expect(review).toContainText('Review Games')
    await expect(panel).toContainText('ROM Folders')
    // Connect a Source opens the Library's own Sources view (#758).
    await expect(panel.locator('[data-add-source]')).toContainText('Connect a Source')
    await expect(panel.locator('[data-library-add-one]')).toContainText('Add a Game Manually')
    for (const control of [review, panel.locator('[data-add-source]'), panel.locator('[data-library-add-one]')]) await target(control, 'add choice')
    await noSideways(page, `fresh ${width}`)
    await shoot(page, testInfo, `fresh-${width}`)
    // Review Games opens the connected sources' review on this page; nothing is discovered yet.
    await review.click()
    await expect(page.locator('[data-source-choice="rom-folders"]')).toBeVisible()
    await expect(page.locator('#import-source-heading')).toBeFocused()
    // Manual entry opens the editor with nothing saved.
    await page.locator('[data-library-add]').click()
    await panel.locator('[data-library-add-one]').click()
    await expect(page.locator('#appName')).toBeVisible()
    await expect(page.locator('[data-editor-remove]')).toHaveCount(0)
    expect(host.writes).toEqual([])
  })
}

for (const width of [390, 1280]) {
  test(`removing a game happens in Edit, behind its own confirmation, with Cancel first at ${width}px`, async ({ page }, testInfo) => {
    await page.setViewportSize({ width, height: 844 })
    await page.emulateMedia({ reducedMotion: 'reduce' })
    const apps = returning()
    const host = await mockHost(page, apps)
    const victim = apps[7]
    await page.goto(`/#/apps?game=${victim.uuid}`)
    const game = page.locator(`[data-game-page="${victim.uuid}"]`)
    await expect(game).toBeVisible()
    // The game page has no destructive control, and neither does a card's More menu.
    await expect(page.locator('[data-game-page-delete]')).toHaveCount(0)
    await expect(game.getByRole('button', { name: /Delete|Remove/ })).toHaveCount(0)
    await game.locator('[data-game-page-edit]').click()
    const remove = page.locator('[data-editor-remove]')
    await remove.scrollIntoViewIfNeeded()
    await expect(remove.getByRole('heading', { name: 'Remove from Library' })).toBeVisible()
    const del = remove.locator('[data-editor-delete]')
    await expect(del).toHaveText('Delete Game')
    await target(del, 'Delete Game')
    await shoot(page, testInfo, `editor-remove-${width}`)
    await del.click()
    const dialog = page.getByRole('dialog', { name: `Delete ${victim.name}?` })
    await expect(dialog).toBeVisible()
    await expect(dialog).toContainText('stays installed')
    await expect(dialog).toContainText('play history')
    await expect(dialog.locator('[data-confirm-cancel]')).toBeFocused()
    await noSideways(page, `dialog ${width}`)
    await shoot(page, testInfo, `remove-dialog-${width}`)
    // Escape and Cancel keep the game and return focus to Delete Game.
    await page.keyboard.press('Escape')
    await expect(dialog).toBeHidden()
    await expect(del).toBeFocused()
    await del.click()
    await dialog.locator('[data-confirm-cancel]').click()
    await expect(del).toBeFocused()
    expect(host.writes).toEqual([])
    await del.click()
    await dialog.locator('[data-confirm-confirm]').click()
    await expect.poll(() => host.writes).toEqual([{ path: '/api/apps/delete', body: { uuid: victim.uuid, clear_play_history: true } }])
    await expect(dialog).toBeHidden()
    await expect(page.locator('#appName')).toHaveCount(0)
    await expect(page).toHaveURL(/#\/apps$/)
    await expect(games(page)).toHaveCount(23)
    await expect(page.locator(`[data-library-uuid="${victim.uuid}"]`)).toHaveCount(0)
    await expect(page.locator('#library-collection-heading')).toBeFocused()
    await shoot(page, testInfo, `removed-${width}`)
  })
}

test('a launcher shortcut is removed as a shortcut, and a refusal keeps the dialog with its reason', async ({ page }, testInfo) => {
  await page.setViewportSize({ width: 390, height: 844 })
  const host = await mockHost(page, [...returning(), lutrisShortcut], { deleteRefusal: 'Fixture host refuses removal' })
  await page.goto(`/#/apps?game=${lutrisShortcut.uuid}`)
  await page.locator('[data-game-page-edit]').click()
  const del = page.locator('[data-editor-delete]')
  await del.scrollIntoViewIfNeeded()
  await expect(del).toHaveText('Remove Shortcut')
  await del.click()
  const dialog = page.getByRole('dialog', { name: 'Remove the Lutris shortcut?' })
  await expect(dialog).toContainText('Lutris and its games stay installed')
  await dialog.locator('[data-confirm-confirm]').click()
  await expect(dialog).toContainText('Fixture host refuses removal')
  await expect(dialog.locator('[data-confirm-cancel]')).toBeFocused()
  await shoot(page, testInfo, 'remove-shortcut-refused-390')
  expect(host.writes.map(write => write.path)).toEqual(['/api/apps/delete'])
  await dialog.locator('[data-confirm-cancel]').click()
  await expect(page.locator('#appName')).toBeVisible()
})

test('a card keeps Edit, Artwork & Details and Play History in More, and no Delete', async ({ page }) => {
  await page.setViewportSize({ width: 1280, height: 900 })
  const host = await mockHost(page, returning())
  await page.goto('/#/apps')
  const card = games(page).nth(8)
  await card.locator('[data-library-more] > summary').click()
  const menu = card.locator('.library-more-menu')
  await expect(menu.getByRole('button', { name: /^Edit / })).toBeVisible()
  await expect(menu.getByRole('button', { name: /Artwork and Media/ })).toBeVisible()
  await expect(menu.getByRole('button', { name: /Delete|Remove/ })).toHaveCount(0)
  expect(host.writes).toEqual([])
})
