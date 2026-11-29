import { flushPromises, mount } from '@vue/test-utils'
import { afterEach, describe, expect, it, vi } from 'vitest'

import GameSaveBackups from './components/GameSaveBackups.vue'

// The saved game's Save Backups panel against a scripted host. Each request is recorded so the
// tests can show which steps reach the host and which (previews, Cancel) change nothing.
const uuid = '11111111-2222-4333-8444-555555555555'
const ready = {
  status: true, revision: 7, state: 'ready', busy: false, installed: true, active: true,
  ludusavi: { found: true, version: '0.31.0' }, data: { present: true, installed_copy: false },
  destination: '/tmp/fixture-player/Game Save Backups', keep: 5,
  game: { uuid, name: 'My Quest (player title)', title: 'Fixture Quest', running: false },
}
const files = (change, list) => ({
  count: list.length, bytes: list.length * 9, change, truncated: false, failed: 0, review: 'review-' + change,
  files: list.map(([path, fileChange]) => ({ path, bytes: 9, change: fileChange, ignored: false, failed: false })),
})

function host(overrides = {}, steps = {}) {
  const calls = []
  let status = { ...ready, ...overrides }
  global.fetch = vi.fn(async (_url, options = {}) => {
    const body = JSON.parse(options.body)
    calls.push(body)
    const step = steps[body.action]
    if (body.action === 'save-backups-status') return { ok: true, json: async () => ({ ...status }) }
    if (typeof step === 'function') {
      const result = step(body, s => { status = { ...status, ...s } })
      if (result instanceof Error) return { ok: false, json: async () => ({ status: false, error: result.message }) }
      return { ok: true, json: async () => ({ status: true, revision: status.revision, ...result }) }
    }
    return { ok: false, json: async () => ({ status: false, error: 'unexpected ' + body.action }) }
  })
  return calls
}

let view
async function open(props = {}) {
  view = mount(GameSaveBackups, { props: { uuid, name: 'My Quest (player title)', ...props }, attachTo: document.body,
    global: { stubs: { RouterLink: { props: ['to'], template: '<a :data-to="JSON.stringify(to)"><slot /></a>' } } } })
  view.get('details').element.open = true
  await view.get('details').trigger('toggle')
  await flushPromises()
}
const press = async selector => { await view.get(selector).trigger('click'); await flushPromises() }
const actions = calls => calls.map(c => c.action)

afterEach(() => {
  view?.unmount()
  view = null
  delete global.fetch
  document.body.innerHTML = ''
})

