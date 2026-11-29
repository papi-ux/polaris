import { test, expect } from './fixtures/mocked.js'

// The saved game's Save Backups panel on the real built console, against a scripted host that keeps
// Ludusavi's answers in memory. Every mutation the page sends is recorded; previews and Cancel must
// send none.
const uuid = '11111111-2222-4333-8444-555555555555'
const saves = ['~/.local/share/fixture-quest/saves/slot1.sav', '~/.local/share/fixture-quest/saves/settings.ini']

async function mockHost(page) {
  await page.addInitScript(() => {
    localStorage.setItem('polaris-theme', 'polaris')
    window.EventSource = class { close() {} }
  })
  const writes = []
  let state = { revision: 4, destination: null, keep: 5, title: null, backups: [], data: false }
  const status = () => ({
    status: true, revision: state.revision, busy: false, installed: true, active: true,
    state: !state.data ? 'data-missing' : !state.destination ? 'destination-missing' : !state.title ? 'title-missing' : 'ready',
    ludusavi: { found: true, version: '0.31.0' }, data: { present: state.data, installed_copy: true },
    destination: state.destination, keep: state.keep,
    game: { uuid, name: 'My Quest (player title)', title: state.title, running: false },
  })
  const preview = change => ({ count: 2, bytes: 18, change, truncated: false, failed: 0, review: 'r-' + change + state.backups.length,
    files: saves.map((path, i) => ({ path, bytes: 9, change: i === 0 ? change : 'Same', ignored: false, failed: false })) })
  await page.route('**/api/**', async route => {
    const request = route.request(), path = new URL(request.url()).pathname
    if (path === '/api/configLocale') return route.fulfill({ json: { locale: 'en' } })
    if (path === '/api/config') return route.fulfill({ json: { status: true, platform: 'linux', version: '1.5.1' } })
    if (path === '/api/apps') return route.fulfill({ json: { status: true, current_app: '', current_app_available: true, host_name: 'Fixture Host', host_uuid: 'fixture-host',
      apps: [{ uuid, name: 'My Quest (player title)', cmd: 'quest', 'steam-appid': '990001' }] } })
    if (path === '/api/library/catalog') {
      const body = request.method() === 'POST' ? request.postDataJSON() : { action: 'list' }
      if (body.action === 'list') return route.fulfill({ json: { status: true, revision: state.revision, packages: [], order: [] } })
      if (!body.action?.startsWith('save-backups-')) return route.fulfill({ json: { status: true, revision: state.revision, packages: [], order: [], available: [] } })
      if (body.action === 'save-backups-status') return route.fulfill({ json: status() })
      writes.push(body)
      const ok = extra => route.fulfill({ json: { status: true, revision: state.revision, ...extra } })
      switch (body.action) {
        case 'save-backups-data': state.data = true; return ok({})
        case 'save-backups-destination': state.destination = '/tmp/fixture-player/Game Save Backups'; state.keep = body.keep; state.revision++; return ok({ destination: state.destination, keep: body.keep })
        case 'save-backups-find': return ok({ candidates: [{ title: 'Fixture Quest', score: 1 }, { title: 'Fixture Quest: Remastered', score: 0.8 }] })
        case 'save-backups-title': state.title = body.title; state.revision++; return ok({ title: body.title })
        case 'save-backups-preview': return ok({ preview: preview(state.backups.length ? 'Different' : 'New') })
        case 'save-backups-backup':
          state.backups.unshift({ name: 'backup-2026112311' + String(state.backups.length).padStart(4, '0') + 'Z', when: `2026-11-23T11:0${state.backups.length}:00Z` })
          return ok({ result: 'backed-up', files: preview('New'), backups: state.backups })
        case 'save-backups-list': return ok({ backups: state.backups })
        case 'save-backups-restore-preview': return ok({ preview: preview('Different'), backup: body.backup })
        case 'save-backups-restore': return ok({ result: 'restored', files: preview('Different'), backup: body.backup })
      }
      return route.fulfill({ status: 400, json: { status: false, error: 'unexpected' } })
    }
    expect(request.method(), path).toBe('GET')
    return route.fulfill({ json: { status: true, streaming: false } })
  })
  return writes
}

