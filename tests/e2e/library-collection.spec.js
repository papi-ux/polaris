import { test, expect } from './fixtures/mocked.js'
import { collectionUuid, namesakes, recentImport, syntheticCollection } from './fixtures/library-collection.js'

// The Library collection on the real built console against a scripted host with synthetic games only.
// Every write the page sends is recorded: browsing (search, Source, Show, Sort, Layout, Show More) sends
// none; only Arrange for Devices' Save Order and an import's own confirmations do.
async function mockHost(page, apps, { review = null } = {}) {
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
    if (path === '/api/apps/reorder') {
      const { order } = request.postDataJSON()
      state.writes.push({ path, order })
      const position = new Map(order.map((uuid, index) => [uuid, index]))
      state.apps.sort((a, b) => position.get(a.uuid) - position.get(b.uuid))
      return json({ status: true })
    }
    if (path === '/api/library/catalog' && request.method() === 'POST') {
      const body = request.postDataJSON()
      if (body.action === 'library-sources') {
        return json({ status: true, revision: 3, visibility: [],
          connected: review ? [{ id: 'rom-folders', name: 'ROM Folders', digest: 'f'.repeat(64), batch: false }] : [] })
      }
      if (body.action === 'discover' && review) return json({ status: true, revision: 3, input_state: 'available', warnings: [], records: review.records })
      if (['confirm-import', 'link'].includes(body.action) && review) {
        state.writes.push({ path, action: body.action, record: body.record_id })
        const uuid = review.uuidFor[body.record_id]
        if (body.action === 'confirm-import') state.apps.push(review.fresh.find(game => game.uuid === uuid))
        return json({ status: true, uuid, name: state.apps.find(app => app.uuid === uuid).name })
      }
      if (body.action === 'rom-folders') return json({ status: true, revision: 3, presets: [], folders: [] })
      // Artwork / Media reads the game's saved media; nothing is changed in these cases.
      if (body.action === 'media') return json({ status: true, media_version: 1, revision: 3, media_revision: 'observed', assets: {}, candidates: {} })
      if (!body.action) return json({ status: true, revision: 3, packages: [], order: [] })
      return route.fulfill({ status: 400, json: { status: false, error: 'unexpected ' + body.action } })
    }
    const poster = path.match(/^\/api\/apps\/c0110000-0000-4000-8000-(\d{12})\/artwork\/poster$/)
    if (poster && Number(poster[1]) % 3 === 0) {
      const hue = (Number(poster[1]) * 47) % 360
      return route.fulfill({ contentType: 'image/svg+xml', body: `<svg xmlns="http://www.w3.org/2000/svg" width="300" height="450"><defs><linearGradient id="g" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="hsl(${hue} 55% 42%)"/><stop offset="1" stop-color="hsl(${(hue + 60) % 360} 50% 18%)"/></linearGradient></defs><rect width="300" height="450" fill="url(#g)"/><circle cx="150" cy="190" r="78" fill="hsl(${hue} 70% 72%)" opacity=".55"/><rect x="40" y="330" width="220" height="26" rx="6" fill="#fff" opacity=".7"/></svg>` })
    }
    if (path === '/api/apps/artwork' || path.startsWith('/api/apps/')) return route.fulfill({ status: 404, body: '' })
    expect(request.method(), path).toBe('GET')
    return json({ status: true, streaming: false })
  })
  return state
}

