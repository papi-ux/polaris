import { test, expect } from './fixtures/mocked.js'
import { writeFileSync } from 'node:fs'
import { contrast, games, genuineColors, hex, missingKeys, near, pixels, posterHost, readPosters } from './fixtures/poster-title-host.js'

// A missing poster is a title card (#739 artwork follow-up), drawn by the shared PosterImage on the Library's
// cards, Jump Back In, the game page and Mission Control's shelf. The approved cover (cover-design.md, the same
// layout as the host's Moonlight PNG), on a 400×600 reference:
// - an opaque field in Deep Indigo #2A2840 to every corner: no fade, vignette or scrim
// - the Polaris icon in Light Cyan #C8D6E5 at x40 y56, 112 wide
// - a 36×3 Medium Purple #7C73FF rule 22 above the title
// - the full title, start-aligned from x40 with a matching far margin, ending by y465
// - the game's name is the only text
// Genuine posters keep their own pixels; a missing one never shows an image.
const shots = process.env.POSTER_SHOTS
async function shoot(page, testInfo, name) {
  await page.screenshot({ path: testInfo.outputPath(`${name}.png`), animations: 'disabled' })
  if (shots) await page.screenshot({ path: `${shots}/${name}.png`, animations: 'disabled' })
}
function record(testInfo, name, value) {
  writeFileSync(testInfo.outputPath(`${name}.json`), JSON.stringify(value, null, 2))
  if (shots) writeFileSync(`${shots}/${name}.json`, JSON.stringify(value, null, 2))
}
const FIELD = [0x2a, 0x28, 0x40], ICE = [0xc8, 0xd6, 0xe5], ACCENT = [0x7c, 0x73, 0xff]
// Names that only missing games carry; the namesake with real art is checked as a pair.
const genuineNames = new Set(Object.values(games).filter(game => !missingKeys.some(key => games[key] === game)).map(game => game.name))
const missingNames = new Set(missingKeys.map(key => games[key].name).filter(name => !genuineNames.has(name)))
const genuineByName = { 'Harbor Atlas': genuineColors[games.harbor.uuid], 'Steam Big Picture': genuineColors[games.launcher.uuid] }
const rgb = color => color.match(/\d+/g).slice(0, 3).map(Number)
const fromHex = value => [1, 3, 5].map(i => parseInt(value.slice(i, i + 2), 16))
const settle = page => page.evaluate(() => document.fonts.ready.then(() => new Promise(done => requestAnimationFrame(() => requestAnimationFrame(done)))))

