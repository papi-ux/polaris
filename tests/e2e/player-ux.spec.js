import { test, expect } from './fixtures/mocked.js'

// Library import review, Jump Back In pins, the Settings leave guard and the SteamGridDB key round trip,
// on the real built console against a host that answers every request. Catalog confirmations follow
// the host's rules: one at a time, each against the reviewed revision and the record's own token.
const sgdb = { id: 'steamgriddb', kind: 'artwork', name: 'SteamGridDB', version: '1.0.0', api: 3, publisher: 'Polaris', provider: 'steamgriddb',
  digest: '4038f5a5b7b43f73dd20cbc0ca2fda11de70ccddc63518bd6c6c33f4b56441bf', origin: 'repository', compatible: true, trust: 'repository-pinned',
  access: 'Send a selected game title or search to SteamGridDB and read artwork you choose', roles: ['poster', 'hero', 'logo', 'icon'],
  permissions: ['lookup-selected-game', 'read-provider-artwork'], installed: true, enabled: true, granted: true, state: 'enabled' }
const source = { id: 'fixture-source', kind: 'source', name: 'Fixture Shelf', version: '1.0.0', api: 2, publisher: 'Polaris', digest: 'f'.repeat(64),
  origin: 'repository', compatible: true, trust: 'repository-pinned', access: 'Read the shelf file you chose', installed: true, enabled: true, granted: true, state: 'enabled' }
const record = (record_id, title) => ({ source_id: 'fixture-source', record_id, title, decision: 'import', review: 'review-' + record_id,
  launch: { action: 'desktop-id', target: `org.example.${record_id}.desktop` } })
const records = [record('relay', 'Reed Relay'), record('relay-a', 'Reed Relay (Rev. A)'), record('lantern', 'Lantern Lines')]

async function mockHost(page, { theme = 'polaris' } = {}) {
  await page.addInitScript(skin => {
    if (!sessionStorage.getItem('player-ux-seeded')) {
      localStorage.setItem('polaris-theme', skin)
      sessionStorage.setItem('player-ux-seeded', '1')
    }
    window.EventSource = class { close() {} }
  }, theme)
  const writes = []
  let config = { status: true, platform: 'linux', version: '1.5.1', configuration_revision: 'a'.repeat(64), sunshine_name: 'Fixture Host',
    has_steamgriddb_api_key: false, beat_times_lookup: 'enabled', client_settings_live_fields: ['steamgriddb_api_key'], client_settings_restart_fields: ['sunshine_name'] }
  const apps = [
    { uuid: 'U-MANUAL', name: 'Reed Relay', cmd: 'manual-run', source: 'manual' },
    { uuid: 'U-SECOND', name: 'Second Game', cmd: 'run-second' },
  ]
  const imported = { relay: 'U-RELAY', 'relay-a': 'U-RELAY-A', lantern: 'U-LANTERN' }
  await page.route('**/api/**', async route => {
    const request = route.request(), path = new URL(request.url()).pathname
    if (path === '/api/configLocale') return route.fulfill({ json: { locale: 'en' } })
    if (path === '/api/covers/key/check') {
      return route.fulfill({ json: { status: true, code: 'steamgriddb_ok' } })
    }
    if (path === '/api/config') {
      if (['PATCH', 'POST'].includes(request.method())) {
        const body = request.postDataJSON(); writes.push({ path, body })
        config = { ...config, ...body, configuration_revision: 'b'.repeat(64), has_steamgriddb_api_key: config.has_steamgriddb_api_key || !!body.steamgriddb_api_key }
        delete config.steamgriddb_api_key
        return route.fulfill({ json: { status: true, configuration_revision: config.configuration_revision, restart_required: 'sunshine_name' in body } })
      }
      return route.fulfill({ json: config })
    }
    if (path === '/api/settings/metadata') return route.fulfill({ status: 404, json: { status: false } })
    if (path === '/api/apps') return route.fulfill({ json: { status: true, apps, current_app: '', current_app_available: true, host_name: 'Fixture Host', host_uuid: 'fixture-host' } })
    if (path === '/api/library/catalog') {
      const body = request.method() === 'POST' ? request.postDataJSON() : { action: 'list' }
      const listing = { status: true, revision: 4, packages: [source, sgdb], order: ['steamgriddb'], host_api: 7, error: '' }
      if (body.action === 'list') return route.fulfill({ json: listing })
      if (body.action === 'browse') return route.fulfill({ json: { ...listing, available: [], index_sha256: 'c'.repeat(64), repository_error: '' } })
      if (body.action === 'library-sources') return route.fulfill({ json: { status: true, connected: [{ id: source.id, name: source.name, digest: source.digest, batch: false }], visibility: [], revision: 4 } })
      if (body.action === 'discover') return route.fulfill({ json: { status: true, records, input_state: 'available', warnings: [], revision: 4 } })
      if (body.action === 'confirm-import') {
        writes.push({ path, body })
        const row = records.find(item => item.record_id === body.record_id)
        if (!row || body.revision !== 4 || body.review !== row.review) return route.fulfill({ status: 400, json: { status: false, error: 'The game or saved match changed. Review again.' } })
        apps.push({ uuid: imported[row.record_id], name: row.title, source: 'catalog', detached: ['run'], 'catalog-source-id': source.id, 'catalog-record-id': row.record_id })
        return route.fulfill({ json: { status: true, uuid: imported[row.record_id], name: row.title } })
      }
      return route.fulfill({ status: 409, json: { status: false, error: 'Fixture host refuses this change' } })
    }
    if (path === '/api/clients/list') return route.fulfill({ json: { status: true, named_certs: [] } })
    if (path === '/api/logs') return route.fulfill({ body: '' })
    // Anything else is a read; a stray mutation must never pass silently.
    expect(request.method(), path).toBe('GET')
    return route.fulfill({ json: { status: true, streaming: false } })
  })
  return writes
}

