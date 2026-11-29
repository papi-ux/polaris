import { test, expect } from './fixtures/mocked.js'
import { artCollection, artFor, artGames } from './fixtures/library-art.js'
import { collectionUuid } from './fixtures/library-collection.js'

// Jump Back In as a shelf of covers on the real built console, against a scripted host with synthetic,
// fictional artwork. Browsing writes nothing; only a confirmed Stop closes the running game.
const [neon, lantern, quiet, harbor, untitled] = artGames
const broken = collectionUuid(1)

// One returning game: Neon Drift was played from this host.
const oneReturning = () => artCollection()
// Several: one running, one pinned in this browser, a saved favorite, two played and one that needs a fix.
function severalReturning() {
  return artCollection().map(app => {
    if (app.uuid === lantern.uuid) return { ...app, 'last-launched': 1779000000 }
    if (app.uuid === harbor.uuid) return { ...app, favorite: true }
    if (app.uuid === untitled.uuid) return { ...app, 'last-launched': 1778000000 }
    if (app.uuid === broken) {
      const relay = { ...app, name: 'Relay Without A Command', 'last-launched': 1777000000 }
      delete relay.cmd
      return relay
    }
    return app
  })
}
const freshCollection = () => artCollection().map(app => {
  const fresh = { ...app }
  delete fresh['last-launched']
  return fresh
})

async function mockHost(page, { apps, currentApp = '', pins = [] } = {}) {
  await page.addInitScript(saved => {
    localStorage.setItem('polaris-theme', 'polaris')
    if (saved.length) localStorage.setItem('polaris.library-pins.v1.host.fixture-host', JSON.stringify(saved))
    window.EventSource = class { close() {} }
  }, pins)
  const state = { apps, currentApp, writes: [] }
  await page.route('**/api/**', async route => {
    const request = route.request(), path = new URL(request.url()).pathname
    const json = body => route.fulfill({ json: body })
    if (request.method() !== 'GET' && !(path === '/api/library/catalog' && ['library-sources', 'media'].includes(request.postDataJSON()?.action))) {
      state.writes.push(path)
    }
    if (path === '/api/configLocale') return json({ locale: 'en' })
    if (path === '/api/config') return json({ status: true, platform: 'linux', version: '1.5.1' })
    if (path === '/api/apps' && request.method() === 'GET') {
      return json({ status: true, apps: state.apps, current_app: state.currentApp, current_app_available: true, host_name: 'Fixture Host', host_uuid: 'fixture-host' })
    }
    if (path === '/api/apps/close' && request.method() === 'POST') { state.currentApp = ''; return json({ status: true }) }
    const art = path.match(/^\/api\/apps\/([0-9a-f-]{36})\/artwork\/(poster|hero|logo|icon)$/)
    if (art) {
      const svg = artFor(art[1], art[2])
      return svg ? route.fulfill({ contentType: 'image/svg+xml', body: svg }) : route.fulfill({ status: 404, body: '' })
    }
    if (path === '/api/library/catalog') return json({ status: true, revision: 3, packages: [], order: [], connected: [], visibility: [] })
    expect(request.method(), path).toBe('GET')
    return json({ status: true, streaming: false })
  })
  return state
}

const shots = process.env.DESIGN_SHOTS
async function shoot(page, name) {
  if (shots) await page.screenshot({ path: `${shots}/${name}.png` })
}
async function noSideways(page, label) {
  const [scroll, client] = await page.evaluate(() => [document.documentElement.scrollWidth, document.documentElement.clientWidth])
  expect(scroll, `page overflow ${label}`).toBeLessThanOrEqual(client)
}
const shelf = page => page.locator('[data-library-shelf]')
const tile = (page, uuid) => page.locator(`[data-quick-launch-app="${uuid}"]`)
// The collection itself starts on the first screen: its heading and at least 40px of its first cover.
async function collectionOnFirstScreen(page, height) {
  await expect(page.locator('#library-collection-heading')).toBeInViewport()
  const first = page.locator('[data-library-body] .library-item-poster').first()
  await expect(first).toBeInViewport()
  const cover = await first.boundingBox()
  expect(cover.y, 'first collection cover starts on the first screen').toBeLessThan(height - 40)
  return cover.y
}
// A tap anywhere on a shelf cover lands on that game's title button (its hit area), except Play's corner.
async function coverHitsTitle(page, uuid) {
  const box = await tile(page, uuid).locator('.library-shelf-cover').boundingBox()
  const hit = await page.evaluate(([x, y]) => document.elementFromPoint(x, y)?.closest('[data-quick-open]')?.getAttribute('data-quick-open') || '',
    [box.x + box.width / 2, box.y + box.height / 3])
  expect(hit).toBe(uuid)
  return box
}