const shots = process.env.COLLECTION_SHOTS
async function shoot(page, name) {
  if (shots) await page.screenshot({ path: `${shots}/${name}.png` })
}
async function noSideways(page, label) {
  const [scroll, client] = await page.evaluate(() => [document.documentElement.scrollWidth, document.documentElement.clientWidth])
  expect(scroll, `page overflow ${label}`).toBeLessThanOrEqual(client)
}
const items = page => page.locator('[data-library-body] [data-library-uuid]')
// On a phone the filters start folded behind the Filters button; wider screens show them open.
async function openFilters(page) {
  const toggle = page.locator('[data-library-filters-summary]')
  if (await toggle.getAttribute('aria-expanded') !== 'true') await toggle.click()
  await expect(page.locator('[data-library-filters]')).toBeVisible()
}
// A phone keeps Sort and Grid or List behind View; wider screens show them inline.
async function openView(page) {
  const toggle = page.locator('[data-library-view-toggle]')
  if (await toggle.count() && await toggle.getAttribute('aria-expanded') !== 'true') await toggle.click()
  await expect(page.locator('[data-library-sort]')).toBeVisible()
}

test('Library search shows its prompt and keyboard focus in the active theme', async ({ page }) => {
  await mockHost(page, syntheticCollection(25))
  await page.goto('/#/apps')
  const search = page.getByRole('searchbox', { name: 'Search Library Apps' })
  const field = page.locator('.library-search').filter({ has: search })
  await search.focus()
  await expect(field).toHaveCSS('outline-style', 'solid')
  await expect(field).toHaveCSS('outline-width', '2px')
  const prompt = await search.evaluate(input => {
    const placeholder = getComputedStyle(input, '::placeholder')
    return { color: placeholder.color, text: getComputedStyle(input).color, opacity: placeholder.opacity }
  })
  expect(prompt.color).toBe(prompt.text)
  expect(prompt.opacity).toBe('1')
  await page.emulateMedia({ forcedColors: 'active' })
  await expect(field).toHaveCSS('outline-style', 'solid')
  await expect(search).toBeFocused()
})

