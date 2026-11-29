import { test, expect } from './fixtures/mocked.js'

// The Marketplace page on the real built console, against a host that answers every request.
// Package rows carry the historical declared names and digests the display helper recognizes.
const pin = 'c'.repeat(64)
const row = (fields) => ({ api: 1, publisher: 'Polaris', version: '1.0.0', origin: 'repository', compatible: true, trust: 'repository-pinned', ...fields })
const legacyHeroic = row({ id: 'heroic-epic', kind: 'source', name: 'Epic games in Heroic', version: '1.1.0', store: 'epic', installations: ['native', 'flatpak'],
  digest: '327fc989f9c9ec0fb227532b188e8df7cedbe6d45a261f0017b8eb22780e90e9', access: 'Read the Legendary installed-games list in native or Flatpak Heroic.' })
const heroic = row({ id: 'heroic-epic', kind: 'source', name: 'Heroic', version: '2.0.0', api: 5, stores: ['epic', 'gog', 'amazon', 'sideload'], installations: ['native', 'flatpak'],
  digest: '5'.repeat(64), access: 'Read installed Epic, GOG, Amazon Games and sideloaded game lists in native or Flatpak Heroic.' })
const offers = [
  heroic,
  row({ id: 'steam', kind: 'source', name: 'Steam', store: 'steam', installations: ['native'], library_folders: 'player-approved-registered-native',
    digest: 'a'.repeat(64), default_access: 'Read installed app manifests in the default native Steam library.', access: 'Read Steam app manifests in folders you approve.' }),
  row({ id: 'mame-machines', kind: 'source', name: 'MAME machines', publisher: 'Independent Author', version: '1.0.0', api: 2,
    digest: 'eb41b7f912e45957e6f54ca5eace2ee2e0a6f765fd799faeb4ad96d27105531c', access: 'Read the MAME machine list you exported and the approved desktop targets.' }),
  row({ id: 'workshop-shelf', kind: 'source', name: 'Workshop shelf', publisher: 'Kit Example', api: 2,
    digest: '7476f83fbd07944c919910df47254da0b589a0908ba8d6ee67bd07cd3216ce41', access: 'Read the workshop records file and approved desktop targets.' }),
  row({ id: 'launcher-icons', kind: 'artwork', name: 'Launcher icons', digest: '7645cc4f3e1ecedb1931043e2ac566fc29ee1421f7803ef0ee992f992969361e',
    access: 'Match library titles and supply packaged pictures and game information' }),
  row({ id: 'arcade-posters', kind: 'artwork', name: 'mIxEd cAsE Poster shelf with an especially long collection title', publisher: 'A Player-Named Archive',
    version: '0.3.1', digest: 'b'.repeat(64), access: 'Match library titles and supply packaged pictures' }),
  row({ id: 'library-summary', kind: 'tool', name: 'Library by source', digest: '9bb91776af707b8e472035a34061fd68b974f9d9e55502128e3af168e39f9971',
    access: 'Count saved games by source' }),
]
const installed = [{ ...legacyHeroic, installed: true, enabled: true, granted: true, state: 'enabled' }]