const shots = process.env.PLAYER_UX_SHOTS
async function shoot(page, name) {
  if (shots) await page.screenshot({ path: `${shots}/${name}.png` })
}
async function noSideways(page, width) {
  const [scroll, client] = await page.evaluate(() => [document.documentElement.scrollWidth, document.documentElement.clientWidth])
  expect(scroll, `page overflow at ${width}`).toBeLessThanOrEqual(client)
}

for (const width of [390, 1280]) {
  test(`imports several reviewed games and views one by its UUID at ${width}px`, async ({ page }) => {
    await page.setViewportSize({ width, height: 900 })
    await page.emulateMedia({ reducedMotion: 'reduce' })
    const writes = await mockHost(page)
    await page.goto('/#/apps?import=review&source=fixture-source')
    const review = page.locator('[data-source-choice="fixture-source"]')
    await expect(review.locator('[data-source-coverage="fixture-source"]')).toContainText('You review each game before it’s added.')
    await expect(page.locator('[data-source-record]')).toHaveCount(0)
    await review.getByRole('button', { name: 'Review Games' }).click()
    await expect(page.locator('[data-record-select]')).toHaveCount(3)
    await page.locator('[data-review-select-all]').click()
    await expect(page.locator('[data-review-confirm-selected]')).toHaveText('Import Selected (3)')
    await expect(page.locator('[data-review-select-all]')).toBeDisabled()
    await expect(page.locator('[data-review-clear]')).toBeEnabled()
    // The disabled control looks disabled and the available one does not, once the reduced-motion
    // transition has settled (it would otherwise be captured one state late).
    await expect.poll(() => page.evaluate(() => ['[data-review-select-all]', '[data-review-clear]']
      .map(selector => getComputedStyle(document.querySelector(selector)).opacity).join(','))).toBe('0.5,1')
    await noSideways(page, width)
    await shoot(page, `library-review-selected-${width}`)
    await page.locator('[data-review-confirm-selected]').click()
    const result = page.locator('[data-review-result]')
    await expect(result).toContainText('Imported 3 games.')
    await expect(result).toBeFocused()
    expect(writes.filter(write => write.body.action === 'confirm-import').map(write => [write.body.record_id, write.body.review])).toEqual(
      records.map(row => [row.record_id, row.review]))
    await expect(page.locator('[data-source-record]')).toHaveCount(3)
    await noSideways(page, width)
    await shoot(page, `library-review-result-${width}`)
    // The manual "Reed Relay" stays where it is; View in Library goes to the imported one.
    await page.locator('[data-source-record="relay"] [data-record-view]').focus()
    await page.keyboard.press('Enter')
    const target = page.locator('[data-library-uuid="U-RELAY"]')
    await expect(target).toBeFocused()
    await expect(target).toBeInViewport()
    await expect(page.locator('[data-library-uuid="U-MANUAL"]')).not.toHaveAttribute('data-library-focus-target', '')
    await shoot(page, `library-view-in-library-${width}`)
  })

  test(`pins a game to Jump Back In for this host and keeps it after reload at ${width}px`, async ({ page }) => {
    await page.setViewportSize({ width, height: 900 })
    const writes = await mockHost(page)
    await page.goto('/#/apps')
    const more = page.locator('[data-library-more="U-SECOND"]')
    await more.locator('summary').click()
    await more.locator('[data-library-pin="U-SECOND"]').click()
    await expect(more.locator('summary')).toBeFocused()
    await expect(page.locator('[data-quick-launch-app="U-SECOND"] [data-quick-pinned]')).toHaveText('Pinned')
    await expect(page.locator('[data-pin-scope]')).toHaveText('Pins stay in this browser.')
    await noSideways(page, width)
    await page.locator('.library-quick-launch-rail').scrollIntoViewIfNeeded()
    await shoot(page, `library-pinned-${width}`)
    await page.reload()
    await expect(page.locator('[data-quick-launch-app="U-SECOND"] [data-quick-pinned]')).toHaveText('Pinned')
    expect(await page.evaluate(() => localStorage.getItem('polaris.library-pins.v1.host.fixture-host'))).toBe('["U-SECOND"]')
    expect(writes).toEqual([])
  })

  test(`asks before leaving Settings with unsaved edits at ${width}px`, async ({ page }) => {
    await page.setViewportSize({ width, height: 900 })
    const writes = await mockHost(page)
    await page.goto('/#/config')
    const name = page.locator('#sunshine_name')
    await name.fill('Living Room')
    await page.evaluate(() => { window.location.hash = '#/apps' })
    const dialog = page.getByRole('dialog', { name: 'You Have Unsaved Settings' })
    await expect(dialog).toBeVisible()
    await expect(dialog.locator('[data-unsaved-keep]')).toBeFocused()
    await noSideways(page, width)
    await shoot(page, `settings-unsaved-dialog-${width}`)
    await page.keyboard.press('Escape')
    await expect(dialog).toBeHidden()
    await expect(page).toHaveURL(/#\/config$/)
    await expect(name).toHaveValue('Living Room')
    await page.evaluate(() => { window.location.hash = '#/apps' })
    await dialog.locator('[data-unsaved-save]').click()
    await expect(page).toHaveURL(/#\/apps$/)
    expect(writes.map(write => write.body.sunshine_name)).toEqual(['Living Room'])
    // Leaving never restarts Polaris.
    expect(writes.some(write => write.path.includes('restart'))).toBe(false)
  })

  test(`sets up the SteamGridDB key from its card and comes back to it at ${width}px`, async ({ page }) => {
    await page.setViewportSize({ width, height: 900 })
    const writes = await mockHost(page)
    await page.goto('/#/plugins?filter=artwork')
    const card = page.locator('[data-plugin="steamgriddb"]')
    await expect(card.locator('[data-artwork-key-state]')).toContainText('Needs Key')
    await noSideways(page, width)
    await card.scrollIntoViewIfNeeded()
    await shoot(page, `marketplace-steamgriddb-key-${width}`)
    await card.locator('[data-artwork-key-setup]').click()
    await expect(card.locator('[data-key-input]')).toBeFocused()
    await shoot(page, `marketplace-inline-key-${width}`)
    await card.locator('[data-key-input]').fill('fixture-key-value')
    await card.locator('[data-key-save]').click()
    await expect(page).toHaveURL(/#\/plugins\?filter=artwork$/)
    await expect(card.locator('[data-art-import-open-library]')).toBeFocused()
    await expect(card.locator('[data-artwork-key-state]')).toHaveText('A SteamGridDB key is saved on this host.')
    expect(page.url()).not.toContain('fixture-key-value')
    expect(await page.evaluate(() => JSON.stringify(localStorage) + JSON.stringify(sessionStorage))).not.toContain('fixture-key-value')
    expect(writes.map(write => write.body.steamgriddb_api_key)).toEqual(['fixture-key-value'])
  })
}
