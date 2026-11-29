import { afterEach, describe, expect, it, vi } from 'vitest'
import { flushPromises, mount } from '@vue/test-utils'
import ArtworkKeyEditor from './components/ArtworkKeyEditor.vue'
import { artworkKeyRoute, artworkKeyReturn, libraryArtworkSource } from './artwork-key-route.js'

function host({ saved = false, check = 'steamgriddb_ok', stale = false } = {}) {
  let revision = 'initial'
  const writes = [], checks = []
  const reply = (body, status = 200) => new Response(JSON.stringify(body), { status, headers: { 'Content-Type': 'application/json' } })
  vi.stubGlobal('fetch', vi.fn(async (url, opts) => {
    if (url === './api/covers/key/check') {
      checks.push(JSON.parse(opts.body))
      return reply({ status: check === 'steamgriddb_ok', code: check })
    }
    if (url !== './api/config') throw new Error('Unexpected request')
    if (opts.method !== 'PATCH') return reply({ status: true, configuration_revision: revision, has_steamgriddb_api_key: saved })
    writes.push({ match: opts.headers['If-Match'], fields: Object.keys(JSON.parse(opts.body)).sort() })
    if (stale || opts.headers['If-Match'] !== '"' + revision + '"') { revision = 'external'; return reply({ status: false }, 412) }
    revision = 'saved'
    saved = !JSON.parse(opts.body).clear_steamgriddb_api_key
    return reply({ status: true, configuration_revision: revision, restart_required: false })
  }))
  return { writes, checks }
}
let view
async function openEditor() {
  view = mount(ArtworkKeyEditor, { attachTo: document.body })
  await flushPromises()
}
async function submit() {
  await view.get('[data-key-input]').setValue('example-fixture')
  await view.get('form').trigger('submit')
  await flushPromises()
}
afterEach(() => { view?.unmount(); vi.unstubAllGlobals() })
describe('Marketplace artwork key', () => {
  it('checks the proposed key before revision-bound save and readback', async () => {
    const { checks, writes } = host()
    await openEditor()
    await submit()
    expect(checks).toEqual([{ steamgriddb_api_key: 'example-fixture' }])
    expect(writes).toEqual([{ match: '"initial"', fields: ['steamgriddb_api_key'] }])
    expect(view.emitted('saved')).toEqual([[true]])
    expect(view.get('[data-key-input]').element.value).toBe('')
    expect(view.text()).not.toContain('example-fixture')
  })
  it.each([['steamgriddb_unauthorized', 'rejected'], ['steamgriddb_rate_limited', 'paused']])('leaves the stored key alone on %s', async (code, message) => {
    const { writes } = host({ saved: true, check: code })
    await openEditor()
    await submit()
    expect(writes).toHaveLength(0)
    expect(view.emitted('saved')).toBeUndefined()
    expect(view.get('[data-key-message]').text()).toContain(message)
  })
  it('requires another deliberate save after a concurrent settings edit', async () => {
    const { writes } = host({ stale: true })
    await openEditor()
    await submit()
    expect(writes).toHaveLength(1)
    expect(view.get('[data-key-message]').text()).toContain('settings changed')
    expect(view.emitted('saved')).toBeUndefined()
  })
  it('clears an existing key only after confirmation, without a lookup', async () => {
    const { writes, checks } = host({ saved: true })
    await openEditor()
    await view.get('[data-key-remove]').trigger('click')
    expect(writes).toEqual([])
    await view.get('[data-key-remove-review] button').trigger('click')
    await flushPromises()
    expect(checks).toHaveLength(0)
    expect(writes).toEqual([{ match: '"initial"', fields: ['clear_steamgriddb_api_key', 'steamgriddb_api_key'] }])
    expect(view.emitted('saved')).toEqual([[false]])
  })
  it('only carries a supported return destination', () => {
    expect(artworkKeyReturn({ return:'media', game:'../bad', role:'poster' })).toBeNull()
    expect(artworkKeyReturn({ return:'media', game:'fixture', role:'path' })).toBeNull()
    expect(artworkKeyReturn({ return:'media', game:'fixture', role:'hero' })).toEqual({ path:'/apps', query:{media:'fixture', role:'hero'} })
  })
  it('returns from Marketplace to the same game page and artwork role', () => {
    const setup = artworkKeyRoute({ return: 'media', game: 'edition-b', role: 'hero', from: 'game' })
    expect(artworkKeyReturn(setup.query)).toEqual({
      path: '/apps', query: { game: 'edition-b', media: 'edition-b', role: 'hero' },
    })
  })
})

it('opens installed image packages on a saved game and supported bulk sources on the collection', () => {
  const media = '1727d642-a420-4fce-ae01-000000000001'
  expect(libraryArtworkSource({ media, artworkSource: 'launcher-icons' })).toBe('launcher-icons')
  expect(libraryArtworkSource({ artworkSource: 'launcher-icons' })).toBeUndefined()
  expect(libraryArtworkSource({ artworkSource: 'launchbox-library' })).toBe('launchbox-library')
  expect(libraryArtworkSource({ media, artworkSource: ['launcher-icons'] })).toBeUndefined()
  expect(libraryArtworkSource({ media, artworkSource: '../launcher-icons' })).toBeUndefined()
})
