import { flushPromises, mount } from '@vue/test-utils'
import { afterEach, expect, it, vi } from 'vitest'
import LibrarySourceReview from './components/LibrarySourceReview.vue'
import { sourceCapability } from './marketplace-capability.js'

let view
afterEach(() => { view?.unmount(); vi.unstubAllGlobals() })
async function open({ available = true, fail = false } = {}) {
  let revision = 4, folders = []
  const calls = []
  const names = { 'rom-folders': 'ROM Folders', 'linux-game-shortcuts': 'Linux Game Shortcuts' }
  const presets = [{ id: 'snes-snes9x', label: 'Super Nintendo · RetroArch (Snes9x)', installation: 'native', available },
    { id: 'genesis-plus-gx', label: 'Sega Genesis / Mega Drive · RetroArch (Genesis Plus GX)', installation: 'flatpak', available: false }]
  vi.stubGlobal('fetch', vi.fn(async (_, options = {}) => {
    const req = options.body ? JSON.parse(options.body) : { action: 'list' }
    calls.push(req)
    let result = { status: true, revision }
    if (req.action === 'browse-rom-folders') Object.assign(result, {
      host_name: 'Living Room PC', roots: [{ id: 'drive', label: '/mnt/Game Drive' }],
      root: req.root, segments: req.segments || [],
      directories: req.root && !req.segments.length ? ['Mixed Shelf'] : [],
      path: req.root ? ['/mnt/Game Drive', ...req.segments].join('/') : undefined, selectable: Boolean(req.root),
    })
    if (req.action === 'library-sources') result.connected = Object.entries(names).map(([id, name]) => ({ id, name, batch: false }))
    if (req.action === 'list') result.packages = []
    if (req.action.endsWith('rom-folder') || req.action === 'rom-folders') {
      if (req.action === 'add-rom-folder') {
        if (fail) result = { status: false, error: 'The selected folder is unavailable.' }
        else { folders = [{ id: 'chosen', path: req.path, preset: req.preset, installation: req.installation }]; revision++ }
      }
      if (req.action === 'remove-rom-folder') { folders = []; revision++ }
      Object.assign(result, { revision, presets, folders, host_name: 'Living Room PC' })
    }
    if (req.action === 'discover') result = { ...result, input_state: 'unconfigured', records: [] }
    return { ok: result.status, json: async () => result }
  }))
  view = mount(LibrarySourceReview, { global: { mocks: { $t: k => k }, stubs: { RouterLink: true } } })
  await flushPromises()
  return calls
}
it('keeps installation, folder setup and Review Games separate and shows only installed choices', async () => {
  const calls = await open()
  expect(calls.map(c => c.action)).not.toContain('rom-folders')
  expect(view.get('[data-source-choice="linux-game-shortcuts"]').find('[data-rom-manage]').exists()).toBe(false)
  await view.get('[data-rom-manage]').trigger('click'); await flushPromises()
  expect(view.get('[data-rom-manage]').attributes('aria-expanded')).toBe('true')
  expect(view.get('[data-rom-preset]').findAll('option')).toHaveLength(2)
  await view.get('[data-rom-path]').setValue('/tmp/fixture-player/miXeD Shelf')
  await view.get('[data-rom-preset]').setValue('snes-snes9x:native')
  await view.get('form').trigger('submit'); await flushPromises()
  expect(calls.find(c => c.action === 'add-rom-folder')).toEqual({ id: 'rom-folders', action: 'add-rom-folder', path: '/tmp/fixture-player/miXeD Shelf', preset: 'snes-snes9x', installation: 'native', revision: 4 })
  expect(view.get('[data-rom-remove]').attributes('aria-label')).toContain('/tmp/fixture-player/miXeD Shelf')
  await view.get('[data-rom-remove]').trigger('click'); await flushPromises()
  expect(calls.find(c => c.action === 'remove-rom-folder')).toEqual({ id: 'rom-folders', action: 'remove-rom-folder', folder: 'chosen', revision: 5 })
  expect(calls.some(c => ['discover','confirm-import','grant'].includes(c.action))).toBe(false)
  await view.get('[data-review-games="rom-folders"]').trigger('click'); await flushPromises()
  expect(view.text()).toContain('Add a folder and choose its emulator')
})
it('explains missing emulators without offering an install or import', async () => {
  await open({ available: false })
  await view.get('[data-rom-manage]').trigger('click'); await flushPromises()
  expect(view.text()).toContain('No supported emulator preset is installed.')
  expect(view.get('[data-rom-add]').element.disabled).toBe(true)
})
it('preserves the typed path after a host refusal', async () => {
  await open({ fail: true })
  await view.get('[data-rom-manage]').trigger('click'); await flushPromises()
  await view.get('[data-rom-path]').setValue('~/Games/My Copies')
  await view.get('[data-rom-preset]').setValue('snes-snes9x:native')
  await view.get('form').trigger('submit'); await flushPromises()
  expect(view.get('[role="alert"]').text()).toContain('unavailable')
  expect(view.get('[data-rom-path]').element.value).toBe('~/Games/My Copies')
})
it('explains the menu source and the selected-folder source in the Marketplace', () => {
  for (const [id, hint] of [['rom-folders', 'installed emulator'], ['linux-game-shortcuts','application menu']]) {
    expect(sourceCapability({ api: 9, id, kind: 'source', store: id })).toContain(hint)
  }
})

it('uses the named host and keeps browsing, choosing and adding separate', async () => {
  const calls = await open()
  await view.get('[data-rom-manage]').trigger('click'); await flushPromises()
  await view.get('[data-rom-preset]').setValue('snes-snes9x:native')
  expect(view.get('[data-rom-browse]').text()).toBe('Browse Living Room PC')
  expect(calls.some(c => c.action === 'browse-rom-folders')).toBe(false)
  const click = async selector => { await view.get(selector).trigger('click'); await flushPromises() }
  await click('[data-rom-browse]')
  await click('[data-rom-root="drive"]')
  await click('[data-rom-directory="Mixed Shelf"]')
  await click('[data-rom-up]')
  await click('[data-rom-directory="Mixed Shelf"]')
  await click('[data-rom-select]')
  expect(view.get('[data-rom-path]').element.value).toBe('/mnt/Game Drive/Mixed Shelf')
  expect(view.get('[data-rom-preset]').element.value).toBe('snes-snes9x:native')
  expect(calls.filter(c => ['add-rom-folder', 'discover'].includes(c.action))).toEqual([])
  await click('[data-rom-browse]')
  await view.get('[aria-label="Host Folder Browser"]').trigger('keydown.esc')
  expect(view.find('[aria-label="Host Folder Browser"]').exists()).toBe(false)
  await click('[data-rom-enter]')
  expect(view.get('[data-rom-path]').element.value).toBe('/mnt/Game Drive/Mixed Shelf')
  await view.get('form').trigger('submit'); await flushPromises()
  expect(calls.find(c => c.action === 'add-rom-folder')).toMatchObject({
    path: '/mnt/Game Drive/Mixed Shelf', preset: 'snes-snes9x', installation: 'native',
  })
})