describe('Save Backups states', () => {
  it.each([
    ['not-installed', 'Install Game Save Backups in the Marketplace', '[data-save-backups-marketplace]'],
    ['access-off', 'its access is off', '[data-save-backups-marketplace]'],
    ['ludusavi-missing', 'Polaris never installs it', '[data-save-backups-recheck]'],
    ['ludusavi-flatpak', 'only as a Flatpak', '[data-save-backups-recheck]'],
  ])('%s says why and offers only the next step', async (state, text, control) => {
    const calls = host({ state })
    await open()
    expect(view.get('[data-save-backups-state]').text()).toContain(text)
    expect(view.find(control).exists()).toBe(true)
    expect(view.find('[data-save-backups-preview]').exists()).toBe(false)
    expect(actions(calls)).toEqual(['save-backups-status'])
  })

  it('gets the save-location list only when the player chooses where from', async () => {
    const calls = host({ state: 'data-missing', data: { present: false, installed_copy: true } }, {
      'save-backups-data': (body, set) => { set({ state: 'destination-missing', destination: null, data: { present: true } }); return {} },
    })
    await open()
    expect(view.text()).toContain('Polaris never updates it on its own')
    await press('[data-save-backups-data-copy]')
    expect(calls.at(-2)).toMatchObject({ action: 'save-backups-data', source: 'installed', uuid, revision: 7 })
    expect(view.get('[data-save-backups-result]').text()).toBe('Polaris is using your Ludusavi’s save-location list.')
    expect(view.find('[data-save-backups-destination-input]').exists()).toBe(true)
  })

  it('remembers a folder and retention, and says where older backups stay', async () => {
    const calls = host({ state: 'destination-missing', destination: null }, {
      'save-backups-destination': (body, set) => { set({ state: 'title-missing', destination: '/tmp/fixture-player/Saves', keep: body.keep, revision: 8 }); return { destination: '/tmp/fixture-player/Saves', keep: body.keep } },
    })
    await open()
    await view.get('[data-save-backups-destination-input]').setValue('~/Saves')
    await view.get('[data-save-backups-keep]').setValue(3)
    await view.get('form').trigger('submit')
    await flushPromises()
    expect(calls.find(c => c.action === 'save-backups-destination')).toMatchObject({ path: '~/Saves', keep: 3, revision: 7 })
    expect(view.get('[data-save-backups-destination]').text()).toContain('Keeps 3 backups per game')
    await press('[data-save-backups-destination-change]')
    expect(view.text()).toContain('Backups already in /tmp/fixture-player/Saves stay there.')
  })

  it('finds titles, makes the player choose between several, and handles an unknown game', async () => {
    const calls = host({ state: 'title-missing', game: { ...ready.game, title: null } }, {
      'save-backups-find': () => ({ candidates: [{ title: 'Fixture Quest', score: 0.9 }, { title: 'Fixture Quest II', score: 0.8 }] }),
      'save-backups-title': (body, set) => { set({ state: 'ready', game: { ...ready.game, title: body.title } }); return { title: body.title } },
    })
    await open()
    expect(view.text()).toContain('Find the one for My Quest (player title).')
    await press('[data-save-backups-find]')
    expect(view.get('[data-save-backups-title-use]').attributes('disabled')).toBeDefined()
    await view.get('input[data-save-backups-title-choice="Fixture Quest II"]').setValue(true)
    await press('[data-save-backups-title-use]')
    expect(calls.find(c => c.action === 'save-backups-title')).toMatchObject({ title: 'Fixture Quest II', uuid })
    expect(view.get('[data-save-backups-title]').text()).toContain('Fixture Quest II')

    view.unmount()
    host({ state: 'title-missing', game: { ...ready.game, title: null } }, { 'save-backups-find': () => ({ candidates: [] }) })
    await open()
    await press('[data-save-backups-find]')
    expect(view.get('[data-save-backups-unknown]').text()).toBe('Ludusavi doesn’t know this game, so it can’t back up its saves.')
    expect(view.find('[data-save-backups-title-use]').exists()).toBe(false)
  })
})

