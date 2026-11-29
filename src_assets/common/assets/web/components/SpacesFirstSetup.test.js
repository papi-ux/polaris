import { mount, flushPromises } from '@vue/test-utils'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import SpacesFirstSetup from './SpacesFirstSetup.vue'
import { validJobSnapshot } from '../spaces-job.js'
import { spacesGlobal } from './spaces-test-i18n.js'

const id = '12345678-1234-1234-1234-123456789abc'
const runtime = { id: 'steam-test', variant: 'default', nvidia_driver: '' }
const state = job => ({ version: 1, available: true, runtimes: [runtime], job: job || null, message: '' })
const job = (phase = 'downloading') => ({
  request_id: id, runtime_id: runtime.id, name: 'Living room', state: phase,
  message: phase === 'prepared' ? 'Your Steam home is prepared. Configuration still needs attention.' : 'Preparing setup',
  can_cancel: phase === 'downloading', can_retry: phase === 'cancelled' || phase === 'failed',
})
const reply = (body, status = 200) => ({ status, ok: status >= 200 && status < 300, json: async () => body })
const downloadId = '22345678-1234-1234-1234-123456789abc'
const download = (phase = 'downloading') => ({
  request_id: downloadId, runtime_id: runtime.id, state: phase, code: phase === 'ready' ? 'runtime_ready' : phase,
  message: phase === 'ready' ? 'The gaming runtime is downloaded and verified.' : 'Checking and downloading the gaming runtime.',
  can_cancel: phase === 'downloading',
})
let wrapper
beforeEach(() => { sessionStorage.clear(); vi.stubGlobal('crypto', { randomUUID: () => id }) })
afterEach(() => { wrapper?.unmount(); vi.unstubAllGlobals(); vi.useRealTimers() })
const button = label => wrapper.findAll('button').find(item => item.text() === label)
const start = (props = { hostReady: true }) => mount(SpacesFirstSetup, { attachTo: document.body, props, global: spacesGlobal })