// Every poster on screen in `scope` follows the approved cover, or keeps its own genuine pixels.
async function expectCovers(page, scope, label, { overlay = null } = {}) {
  await settle(page)
  const posters = await readPosters(page, scope)
  expect(posters.length, `${label}: posters measured`).toBeGreaterThan(0)
  const sample = pixels(await page.screenshot({ animations: 'disabled' }))
  const checked = []
  for (const poster of posters) {
    const { box } = poster, at = (fx, fy) => sample(box.x + fx, box.y + fy)
    if (poster.card === 'image') {
      // A genuine poster: its own pixels, and nothing of the title card over them.
      expect(poster.title, `${label}: no title over ${poster.name}`).toBeNull()
      const own = genuineByName[poster.name]
      if (own) expect(near(at(box.w / 2, box.h / 2), fromHex(own), 4), `${label}: ${poster.name} keeps its own art`).toBe(true)
      checked.push({ name: poster.name, card: 'image' })
      continue
    }
    expect(poster.card, `${label}: ${poster.name} is settled`).toBe('title')
    const { title, mark, rule } = poster
    expect(title.text, `${label}: the whole name`).toBe(poster.name)
    expect(title.visible && !title.clipped, `${label}: ${poster.name} is fully shown`).toBe(true)
    expect(poster.fieldBackground, `${label}: a solid field`).toBe('none')
    // The field reaches every corner (inside the card's own rounding) and the open space beside the mark.
    // A shelf's own control over the lower corner (Jump Back In's Play) is not the field.
    const inset = Math.min(9, box.w * 0.08)
    const spots = [[inset, inset], [box.w - inset - 1, inset], [inset, box.h - inset - 1], [box.w * 0.8, box.h * 0.12],
      ...(overlay ? [] : [[box.w - inset - 1, box.h - inset - 1]])]
    if (!poster.obstructed) for (const [x, y] of spots) expect(hex(at(x, y)), `${label}: ${poster.name} field at ${Math.round(x)},${Math.round(y)}`).toBe(hex(FIELD))
    // The mark: the Polaris icon at x40 y56, 112 wide on 400.
    expect(mark, `${label}: ${poster.name} carries the Polaris mark`).not.toBeNull()
    if (box.w >= 96) {
      expect(Math.abs(mark.x - box.w * 0.10), `${label}: mark x`).toBeLessThanOrEqual(1.5)
      expect(Math.abs(mark.y - box.w * 0.14), `${label}: mark y`).toBeLessThanOrEqual(1.5)
      expect(Math.abs(mark.w - box.w * 0.28), `${label}: mark width`).toBeLessThanOrEqual(1.5)
      // The title: from x40, the matching far margin, below the mark, ending by y465 (77.5%).
      expect(title.rect.x, `${label}: title start`).toBeGreaterThanOrEqual(box.w * 0.10 - 1)
      expect(title.rect.x + title.rect.w, `${label}: title end`).toBeLessThanOrEqual(box.w * 0.90 + 1)
      expect(title.rect.y, `${label}: title below the mark`).toBeGreaterThanOrEqual(mark.y + mark.h)
      expect(title.rect.y + title.rect.h, `${label}: title clear of the bottom`).toBeLessThanOrEqual((overlay ? box.h - overlay : box.h * 0.775) + 1)
    }
    // The short Medium Purple rule above the title, where it is at least two pixels tall.
    expect(rule, `${label}: ${poster.name} rule`).not.toBeNull()
    if (rule.h >= 2) expect(hex(at(rule.x + rule.w / 2, rule.y + rule.h / 2)), `${label}: rule ink`).toBe(hex(ACCENT))
    // Light Cyan on Deep Indigo.
    expect(rgb(title.color), `${label}: title ink`).toEqual(ICE)
    expect(contrast(ICE, FIELD)).toBeGreaterThanOrEqual(7)
    expect(title.opacity).toBe(1)
    checked.push({ name: poster.name, card: 'title', box, title, mark, rule })
  }
  for (const name of missingNames) {
    const shown = posters.filter(poster => poster.name === name)
    for (const poster of shown) expect(poster.card, `${label}: ${name} never shows an image`).toBe('title')
  }
  return checked
}