const viewports = [
  { name: 'phone', width: 390, height: 844, touch: true },
  { name: 'desktop', width: 1280, height: 900, touch: false },
]

for (const view of viewports) {
  test.describe(`${view.name} ${view.width}px`, () => {
    test('identifies a game directly on its missing poster before focus', async ({ page }) => {
      const names = ['Longshot', 'The Clockmaker’s Last Expedition', '月影の冒険']
      const apps = names.map((name, i) => ({
        uuid: collectionUuid(8000 + i), name, cmd: 'fixture-game', 'last-launched': 1780000000 - i,
      }))
      const host = await mockHost(page, { apps })
      await page.goto('/#/apps')
      for (const app of apps) {
        const covers = [
          tile(page, app.uuid),
          page.locator(`[data-library-uuid="${app.uuid}"]`),
        ]
        for (const cover of covers) {
          const fallback = cover.locator('[data-poster-fallback]')
          await expect(fallback).toBeVisible()
          await expect(fallback).toHaveText(app.name)
          const fits = await fallback.evaluate(node => {
            const range = document.createRange()
            range.selectNodeContents(node.querySelector('[data-poster-title]'))
            const box = node.getBoundingClientRect()
            const play = node.closest('[data-quick-launch-app]')?.querySelector('[data-quick-launch]')?.getBoundingClientRect()
            return Array.from(range.getClientRects()).every(line =>
              line.left >= box.left - 1 && line.right <= box.right + 1 &&
              line.top >= box.top - 1 && line.bottom <= box.bottom + 1 &&
              (!play || line.bottom <= play.top || line.right <= play.left))
          })
          expect(fits, app.name).toBe(true)
        }
      }
      expect(host.writes).toEqual([])
    })

    test.use({ viewport: { width: view.width, height: view.height }, hasTouch: view.touch, isMobile: view.touch })

    test('one returning game is one quiet cover, and the collection starts on the first screen', async ({ page }) => {
      await page.emulateMedia({ reducedMotion: 'reduce' })
      const host = await mockHost(page, { apps: oneReturning() })
      await page.goto('/#/apps')
      await expect(shelf(page).getByRole('heading', { level: 2, name: 'Jump Back In' })).toBeVisible()
      await expect(page.locator('[data-quick-launch-app]')).toHaveCount(1)
      const card = tile(page, neon.uuid)
      await expect(card.locator('.library-shelf-cover img.is-loaded')).toBeVisible()
      // No kicker, explanation, counts, chips or second button: a title, one status line and one action.
      await expect(shelf(page)).not.toContainText(/Quick Launch|ready to launch|shown/)
      await expect(card.locator('[data-quick-open]')).toHaveText('Neon Drift')
      // The reason is the status line; the source is read out with it, and shown beside it from 48rem.
      const meta = card.locator('[data-quick-status]')
      await expect(meta).toHaveText(/^Recent\s*Steam$/)
      await expect(meta).toHaveAttribute('title', 'Recent · Steam')
      const [metaScroll, metaClient] = await meta.evaluate(node => [node.scrollWidth, node.clientWidth])
      expect(metaScroll, 'status line is not cut off').toBeLessThanOrEqual(metaClient + 1)
      const source = await card.locator('.library-shelf-source').boundingBox()
      if (view.touch) expect(source.width).toBeLessThanOrEqual(1)
      else expect(source.width).toBeGreaterThan(20)
      await expect(card.locator('a, button')).toHaveCount(2)
      const [cover, play] = await Promise.all([card.locator('.library-shelf-cover').boundingBox(), card.locator('[data-quick-launch]').boundingBox()])
      expect(Math.abs(play.x + play.width - (cover.x + cover.width))).toBeLessThanOrEqual(1)
      expect(Math.abs(play.y + play.height - (cover.y + cover.height))).toBeLessThanOrEqual(1)
      expect(play.width).toBeGreaterThanOrEqual(43.5)
      expect(await card.locator('[data-quick-launch]').evaluate(node => getComputedStyle(node).opacity)).toBe('1')
      await expect(card.locator('[data-quick-launch]')).toHaveAccessibleName('Launch Neon Drift')
      await coverHitsTitle(page, neon.uuid)
      const coverTop = await collectionOnFirstScreen(page, view.height)
      test.info().annotations.push({ type: 'first collection cover y', description: String(coverTop) })
      await noSideways(page, 'one returning')
      await shoot(page, `jump-back-in-one-${view.name}-${view.width}`)
      expect(host.writes).toEqual([])
    })

    test('several returning games share one scrolling row, in the shelf order, with Live, Pinned and Needs Fix', async ({ page }) => {
      await page.emulateMedia({ reducedMotion: 'reduce' })
      const host = await mockHost(page, { apps: severalReturning(), currentApp: lantern.uuid, pins: [quiet.uuid] })
      await page.goto('/#/apps')
      await expect(page.locator('[data-quick-launch-app]')).toHaveCount(6)
      const order = await page.locator('[data-quick-launch-app]').evaluateAll(nodes => nodes.map(node => node.getAttribute('data-quick-launch-app')))
      expect(order).toEqual([lantern.uuid, quiet.uuid, harbor.uuid, neon.uuid, untitled.uuid, broken])
      const reason = uuid => tile(page, uuid).locator('[data-quick-status] span').first()
      await expect(reason(lantern.uuid)).toHaveText('Live')
      await expect(reason(quiet.uuid)).toHaveText('Pinned')
      await expect(reason(harbor.uuid)).toHaveText('Favorite')
      await expect(reason(broken)).toHaveText('Needs Fix')
      for (const uuid of order) {
        const [scroll, client] = await reason(uuid).evaluate(node => [node.scrollWidth, node.parentElement.clientWidth])
        expect(scroll, `reason for ${uuid} fits its tile`).toBeLessThanOrEqual(client + 1)
      }
      await expect(page.locator('[data-pin-scope]')).toHaveText('Pins stay in this browser.')
      await expect(tile(page, lantern.uuid).locator('[data-quick-stop]')).toHaveAccessibleName('Stop Stream for Lantern Keep')
      await expect(tile(page, broken).locator('[data-quick-fix]')).toHaveAccessibleName('Fix Entry for Relay Without A Command')
      // A game without art keeps its title-coloured cover; the row scrolls sideways, the page never does.
      await expect(tile(page, untitled.uuid).locator('[data-poster-image]')).toBeVisible()
      const row = await shelf(page).locator('.library-shelf').evaluate(node => [node.scrollWidth, node.clientWidth])
      if (view.touch) expect(row[0]).toBeGreaterThan(row[1])
      const coverTop = await collectionOnFirstScreen(page, view.height)
      test.info().annotations.push({ type: 'first collection cover y', description: String(coverTop) })
      await noSideways(page, 'several returning')
      await shoot(page, `jump-back-in-several-${view.name}-${view.width}`)
      expect(host.writes).toEqual([])

      // Stop asks once in place, then closes the running game.
      const stop = tile(page, lantern.uuid).locator('[data-quick-stop]')
      await stop.click()
      await expect(stop).toHaveText('Confirm Stop')
      await expect(stop).toHaveAccessibleName('Confirm Stop for Lantern Keep')
      expect(await stop.evaluate(node => node.getBoundingClientRect().width)).toBeGreaterThanOrEqual(43.5)
      await shoot(page, `jump-back-in-confirm-stop-${view.name}-${view.width}`)
      expect(host.writes).toEqual([])
      await stop.click()
      await expect.poll(() => host.writes).toEqual(['/api/apps/close'])
    })

    test('the title opens the game, Play follows it for the keyboard, and Back returns to the same cover', async ({ page }) => {
      await page.emulateMedia({ reducedMotion: 'reduce' })
      await mockHost(page, { apps: severalReturning(), pins: [quiet.uuid] })
      await page.goto('/#/apps')
      const open = tile(page, neon.uuid).locator('[data-quick-open]')
      await open.focus()
      await page.keyboard.press('Tab')
      await expect(tile(page, neon.uuid).locator('[data-quick-launch]')).toBeFocused()
      await page.keyboard.press('Shift+Tab')
      await expect(open).toBeFocused()
      await page.keyboard.press('Enter')
      await expect(page.getByRole('heading', { level: 1, name: 'Neon Drift' })).toBeFocused()
      await page.locator('[data-game-page-back]').click()
      await expect(open).toBeFocused()
      // The cover itself opens the game too, for touch and pointer: it is the title's hit area.
      const box = await coverHitsTitle(page, harbor.uuid)
      await page.mouse.click(box.x + box.width / 2, box.y + box.height / 3)
      await expect(page.getByRole('heading', { level: 1, name: 'Paper Harbor' })).toBeVisible()
    })

    test('a fresh collection has no shelf and opens on its games', async ({ page }) => {
      await mockHost(page, { apps: freshCollection() })
      await page.goto('/#/apps')
      await expect(page.locator('[data-library-body] [data-library-app]').first()).toBeVisible()
      await expect(page.locator('.library-quick-launch-rail')).toHaveCount(0)
    })

    test('motion on the shelf follows the motion preference', async ({ page }) => {
      await mockHost(page, { apps: oneReturning() })
      await page.emulateMedia({ reducedMotion: 'no-preference' })
      await page.goto('/#/apps')
      const row = shelf(page).locator('.library-shelf')
      await expect(row).toBeVisible()
      expect(await row.evaluate(node => getComputedStyle(node).scrollBehavior)).toBe('smooth')
      await page.emulateMedia({ reducedMotion: 'reduce' })
      expect(await row.evaluate(node => getComputedStyle(node).scrollBehavior)).toBe('auto')
      const art = await tile(page, neon.uuid).locator('.library-shelf-cover img').evaluate(node => getComputedStyle(node).transitionDuration)
      expect(art.split(',').every(duration => parseFloat(duration) <= 0.01)).toBe(true)
    })
  })
}

