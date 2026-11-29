import { test, expect } from './fixtures/mocked.js'
import { artCollection, artFor, artGames } from './fixtures/library-art.js'

// The art-led game page and cover cards on the real built console, against a scripted host that serves
// synthetic, fictional artwork for chosen games and 404 for every other role, as the host does. Browsing
// and opening a game write nothing.
async function mockHost(page, { currentApp = '' } = {}) {
  await page.addInitScript(() => {
    localStorage.setItem('polaris-theme', 'polaris')
    window.EventSource = class { close() {} }
  })
  const state = { apps: artCollection(), writes: [], artRequests: [], artRevision: 'host-art-1' }
  await page.route('**/api/**', async route => {
    const request = route.request(), path = new URL(request.url()).pathname
    const json = body => route.fulfill({ json: body })
    if (request.method() !== 'GET' && !(path === '/api/library/catalog' && ['library-sources','media'].includes(request.postDataJSON()?.action))) {
      state.writes.push(path)
    }
    if (path === '/api/configLocale') return json({ locale: 'en' })
    if (path === '/api/config') return json({ status: true, platform: 'linux', version: '1.5.1' })
    if (path === '/api/apps' && request.method() === 'GET') {
      return json({ status: true, apps: state.apps, current_app: currentApp, current_app_available: true, host_name: 'Fixture Host', host_uuid: 'fixture-host' })
    }
    const art = path.match(/^\/api\/apps\/([0-9a-f-]{36})\/artwork\/(poster|hero|logo|icon)$/)
    if (art) {
      state.artRequests.push(`${art[1]}:${art[2]}`)
      const svg = artFor(art[1], art[2])
      return svg ? route.fulfill({ contentType: 'image/svg+xml', body: svg }) : route.fulfill({ status: 404, body: '' })
    }
    if (path === '/api/library/catalog' && request.method() === 'POST' && request.postDataJSON()?.action === 'media') return json({ status: true, media_revision: state.artRevision })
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
const [neon, lantern, , harbor, untitled] = artGames
const stage = page => page.locator('.library-game-stage')

test('an open game reads artwork edits from the host when the player returns to the tab', async ({ page }) => {
  const state = await mockHost(page)
  await page.goto('/#/apps?game=' + neon.uuid)
  const hero = page.locator('[data-game-page-hero]')
  await expect(hero).toBeVisible()
  state.artRevision = 'paired-edit-2'
  await page.evaluate(() => window.dispatchEvent(new Event('focus')))
  await expect(hero).toHaveAttribute('src', /v=paired-edit-2/)
  expect(state.writes).toEqual([])
})

const viewports = [
  { name: 'phone', width: 390, height: 844, touch: true },
  { name: 'desktop', width: 1280, height: 900, touch: false },
]

for (const view of viewports) {
  test.describe(`${view.name} ${view.width}px`, () => {
    test.use({ viewport: { width: view.width, height: view.height }, hasTouch: view.touch, isMobile: view.touch })

    test('leads each card with its cover; Play rides the cover and the title opens the game', async ({ page }) => {
      await page.emulateMedia({ reducedMotion: 'reduce' })
      const host = await mockHost(page)
      await page.goto('/#/apps')
      const card = page.locator(`[data-library-uuid="${neon.uuid}"]`)
      await expect(page.getByRole('heading', { name: 'Library', exact: true })).toBeVisible()
      await shoot(page, `library-first-screen-${view.name}-${view.width}`)
      await card.scrollIntoViewIfNeeded()
      await expect(card.locator('.library-item-poster img.is-loaded')).toBeVisible()
      const [cover, play, title] = await Promise.all([card.locator('.library-item-poster').boundingBox(),
        card.locator('[data-library-launch]').boundingBox(), card.locator('[data-library-open]').boundingBox()])
      // Play sits inside the cover's lower corner, a 44px target, and the title starts below the cover.
      expect(play.x).toBeGreaterThanOrEqual(cover.x)
      expect(play.y + play.height).toBeLessThanOrEqual(cover.y + cover.height + 1)
      expect(play.width).toBeGreaterThanOrEqual(43.5)
      expect(title.y).toBeGreaterThanOrEqual(cover.y + cover.height - 1)
      // Play is a tab flush in the cover's lower right corner, in the theme's own ink, with no ring.
      expect(Math.abs(play.x + play.width - (cover.x + cover.width))).toBeLessThanOrEqual(1)
      expect(Math.abs(play.y + play.height - (cover.y + cover.height))).toBeLessThanOrEqual(1)
      const [ink, themeInk, ring] = await card.locator('[data-library-launch]').evaluate(node => {
        const probe = document.createElement('span')
        probe.style.color = 'var(--color-ice)'
        node.parentElement.append(probe)
        const value = getComputedStyle(probe).color
        probe.remove()
        return [getComputedStyle(node).color, value, getComputedStyle(node).borderTopWidth]
      })
      expect(ink).toBe(themeInk)
      expect(ring).toBe('0px')
      const playOpacity = () => card.locator('[data-library-launch]').evaluate(node => getComputedStyle(node).opacity)
      if (view.touch) expect(await playOpacity()).toBe('1')
      else {
        // A fine pointer sees Play on hover or keyboard focus; it never hides from the keyboard.
        expect(await playOpacity()).toBe('0')
        await card.locator('[data-library-open]').focus()
        await page.keyboard.press('Tab')
        await expect(card.locator('[data-library-launch]')).toBeFocused()
        expect(await playOpacity()).toBe('1')
        await page.keyboard.press('Tab')
        await expect(card.locator('[data-library-more] > summary')).toBeFocused()
      }
      await noSideways(page, 'cards')
      // The grid shot shows cards at rest: no focus ring, Play hidden again on a fine pointer.
      await page.evaluate(() => document.activeElement?.blur())
      await page.locator('[data-library-body] .library-collection-items').first().evaluate(list => list.scrollIntoView({ block: 'start' }))
      await shoot(page, `cards-${view.name}-${view.width}`)
      expect(host.writes).toEqual([])
    })

    test('keeps a running game’s Stop on its cover and its Live status, in the same quiet tab', async ({ page }) => {
      await page.emulateMedia({ reducedMotion: 'reduce' })
      const host = await mockHost(page, { currentApp: neon.uuid })
      await page.goto('/#/apps')
      const card = page.locator(`[data-library-uuid="${neon.uuid}"]`)
      await card.scrollIntoViewIfNeeded()
      const stop = card.getByRole('button', { name: 'Terminate Neon Drift' })
      // Stop shows without hover on every pointer, beside the cover's Live badge and the Live status line.
      await expect(stop).toBeVisible()
      expect(await stop.evaluate(node => getComputedStyle(node).opacity)).toBe('1')
      await expect(card.locator('.library-item-live')).toHaveText('Live')
      await expect(card.locator('[data-library-status]')).toContainText('Live')
      await page.locator('[data-library-body] .library-collection-items').first().evaluate(list => list.scrollIntoView({ block: 'start' }))
      await shoot(page, `cards-live-${view.name}-${view.width}`)
      expect(host.writes).toEqual([])
    })

    test('shows the hero, a decorative logo and the human title, with Launch on the first screen', async ({ page }) => {
      await page.emulateMedia({ reducedMotion: 'reduce' })
      const host = await mockHost(page)
      await page.goto('/#/apps?game=' + neon.uuid)
      await expect(stage(page)).toHaveAttribute('data-game-page-backdrop', 'hero')
      await expect(page.locator('[data-game-page-hero]')).toHaveClass(/is-loaded/)
      const logo = page.locator('[data-game-page-logo]')
      await expect(logo).toBeVisible()
      await expect(logo).toHaveAttribute('alt', '')
      // The title stays the heading, as visible text, beside the logo.
      const heading = page.getByRole('heading', { level: 1, name: 'Neon Drift' })
      await expect(heading).toBeVisible()
      await expect(heading).toBeFocused()
      await expect(page.locator('[data-game-page-launch]')).toBeInViewport()
      expect(host.artRequests).toEqual(expect.arrayContaining([`${neon.uuid}:hero`, `${neon.uuid}:logo`]))
      await noSideways(page, 'hero page')
      await shoot(page, `game-hero-${view.name}-${view.width}`)
      expect(host.writes).toEqual([])
    })

    test('falls back to the softened poster, then to the game’s own colour, without looking broken', async ({ page }) => {
      await page.emulateMedia({ reducedMotion: 'reduce' })
      await mockHost(page)
      await page.goto('/#/apps?game=' + harbor.uuid)
      await expect(stage(page)).toHaveAttribute('data-game-page-backdrop', 'poster')
      await expect(page.locator('[data-game-page-logo]')).toHaveCount(0)
      await expect(page.getByRole('heading', { level: 1, name: 'Paper Harbor' })).toBeVisible()
      await shoot(page, `game-poster-only-${view.name}-${view.width}`)
      await page.goto('/#/apps?game=' + untitled.uuid)
      await expect(stage(page)).toHaveAttribute('data-game-page-backdrop', 'identity')
      await expect(page.locator('.library-game-monogram')).toHaveText('US')
      await expect(page.getByRole('heading', { level: 1, name: 'Untitled Signal Experiment' })).toBeVisible()
      // The stage keeps its title-keyed colour; the missing cover is the shared title card with the whole name.
      expect(await stage(page).evaluate(node => getComputedStyle(node).getPropertyValue('--game-angle').trim())).toMatch(/deg$/)
      await expect(page.locator('.library-game-cover [data-poster-fallback] [data-poster-title]')).toHaveText('Untitled Signal Experiment')
      await expect(page.locator('[data-game-page-launch]')).toBeInViewport()
      await noSideways(page, 'no-art page')
      await shoot(page, `game-no-art-${view.name}-${view.width}`)
    })

    test('drops the art backdrop in forced colours and keeps the title, Launch and card Play usable', async ({ page }) => {
      await page.emulateMedia({ reducedMotion: 'reduce', forcedColors: 'active' })
      await mockHost(page)
      await page.goto('/#/apps?game=' + neon.uuid)
      await expect(page.getByRole('heading', { level: 1, name: 'Neon Drift' })).toBeVisible()
      expect(await page.locator('.library-game-backdrop').evaluate(node => getComputedStyle(node).display)).toBe('none')
      await expect(page.locator('[data-game-page-launch]')).toBeInViewport()
      await page.locator('[data-game-page-back]').click()
      const play = page.locator(`[data-library-uuid="${neon.uuid}"] [data-library-launch]`)
      // The corner tab turns solid with a system edge, so its glyph never sits on bare art.
      expect(await play.evaluate(node => getComputedStyle(node).borderTopStyle)).toBe('solid')
      if (view.touch) await expect(play).toBeVisible()
      else {
        await page.locator(`[data-library-open="${neon.uuid}"]`).focus()
        await page.keyboard.press('Tab')
        await expect(play).toBeFocused()
        expect(await play.evaluate(node => getComputedStyle(node).opacity)).toBe('1')
      }
      await noSideways(page, 'forced colours')
    })

    test('moves briefly between card and page when motion is welcome, and not at all when reduced', async ({ page }) => {
      await mockHost(page)
      const errors = []
      page.on('pageerror', error => errors.push(error.message))
      await page.emulateMedia({ reducedMotion: 'no-preference' })
      await page.goto('/#/apps')
      const open = page.locator(`[data-library-open="${lantern.uuid}"]`)
      await open.click()
      await expect(page.getByRole('heading', { level: 1, name: 'Lantern Keep' })).toBeFocused()
      // Vue scopes the keyframes' name; the animation is ours either way.
      expect(await stage(page).evaluate(node => getComputedStyle(node).animationName)).toMatch(/^library-game-arrive/)
      await page.locator('[data-game-page-back]').click()
      await expect(open).toBeFocused()
      await page.emulateMedia({ reducedMotion: 'reduce' })
      await open.click()
      expect(await stage(page).evaluate(node => getComputedStyle(node).animationName)).toBe('none')
      expect(errors).toEqual([])
    })
  })
}