const shots = process.env.SAVE_BACKUPS_SHOTS
async function shoot(page, name) {
  if (shots) await page.screenshot({ path: `${shots}/${name}.png` })
}
async function noSideways(page, width) {
  const [scroll, client] = await page.evaluate(() => [document.documentElement.scrollWidth, document.documentElement.clientWidth])
  expect(scroll, `page overflow at ${width}`).toBeLessThanOrEqual(client)
}

for (const width of [390, 1280]) {
  test(`backs up and restores one game's saves from its editor at ${width}px`, async ({ page }) => {
    await page.setViewportSize({ width, height: 900 })
    await page.emulateMedia({ reducedMotion: 'reduce' })
    const writes = await mockHost(page)
    await page.goto('/#/apps')
    const more = page.locator(`[data-library-more="${uuid}"]`)
    await more.locator('summary').click()
    await more.getByRole('button', { name: 'Edit My Quest (player title)' }).click()
    const panel = page.locator('[data-save-backups]')
    await panel.locator('summary').click()
    await expect(panel.locator('[data-save-backups-state]')).toHaveAttribute('data-state', 'data-missing')
    await panel.locator('[data-save-backups-data-copy]').click()
    await panel.locator('[data-save-backups-destination-input]').fill('~/Game Save Backups')
    await panel.locator('[data-save-backups-keep]').selectOption('3')
    await panel.locator('[data-save-backups-destination-save]').click()
    await panel.locator('[data-save-backups-find]').click()
    await panel.locator('input[data-save-backups-title-choice="Fixture Quest"]').check()
    await panel.locator('[data-save-backups-title-use]').click()
    await expect(panel.locator('[data-save-backups-state]')).toHaveText('Ready, with Ludusavi 0.31.0.')

    await panel.locator('[data-save-backups-preview]').click()
    await expect(panel.locator('[data-save-backups-file]')).toHaveCount(2)
    await expect(panel.getByRole('heading', { name: 'Files to Back Up' })).toBeFocused()
    await noSideways(page, width)
    await shoot(page, `save-backups-preview-${width}`)
    const before = writes.length
    await panel.locator('[data-save-backups-cancel]').click()
    await expect(panel.locator('[data-save-backups-result]')).toHaveText('Nothing was changed.')
    expect(writes.length).toBe(before)

    await panel.locator('[data-save-backups-preview]').click()
    await panel.locator('[data-save-backups-backup-now]').click()
    await expect(panel.locator('[data-save-backups-result]')).toHaveText('Backed up 2 files (18 B).')
    await panel.locator('[data-save-backups-preview]').click()
    await panel.locator('[data-save-backups-backup-now]').click()
    await panel.locator('[data-save-backups-list]').click()
    const versions = panel.locator('input[data-save-backups-version]')
    await expect(versions).toHaveCount(2)
    await versions.last().check()
    await panel.locator('[data-save-backups-restore-preview]').click()
    await expect(panel.locator('[data-save-backups-restore-now]')).toBeDisabled()
    await panel.locator('[data-save-backups-restore-confirm]').check()
    await noSideways(page, width)
    await shoot(page, `save-backups-restore-${width}`)
    await panel.locator('[data-save-backups-restore-now]').click()
    await expect(panel.locator('[data-save-backups-result]')).toContainText('Restored the backup from')
    const restore = writes.find(w => w.action === 'save-backups-restore')
    expect(restore.backup).toBe(await versions.last().getAttribute('data-save-backups-version'))
    expect(writes.map(w => w.action)).toEqual(['save-backups-data', 'save-backups-destination', 'save-backups-find', 'save-backups-title',
      'save-backups-preview', 'save-backups-preview', 'save-backups-backup', 'save-backups-preview', 'save-backups-backup',
      'save-backups-list', 'save-backups-restore-preview', 'save-backups-restore'])
    expect(writes.every(w => w.uuid === uuid)).toBe(true)
  })
}
