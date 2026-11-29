import { flushPromises, mount } from '@vue/test-utils'
import { afterEach, expect, it, vi } from 'vitest'
import GamePlayHistory from './components/GamePlayHistory.vue'
import en from './public/assets/locale/en.json'

let view
function open(fetcher) {
  vi.stubGlobal('fetch', vi.fn(fetcher))
  view = mount(GamePlayHistory, {
    attachTo: document.body,
    props: { app: { uuid: 'game-A', name: 'Signal from iO' } },
    global: { mocks: { $t: key => en.play_history[key.split('.')[1]] } },
  })
  return flushPromises()
}
function button(label) { return view.findAll('button').find(item => item.text() === label) }
const response = data => ({ ok: true, json: async () => data })
const played = { seconds: 43200, last_streamed: 1700000000, devices: [{ name: 'Steam Deck', seconds: 43200 }] }
const empty = { seconds: 0, last_streamed: null, devices: [] }
afterEach(() => { view?.unmount(); vi.unstubAllGlobals() })

it('shows the host total and device time, and cancel keeps the original game history', async () => {
  await open(() => response(played))
  expect(view.text()).toContain('12 hours streamed from this PC')
  expect(view.text()).toContain('Steam Deck')
  expect(document.activeElement.id).toBe('play-history-heading')
  await button('Clear Play History').trigger('click')
  expect(document.activeElement.textContent).toBe('Cancel')
  await button('Cancel').trigger('click')
  expect(fetch).toHaveBeenCalledTimes(1)
  expect(document.activeElement.textContent).toBe('Clear Play History')
})

it('clears only the selected game on confirmation and reads its new total', async () => {
  let cleared = false
  await open((url, options) => {
    if (options.method === 'POST') {
      expect(url).toBe('./api/apps/game-A/play-history/clear')
      cleared = true
      return response({ status: true })
    }
    expect(url).toBe('./api/apps/game-A/play-history')
    return response(cleared ? empty : played)
  })
  await button('Clear Play History').trigger('click')
  await button('Clear Play History').trigger('click')
  await flushPromises()
  expect(fetch).toHaveBeenCalledTimes(3)
  expect(view.text()).toContain('No streamed sessions recorded')
  expect(view.text()).toContain('Play history cleared.')
  expect(document.activeElement.textContent).toBe('Refresh')
})

it('distinguishes unreadable history from a game with no recorded sessions', async () => {
  await open(() => ({ ok: false }))
  expect(view.get('[role="alert"]').text()).toContain('could not read')
  expect(view.text()).not.toContain('No streamed sessions')
  fetch.mockResolvedValue(response(empty))
  await button('Refresh').trigger('click')
  await flushPromises()
  expect(view.text()).toContain('No streamed sessions')
})

it('keeps the game and device totals readable when a date is outside the calendar range', async () => {
  await open(() => response({ ...played, last_streamed: 8640000000001 }))
  expect(view.text()).toContain('12 hours streamed from this PC')
  expect(view.text()).toContain('Steam Deck')
  expect(view.find('time').exists()).toBe(false)
})