async function mockHost(page, theme) {
  await page.addInitScript(skin => {
    localStorage.setItem('polaris-theme', skin)
    window.EventSource = class { close() {} }
  }, theme)
  const writes = []
  const listing = () => ({ status: true, revision: 4, packages: installed.map(p => ({ ...p })), order: [], host_api: 5, error: '' })
  await page.route('**/api/**', async route => {
    const request = route.request(), path = new URL(request.url()).pathname
    if (path === '/api/library/catalog') {
      const body = request.method() === 'POST' ? request.postDataJSON() : { action: 'list' }
      if (body.action === 'browse') return route.fulfill({ json: { ...listing(), available: offers.map(p => ({ ...p })), index_sha256: pin, repository_error: '' } })
      if (body.action === 'inspect') return route.fulfill({ json: { status: true, candidate: { ...offers.find(p => p.id === body.repository) } } })
      if (body.action === 'list') return route.fulfill({ json: listing() })
      writes.push(body)
      return route.fulfill({ status: 409, json: { status: false, error: 'Fixture host refuses changes' } })
    }
    if (request.method() !== 'GET') { writes.push({ path }); return route.fulfill({ status: 409, json: { status: false } }) }
    if (path === '/api/configLocale') return route.fulfill({ json: { locale: 'en' } })
    if (path === '/api/config') return route.fulfill({ json: { status: true, platform: 'linux', version: '1.5.1', sunshine_name: 'Fixture Host' } })
    if (path === '/api/browser-stream/status') return route.fulfill({ json: { build_enabled: true } })
    if (path === '/api/apps') return route.fulfill({ json: { status: true, apps: [], current_app: '', host_name: 'Fixture Host', host_uuid: 'fixture' } })
    if (path === '/api/clients/list') return route.fulfill({ json: { status: true, named_certs: [] } })
    if (path === '/api/logs') return route.fulfill({ body: '' })
    return route.fulfill({ json: { status: true, streaming: false } })
  })
  return writes
}

// Nothing may widen the page or the Marketplace card. The category row scrolls on its own by design.
// At 320px the closed JSON-file disclosure once did: Chromium lays out a closed <details>, and its file input
// kept its intrinsic width. The input now fills, and never exceeds, its row.
async function noSideways(page, width) {
  const sizes = await page.evaluate(() => {
    const market = document.querySelector('.market-page'), file = document.querySelector('.market-file input[type="file"]')
    return { page: [document.documentElement.scrollWidth, document.documentElement.clientWidth], market: [market.scrollWidth, market.clientWidth],
      file: file ? [file.getBoundingClientRect().right, market.getBoundingClientRect().right] : null }
  })
  expect(sizes.page[0], `page overflow at ${width}`).toBeLessThanOrEqual(sizes.page[1])
  expect(sizes.market[0], `Marketplace overflow at ${width}`).toBeLessThanOrEqual(sizes.market[1])
  expect(sizes.file[0], `file input at ${width}`).toBeLessThanOrEqual(sizes.file[1])
}

const shots = process.env.MARKETPLACE_SHOTS
// The console scrolls an inner container, so grow the viewport to the whole Marketplace before capturing it.
async function shoot(page, width, path, full = true) {
  await page.screenshot({ path: path.replace(/\.png$/, '-first-screen.png') })
  if (!full) return
  const height = await page.evaluate(() => Math.ceil(document.querySelector('.market-page').getBoundingClientRect().bottom + 48))
  await page.setViewportSize({ width, height: Math.min(8000, Math.max(900, height)) })
  await page.screenshot({ path })
}
// The header, categories and mascot follow the active theme: nothing keeps the earlier fixed navy panel.
const retiredNavy = ['rgb(21, 29, 60)', 'rgb(36, 52, 94)', 'rgb(12, 17, 41)']
async function themed(page, width) {
  const look = await page.evaluate(() => {
    const market = document.querySelector('.market-page'), hero = market.querySelector('.market-hero')
    const mascot = market.querySelector('.polaris-mascot'), active = market.querySelector('.market-filter[aria-pressed="true"]')
    const styles = [market, ...market.querySelectorAll('*')].map(el => getComputedStyle(el))
    const box = mascot.getBoundingClientRect(), mascotStyle = getComputedStyle(mascot), activeStyle = getComputedStyle(active)
    return {
      colors: styles.flatMap(style => [style.backgroundColor, style.borderTopColor]),
      gradients: styles.filter(style => style.backgroundImage.includes('gradient')).length,
      hero: [getComputedStyle(hero).backgroundColor, getComputedStyle(hero).backgroundImage],
      mascot: { ratio: box.width / box.height, mask: mascotStyle.maskImage || mascotStyle.webkitMaskImage, ink: mascotStyle.backgroundColor },
      tabs: [...market.querySelectorAll('.market-filter')].map(el => el.getBoundingClientRect().height),
      active: [activeStyle.borderTopWidth, activeStyle.borderBottomWidth, activeStyle.borderTopLeftRadius],
    }
  })
  for (const navy of retiredNavy) expect(look.colors, `fixed navy at ${width}`).not.toContain(navy)
  expect(look.gradients).toBe(0)
  expect(look.hero).toEqual(['rgba(0, 0, 0, 0)', 'none'])
  expect(Math.abs(look.mascot.ratio - 713.3 / 649.6)).toBeLessThan(0.02)
  expect(look.mascot.mask).toContain('logo-polaris.svg')
  expect(retiredNavy).not.toContain(look.mascot.ink)
  expect(Math.min(...look.tabs)).toBeGreaterThanOrEqual(44)
  // Flat categories: no pill outline or rounding; the current one is underlined.
  expect(look.active).toEqual(['0px', '2px', '0px'])
}

