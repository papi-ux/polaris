import { flushPromises, mount } from '@vue/test-utils'
import { expect, it, vi } from 'vitest'
import MangoHudGames from './components/MangoHudGames.vue'
import { catalogRequest } from './library-catalog.js'

vi.mock('./library-catalog.js', () => ({ catalogRequest: vi.fn() }))
const uuid = 'a7307780-a012-44f8-a29c-1a44d8aa0821'
const game = { uuid, name: 'miXeD demo', eligible: true, selected: false }
const mountPanel = props => mount(MangoHudGames, { props, global: { stubs: {
  RouterLink: { name: 'RouterLink', props: ['to'], template: '<a><slot /></a>' },
} } })
async function open(panel) {
  panel.element.open = true
  await panel.trigger('toggle')
  await flushPromises()
}

it('retains exact names and distinguishes two matching titles when choosing a game', async () => {
  catalogRequest.mockReset()
  const other = { ...game, uuid: 'a36d7785-f66d-47f1-a8f6-0c86dd951ffa', source: 'steam' }
  catalogRequest.mockResolvedValueOnce({ state: 'enabled', revision: 3, games: [
    { ...game, source: 'manual' }, other,
  ] })
  const panel = mountPanel({})
  await open(panel)
  expect(panel.findAll('option').map(o => [o.element.value, o.text()])).toEqual([
    [uuid, 'miXeD demo · Manual · 1 of 2'],
    [other.uuid, 'miXeD demo · Steam · 2 of 2'],
  ])
  await panel.get('select').setValue(other.uuid)
  catalogRequest.mockResolvedValueOnce({ revision: 4, games: [{ ...other, selected: true }] })
  await panel.get('[data-mangohud-choice]').setValue(true)
  expect(catalogRequest).toHaveBeenLastCalledWith({ action: 'mangohud-set', uuid: other.uuid, enabled: true, revision: 3 })
  panel.unmount()
})

it('reads on opening, then writes only the chosen UUID and revision and waits for confirmation', async () => {
  catalogRequest.mockReset()
  const panel = mountPanel({})
  expect(catalogRequest).not.toHaveBeenCalled()
  catalogRequest.mockResolvedValueOnce({ state: 'enabled', revision: 6, games: [{ ...game }] })
  await open(panel)
  expect(catalogRequest).toHaveBeenCalledWith({ action: 'mangohud-games' })
  const checkbox = panel.get('[data-mangohud-choice]')
  catalogRequest.mockResolvedValueOnce({ revision: 7, games: [{ ...game, selected: true }] })
  await checkbox.setValue(true)
  await flushPromises()
  expect(catalogRequest).toHaveBeenLastCalledWith({ action: 'mangohud-set', uuid, enabled: true, revision: 6 })
  expect(checkbox.element.checked).toBe(true)
  expect(panel.emitted('saved')).toEqual([[6, 7]])
  expect(panel.get('[role="status"]').text()).toContain('next launch of miXeD demo')
  catalogRequest.mockRejectedValueOnce(new Error('Plugin access changed.'))
  await checkbox.setValue(false)
  await flushPromises()
  expect(panel.get('[role="alert"]').text()).toContain('Plugin access changed.')
  expect(panel.find('[data-mangohud-choice]').exists()).toBe(false)
  expect(panel.emitted('saved')).toHaveLength(1)
  panel.unmount()
})

it('preserves a saved custom environment and shows the missing-plugin destination', async () => {
  catalogRequest.mockReset()
  const panel = mountPanel({ uuid })
  catalogRequest.mockResolvedValueOnce({ state: 'enabled', revision: 5, games: [{ ...game, eligible: false, custom: true }] })
  await open(panel)
  expect(catalogRequest).toHaveBeenCalledWith({ action: 'mangohud-games', uuid })
  expect(panel.text()).toContain('Environment Variables')
  expect(panel.find('input').exists()).toBe(false)
  panel.unmount()
  const missing = mountPanel({ uuid })
  catalogRequest.mockResolvedValueOnce({ state: 'missing', revision: 5, games: [] })
  await open(missing)
  expect(missing.getComponent({ name: 'RouterLink' }).props('to')).toEqual({ path: '/plugins', query: { filter: 'tool' } })
  missing.unmount()
})
