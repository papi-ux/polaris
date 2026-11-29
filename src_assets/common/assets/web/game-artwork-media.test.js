import { afterEach, expect, it, vi } from 'vitest'
import { flushPromises, shallowMount } from '@vue/test-utils'
import AppsView from './views/AppsView.vue'

const uuids = ['17777777-1111-4111-8111-111111111111', '28888888-2222-4222-8222-222222222222']
const games = uuids.map(uuid => ({ uuid, name: 'Same title', source: 'manual', cmd: 'saved-test-route' }))
const button = { props: ['disabled'], template: '<button :disabled="disabled"><slot/></button>' }
const t = key => key
let view
afterEach(() => { view?.unmount(); vi.unstubAllGlobals(); document.body.innerHTML = '' })

async function render(respond, props = {}) {
  const calls = []
  vi.stubGlobal('fetch', vi.fn(async (url, opts = {}) => {
    let data = { status: true }
    if (url === './api/apps') data = { apps: games, current_app: '', current_app_available: true }
    if (url === './api/library/catalog' && opts.body) {
      const request = JSON.parse(opts.body)
      calls.push(request)
      data = { status: true, media_version: 1, revision: 2, media_revision: 'observed', assets: {}, candidates: {} }
      if (request.action === 'media-save') data = { status: false, error: 'Artwork changed. Review again.' }
      if (respond) data = respond(request, data)
    }
    return { ok: data.status !== false, json: async () => data }
  }))
  view = shallowMount(AppsView, { props, attachTo: document.body, global: {
    provide: { i18n: { t } }, mocks: { $t: t }, stubs: { Button: button, RouterLink: true, GameArtworkManager: false, GameArtworkReview: false, GameDetailsImport: false },
  } })
  await flushPromises()
  return calls
}

it('opens the requested artwork role for the saved game on return from Settings', async () => {
  await render(undefined, { mediaTarget: uuids[1], mediaRole: 'hero' })
  expect(view.get('[data-game-media]').attributes('data-game-media')).toBe(uuids[1])
  expect(view.get('[data-media-role="hero"]').attributes('aria-pressed')).toBe('true')
  expect(view.get('[data-media-role="poster"]').attributes('aria-pressed')).toBe('false')
})

it('opens the clicked namesake by UUID, and reorders only in Arrange for Devices', async () => {
  const calls = await render()
  const second = view.get('[data-library-app="' + uuids[1] + '"]')
  for (const uuid of uuids) {
    expect(view.get('[data-library-app="' + uuid + '"] poster-image-stub').attributes('src'))
      .toBe('./api/apps/' + uuid + '/artwork/poster?media=current')
  }
  // Browsing the collection has no reorder controls; they belong to Arrange for Devices.
  expect(second.find('[data-move-direction]').exists()).toBe(false)
  await second.get('[data-media-open]').trigger('click')
  await flushPromises()
  expect(view.get('[data-game-media]').attributes('data-game-media')).toBe(uuids[1])
  expect(calls.filter(c => c.action === 'media').map(c => c.uuid)).toEqual([uuids[1]])
  expect(view.text()).toContain('Artwork & Details')
  expect(view.text()).toMatch(/Wide header.*not supported/i)
  expect(view.findAll('[data-media-role]').map(row => row.attributes('data-media-role')).sort()).toEqual(['hero','icon','logo','poster'])
  await view.get('[data-media-back]').trigger('click')
  await flushPromises()
  // The card itself opens that namesake's own game page.
  await view.get('[data-library-app="' + uuids[1] + '"] h3').trigger('click')
  await flushPromises()
  expect(view.findComponent({ name: 'LibraryGamePage' }).props('app').uuid).toBe(uuids[1])
  await view.vm.closeGame()
  await flushPromises()
  await view.vm.startArrange()
  await view.get('[data-library-app="' + uuids[1] + '"] [data-move-direction="-1"]').trigger('click')
  expect(view.find('[data-game-media]').exists()).toBe(false)
  expect(view.findAll('[data-library-app]').map(r => r.attributes('data-library-app'))).toEqual([uuids[1],uuids[0]])
  expect(view.text()).toContain('Pending order save')
})

it('gives keyboard users a native artwork button and discards a local proposal on Cancel', async () => {
  const calls = await render()
  const row = view.get('[data-library-app="' + uuids[0] + '"]')
  const control = row.get('button[data-media-open]')
  expect(control.attributes('type')).toBe('button')
  control.element.focus()
  await control.trigger('click')
  await flushPromises()
  const input = view.get('[data-media-local]')
  const png = Uint8Array.from(atob('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+aWaEAAAAASUVORK5CYII='), c => c.charCodeAt(0))
  const file = new File([png], 'chosen.png', { type: 'image/png' })
  Object.defineProperty(input.element, 'files', { configurable: true, value: [file] })
  await input.trigger('change')
  await vi.waitFor(() => expect(view.find('[data-media-proposed]').exists()).toBe(true))
  expect(view.get('[data-media-proposed]').text()).toContain('Local Image')
  await view.get('[data-media-cancel]').trigger('click')
  expect(view.find('[data-media-proposed]').exists()).toBe(false)
  await view.get('[data-media-back]').trigger('click')
  await flushPromises()
  // Back on the collection, focus returns to the same game's card.
  expect(document.activeElement).toBe(view.get('[data-library-app="' + uuids[0] + '"] [data-library-open]').element)
  expect(calls.every(c => ['media','media-preview','art-import-status'].includes(c.action))).toBe(true)
})

it('saves a single reviewed reset and keeps a stale proposal from submitting again', async () => {
  const calls = await render((request, response) => {
    if (request.action === 'media') return { ...response, provider_lookup: false, assets: { poster: { source: 'override', selection: 'local' } } }
    if (request.action === 'media-preview') return { status: true, image: null, asset: null, automatic_review: 'fallback-generation' }
    return response
  })
  await view.get('button[data-media-open="' + uuids[1] + '"]').trigger('click')
  await flushPromises()
  expect(view.text()).toContain('Provider lookup is off for this game')
  await view.get('[data-media-reset]').trigger('click')
  await flushPromises()
  expect(view.text()).toContain('No automatic image')
  expect(calls.some(c => c.action === 'media-save')).toBe(false)
  await view.get('[data-media-save]').trigger('click')
  await flushPromises()
  expect(calls.filter(c => c.action === 'media-save')).toEqual([{ action: 'media-save', uuid: uuids[1], role: 'poster',
    choice: 'automatic', automatic_review: 'fallback-generation', revision: 2, media_revision: 'observed' }])
  expect(view.get('[role="alert"]').text()).toContain('Review again')
  expect(view.get('[data-media-save]').element.disabled).toBe(true)
})