describe('first-space preparation', () => {
  it('shows unpublished runtimes honestly without offering a fake download', async () => {
    vi.stubGlobal('fetch', vi.fn().mockResolvedValue(reply({ ...state(), available: false, runtimes: [], message: 'The runtime is not published yet.' })))
    wrapper = start()
    await flushPromises()
    expect(wrapper.get('[data-setup-unavailable]').text()).toContain('not published')
    expect(wrapper.find('form').exists()).toBe(false)
    expect(fetch.mock.calls[0][1].method).toBeUndefined()
  })

  it('names the reason the host gives for an unavailable setup and links its section', async () => {
    vi.stubGlobal('fetch', vi.fn().mockResolvedValue(reply({ ...state(), available: false, runtimes: [],
      message: 'The verified gaming runtime is not published for this preview yet.', unavailable_reason: 'runtime_not_published' })))
    wrapper = start()
    await flushPromises()
    const card = wrapper.get('[data-setup-unavailable]')
    expect(card.get('h4').text()).toBe('Setup Unavailable')
    expect(card.text()).toContain('There is nothing to download until a Polaris build includes a verified gaming runtime.')
    // The card sits under Host Setup even when a host check fails, so it must not claim the host is ready.
    expect(card.text()).not.toContain('host checks above are ready')
    expect(card.get('a').text()).toBe('Current Limits')
    expect(card.get('a').attributes('href')).toBe('https://papi-ux.com/docs/spaces/#current-limits')
    expect(wrapper.emitted('runtime').at(-1)).toEqual([{ available: false, reason: 'runtime_not_published', download: null, job: '' }])
  })

  it('reconnects to the host job after navigation and sends no duplicate request', async () => {
    vi.stubGlobal('fetch', vi.fn().mockResolvedValue(reply(state(job()))))
    wrapper = start()
    await flushPromises()
    expect(wrapper.text()).toContain('Living room')
    expect(wrapper.text()).toContain('Downloading')
    expect(wrapper.find('form').exists()).toBe(false)
    expect(wrapper.emitted('runtime').at(-1)).toEqual([{ available: true, reason: '', download: null, job: 'downloading' }])
    wrapper.unmount()
    wrapper = start()
    await flushPromises()
    expect(fetch).toHaveBeenCalledTimes(2)
    expect(fetch.mock.calls.every(([, options]) => options.method === undefined)).toBe(true)
  })

  it('polls a working job only while the tab is visible and backs off when the host fails', async () => {
    vi.useFakeTimers()
    vi.stubGlobal('fetch', vi.fn().mockResolvedValue(reply(state(job()))))
    wrapper = start()
    await vi.advanceTimersByTimeAsync(0)
    expect(fetch).toHaveBeenCalledTimes(1)
    await vi.advanceTimersByTimeAsync(2000)
    expect(fetch).toHaveBeenCalledTimes(2)
    Object.defineProperty(document, 'hidden', { configurable: true, get: () => true })
    document.dispatchEvent(new Event('visibilitychange'))
    await vi.advanceTimersByTimeAsync(10000)
    expect(fetch).toHaveBeenCalledTimes(2)
    Object.defineProperty(document, 'hidden', { configurable: true, get: () => false })
    fetch.mockRejectedValueOnce(new Error('Offline'))
    document.dispatchEvent(new Event('visibilitychange'))
    await vi.advanceTimersByTimeAsync(0)
    expect(fetch).toHaveBeenCalledTimes(3)
    await vi.advanceTimersByTimeAsync(2000)
    expect(fetch).toHaveBeenCalledTimes(3)
    await vi.advanceTimersByTimeAsync(2000)
    expect(fetch).toHaveBeenCalledTimes(4)
  })

  it('retains the same request after an uncertain response and reload', async () => {
    vi.stubGlobal('fetch', vi.fn()
      .mockResolvedValueOnce(reply(state()))
      .mockRejectedValueOnce(new Error('Offline'))
      .mockResolvedValueOnce(reply(state()))
      .mockResolvedValueOnce(reply({ ...state(job()), accepted: true }, 202)))
    wrapper = start()
    await flushPromises()
    await wrapper.get('input').setValue('Living room')
    await wrapper.get('form').trigger('submit')
    await flushPromises()
    const original = JSON.parse(fetch.mock.calls[1][1].body)
    expect(original).toEqual({ operation: 'start', request_id: id, runtime_id: runtime.id, name: 'Living room' })
    wrapper.unmount()
    wrapper = start()
    await flushPromises()
    await button('Retry Saved Request').trigger('click')
    await flushPromises()
    expect(JSON.parse(fetch.mock.calls[3][1].body)).toEqual(original)
    expect(sessionStorage.getItem('polaris.spaces.first-setup')).toBeNull()
  })

  it('fences cancellation by request identity and offers no cancel during the home commit', async () => {
    vi.stubGlobal('fetch', vi.fn().mockResolvedValueOnce(reply(state(job())))
      .mockResolvedValueOnce(reply({ ...state(job('preparing')), accepted: false }, 409)))
    wrapper = start()
    await flushPromises()
    await button('Stop Setup').trigger('click')
    await flushPromises()
    expect(JSON.parse(fetch.mock.calls[1][1].body)).toEqual({ operation: 'cancel', request_id: id })
    expect(wrapper.text()).toContain('not accepted')
    expect(button('Stop Setup')).toBeUndefined()
  })

  it('disables mutation on a malformed refresh rather than trusting stale progress', async () => {
    vi.stubGlobal('fetch', vi.fn().mockResolvedValueOnce(reply(state(job())))
      .mockResolvedValueOnce(reply({ ...state(job()), version: 2 })))
    wrapper = start()
    await flushPromises()
    await button('Reconnect to Setup').trigger('click')
    await flushPromises()
    expect(button('Stop Setup').attributes('disabled')).toBeDefined()
    expect(wrapper.text()).toContain('could not be verified')
  })

  it('requires host prerequisites and does not present prepared storage as playable', async () => {
    vi.stubGlobal('fetch', vi.fn().mockResolvedValueOnce(reply(state()))
      .mockResolvedValueOnce(reply(state(job('prepared')))))
    wrapper = start({})
    await flushPromises()
    expect(button('Download and Prepare').attributes('disabled')).toBeDefined()
    await button('Reconnect to Setup').trigger('click')
    await flushPromises()
    expect(wrapper.text()).toContain('has not started a game or enabled streaming')
    expect(button('Stop Setup')).toBeUndefined()
  })

  it('names what blocks a job and what was kept for recovery', async () => {
    vi.stubGlobal('fetch', vi.fn().mockResolvedValue(reply({ ...state({ ...job('recovery_required'), can_cancel: false, can_retry: false,
      blocked_by: ['journal_fault'], recovery: { reference: 'ghcr.io/papi-ux/polaris-worker-steam@sha256:' + 'a'.repeat(64),
        image: 'sha256:' + 'b'.repeat(64), code: 'preparing', doc_anchor: '#recover-an-interrupted-setup' } }), available: false,
      message: 'Saved setup state could not be secured.', unavailable_reason: 'journal_fault' })))
    wrapper = start()
    await flushPromises()
    expect(wrapper.text()).toContain('Recovery Required')
    expect(wrapper.get('[data-setup-blocked]').text()).toContain('setup journal could not be secured')
    const recovery = wrapper.get('[data-setup-recovery]')
    expect(recovery.text()).toContain('sha256:' + 'b'.repeat(64))
    expect(recovery.get('a').attributes('href')).toBe('https://papi-ux.com/docs/spaces/#recover-an-interrupted-setup')
    expect(button('Retry Setup')).toBeUndefined()
    expect(button('Stop Setup')).toBeUndefined()
  })

  it('downloads the runtime alone for Host Setup and keeps one poll until it ends', async () => {
    vi.useFakeTimers()
    vi.stubGlobal('crypto', { randomUUID: () => downloadId })
    vi.stubGlobal('fetch', vi.fn()
      .mockResolvedValueOnce(reply(state()))
      .mockResolvedValueOnce(reply({ ...state(), download: download(), accepted: true }, 202))
      .mockResolvedValueOnce(reply({ ...state(), download: download('ready') })))
    wrapper = start()
    await vi.advanceTimersByTimeAsync(0)
    await wrapper.get('input').setValue('Living room')
    // A second click while the host is still answering is told so, not dropped silently.
    const first = wrapper.vm.download(runtime.id)
    expect(await wrapper.vm.download(runtime.id)).toBe('Polaris is still checking setup. Try again in a moment.')
    expect(await first).toBe('')
    expect(fetch).toHaveBeenCalledTimes(2)
    expect(JSON.parse(fetch.mock.calls[1][1].body)).toEqual({ operation: 'download', request_id: downloadId, runtime_id: runtime.id })
    await vi.advanceTimersByTimeAsync(0)
    expect(wrapper.emitted('runtime').at(-1)[0].download).toEqual(download())
    // The first Space waits for the download instead of being refused by the host.
    expect(wrapper.get('[data-runtime-downloading]').text()).toBe('The gaming runtime is downloading. You can prepare your first Space when it finishes.')
    expect(button('Download and Prepare').attributes('disabled')).toBeDefined()
    expect(wrapper.find('[data-setup-job]').exists()).toBe(false)
    await vi.advanceTimersByTimeAsync(2000)
    expect(fetch).toHaveBeenCalledTimes(3)
    expect(wrapper.emitted('runtime').at(-1)[0].download.state).toBe('ready')
    await vi.advanceTimersByTimeAsync(10000)
    expect(fetch).toHaveBeenCalledTimes(3)
    expect(button('Download and Prepare').attributes('disabled')).toBeUndefined()
    expect(sessionStorage.getItem('polaris.spaces.first-setup')).toBeNull()
  })

  it('stops only its own download and reports a refused runtime action to the check, not the form', async () => {
    vi.stubGlobal('fetch', vi.fn()
      .mockResolvedValueOnce(reply({ ...state(), download: download() }))
      .mockResolvedValueOnce(reply({ ...state(), download: download(), accepted: false }, 409))
      .mockResolvedValueOnce(reply({ ...state(), download: download('cancelled') })))
    wrapper = start()
    await flushPromises()
    expect(await wrapper.vm.stopDownload()).toBe('This request was not accepted. Check the saved setup shown here before retrying.')
    expect(JSON.parse(fetch.mock.calls[1][1].body)).toEqual({ operation: 'cancel', request_id: downloadId })
    await flushPromises()
    expect(wrapper.find('[role=alert]').exists()).toBe(false)
    await button('Reconnect to Setup').trigger('click')
    await flushPromises()
    // Nothing is sent once the host no longer offers to stop it.
    expect(await wrapper.vm.stopDownload()).toBe('')
    expect(fetch).toHaveBeenCalledTimes(3)
  })

  it('accepts a download-only job and refuses a contradictory one', () => {
    expect(validJobSnapshot({ ...state(), download: download() })).toBe(true)
    expect(validJobSnapshot({ ...state(), download: null })).toBe(true)
    expect(validJobSnapshot({ ...state(job()), download: download('failed') })).toBe(true)
    for (const bad of [{ ...download(), state: 'prepared' }, { ...download(), request_id: 'other' },
      { ...download(), runtime_id: '../image' }, { ...download('ready'), can_cancel: true },
      { ...download(), code: 'not a word' }, { ...download(), message: 7 }, 'downloading']) {
      expect(validJobSnapshot({ ...state(), download: bad })).toBe(false)
    }
    expect(validJobSnapshot({ ...state(), available: false, download: download() })).toBe(false)
  })

  it('rejects ambiguous status and runtime identities', () => {
    expect(validJobSnapshot(state(job()))).toBe(true)
    for (const bad of [
      { ...state(), runtimes: [runtime, runtime] },
      { ...state(), runtimes: [] },
      state({ ...job('prepared'), can_cancel: true }),
      state({ ...job(), can_retry: true }),
      state({ ...job(), request_id: 'other' }),
      { ...state(), runtimes: [{ ...runtime, id: '../image' }] },
      { ...state(), unavailable_reason: 'not a word' },
      state({ ...job(), blocked_by: 'journal_fault' }),
      state({ ...job(), recovery: { doc_anchor: 'javascript:1' } }),
    ]) expect(validJobSnapshot(bad)).toBe(false)
  })
})


