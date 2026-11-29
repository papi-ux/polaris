import { flushPromises, mount } from '@vue/test-utils'
import { afterEach, expect, it, vi } from 'vitest'
import LibrarySourceReview from './components/LibrarySourceReview.vue'
import { pluginDisplayName } from './plugin-presentation.js'

const heroic = { id: 'heroic-epic', name: 'Epic games in Heroic', digest: 'f10f1095f1c073faeb9cd7cb8d3f008a3fce3e2a2f7d80db066fda1b232d55b0' }
const mame = { id: 'mame-machines', name: 'MAME machines', digest: 'eb41b7f912e45957e6f54ca5eace2ee2e0a6f765fd799faeb4ad96d27105531c' }
const shelf = { id: 'workshop-shelf', name: 'Workshop shelf', digest: '7476f83fbd07944c919910df47254da0b589a0908ba8d6ee67bd07cd3216ce41' }
const lutris = { id: 'lutris', name: 'Lutris games', digest: '99a1a026e003306f5034fc8a4809afae309d99d6be3d242764f8c7e788818c38' }
const category = { id: 'library-by-category', name: 'Library by category', digest: '338e5db243d8e26e0d87ff81eacaeb6ad009917acfaf94b54d2dac16f4227bb5' }

it.each([[heroic, 'Heroic'], [mame, 'MAME Machines'], [shelf, 'Workshop Shelf'], [lutris, 'Lutris'], [category, 'Library by Category']])(
  'shows the curated name of an identified historical package on each projection', (row, title) => {
    expect(pluginDisplayName(row)).toBe(title)
    expect(pluginDisplayName({ name: row.name, sha256: row.digest })).toBe(title)
    expect(pluginDisplayName({ provider_name: row.name, package_digest: row.digest })).toBe(title)
    expect(pluginDisplayName({ ...row, digest: 'b'.repeat(64) })).toBe(row.name)
    expect(pluginDisplayName({ ...row, name: 'my MIXed shelf' })).toBe('my MIXed shelf')
  },
)

let view
afterEach(() => {
  view?.unmount()
  vi.unstubAllGlobals()
})

it.each([
  ['missing', 'Source files were not found.'],
  ['denied', 'Polaris cannot read the source files. Check their permissions and try again.'],
  ['unavailable', 'The source files are unavailable. Check the source and try again.'],
  ['available', 'No games available for review.'],
])('shows the source title and the actual %s result on Review Games', async (inputState, detail) => {
  const calls = []
  vi.stubGlobal('fetch', vi.fn(async (_url, options) => {
    const { action } = JSON.parse(options.body)
    calls.push(action)
    const data = action === 'library-sources'
      ? { connected: [heroic], visibility: [heroic] }
      : { records: [], warnings: [], input_state: inputState }
    return { ok: true, json: async () => ({ status: true, ...data }) }
  }))
  view = mount(LibrarySourceReview, { global: { stubs: { RouterLink: true } } })
  await flushPromises()
  const source = view.get('[data-source-choice="heroic-epic"]')
  expect(source.get('h3').text()).toBe('Heroic')
  expect(view.get('[data-visibility] h3').text()).toBe('Heroic Library Visibility')
  expect(calls).toEqual(['library-sources'])
  await source.get('button').trigger('click')
  await flushPromises()
  expect(source.text()).toContain(detail)
  expect(calls).toEqual(['library-sources', 'discover'])
})
