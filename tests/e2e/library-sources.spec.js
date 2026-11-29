import { test, expect } from './fixtures/mocked.js'
import { writeFileSync } from 'node:fs'
import { installed, offers, pin, returningApps, returningRecords, sourcesHost } from './fixtures/library-sources-host.js'

// The Library's Sources view (#758) on the real built console against a scripted host. Games and Sources are
// the Library's two views. Sources shows the launchers the host found, the sources always offered, every
// installed source in its own state, and the artwork providers in priority order. Each write waits for the
// press that names it: Connect installs and grants, Find runs one discovery, and Confirm Import saves one game.
// beta.1 baseline (issue 743): reaching Heroic took 2 actions, connecting it 3, saving its first game 6, and a
// returning player needed 3 to see Linked.
const shots = process.env.SOURCES_SHOTS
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
async function target(locator, label) {
  const box = await locator.boundingBox()
  expect(box, `${label} shown`).not.toBeNull()
  expect(box.height, `${label} height`).toBeGreaterThanOrEqual(43.5)
  expect(box.width, `${label} width`).toBeGreaterThanOrEqual(43.5)
}
const escape = text => text.replace(/[.*+?^${}()|[\]\\]/g, '\\$&')
// One counted player action: a press or a click.
function counter() {
  const steps = []
  return { steps, async press(locator, name) { await locator.click(); steps.push(name) } }
}
const tab = (page, view) => page.locator(`[role="tablist"][aria-label="Library"] [data-library-view-tab="${view}"]`)
const panel = page => page.locator('#library-sources-panel[data-library-sources]')
const card = (page, id) => panel(page).locator(`[data-source-card="${id}"]`)
const writes = host => host.writes.map(write => write.action || write.path)