describe('Back up and restore', () => {
  const preview = files('Different', [['~/.local/share/fixture-quest/saves/slot1.sav', 'Different'], ['~/.local/share/fixture-quest/saves/settings.ini', 'Same']])

  it('previews the exact files, and Cancel sends nothing', async () => {
    const calls = host({}, { 'save-backups-preview': () => ({ preview }) })
    await open()
    await press('[data-save-backups-preview]')
    const rows = view.findAll('[data-save-backups-file]')
    expect(rows.map(row => [
      row.attributes('data-change'),
      row.get('.save-backups-path').text(),
      row.get('.save-backups-change').text(),
    ])).toEqual([
      ['Different', '~/.local/share/fixture-quest/saves/slot1.sav', 'Changed · 9 B'],
      ['Same', '~/.local/share/fixture-quest/saves/settings.ini', 'Unchanged · 9 B'],
    ])
    expect(document.activeElement.textContent).toBe('Files to Back Up')
    await press('[data-save-backups-cancel]')
    expect(view.get('[data-save-backups-result]').text()).toBe('Nothing was changed.')
    expect(actions(calls)).toEqual(['save-backups-status', 'save-backups-preview'])
  })

  it('backs up with the reviewed token and reports the new list', async () => {
    const calls = host({}, {
      'save-backups-preview': () => ({ preview }),
      'save-backups-backup': () => ({ result: 'backed-up', files: preview, backups: [{ name: 'backup-20261123T105127Z', when: '2026-11-23T10:51:27Z' }] }),
    })
    await open()
    await press('[data-save-backups-preview]')
    await press('[data-save-backups-backup-now]')
    expect(calls.find(c => c.action === 'save-backups-backup')).toMatchObject({ review: 'review-Different', uuid, revision: 7 })
    expect(view.get('[data-save-backups-result]').text()).toBe('Backed up 2 files (18 B).')
    expect(document.activeElement).toBe(view.get('[data-save-backups-result]').element)
  })

  it('offers no backup when nothing changed or the game is running', async () => {
    host({}, { 'save-backups-preview': () => ({ preview: files('Same', [['~/a.sav', 'Same']]) }) })
    await open()
    await press('[data-save-backups-preview]')
    expect(view.get('[data-save-backups-unchanged]').text()).toBe('Nothing changed since the last backup.')
    expect(view.get('[data-save-backups-backup-now]').attributes('disabled')).toBeDefined()
    view.unmount()
    host({ game: { ...ready.game, running: true } }, { 'save-backups-preview': () => ({ preview }) })
    await open()
    expect(view.get('[data-save-backups-running]').text()).toBe('Close this game before backing up or restoring its saves.')
    await press('[data-save-backups-preview]')
    expect(view.get('[data-save-backups-backup-now]').attributes('disabled')).toBeDefined()
  })

  it('restores only a chosen version after an explicit confirmation', async () => {
    const versions = [{ name: 'backup-20261123T110000Z', when: '2026-11-23T11:00:00Z' }, { name: 'backup-20261123T105127Z', when: '2026-11-23T10:51:27Z' }]
    const restorePreview = files('Different', [['~/.local/share/fixture-quest/saves/slot1.sav', 'Different']])
    const calls = host({}, {
      'save-backups-list': () => ({ backups: versions }),
      'save-backups-restore-preview': body => ({ preview: restorePreview, backup: body.backup }),
      'save-backups-restore': () => ({ result: 'restored', files: restorePreview, backup: 'backup-20261123T105127Z' }),
    })
    await open()
    await press('[data-save-backups-list]')
    expect(view.findAll('input[data-save-backups-version]').map(i => i.attributes('data-save-backups-version'))).toEqual(versions.map(v => v.name))
    await view.get('input[data-save-backups-version="backup-20261123T105127Z"]').setValue(true)
    await press('[data-save-backups-restore-preview]')
    expect(calls.at(-1)).toMatchObject({ action: 'save-backups-restore-preview', backup: 'backup-20261123T105127Z' })
    expect(view.get('[data-save-backups-restore-review] [data-save-backups-file]').text()).toContain('Replaces your current file')
    const restoreNow = view.get('[data-save-backups-restore-now]')
    expect(restoreNow.attributes('disabled')).toBeDefined()
    await view.get('[data-save-backups-restore-confirm]').setValue(true)
    await press('[data-save-backups-restore-now]')
    expect(calls.find(c => c.action === 'save-backups-restore')).toMatchObject({ backup: 'backup-20261123T105127Z', review: 'review-Different' })
    expect(view.get('[data-save-backups-result]').text()).toContain('Restored the backup from')
  })

  it('shows the host’s reason when a step is refused and keeps the panel usable', async () => {
    const calls = host({}, { 'save-backups-preview': () => new Error('Plugin access changed. Review the game again.') })
    await open()
    await press('[data-save-backups-preview]')
    const alert = view.get('[data-save-backups-error]')
    expect(alert.attributes('role')).toBe('alert')
    expect(alert.text()).toBe('Plugin access changed. Review the game again.')
    expect(document.activeElement).toBe(alert.element)
    expect(actions(calls)).toEqual(['save-backups-status', 'save-backups-preview', 'save-backups-status'])
    expect(view.get('[data-save-backups-preview]').attributes('disabled')).toBeUndefined()
  })
})