for (const view of [{ width: 390, height: 844 }, { width: 1280, height: 900 }]) {
  test(`the Library's cards and Jump Back In show missing posters as title cards at ${view.width}px`, async ({ page }, testInfo) => {
    await page.setViewportSize(view)
    await page.emulateMedia({ reducedMotion: 'reduce' })
    const host = await posterHost(page)
    await page.goto('/#/apps')
    await expect(page.locator('[data-library-body] [data-library-uuid]').first()).toBeVisible()
    await shoot(page, testInfo, `library-${view.width}`)
    const shelf = await expectCovers(page, '[data-library-shelf]', 'Jump Back In', { overlay: 48 })
    // The grid's first rows, brought on screen (at 1280 they start below the fold).
    await page.locator('[data-library-body] [data-library-uuid]').first().evaluate(node => node.scrollIntoView({ block: 'center' }))
    const grid = await expectCovers(page, '[data-library-body]', 'Library')
    record(testInfo, `library-${view.width}`, { shelf, grid })
    // Missing posters are never asked for; genuine ones are.
    for (const key of missingKeys) expect(host.posterReads[games[key].uuid] || 0, `${games[key].name} poster read`).toBe(0)
    expect(host.posterReads[games.harbor.uuid]).toBeGreaterThan(0)
    // The long, CJK and RTL names, further down.
    for (const key of ['long', 'cjk', 'rtl']) {
      await page.locator(`[data-library-body] [data-library-uuid="${games[key].uuid}"]`).evaluate(node => node.scrollIntoView({ block: 'center' }))
      const card = (await expectCovers(page, `[data-library-body] [data-library-uuid="${games[key].uuid}"]`, games[key].name))[0]
      expect(card.card).toBe('title')
      if (key === 'rtl') {
        // The mark keeps its place at x40 y56; the rule and the title start at the right.
        expect(card.title.direction).toBe('rtl')
        expect(Math.abs(card.mark.x - card.box.w * 0.10)).toBeLessThanOrEqual(1.5)
        expect(Math.abs(card.mark.y - card.box.w * 0.14)).toBeLessThanOrEqual(1.5)
        expect(Math.abs(card.rule.x + card.rule.w - card.box.w * 0.90)).toBeLessThanOrEqual(1.5)
        expect(Math.abs(card.title.rect.x + card.title.rect.w - card.box.w * 0.90)).toBeLessThanOrEqual(1.5)
      }
    }
    await page.locator(`[data-library-body] [data-library-uuid="${games.rtl.uuid}"]`).scrollIntoViewIfNeeded()
    await shoot(page, testInfo, `library-names-${view.width}`)
    expect(host.writes).toEqual([])
  })

  test(`Mission Control's recent posters show missing ones as title cards at ${view.width}px`, async ({ page }, testInfo) => {
    await page.setViewportSize(view)
    await page.emulateMedia({ reducedMotion: 'reduce' })
    const host = await posterHost(page)
    await page.goto('/#/')
    const rail = page.locator('[data-dashboard-play-rail]')
    await expect(rail).toBeVisible()
    await rail.scrollIntoViewIfNeeded()
    await shoot(page, testInfo, `mission-${view.width}`)
    // Each tile in turn, centred in the film, away from the film's own edge fade.
    const shelf = []
    const tiles = rail.locator('li.dashboard-play-tile')
    for (let i = 0; i < await tiles.count(); i++) {
      await tiles.nth(i).evaluate(node => node.scrollIntoView({ block: 'center', inline: 'center' }))
      shelf.push(...await expectCovers(page, `[data-dashboard-play-rail] li.dashboard-play-tile:nth-child(${i + 1})`, 'Mission Control'))
    }
    record(testInfo, `mission-${view.width}`, { shelf })
    expect(shelf.filter(card => card.card === 'title').map(card => card.name)).toEqual(expect.arrayContaining(['Longshot', 'Twin Edition']))
    // The namesake with real art keeps it.
    expect(shelf.filter(card => card.name === 'Twin Edition').map(card => card.card).sort()).toEqual(['image', 'title'])
    expect(host.writes).toEqual([])
  })
}

test('the game page shows the title card, and the list view keeps a small mark beside the name', async ({ page }, testInfo) => {
  await page.setViewportSize({ width: 1280, height: 900 })
  await page.emulateMedia({ reducedMotion: 'reduce' })
  await posterHost(page)
  await page.goto(`/#/apps?game=${games.long.uuid}`)
  await expect(page.locator(`[data-game-page="${games.long.uuid}"]`)).toBeVisible()
  const pageCard = await expectCovers(page, `[data-game-page="${games.long.uuid}"]`, 'game page')
  expect(pageCard.map(card => card.card)).toContain('title')
  await shoot(page, testInfo, 'game-page-long-1280')
  // The list view's 48px thumbnail: the mark only; the name is already its row's text.
  await page.evaluate(() => localStorage.setItem('polaris.library-view.v1', 'list'))
  await page.goto('/#/apps')
  await page.reload()
  const row = page.locator(`[data-library-body] [data-library-uuid="${games.longshot.uuid}"]`)
  await expect(row).toBeVisible()
  await row.scrollIntoViewIfNeeded()
  const thumbnails = await readPosters(page, `[data-library-body] [data-library-uuid="${games.longshot.uuid}"]`)
  expect(thumbnails).toHaveLength(1)
  const [thumb] = thumbnails
  expect(thumb.box.w).toBeLessThan(64)
  expect(thumb.card).toBe('title')
  expect(thumb.mark).not.toBeNull()
  expect(thumb.title.visible).toBe(false)
  await expect(row.locator('[data-poster-fallback]')).toHaveAttribute('aria-label', 'Longshot artwork unavailable')
  await shoot(page, testInfo, 'library-list-1280')
})