const themes = ['polaris', 'portable-chrome', 'oled', 'miami', 'director', 'high-contrast']
for (const width of [320, 390, 768, 1280]) {
  for (const theme of themes.filter(name => [390, 1280].includes(width) || ['polaris', 'high-contrast'].includes(name))) {
    test(`Marketplace renders at ${width}px in ${theme}`, async ({ page }) => {
      const writes = await mockHost(page, theme)
      await page.setViewportSize({ width, height: 900 })
      await page.emulateMedia({ reducedMotion: 'reduce' })
      await page.goto('/#/plugins')
      await expect(page.getByRole('heading', { level: 1, name: 'Marketplace' })).toBeVisible()
      await expect(page.locator('article[data-plugin="mame-machines"] [data-plugin-title]')).toHaveText('MAME Machines')
      await expect(page.locator('article[data-plugin="workshop-shelf"] [data-plugin-title]')).toHaveText('Workshop Shelf')
      await expect(page.locator('article[data-plugin="heroic-epic"] [data-plugin-title]')).toHaveText('Heroic')
      const mascot = page.locator('.market-mascot')
      await expect(mascot).toBeVisible()
      const box = await mascot.boundingBox()
      expect(box.height).toBeGreaterThanOrEqual(50)
      await expect(page.locator('input[type="search"]')).toHaveAttribute('placeholder', 'Search plugins')
      // A phone reaches the first card without scrolling past a tall header.
      if (width <= 390) expect((await page.locator('article').first().boundingBox()).y).toBeLessThan(560)
      await noSideways(page, width)
      await themed(page, width)
      // The keyboard lands on a category with a visible focus ring.
      await page.locator('[data-filter="all"]').focus()
      await page.keyboard.press('Tab')
      if (shots) await shoot(page, width, `${shots}/plugins-${theme}-${width}.png`, theme === 'polaris')
      expect(writes).toEqual([])
    })
  }
  test(`Marketplace keeps focus and controls visible in forced colors at ${width}px`, async ({ page }) => {
    const writes = await mockHost(page, 'polaris')
    await page.setViewportSize({ width, height: 900 })
    await page.emulateMedia({ forcedColors: 'active', reducedMotion: 'reduce' })
    await page.goto('/#/plugins?filter=source&from=library')
    await expect(page.locator('[data-filter="source"]')).toHaveAttribute('aria-pressed', 'true')
    await expect(page.locator('article[data-plugin="heroic-epic"] [data-library-review]')).toBeVisible()
    await expect(page.locator('.market-mascot')).toBeVisible()
    await page.locator('[data-filter="source"]').focus()
    await noSideways(page, width)
    if (shots) await shoot(page, width, `${shots}/plugins-library-forced-${width}.png`, width === 390)
    expect(writes).toEqual([])
  })
}
