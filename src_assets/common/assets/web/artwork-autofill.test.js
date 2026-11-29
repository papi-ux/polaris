import { flushPromises, mount } from '@vue/test-utils'
import { afterEach, expect, it, vi } from 'vitest'
import ArtworkAutofill from './components/ArtworkAutofill.vue'
import { purposeLine } from './marketplace-capability.js'

const status = (revision, enabled = true) => ({ status: true, revision, autofill: {
  enabled, state: enabled ? 'idle' : 'off', pending: 0,
  providers: [{ id: 'steamgriddb', mode: 'automatic', ready: true }, { id: 'wikimedia', mode: 'review', ready: true }],
} })
let page
const bodies = () => fetch.mock.calls.map(([, req]) => JSON.parse(req.body))
function open(responses) {
  vi.stubGlobal('fetch', vi.fn(async () => {
    const data = responses.shift()
    return { ok: data?.status === true, json: async () => data }
  }))
  page = mount(ArtworkAutofill, { props: { revision: 3 } })
  return flushPromises()
}
afterEach(() => { page?.unmount(); vi.unstubAllGlobals() })

it('reads provider readiness and commits an explicit host-wide change against its displayed revision', async () => {
  await open([status(3), status(4, false)])
  expect(bodies()).toEqual([{ action: 'artwork-autofill-status' }])
  expect(page.get('[role=status]').text()).toBe('Ready · SteamGridDB')
  await page.get('input').setValue(false)
  await flushPromises()
  expect(bodies().at(-1)).toEqual({ action: 'artwork-autofill-set', revision: 3, enabled: false })
  expect(page.get('input').element.checked).toBe(false)
  expect(page.emitted('saved')).toEqual([[3, 4]])
})

it('keeps the chosen checkbox state visible while the host confirms a slow save', async () => {
  await open([status(3)])
  let confirm
  const response = new Promise(resolve => { confirm = resolve })
  fetch.mockReturnValueOnce(response)
  const checkbox = page.get('input')
  await checkbox.setValue(false)
  expect(checkbox.element.checked).toBe(false)
  expect(checkbox.element.disabled).toBe(true)
  expect(page.get('[role=status]').text()).toBe('Saving artwork preference…')
  expect(page.emitted('saved')).toBeUndefined()
  confirm({ ok: true, json: async () => status(4, false) })
  await flushPromises()
  expect(checkbox.element.disabled).toBe(false)
  expect(checkbox.element.checked).toBe(false)
  expect(page.emitted('saved')).toEqual([[3, 4]])
})

it('recovers a stale setting with a read and leaves a manual-only provider out of the ready list', async () => {
  const current = status(5, false)
  await open([status(3), { status: false, error: 'Catalog has changed' }, current])
  await page.get('input').setValue(false)
  await flushPromises()
  expect(page.get('[role=alert]').text()).toContain('Catalog has changed')
  await page.get('button').trigger('click')
  await flushPromises()
  expect(bodies().map(body => body.action)).toEqual(['artwork-autofill-status', 'artwork-autofill-set', 'artwork-autofill-status'])
  expect(page.get('input').element.checked).toBe(false)
})

it('describes automatic access only on the expanded provider packages', () => {
  const row = { kind: 'artwork', provider: 'steamgriddb', api: 13 }
  expect(purposeLine(row)).toContain('Fill missing posters')
  expect(purposeLine({ ...row, api: 3 })).not.toContain('Fill missing')
  expect(purposeLine({ kind: 'artwork', api: 13, import_source: 'libretro' })).toContain('exact ROM Folders editions')
})