test('a poster the player removes becomes a title card without a stale image, in motion and reduced motion', async ({ page }, testInfo) => {
  await page.setViewportSize({ width: 390, height: 844 })
  const host = await posterHost(page)
  await page.goto('/#/apps')
  const card = page.locator(`[data-library-body] [data-library-uuid="${games.harbor.uuid}"]`)
  await expect(card.locator('img.is-loaded')).toBeVisible()
  host.remove(games.harbor.uuid)
  // The Library re-reads on focus, as it does after Artwork & Details saves a change in another tab.
  await page.evaluate(() => window.dispatchEvent(new Event('focus')))
  await expect(card.locator('img')).toHaveCount(0)
  await expect(card.locator('[data-poster-fallback]')).toBeVisible()
  const [removed] = await expectCovers(page, `[data-library-body] [data-library-uuid="${games.harbor.uuid}"]`, 'removed')
  expect(removed.card).toBe('title')
  // With motion welcome, the title card still shows at once: no fade over the name.
  expect(await card.locator('[data-poster-title]').evaluate(node => Number(getComputedStyle(node).opacity))).toBe(1)
  await shoot(page, testInfo, 'library-removed-390')
})

test('the title card keeps its own colours in another console theme, like a genuine poster', async ({ page }, testInfo) => {
  await page.setViewportSize({ width: 390, height: 844 })
  await page.emulateMedia({ reducedMotion: 'reduce' })
  await posterHost(page, { theme: 'miami' })
  await page.goto('/#/apps')
  await expect(page.locator('[data-library-body] [data-library-uuid]').first()).toBeVisible()
  const cards = await expectCovers(page, '[data-library-body]', 'Miami theme')
  expect(cards.some(card => card.card === 'title')).toBe(true)
  // Japanese breaks between phrases; Arabic runs right to left; both whole.
  const japanese = page.locator(`[data-library-body] [data-library-uuid="${games.cjk.uuid}"] [data-poster-title]`)
  await japanese.scrollIntoViewIfNeeded()
  expect(await japanese.evaluate(node => [node.lang, getComputedStyle(node).wordBreak, getComputedStyle(node).textWrap || getComputedStyle(node).textWrapStyle])).toEqual(['ja', 'auto-phrase', 'balance'])
  await shoot(page, testInfo, 'library-miami-390')
})