describe('first-space button', () => {
  it('offers Prepare without the download note once Host Setup verified the chosen runtime', async () => {
    vi.stubGlobal('fetch', vi.fn().mockResolvedValue(reply(state())))
    wrapper = start({ hostReady: true, readyRuntimeId: runtime.id })
    await flushPromises()
    expect(button('Prepare')).toBeTruthy()
    expect(button('Download and Prepare')).toBeUndefined()
    expect(wrapper.text()).not.toContain('several gigabytes')
    expect(wrapper.text()).toContain('The gaming runtime is already on this PC')
    // A different runtime than the verified one still downloads.
    await wrapper.setProps({ readyRuntimeId: 'steam-other' })
    expect(button('Download and Prepare')).toBeTruthy()
    expect(wrapper.text()).toContain('several gigabytes')
  })
})

describe('first-space activation', () => {
  const prepared = () => ({ ...state({ ...job('prepared'), can_activate: true, gpu_id: '' }),
    graphics: [{ id: 'pci-0000_01_00.0', label: 'NVIDIA graphics' }] })
  it('sends only the saved request and discovered graphics selection, then confirms the restart and waits for the host', async () => {
    const configured = { ...prepared(), job: { ...job('restart_required'), can_activate: false, gpu_id: 'pci-0000_01_00.0' } }
    vi.stubGlobal('fetch', vi.fn(async (url, options) => {
      if (url === './api/restart') return reply({ restarting: true })
      if (url === './api/config') return reply({ status: true })
      return options?.method === 'POST' ? reply({ ...configured, accepted: true }, 202) : reply(prepared())
    }))
    wrapper = start()
    await flushPromises()
    await button('Enable Spaces').trigger('click')
    await flushPromises()
    expect(JSON.parse(fetch.mock.calls[1][1].body)).toEqual({ operation: 'activate', request_id: id, gpu_id: 'pci-0000_01_00.0' })
    expect(fetch).toHaveBeenCalledTimes(2)
    expect(wrapper.text()).toContain('disconnects active streams')
    await button('Restart Polaris and Finish Setup').trigger('click')
    await flushPromises()
    const dialog = document.body.querySelector('[role="dialog"]')
    expect(dialog.textContent).toContain('Every stream disconnects')
    expect(fetch.mock.calls.filter(([url]) => url === './api/restart')).toHaveLength(0)
    vi.useFakeTimers()
    dialog.querySelector('[data-confirm-confirm]').click()
    await vi.advanceTimersByTimeAsync(1500)
    expect(fetch.mock.calls.filter(([url]) => url === './api/restart')).toHaveLength(1)
    expect(fetch.mock.calls.find(([url]) => url === './api/restart')[1].body).toBeUndefined()
    expect(wrapper.get('[role=status]').text()).toContain('Polaris is back')
    expect(wrapper.find('[role=alert]').exists()).toBe(false)
    expect(document.body.querySelector('[role="dialog"]')).toBeNull()
    expect(button('Restart Polaris and Finish Setup').attributes('disabled')).toBeDefined()
  })
  it('cannot enable without a matching GPU or after an unverified response', async () => {
    vi.stubGlobal('fetch', vi.fn().mockResolvedValueOnce(reply({ ...prepared(), graphics: [] }))
      .mockResolvedValueOnce(reply(prepared()))
      .mockRejectedValueOnce(new Error('Offline')))
    wrapper = start()
    await flushPromises()
    expect(button('Enable Spaces').attributes('disabled')).toBeDefined()
    expect(wrapper.text()).toContain('No accessible graphics card')
    await button('Reconnect to Setup').trigger('click'); await flushPromises()
    await button('Enable Spaces').trigger('click'); await flushPromises()
    expect(button('Enable Spaces').attributes('disabled')).toBeDefined()
    expect(fetch.mock.calls.filter(([url]) => url === './api/restart')).toHaveLength(0)
  })
  it('rejects activation authority in contradictory or malformed snapshots', () => {
    expect(validJobSnapshot(prepared())).toBe(true)
    expect(validJobSnapshot({ ...prepared(), graphics: [{ id: '/dev/dri/renderD128', label: 'GPU' }] })).toBe(false)
    expect(validJobSnapshot({ ...prepared(), job: { ...job('downloading'), can_activate: true } })).toBe(false)
    expect(validJobSnapshot({ ...prepared(), job: { ...job('restart_required'), gpu_id: '' } })).toBe(false)
  })
})