for (const width of [390, 1280]) {
  for (const size of [25, 150, 600]) {
    test(`browses a ${size}-game collection by source, sort and window at ${width}px`, async ({ page }) => {
      await page.setViewportSize({ width, height: 900 })
      await page.emulateMedia({ reducedMotion: 'reduce' })
      const apps = size === 25 ? [...syntheticCollection(23), ...namesakes] : syntheticCollection(size)
      const host = await mockHost(page, apps)
      const started = Date.now()
      await page.goto('/#/apps')
      await expect(items(page).first()).toBeVisible()
      const firstPaint = Date.now() - started
      // A fresh collection opens directly on its games.
      await expect(page.locator('.library-quick-launch-rail')).toHaveCount(0)
      await expect(items(page)).toHaveCount(Math.min(size, 60))
      await expect(page.locator('[data-library-summary]')).toHaveText(`${size} games · 7 sources`)
      await noSideways(page, `${size} at ${width}`)
      await shoot(page, `collection-${size}-${width}-grid`)

      const roms = apps.filter(app => app['catalog-source-id'] === 'rom-folders').length
      await openFilters(page)
      const rom = page.locator('[data-library-source="rom-folders"]')
      await expect(rom).toHaveText(`ROM Folders${roms}`)
      await rom.click()
      await expect(rom).toHaveAttribute('aria-pressed', 'true')
      await expect(page.locator('[data-library-filters-active]')).toHaveText('ROM Folders')
      await expect(items(page)).toHaveCount(Math.min(roms, 60))
      await expect(page.locator('[data-library-body] [data-library-source-label]').first()).toHaveText(/^ROM Folders · (SNES|Genesis|Game Boy Advance)$/)
      await page.locator('[data-library-source="all"]').click()

      await openView(page)
      await page.locator('[data-library-sort]').selectOption('source')
      await expect(page.locator('[data-library-group]').first()).toBeVisible()
      await page.locator('[data-library-sort]').selectOption('name')
      await page.locator('[data-library-layout="list"]').click()
      await expect(page.locator('[data-library-layout-items]').first()).toHaveAttribute('data-library-layout-items', 'list')
      // Each list row shows its poster, then the title and source with real width, then its actions.
      const row = items(page).first()
      const [poster, title, launch] = await Promise.all([row.locator('.library-item-poster').boundingBox(),
        row.locator('.library-item-title').boundingBox(), row.locator('.library-item-play').boundingBox()])
      expect(title.width, 'list title width').toBeGreaterThan(80)
      expect(title.x).toBeGreaterThan(poster.x + poster.width - 1)
      if (width >= 1280) expect(launch.x).toBeGreaterThan(title.x + title.width - 1)
      else expect(launch.y).toBeGreaterThan(title.y)
      await noSideways(page, `${size} list at ${width}`)
      await shoot(page, `collection-${size}-${width}-list`)

      if (size > 60) {
        await expect(page.locator('[data-library-shown]')).toHaveText(`Showing 60 of ${size}`)
        await page.locator('[data-library-show-more]').click()
        await expect(items(page)).toHaveCount(120)
        const before = Date.now()
        await page.locator('[data-library-show-all]').click()
        await expect(items(page)).toHaveCount(size)
        const allPaint = Date.now() - before
        await items(page).last().scrollIntoViewIfNeeded()
        await noSideways(page, `${size} all at ${width}`)
        test.info().annotations.push({ type: 'timing', description: JSON.stringify({ size, width, firstPaint, allPaint }) })
        expect(allPaint, 'rendering every game').toBeLessThan(5000)
      }
      expect(firstPaint, 'first collection paint').toBeLessThan(5000)
      // Browsing never writes: the published order and every saved game are as they were.
      expect(host.writes).toEqual([])
    })
  }

  test(`puts the first game on the first screen and keeps the header actions whole at ${width}px`, async ({ page }) => {
    const height = width === 390 ? 844 : 900
    await page.setViewportSize({ width, height })
    await page.emulateMedia({ reducedMotion: 'reduce' })
    await mockHost(page, syntheticCollection(150))
    await page.goto('/#/apps')
    const first = items(page).first()
    await expect(first).toBeVisible()
    const poster = await first.locator('.library-item-poster').boundingBox()
    // The first saved game's cover starts well inside the first screen, without scrolling.
    expect(await page.evaluate(() => document.querySelector('main')?.scrollTop || window.scrollY)).toBe(0)
    expect(poster.y + 120, 'first cover on the first screen').toBeLessThan(height)
    // On phones the navigation and Add games share a row. Desktop keeps its tabs below the title.
    const actions = page.locator('.library-page-header').locator('button, a:not([data-tab-docs-link])')
    const boxes = await actions.evaluateAll(nodes => nodes.map(node => { const r = node.getBoundingClientRect(); return { y: r.y, h: r.height, text: node.textContent.trim() } }))
    expect(boxes.map(box => box.text)).toEqual(width === 390 ? ['Games', 'Sources', 'Add games'] : ['Add games'])
    for (const box of boxes) {
      expect(box.h, `${box.text} target height`).toBeGreaterThanOrEqual(43.5)
      expect(box.h, `${box.text} label on one line`).toBeLessThan(56)
    }
    // The guide sits beside the Library title instead of taking its own row, and keeps its name.
    const lead = width === 390 ? page.getByRole('tablist', { name: 'Library' }) : page.getByRole('heading', { name: 'Library', exact: true })
    const [guide, header] = await Promise.all([page.locator('[data-tab-docs-link]').boundingBox(), lead.boundingBox()])
    expect(Math.abs(guide.y - header.y), 'guide beside the Library navigation or title').toBeLessThan(header.height)
    await expect(page.locator('[data-tab-docs-link]')).toHaveAccessibleName('Library and App Editor Guide')
    await expect(page.locator('[data-library-artwork-open]')).toBeInViewport()
    await noSideways(page, `first screen at ${width}`)
    await shoot(page, `first-screen-${width}x${height}`)
  })

  test(`opens a game's page from its card and returns to the same card at ${width}px`, async ({ page }) => {
    await page.setViewportSize({ width, height: 900 })
    await page.emulateMedia({ reducedMotion: 'reduce' })
    const host = await mockHost(page, syntheticCollection(150))
    await page.goto('/#/apps')
    const play = page.locator(`[data-library-launch="${collectionUuid(5)}"]`)
    await expect(play).toHaveAttribute('aria-label', 'Launch Synthetic Game 005')
    const target = await play.boundingBox()
    expect(target.width, 'play target').toBeGreaterThanOrEqual(43.5)
    expect(target.height, 'play target').toBeGreaterThanOrEqual(43.5)
    const title = page.locator(`[data-library-open="${collectionUuid(5)}"]`)
    await title.focus()
    await page.keyboard.press('Enter')
    const heading = page.locator('[data-game-page-title]')
    await expect(heading).toBeFocused()
    await expect(heading).toHaveText('Synthetic Game 005')
    await expect(page.locator('[data-game-page-source]')).toHaveText('Eden · Switch')
    const launch = await page.locator('[data-game-page-launch]').boundingBox()
    expect(launch.height, 'launch target').toBeGreaterThanOrEqual(43.5)
    // The cover sits beside the name and Launch on the first row, also on a phone; facts do not repeat the source.
    const [cover, name] = await Promise.all([page.locator('.library-game-cover').boundingBox(), heading.boundingBox()])
    expect(cover.x + cover.width, 'cover beside the title').toBeLessThanOrEqual(name.x + 1)
    expect(launch.y, 'Launch in the first row').toBeLessThan(cover.y + cover.height)
    await expect(page.locator('[data-game-page-facts]')).not.toContainText('Eden')
    await expect(page.locator('[data-library-body]')).toBeHidden()
    await noSideways(page, `game page at ${width}`)
    await shoot(page, `game-page-${width}`)
    // The page has its own address; Back to Library steps back to the same card.
    expect(new URL(page.url()).hash).toBe(`#/apps?game=${collectionUuid(5)}`)
    await page.locator('[data-game-page-back]').click()
    await expect(title).toBeFocused()
    await expect(title).toBeInViewport()
    expect(new URL(page.url()).hash).toBe('#/apps')
    // A tap on the cover opens the page too, and the browser's Back and Forward and a reload follow it.
    await page.locator(`[data-library-uuid="${collectionUuid(7)}"] .library-item-poster`).click()
    await expect(heading).toHaveText('Synthetic Game 007')
    await page.goBack()
    await expect(page.locator(`[data-library-open="${collectionUuid(7)}"]`)).toBeFocused()
    await page.goForward()
    await expect(page.locator('[data-game-page-title]')).toHaveText('Synthetic Game 007')
    await page.reload()
    await expect(page.locator('[data-game-page-title]')).toHaveText('Synthetic Game 007')
    expect(host.writes).toEqual([])
  })

  test(`returns from a direct game link to its card past the rendered window, and from Artwork to the game at ${width}px`, async ({ page }) => {
    await page.setViewportSize({ width, height: 900 })
    await page.emulateMedia({ reducedMotion: 'reduce' })
    await mockHost(page, syntheticCollection(600))
    await page.goto('/#/apps?game=' + collectionUuid(591))
    await expect(page.locator('[data-game-page-title]')).toHaveText('Synthetic Game 591')
    await expect(page.locator('.library-game-cover img')).toBeVisible()
    await shoot(page, `game-page-cover-${width}`)
    await page.locator('[data-game-page-back]').click()
    const card = page.locator(`[data-library-open="${collectionUuid(591)}"]`)
    await expect(card).toBeFocused()
    await expect(card).toBeInViewport()
    expect(new URL(page.url()).hash).toBe('#/apps')
    // Coming back from the Marketplace key form: the game's address plus its artwork role.
    await page.goto(`/#/apps?game=${collectionUuid(12)}&media=${collectionUuid(12)}&role=hero`)
    await expect(page.locator('[data-game-media]')).toHaveAttribute('data-game-media', collectionUuid(12))
    await page.locator('[data-media-back]').click()
    await expect(page.locator('[data-game-page-artwork]')).toBeFocused()
    expect(new URL(page.url()).hash).toBe(`#/apps?game=${collectionUuid(12)}`)
  })

  test(`arranges client order by keyboard, cancels and saves at ${width}px`, async ({ page }) => {
    await page.setViewportSize({ width, height: 900 })
    await page.emulateMedia({ reducedMotion: 'reduce' })
    const apps = syntheticCollection(150)
    const host = await mockHost(page, apps)
    await page.goto('/#/apps')
    await expect(items(page).first()).toBeVisible()
    await page.locator('[data-library-arrange-open]').focus()
    await page.keyboard.press('Enter')
    await expect(page.locator('#library-arrange-heading')).toBeFocused()
    const top = page.locator(`[data-move-top="${collectionUuid(150)}"]`)
    await top.focus()
    await page.keyboard.press('Enter')
    const order = () => page.locator('[data-library-arrange] li[data-library-app]').evaluateAll(rows => rows.map(row => row.dataset.libraryApp).filter(Boolean))
    await expect.poll(async () => (await order())[0]).toBe(collectionUuid(150))
    // Focus stays on the moved game's row.
    expect(await page.evaluate(() => document.activeElement.closest('[data-library-app]')?.dataset.libraryApp)).toBe(collectionUuid(150))
    await expect(page.locator('[data-reorder-status]')).toHaveText('Synthetic Game 150 moved to position 1 of 150. Save order to apply.')
    await noSideways(page, `arrange at ${width}`)
    await shoot(page, `arrange-${width}`)
    await page.locator('[data-arrange-cancel]').click()
    await expect(page.locator('[data-library-arrange-open]')).toBeFocused()
    expect(host.writes).toEqual([])

    await page.locator('[data-library-arrange-open]').click()
    await page.locator(`[data-move-down="${collectionUuid(1)}"]`).focus()
    await page.keyboard.press('Enter')
    await page.locator('[data-arrange-save]').click()
    await expect(page.locator('[data-library-arrange]')).toHaveCount(0)
    expect(host.writes).toHaveLength(1)
    expect(host.writes[0].order.slice(0, 2)).toEqual([collectionUuid(2), collectionUuid(1)])
    await expect(page.locator('[data-library-arrange-open]')).toBeFocused()
  })

  test(`tells same-titled games apart and selects each on its own at ${width}px`, async ({ page }) => {
    await page.setViewportSize({ width, height: 900 })
    await mockHost(page, [...syntheticCollection(10), ...namesakes])
    await page.goto('/#/apps')
    await page.locator('[data-library-search]').fill('Namesake')
    await expect(items(page)).toHaveCount(2)
    await expect(page.locator(`[data-library-source-label="${namesakes[0].uuid}"]`)).toHaveText('ROM Folders · SNES')
    await expect(page.locator(`[data-library-source-label="${namesakes[1].uuid}"]`)).toHaveText('Heroic · PC')
    const select = page.locator('[data-library-select-toggle]')
    await expect(select).toHaveText(width === 390 ? 'Select' : 'Select Games', { useInnerText: true })
    await select.click()
    await expect(select).toHaveText(width === 390 ? 'Done' : 'Done Selecting', { useInnerText: true })
    await page.getByRole('checkbox', { name: 'Select Namesake Quest (Heroic · PC)' }).check()
    await expect(page.locator(`[data-library-select="${namesakes[0].uuid}"]`)).not.toBeChecked()
    await expect(page.locator('[data-library-selection-count]')).toHaveText('1 selected')
    await page.locator('[data-library-selection-artwork]').click()
    await expect(page.locator('[data-library-bulk-host]')).toBeVisible()
    const scope = await page.evaluate(() => sessionStorage.getItem('polaris-library-scope:fixture-host'))
    expect(JSON.parse(scope)).toMatchObject({ scope: 'selected', selectedIds: [namesakes[1].uuid], bulk: true })
    expect(scope).not.toContain('Namesake')
  })

  test(`continues a 15-game import into artwork and details at ${width}px`, async ({ page }) => {
    await page.setViewportSize({ width, height: 900 })
    await page.emulateMedia({ reducedMotion: 'reduce' })
    const base = syntheticCollection(150)
    const review = recentImport(base)
    const host = await mockHost(page, base, { review })
    await page.goto('/#/apps?import=review&source=rom-folders')
    await page.locator('[data-review-games="rom-folders"]').click()
    await page.locator('[data-review-select-all]').click()
    await page.locator('[data-review-confirm-selected]').click()
    const next = page.locator('[data-review-artwork]')
    await expect(next).toHaveText('Import Artwork & Details for These 15 Games')
    expect(host.writes.filter(write => write.action === 'confirm-import')).toHaveLength(12)
    expect(host.writes.filter(write => write.action === 'link')).toHaveLength(3)
    const panel = page.locator('[data-library-last-import]')
    await expect(panel.locator('h2')).toHaveText('15 Games Imported')
    await expect(page.locator('[data-library-last-import-copy]')).toHaveText('12 new, 3 already in your Library and now linked to the source.')
    await page.locator('[data-library-last-import-show]').click()
    await expect(items(page)).toHaveCount(15)
    await noSideways(page, `last import at ${width}`)
    await shoot(page, `last-import-${width}`)
    await next.click()
    await expect(page.locator('[data-library-bulk-host]')).toBeVisible()
    const scope = JSON.parse(await page.evaluate(() => sessionStorage.getItem('polaris-library-scope:fixture-host')))
    expect(scope).toMatchObject({ scope: 'last', bulk: true, lastImport: review.saved.map(entry => entry.uuid),
      lastImportNew: review.fresh.map(game => game.uuid) })
    expect(JSON.stringify(scope)).not.toMatch(/Imported Edition|Synthetic Game/)
  })

  test(`opens the artwork review from a Marketplace provider at ${width}px`, async ({ page }) => {
    await page.setViewportSize({ width, height: 900 })
    await mockHost(page, syntheticCollection(25))
    await page.goto('/#/apps?artworkSource=libretro-artwork')
    await expect(page.locator('[data-library-bulk-host]')).toBeVisible()
    await expect(page.locator('[data-library-body]')).toBeHidden()
  })

  test(`opens Library by Source grouped with the Source filter focused at ${width}px`, async ({ page }) => {
    await page.setViewportSize({ width, height: 900 })
    await mockHost(page, syntheticCollection(25))
    await page.goto('/#/apps?group=source')
    await expect(page.locator('[data-library-filters-summary]')).toHaveAttribute('aria-expanded', 'true')
    await expect(page.locator('[data-library-filters]')).toBeVisible()
    await expect(page.locator('[data-library-source-filter]')).toBeFocused()
    await expect(page.locator('[data-library-group]')).toHaveCount(9)
    await noSideways(page, `grouped at ${width}`)
    await shoot(page, `grouped-${width}`)
  })
}

test('keeps two equal grid columns down to a 320px phone', async ({ page }) => {
  await page.setViewportSize({ width: 320, height: 700 })
  await page.emulateMedia({ reducedMotion: 'reduce' })
  await mockHost(page, syntheticCollection(25))
  await page.goto('/#/apps')
  await expect(items(page).first()).toBeVisible()
  const [first, second] = await Promise.all([items(page).nth(0).boundingBox(), items(page).nth(1).boundingBox()])
  expect(Math.abs(first.y - second.y), 'two columns').toBeLessThan(2)
  expect(Math.abs(first.width - second.width), 'equal columns').toBeLessThan(2)
  await noSideways(page, 'grid at 320')
  await shoot(page, 'collection-320')
})