// A word stays whole while a slightly smaller size can hold it; only a token longer than any line breaks.
for (const view of [{ width: 390, height: 844 }, { width: 1280, height: 900 }]) {
  test(`ordinary words break between words at every shelf width; a long token still shows whole at ${view.width}px`, async ({ page }, testInfo) => {
    await page.setViewportSize(view)
    await page.emulateMedia({ reducedMotion: 'reduce' })
    await posterHost(page)
    const report = []
    const check = async (scope, label) => {
      const posters = await readPosters(page, scope)
      expect(posters.length, `${label}: ${scope} measured`).toBeGreaterThan(0)
      for (const poster of posters) {
        if (poster.card !== 'title' || !poster.title.visible) continue
        report.push({ label, name: poster.name, width: Math.round(poster.box.w), size: poster.title.fontSize, lines: poster.title.lines, split: poster.title.splitWords })
        expect(poster.title.clipped, `${label}: ${poster.name} whole`).toBe(false)
        if (poster.name !== games.token.name) expect(poster.title.splitWords, `${label}: ${poster.name} at ${Math.round(poster.box.w)}px`).toEqual([])
      }
    }
    await page.goto('/#/apps')
    await expect(page.locator('[data-library-body] [data-library-uuid]').first()).toBeVisible()
    for (const key of ['clockStraight', 'clockCurly']) {
      const tile = page.locator(`[data-library-shelf] [data-quick-launch-app="${games[key].uuid}"]`)
      await expect(tile, `${games[key].name} on Jump Back In`).toHaveCount(1)
      await tile.evaluate(node => node.scrollIntoView({ block: 'center', inline: 'center' }))
      await check(`[data-library-shelf] [data-quick-launch-app="${games[key].uuid}"]`, 'Jump Back In')
    }
    for (const key of ['clockStraight', 'clockCurly', 'token']) {
      await page.locator(`[data-library-body] [data-library-uuid="${games[key].uuid}"]`).evaluate(node => node.scrollIntoView({ block: 'center' }))
      await check(`[data-library-body] [data-library-uuid="${games[key].uuid}"]`, 'Library')
    }
    await shoot(page, testInfo, `library-words-${view.width}`)
    await page.goto('/#/')
    const tiles = page.locator('[data-dashboard-play-rail] li.dashboard-play-tile')
    await expect(tiles.first()).toBeVisible()
    for (let i = 0; i < await tiles.count(); i++) {
      await tiles.nth(i).evaluate(node => node.scrollIntoView({ block: 'center', inline: 'center' }))
      await check(`[data-dashboard-play-rail] li.dashboard-play-tile:nth-child(${i + 1})`, 'Mission Control')
    }
    record(testInfo, `words-${view.width}`, report)
    // Both possessives on all three shelves: Jump Back In, the Library grid and Mission Control.
    for (const label of ['Jump Back In', 'Library', 'Mission Control']) {
      expect(report.filter(row => row.label === label && row.name.includes('Clockmaker')).length, label).toBe(2)
    }
  })
}

test('a title card takes no focus of its own; the card keeps its focus ring', async ({ page }) => {
  await page.setViewportSize({ width: 1280, height: 900 })
  await posterHost(page)
  await page.goto('/#/apps')
  const card = page.locator(`[data-library-body] [data-library-uuid="${games.longshot.uuid}"]`)
  await expect(card.locator('[data-poster-fallback]')).toBeVisible()
  expect(await card.locator('[data-poster-fallback] [tabindex], [data-poster-fallback] a, [data-poster-fallback] button').count()).toBe(0)
  const open = card.locator('[data-library-open]')
  await open.focus()
  await expect(open).toBeFocused()
  expect(await open.evaluate(node => getComputedStyle(node).outlineStyle !== 'none' || getComputedStyle(node).boxShadow !== 'none')).toBe(true)
})

// Evidence only: the cards as they draw now, at both widths, with geometry. Passes on any design.
for (const view of [{ width: 390, height: 844 }, { width: 1280, height: 900 }]) {
  test(`captures the missing and genuine posters at ${view.width}px`, async ({ page }, testInfo) => {
    await page.setViewportSize(view)
    await page.emulateMedia({ reducedMotion: 'reduce' })
    await posterHost(page)
    await page.goto('/#/apps')
    await expect(page.locator('[data-library-body] [data-library-uuid]').first()).toBeVisible()
    await settle(page)
    const library = await readPosters(page)
    const sample = pixels(await page.screenshot({ animations: 'disabled' }))
    const corners = library.filter(poster => poster.card === 'title').map(poster => {
      const { x, y, w, h } = poster.box, inset = Math.min(9, w * 0.08)
      return { name: poster.name, w, h, corners: [[inset, inset], [w - inset - 1, inset], [inset, h - inset - 1], [w - inset - 1, h - inset - 1]].map(([dx, dy]) => hex(sample(x + dx, y + dy))),
        middle: hex(sample(x + w / 2, y + h / 2)) }
    })
    await shoot(page, testInfo, `capture-library-${view.width}`)
    await page.goto('/#/')
    await expect(page.locator('[data-dashboard-play-rail]')).toBeVisible()
    await page.locator('[data-dashboard-play-rail]').scrollIntoViewIfNeeded()
    await settle(page)
    const mission = await readPosters(page, '[data-dashboard-play-rail]')
    await shoot(page, testInfo, `capture-mission-${view.width}`)
    record(testInfo, `capture-${view.width}`, { library, corners, mission })
  })
}