// 200% text: the shelf grows with the text, every cover fits once scrolled to, and nothing spills sideways.
test('the shelf stays readable at 200% text on a phone', async ({ page }) => {
  await page.setViewportSize({ width: 390, height: 844 })
  await page.emulateMedia({ reducedMotion: 'reduce' })
  const cdp = await page.context().newCDPSession(page)
  await cdp.send('Page.setFontSizes', { fontSizes: { standard: 32 } })
  await mockHost(page, { apps: severalReturning(), currentApp: lantern.uuid, pins: [quiet.uuid] })
  await page.goto('/#/apps')
  expect(await page.evaluate(() => getComputedStyle(document.documentElement).fontSize)).toBe('32px')
  for (const card of await page.locator('[data-quick-launch-app]').all()) {
    await card.scrollIntoViewIfNeeded()
    const box = await card.boundingBox()
    expect(box.x).toBeGreaterThanOrEqual(-1)
    expect(box.x + box.width).toBeLessThanOrEqual(391)
    expect((await card.locator('h3').boundingBox()).width).toBeGreaterThan(80)
    const action = await card.locator('.library-quick-launch-action').boundingBox()
    expect(action.x + action.width).toBeLessThanOrEqual(box.x + box.width + 1)
  }
  await noSideways(page, '200% text')
  await shelf(page).scrollIntoViewIfNeeded()
  await shoot(page, 'jump-back-in-text-200-phone-390')
})