for (const view of [{ width: 390, height: 844 }, { width: 1280, height: 900 }]) {
  test(`a player connects the Heroic the host found and saves a game in four actions at ${view.width}px`, async ({ page }, testInfo) => {
    await page.setViewportSize(view)
    await page.emulateMedia({ reducedMotion: 'reduce' })
    const host = await sourcesHost(page, { presence: { 'heroic-epic': 'flatpak' }, apps: returningApps() })
    const act = counter()
    await page.goto('/#/apps')
    await expect(page.locator('[data-library-body] [data-library-uuid]').first()).toBeVisible()
    await expect(tab(page, 'games')).toHaveAttribute('aria-selected', 'true')
    await expect(tab(page, 'sources')).toHaveAttribute('aria-selected', 'false')
    await target(tab(page, 'sources'), 'Sources tab')

    await act.press(tab(page, 'sources'), 'Sources')
    await expect(page).toHaveURL(/#\/apps\?view=sources$/)
    await expect(tab(page, 'sources')).toHaveAttribute('aria-selected', 'true')
    await expect(panel(page).locator('[data-library-sources-title]')).toHaveText('Game Sources')
    const heroic = card(page, 'heroic-epic')
    await expect(heroic).toHaveAttribute('data-source-state', 'found')
    await expect(heroic).toHaveAttribute('data-launcher-presence', 'flatpak')
    // Everything the player approves is on the card before its only write.
    await expect(heroic.locator('[data-source-reason]')).toHaveText('Launcher found on this PC · Flatpak')
    await expect(heroic.locator('[data-source-access]')).toContainText(offers.heroic.access)
    await expect(heroic.locator('[data-plugin-meta]')).toHaveText('Polaris · v2.0.0 · Polaris Catalog · Compatible')
    await heroic.locator('[data-source-details] summary').click()
    await expect(heroic.locator('[data-source-details]')).toContainText(offers.heroic.digest)
    await expect(heroic.locator('[data-source-details]')).toContainText('Catalog API 5. This host supports 14.')
    await heroic.locator('[data-source-details] summary').click()
    const connect = heroic.locator('[data-source-connect="heroic-epic"]')
    await expect(connect).toHaveText('Connect Heroic games')
    await expect(connect).toHaveAccessibleDescription(new RegExp(escape(offers.heroic.access)))
    await target(connect, 'Connect')
    // Not found here, so not offered here: Steam and Lutris wait under Browse All Sources.
    await expect(card(page, 'steam')).toHaveCount(0)
    await expect(card(page, 'lutris')).toHaveCount(0)
    await expect(card(page, 'rom-folders')).toHaveAttribute('data-source-state', 'available')
    await expect(card(page, 'linux-game-shortcuts')).toHaveAttribute('data-source-state', 'available')
    await expect(panel(page).locator('[data-source-browse]')).toHaveAttribute('href', '#/plugins?filter=source&from=library')
    expect(host.writes).toEqual([])
    await noSideways(page, 'found')
    await shoot(page, testInfo, `sources-found-${view.width}`)

    await act.press(connect, 'Connect Heroic games')
    const find = card(page, 'heroic-epic').locator('[data-source-find="heroic-epic"]')
    await expect(find).toBeFocused()
    await expect(find).toHaveText('Find Heroic Games')
    await expect(card(page, 'heroic-epic')).toHaveAttribute('data-source-state', 'connected')
    await expect(card(page, 'heroic-epic').locator('[data-source-status]')).toHaveText('Heroic games connected. Access granted.')
    expect(writes(host)).toEqual(['install', 'grant'])
    expect(host.writes[0]).toMatchObject({ id: 'heroic-epic', repository: 'heroic-epic', index_sha256: pin, confirmed: offers.heroic.digest, grant: false })
    expect(host.reads.discover || 0).toBe(0)
    await shoot(page, testInfo, `sources-connected-${view.width}`)

    await act.press(find, 'Find Heroic Games')
    await expect(page).toHaveURL(/#\/apps\?view=sources&find=heroic-epic$/)
    const review = page.locator('[data-library-source-review="heroic-epic"]')
    await expect(review.locator('#library-source-review-title')).toBeFocused()
    await expect(review.locator('#library-source-review-title')).toHaveText('Heroic Games')
    await expect(review.locator('[data-source-record]')).toHaveCount(2)
    expect(host.reads.discover).toBe(1)
    await noSideways(page, 'review')
    await shoot(page, testInfo, `sources-review-${view.width}`)

    await act.press(review.locator('[data-record-confirm="gog:harbor"]'), 'Confirm Import')
    await expect(review.locator('[data-source-record="gog:harbor"] [data-record-outcome-text]')).toHaveText('Imported')
    expect(writes(host)).toEqual(['install', 'grant', 'confirm-import'])
    await shoot(page, testInfo, `sources-imported-${view.width}`)
    // Reach 1 (beta.1: 2), connect 2 (3), save 4 (6).
    expect(act.steps).toEqual(['Sources', 'Connect Heroic games', 'Find Heroic Games', 'Confirm Import'])
    writeFileSync(testInfo.outputPath('actions.json'), JSON.stringify({ width: view.width, path: act.steps, reach: 1, connect: 2, save: 4, baseline: { reach: 2, connect: 3, save: 6 } }, null, 2))

    // View in Library returns to Games with the saved game focused.
    await review.locator('[data-record-view="U-GOG-HARBOR"]').click()
    await expect(tab(page, 'games')).toHaveAttribute('aria-selected', 'true')
    await expect(page.locator('[data-library-uuid="U-GOG-HARBOR"]')).toBeFocused()
  })

  test(`a returning player finds Heroic games in two actions at ${view.width}px`, async ({ page }, testInfo) => {
    await page.setViewportSize(view)
    await page.emulateMedia({ reducedMotion: 'reduce' })
    const host = await sourcesHost(page, { packages: [installed(offers.heroic)], apps: returningApps(),
      discover: { 'heroic-epic': { records: returningRecords, input_state: 'available' } } })
    const act = counter()
    await page.goto('/#/apps')
    await expect(page.locator('[data-library-body] [data-library-uuid]').first()).toBeVisible()
    await act.press(tab(page, 'sources'), 'Sources')
    const heroic = card(page, 'heroic-epic')
    await expect(heroic).toHaveAttribute('data-source-state', 'connected')
    await expect(heroic.locator('[data-source-status]')).toHaveText('Heroic games connected. Access granted.')
    await shoot(page, testInfo, `sources-returning-${view.width}`)
    await act.press(heroic.locator('[data-source-find="heroic-epic"]'), 'Find Heroic Games')
    const review = page.locator('[data-library-source-review="heroic-epic"]')
    await expect(review.locator('[data-source-record="gog:harbor"]')).toContainText('Linked')
    await expect(review.locator('[data-record-confirm="epic:skyline"]')).toHaveText('Confirm Import')
    expect(act.steps).toEqual(['Sources', 'Find Heroic Games'])
    expect(host.writes).toEqual([])
    await shoot(page, testInfo, `sources-returning-review-${view.width}`)
    writeFileSync(testInfo.outputPath('actions.json'), JSON.stringify({ width: view.width, path: act.steps, returning: 2, baseline: { returning: 3 } }, null, 2))
  })
}

for (const [label, presence, found] of [
  ['Steam only', { steam: 'native' }, ['steam']],
  ['Lutris only', { lutris: 'flatpak' }, ['lutris']],
  ['Steam, Heroic and Lutris', { steam: 'native', 'heroic-epic': 'flatpak', lutris: 'native' }, ['steam', 'heroic-epic', 'lutris']],
  ['no launcher', {}, []],
]) {
  test(`the host found ${label}: those lead, and ROM Folders and Linux Game Shortcuts are always offered`, async ({ page }, testInfo) => {
    await page.setViewportSize({ width: 1280, height: 900 })
    const host = await sourcesHost(page, { presence })
    await page.goto('/#/apps?view=sources')
    await expect(card(page, 'rom-folders')).toBeVisible()
    const shown = await panel(page).locator('[data-source-group="found"] [data-source-card]').evaluateAll(nodes => nodes.map(node => node.dataset.sourceCard))
    expect(shown.sort()).toEqual([...found].sort())
    for (const id of found) {
      await expect(card(page, id)).toHaveAttribute('data-launcher-presence', presence[id])
      await expect(card(page, id).locator('[data-source-reason]')).toHaveText(`Launcher found on this PC · ${presence[id] === 'native' ? 'Native' : 'Flatpak'}`)
    }
    if (!found.length) {
      await expect(panel(page).locator('[data-source-group="found"]')).toHaveCount(0)
      await expect(panel(page).locator('[data-source-none]')).toHaveText('Polaris didn’t find Steam, Heroic or Lutris on this PC. You can still connect ROM folders or your Linux game shortcuts, or browse all sources.')
    }
    for (const id of ['rom-folders', 'linux-game-shortcuts']) {
      await expect(panel(page).locator(`[data-source-group="more"] [data-source-card="${id}"]`)).toHaveAttribute('data-source-state', 'available')
    }
    await expect(card(page, 'rom-folders').locator('[data-source-reason]')).toHaveText('Choose a game folder and an installed emulator, then review SNES, Genesis and other supported games.')
    await expect(card(page, 'rom-folders').locator('[data-source-connect="rom-folders"]')).toHaveText('Connect ROM Folders')
    expect(host.writes).toEqual([])
    await shoot(page, testInfo, `sources-presence-${found.join('-') || 'none'}-1280`)
  })
}

test('Games keeps its search, selection, scroll and focus while the player visits Sources, by keyboard and by Back', async ({ page }) => {
  await page.setViewportSize({ width: 1280, height: 900 })
  await page.emulateMedia({ reducedMotion: 'reduce' })
  const host = await sourcesHost(page, { packages: [installed(offers.heroic)], apps: returningApps() })
  await page.goto('/#/apps')
  await page.locator('[data-library-search]').fill('Synthetic Game 01')
  await page.locator('[data-library-select-toggle]').click()
  const firstGame = page.locator('[data-library-body] [data-library-uuid]').first()
  await page.locator(`[data-library-select="${await firstGame.getAttribute('data-library-uuid')}"]`).check()
  await expect(page.locator('[data-library-selection-count]')).toHaveText('1 selected')
  await page.locator('#polaris-main').evaluate(node => { node.scrollTop = 120 })

  // The tabs are one stop: arrows move between them and Enter opens one.
  await tab(page, 'games').focus()
  await page.keyboard.press('ArrowRight')
  await expect(tab(page, 'sources')).toBeFocused()
  await expect(tab(page, 'games')).toHaveAttribute('tabindex', '-1')
  // Where the page is when the player leaves, with the tabs in reach.
  const scrolled = await page.locator('#polaris-main').evaluate(node => node.scrollTop)
  await page.keyboard.press('Enter')
  await expect(page).toHaveURL(/#\/apps\?view=sources$/)
  await expect(tab(page, 'sources')).toHaveAttribute('aria-selected', 'true')
  await expect(page.locator('#library-games-panel')).toBeHidden()
  const find = card(page, 'heroic-epic').locator('[data-source-find="heroic-epic"]')
  await find.focus()
  await page.keyboard.press('Enter')
  await expect(page.locator('#library-source-review-title')).toBeFocused()
  await page.locator('[data-library-source-review-close]').click()
  await expect(page).toHaveURL(/#\/apps\?view=sources$/)
  await expect(find).toBeFocused()

  await page.goBack()
  await expect(page).toHaveURL(/#\/apps$/)
  await expect(tab(page, 'games')).toHaveAttribute('aria-selected', 'true')
  await expect(page.locator('[data-library-search]')).toHaveValue('Synthetic Game 01')
  await expect(page.locator('[data-library-selection-count]')).toHaveText('1 selected')
  await expect.poll(() => page.locator('#polaris-main').evaluate(node => node.scrollTop)).toBe(scrolled)
  await expect(tab(page, 'games')).toBeFocused()
  await page.goForward()
  await expect(tab(page, 'sources')).toHaveAttribute('aria-selected', 'true')
  expect(host.writes).toEqual([])
})

test('Back through the Marketplace shows Sources as it is now and Games as the player left it', async ({ page }, testInfo) => {
  await page.setViewportSize({ width: 1280, height: 900 })
  await page.emulateMedia({ reducedMotion: 'reduce' })
  const host = await sourcesHost(page, { packages: [installed(offers.heroic)], apps: returningApps() })
  await page.goto('/#/apps')
  await page.locator('[data-library-search]').fill('Synthetic Game 01')
  await page.locator('[data-library-select-toggle]').click()
  const ids = await page.locator('[data-library-body] [data-library-uuid]').evaluateAll(nodes => nodes.slice(0, 2).map(node => node.dataset.libraryUuid))
  for (const id of ids) await page.locator(`[data-library-select="${id}"]`).check()
  await expect(page.locator('[data-library-selection-count]')).toHaveText('2 selected')
  await expect(page.locator(`[data-library-select="${ids[1]}"]`)).toBeFocused()
  // Scrolled past it, then up again to the tabs: the last control used in Games is the anchor.
  await page.locator('#polaris-main').evaluate(node => { node.scrollTop = node.scrollHeight })

  await tab(page, 'sources').click()
  await expect(card(page, 'heroic-epic')).toHaveAttribute('data-source-state', 'connected')
  await card(page, 'heroic-epic').locator('[data-source-manage="heroic-epic"]').click()
  await expect(page).toHaveURL(/#\/plugins\?filter=source&from=library&focus=heroic-epic$/)
  // An ordinary change in the Marketplace: revoke Heroic's access.
  const market = page.locator('article[data-plugin="heroic-epic"]')
  await market.locator('[data-plugin-manage] summary').click()
  await market.getByRole('button', { name: 'Revoke Access' }).click()
  await expect.poll(() => writes(host)).toEqual(['revoke'])

  await page.goBack()
  await expect(page).toHaveURL(/#\/apps\?view=sources$/)
  await expect(card(page, 'heroic-epic')).toHaveAttribute('data-source-state', 'installed')
  await expect(card(page, 'heroic-epic').locator('[data-source-grant="heroic-epic"]')).toBeVisible()
  await expect(card(page, 'heroic-epic').locator('[data-source-find]')).toHaveCount(0)
  await shoot(page, testInfo, 'sources-after-marketplace-1280')

  await page.goBack()
  await expect(page).toHaveURL(/#\/apps$/)
  await expect(tab(page, 'games')).toHaveAttribute('aria-selected', 'true')
  await expect(page.locator('[data-library-search]')).toHaveValue('Synthetic Game 01')
  await expect(page.locator('[data-library-selection-count]')).toHaveText('2 selected')
  for (const id of ids) await expect(page.locator(`[data-library-select="${id}"]`)).toBeChecked()
  await expect(page.locator(`[data-library-select="${ids[1]}"]`)).toBeFocused()
  await expect(page.locator(`[data-library-select="${ids[1]}"]`)).toBeInViewport()
  expect(writes(host)).toEqual(['revoke'])
})

test('an empty ROM Folders leads to its folder settings, and Linux Game Shortcuts finds games in one press', async ({ page }, testInfo) => {
  await page.setViewportSize({ width: 390, height: 844 })
  await page.emulateMedia({ reducedMotion: 'reduce' })
  const shortcut = { source_id: 'linux-game-shortcuts', record_id: 'desktop:lantern', title: 'Lantern Drift', decision: 'import', review: 'r-lantern',
    launch: { action: 'desktop', target: 'lantern-drift.desktop', installation: 'native' }, legacy: { source: 'linux-game-shortcuts', desktop_id: 'lantern-drift.desktop' } }
  const host = await sourcesHost(page, { packages: [installed(offers.rom), installed(offers.shortcuts)],
    discover: { 'linux-game-shortcuts': { records: [shortcut], input_state: 'available' }, 'rom-folders': { records: [], input_state: 'unconfigured' } } })
  await page.goto('/#/apps?view=sources')
  const rom = card(page, 'rom-folders')
  await expect(rom.locator('[data-source-rom-folders]')).toHaveText('No folders yet')
  await expect(rom.locator('[data-source-find]')).toHaveCount(0)
  const add = rom.locator('[data-source-rom-add]')
  await expect(add).toHaveText('Add a ROM Folder')
  await target(add, 'Add a ROM Folder')
  await shoot(page, testInfo, 'sources-rom-empty-390')
  await add.click()
  const review = page.locator('[data-library-source-review="rom-folders"]')
  await expect(review.locator('#library-source-review-title')).toHaveText('Games in ROM Folders')
  await expect(review.locator('[data-rom-manage]')).toHaveAttribute('aria-expanded', 'true')
  await expect(review.locator('[data-rom-browse]')).toBeFocused()
  expect(host.reads.discover || 0).toBe(0)
  await shoot(page, testInfo, 'sources-rom-settings-390')
  await review.locator('[data-library-source-review-close]').click()
  await expect(add).toBeFocused()

  const find = card(page, 'linux-game-shortcuts').locator('[data-source-find="linux-game-shortcuts"]')
  await expect(find).toHaveText('Find Games in Linux Game Shortcuts')
  await find.click()
  await expect(page.locator('#library-source-review-title')).toHaveText('Games in Linux Game Shortcuts')
  await expect(page.locator('[data-source-record="desktop:lantern"]')).toContainText('Lantern Drift')
  expect(host.reads.discover).toBe(1)
  expect(host.writes).toEqual([])
  await shoot(page, testInfo, 'sources-shortcuts-review-390')
})

test('ROM Folders with folders finds games, and Manage ROM Folders opens its settings without discovering', async ({ page }) => {
  await page.setViewportSize({ width: 1280, height: 900 })
  const host = await sourcesHost(page, { packages: [installed(offers.rom)], romFolders: [{ id: 'f1', path: '/games/snes', preset: 'snes', installation: 'native' }, { id: 'f2', path: '/games/md', preset: 'genesis', installation: 'flatpak' }] })
  await page.goto('/#/apps?view=sources')
  const rom = card(page, 'rom-folders')
  await expect(rom.locator('[data-source-rom-folders]')).toHaveText('2 folders')
  await expect(rom.locator('[data-source-find="rom-folders"]')).toHaveText('Find Games in ROM Folders')
  await rom.locator('[data-source-rom-manage]').click()
  await expect(page.locator('[data-library-source-review="rom-folders"] [data-rom-manage]')).toHaveAttribute('aria-expanded', 'true')
  expect(host.reads.discover || 0).toBe(0)
  expect(host.writes).toEqual([])
})

test('a canceled review writes nothing, and an address never discovers', async ({ page }) => {
  await page.setViewportSize({ width: 390, height: 844 })
  const host = await sourcesHost(page, { packages: [installed(offers.heroic)] })
  await page.goto('/#/apps?view=sources')
  await card(page, 'heroic-epic').locator('[data-source-find="heroic-epic"]').click()
  await expect(page.locator('[data-source-record]')).toHaveCount(2)
  expect(host.reads.discover).toBe(1)
  await page.goBack()
  await expect(page).toHaveURL(/#\/apps\?view=sources$/)
  await expect(card(page, 'heroic-epic').locator('[data-source-find="heroic-epic"]')).toBeFocused()
  await page.goForward()
  await expect(page.locator('[data-library-source-review="heroic-epic"]')).toBeVisible()
  await expect(page.locator('[data-review-games="heroic-epic"]')).toBeVisible()
  await expect(page.locator('[data-source-record]')).toHaveCount(0)
  expect(host.reads.discover).toBe(1)
  await page.goto('/#/apps?view=sources&find=heroic-epic')
  await page.reload()
  await expect(page.locator('[data-library-source-review="heroic-epic"] [data-review-games="heroic-epic"]')).toBeVisible()
  await expect(page.locator('[data-source-record]')).toHaveCount(0)
  expect(host.reads.discover).toBe(1)
  expect(host.writes).toEqual([])
})

for (const width of [390, 1280]) {
  test(`an installed source shows its own state: access off, an update, and an offline catalog at ${width}px`, async ({ page }, testInfo) => {
    await page.setViewportSize({ width, height: 900 })
    // Access off: the source is installed, so its card offers Grant Access, and then Find.
    let host = await sourcesHost(page, { packages: [installed(offers.heroic, { granted: false, state: 'denied' })] })
    await page.goto('/#/apps?view=sources')
    let heroic = card(page, 'heroic-epic')
    await expect(heroic).toHaveAttribute('data-source-state', 'installed')
    await expect(heroic.locator('[data-source-status]')).toHaveText('Heroic games disconnected. Access off.')
    await expect(heroic.locator('[data-source-find]')).toHaveCount(0)
    await shoot(page, testInfo, `sources-access-off-${width}`)
    await heroic.locator('[data-source-grant="heroic-epic"]').click()
    await expect(heroic.locator('[data-source-find="heroic-epic"]')).toBeFocused()
    expect(writes(host)).toEqual(['grant'])
    await page.unrouteAll({ behavior: 'ignoreErrors' })

    // An update never takes Find away; reviewing it happens in the Marketplace.
    host = await sourcesHost(page, { packages: [installed(offers.heroic)], available: [{ ...offers.heroic, version: '2.1.0', digest: 'e'.repeat(64) }, offers.rom, offers.shortcuts] })
    await page.goto('/#/apps?view=sources')
    await page.reload()
    heroic = card(page, 'heroic-epic')
    await expect(heroic.locator('[data-plugin-update]')).toHaveText('Update Available · v2.1.0')
    await expect(heroic.locator('[data-source-find="heroic-epic"]')).toBeVisible()
    await expect(heroic.locator('[data-source-update="heroic-epic"]')).toHaveAttribute('href', '#/plugins?filter=source&from=library&focus=heroic-epic')
    await expect(heroic.locator('[data-source-manage="heroic-epic"]')).toHaveAttribute('href', '#/plugins?filter=source&from=library&focus=heroic-epic')
    await shoot(page, testInfo, `sources-update-${width}`)
    expect(host.writes).toEqual([])
    await page.unrouteAll({ behavior: 'ignoreErrors' })

    // Offline: installed sources keep working; Try Again reads again and changes nothing.
    host = await sourcesHost(page, { packages: [installed(offers.heroic)], offline: true })
    await page.goto('/#/apps?view=sources')
    await page.reload()
    await expect(panel(page).locator('[data-source-offline]')).toContainText('Your connected sources still work.')
    await expect(card(page, 'heroic-epic').locator('[data-source-find="heroic-epic"]')).toBeVisible()
    await expect(card(page, 'rom-folders')).toHaveCount(0)
    await shoot(page, testInfo, `sources-offline-${width}`)
    const browses = host.reads.browse
    await panel(page).locator('[data-source-retry]').click()
    await expect.poll(() => host.reads.browse).toBe(browses + 1)
    expect(host.writes).toEqual([])
    if (width === 390) await noSideways(page, 'offline')
  })
}

test('a refused Connect and an unreadable source keep their reasons with the card', async ({ page }, testInfo) => {
  await page.setViewportSize({ width: 390, height: 844 })
  const host = await sourcesHost(page, { presence: { 'heroic-epic': 'native' }, packages: [installed(offers.rom)], refuse: { install: 'Fixture host refuses this change' },
    romFolders: [{ id: 'f1', path: '/games/snes', preset: 'snes', installation: 'native' }], discover: { 'rom-folders': { records: [], input_state: 'denied' } } })
  await page.goto('/#/apps?view=sources')
  const connect = card(page, 'heroic-epic').locator('[data-source-connect="heroic-epic"]')
  await connect.focus()
  await page.keyboard.press('Enter')
  await expect(card(page, 'heroic-epic').locator('[data-source-error="heroic-epic"]')).toContainText('Fixture host refuses this change')
  await expect(card(page, 'heroic-epic')).toHaveAttribute('data-source-state', 'found')
  // The refused index is not reused: the next step is a read-only Browse Again, which then returns to Connect.
  const again = panel(page).locator('[data-source-recheck] button')
  await expect(again).toBeFocused()
  expect(writes(host)).toEqual(['install'])
  const browses = host.reads.browse
  await page.keyboard.press('Enter')
  await expect.poll(() => host.reads.browse).toBe(browses + 1)
  await expect(panel(page).locator('[data-source-recheck]')).toHaveCount(0)
  await expect(connect).toBeVisible()
  expect(writes(host)).toEqual(['install'])
  await shoot(page, testInfo, 'sources-refused-390')
  await card(page, 'rom-folders').locator('[data-source-find="rom-folders"]').click()
  await expect(page.locator('#library-source-review-title')).toHaveText('Games in ROM Folders')
  await expect(page.locator('[data-library-source-review="rom-folders"]')).toContainText('Polaris cannot read the source files. Check their permissions and try again.')
  await shoot(page, testInfo, 'sources-unreadable-390')
})

test('artwork providers show in the host’s priority order, with the Marketplace’s edit route', async ({ page }, testInfo) => {
  await page.setViewportSize({ width: 390, height: 844 })
  await sourcesHost(page, { packages: [installed(offers.heroic), installed(offers.steamgriddb), installed(offers.wikimedia)], order: ['wikimedia', 'steamgriddb'] })
  await page.goto('/#/apps?view=sources')
  const order = panel(page).locator('[data-source-artwork-order] [data-source-artwork]')
  await expect(order).toHaveCount(2)
  expect(await order.evaluateAll(nodes => nodes.map(node => node.dataset.sourceArtwork))).toEqual(['wikimedia', 'steamgriddb'])
  await expect(order.first()).toContainText('Wikidata & Wikimedia Commons')
  await expect(panel(page).locator('[data-source-artwork-edit]')).toHaveAttribute('href', '#/plugins?filter=artwork&from=library')
  await panel(page).locator('[data-source-artwork-order]').scrollIntoViewIfNeeded()
  await shoot(page, testInfo, 'sources-artwork-order-390')
})

test('Add games leads to Sources, and Browse All Sources keeps the Marketplace', async ({ page }) => {
  await page.setViewportSize({ width: 390, height: 844 })
  const host = await sourcesHost(page, { presence: { 'heroic-epic': 'flatpak' } })
  await page.goto('/#/apps')
  const add = page.locator('[data-library-add-panel]')
  await expect(add).toBeVisible()
  const manage = add.getByRole('link', { name: /Library Sources/ })
  await manage.click()
  await expect(page).toHaveURL(/#\/apps\?view=emulators$/)
  await expect(page.getByRole('heading', { name: 'Library Sources', exact: true })).toBeFocused()
  await expect(page.locator('[data-library-runtimes] summary').first()).toBeVisible()
  await page.getByRole('button', { name: 'Back to Add Games' }).click()
  await expect(manage).toBeFocused()
  expect(host.writes).toEqual([])
  await add.locator('[data-add-source]').click()
  await expect(page).toHaveURL(/#\/apps\?view=sources$/)
  await expect(panel(page).locator('[data-library-sources-title]')).toBeFocused()
  await panel(page).locator('[data-source-browse]').click()
  await expect(page).toHaveURL(/#\/plugins\?filter=source&from=library$/)
  await expect(page.locator('[data-suggestion="heroic-epic"] [data-suggestion-connect]')).toHaveText('Connect Heroic games')
})
