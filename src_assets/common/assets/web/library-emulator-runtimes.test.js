import { flushPromises, mount } from '@vue/test-utils'
import { afterEach, beforeEach, expect, it, vi } from 'vitest'
import LibraryEmulatorRuntimes from './components/LibraryEmulatorRuntimes.vue'

const row = (state = 'available', job = null, installation = '') => ({ id: 'mgba', name: 'mGBA', system: 'Game Boy Advance, Game Boy, Game Boy Color', state, job, installation })
const jobs = (state, message) => ({ state, message, generation: 42 })
const all = (current) => ({ status: true, runtimes: [current, { id: 'eden', name: 'Eden', system: 'Nintendo Switch', state: 'unavailable' }] })
let request, wrapper
const replies = []
const show = (response) => { replies.push(response); wrapper = mount(LibraryEmulatorRuntimes, { attachTo: document.body }); return flushPromises() }
const next = async (selector, response) => { if (response) replies.push(response); await wrapper.get(selector).trigger('click'); await flushPromises() }
beforeEach(() => {
  vi.useFakeTimers()
  request = vi.fn(async () => { const data = replies.shift(); if (!data) throw Error('Unexpected request'); return { ok: data.status === true, json: async () => data } })
  vi.stubGlobal('fetch', request)
})
afterEach(() => { wrapper?.unmount(); replies.length = 0; vi.unstubAllGlobals(); vi.useRealTimers() })

it('opens a keyboard-accessible review, names package access and cancels before any mutation', async () => {
  await show(all(row()))
  expect(wrapper.get('summary').text()).toBe('Emulators')
  expect(wrapper.findAll('[data-runtime-review]')).toHaveLength(1)
  await next('[data-runtime-review]')
  expect(wrapper.get('h4').element).toBe(document.activeElement)
  expect(wrapper.get('[data-runtime-install-review]').text()).toContain('io.mgba.mGBA')
  expect(wrapper.get('[data-runtime-install-review]').text()).toContain('host files, devices and the network')
  await next('[data-runtime-cancel-review]')
  expect(wrapper.get('[data-runtime-review]').element).toBe(document.activeElement)
  expect(request.mock.calls.every(([, options]) => !options.method)).toBe(true)
  expect(wrapper.text()).toContain('Nintendo Switch · Eden')
})

it('confirms only the fixed user install, polls, and reports fresh detection to the Library', async () => {
  await show(all(row()))
  await next('[data-runtime-review]')
  await next('[data-runtime-confirm]', all(row('available', jobs('installing', 'Installing mGBA.'))))
  const [path, options] = request.mock.calls[1]
  expect(path).toBe('./api/library/emulators/install')
  expect(options.method).toBe('POST')
  expect(JSON.parse(options.body)).toEqual({ emulator: 'mgba', confirm: true })
  expect(wrapper.find('[data-runtime-confirm]').exists()).toBe(false)
  replies.push(all(row('detected', jobs('installed', 'mGBA is installed.'), 'flatpak')))
  await vi.advanceTimersByTimeAsync(1250)
  expect(wrapper.text()).toContain('Detected · Flatpak')
  expect(wrapper.emitted('detected')).toEqual([['mgba']])
  await next('[data-runtime-refresh]', all(row('available', jobs('installed', 'mGBA is installed.'))))
  expect(wrapper.text()).not.toContain('mGBA is installed.')
  expect(wrapper.find('[data-runtime-review]').exists()).toBe(true)
})
it('cancels only the active generation and keeps failed and cancelled transactions reviewable', async () => {
  await show(all(row('available', jobs('installing', 'Installing.'))))
  await next('[data-runtime-cancel-install]', all(row('available', jobs('cancelling', 'Stopping.'))))
  expect(JSON.parse(request.mock.calls[1][1].body)).toEqual({ emulator: 'mgba', generation: 42 })
  expect(wrapper.get('[data-runtime-cancel-install]').attributes('disabled')).toBeDefined()
  replies.push(all(row('available', jobs('cancelled', 'Installation cancelled.'))))
  await vi.advanceTimersByTimeAsync(1250)
  expect(wrapper.text()).toContain('Installation cancelled.')
  await next('[data-runtime-review]')
  await next('[data-runtime-confirm]', all(row('available', jobs('failed', 'Cannot reach Flathub.'))))
  expect(wrapper.text()).toContain('Cannot reach Flathub.')
  expect(wrapper.find('[data-runtime-review]').exists()).toBe(true)
})
it('reports unavailable and native hosts, reads again after returning, and never installs during navigation', async () => {
  await show(all(row('unavailable')))
  expect(wrapper.find('[data-runtime-review]').exists()).toBe(false)
  replies.push(all(row('detected', null, 'native')))
  window.dispatchEvent(new Event('pageshow'))
  await flushPromises()
  expect(wrapper.text()).toContain('Detected · Native')
  expect(request.mock.calls.every(([, options]) => !options.method)).toBe(true)
  expect(wrapper.find('[data-runtime-review]').exists()).toBe(false)
})
it('shows an actionable transport error and clears polling when the view unmounts', async () => {
  await show({ status: false, error: 'Sign in again.' })
  expect(wrapper.get('[role=alert]').text()).toBe('Sign in again.')
  await next('[data-runtime-refresh]', all(row('available', jobs('installing', 'Installing.'))))
  wrapper.unmount(); wrapper = undefined
  await vi.advanceTimersByTimeAsync(5000)
  expect(request).toHaveBeenCalledTimes(2)
})

it('shows an unavailable Flatpak pilot and separate system, installation and remedy for each other preset', async () => {
  await show({ status: true, runtimes: [
    row('unavailable'),
    { id: 'dolphin-gc', name: 'Dolphin', system: 'GameCube', state: 'detected', installation: 'flatpak' },
    { id: 'dolphin-wii', name: 'Dolphin', system: 'Wii', state: 'detected', installation: 'native' },
    { id: 'snes-snes9x', name: 'RetroArch (Snes9x)', system: 'Super Nintendo', state: 'unavailable', requires_core: true },
    { id: 'eden', name: 'Eden', system: 'Nintendo Switch', state: 'unavailable' },
  ] })
  expect(wrapper.get('[data-runtime-id="mgba"]').text()).toContain('needs a Linux user account with Flatpak')
  expect(wrapper.get('[data-runtime-id="dolphin-gc"]').text()).toContain('GameCube · DolphinDetected · Flatpak')
  expect(wrapper.get('[data-runtime-id="dolphin-wii"]').text()).toContain('Wii · DolphinDetected · Native')
  expect(wrapper.get('[data-runtime-id="snes-snes9x"]').text()).toContain('Install the emulator and its listed core separately')
  expect(wrapper.get('[data-runtime-id="eden"]').text()).toContain('Install separately')
  expect(wrapper.find('[data-runtime-review]').exists()).toBe(false)
})

it.each([
  'Install Flatpak on this host, then choose Check Again.',
  'The built-in installer supports Linux. On this host, use Add a Game Manually for an emulator installed separately.',
])('shows the remedy from the host and keeps install unavailable: %s', async remedy => {
  await show(all({ ...row('unavailable'), unavailable_reason: remedy }))
  expect(wrapper.get('[data-runtime-id="mgba"]').text()).toContain(remedy)
  expect(wrapper.find('[data-runtime-review]').exists()).toBe(false)
  expect(wrapper.find('[data-runtime-confirm]').exists()).toBe(false)
  expect(request.mock.calls.every(([, options]) => !options.method)).toBe(true)
})
