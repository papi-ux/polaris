import { flushPromises, mount } from '@vue/test-utils'
import { afterEach, describe, expect, it, vi } from 'vitest'
import { defineComponent, h } from 'vue'
import { createRouter, createWebHashHistory } from 'vue-router'
import { readFileSync } from 'node:fs'
import App from './App.vue'
import { initializeWebUiAuthState, markWebUiAuthenticated } from './auth-state.js'
import { focusSelector, installRouteMotion, routeDirection, routeMotionKey } from './route-motion.js'

// The shared page entrance and the shell's place keeping (route-motion.js), with a real hash router.
const mounts = {}
const page = name => defineComponent({ name, setup() { mounts[name] = (mounts[name] || 0) + 1; return () => h('div', { 'data-page': name }, name) } })
const routes = ['/', '/apps', '/plugins', '/config', '/welcome'].map(path => ({ path, component: page(path) }))
const frames = () => new Promise(resolve => setTimeout(resolve, 60))
const settled = router => new Promise(resolve => { const stop = router.afterEach(() => { stop(); resolve() }) })
// Each case's router stops listening to the shared window history when the case ends.
const routers = []
const track = router => { routers.push(router); return router }

function shell({ guard } = {}) {
  document.body.innerHTML = '<main id="polaris-main" tabindex="-1"><button data-dashboard-open-app="a">Open Alpha</button></main>'
  const main = document.querySelector('main')
  Object.defineProperty(main, 'scrollHeight', { configurable: true, get: () => 4000 })
  Object.defineProperty(main, 'clientHeight', { configurable: true, get: () => 800 })
  const router = track(createRouter({ history: createWebHashHistory(), routes }))
  if (guard) router.beforeEach(guard)
  installRouteMotion(router)
  return { main, router }
}

afterEach(() => {
  for (const router of routers.splice(0)) router.options.history.destroy()
  document.body.innerHTML = ''; vi.unstubAllGlobals(); initializeWebUiAuthState()
})

describe('route motion: one page at a time', () => {
  it('keys a page by its path, so a query or hash keeps the page', () => {
    expect(routeMotionKey({ path: '/apps', query: { game: 'a' } })).toBe('/apps')
    expect(routeMotionKey({ path: '/apps', hash: '#x' })).toBe('/apps')
    expect(routeMotionKey({ path: '/config' })).toBe('/config')
  })

  it('names a control by its id or a unique data attribute, and nothing else', () => {
    document.body.innerHTML = '<button id="save">Save</button><a data-dashboard-open-app="a">A</a><a data-dashboard-open-app="b">B</a>' +
      '<button data-kind="x">1</button><button data-kind="x">2</button><button>plain</button>'
    const [save, a, , twin, , plain] = document.body.children
    expect(focusSelector(save)).toBe('#save')
    expect(focusSelector(a)).toBe('a[data-dashboard-open-app="a"]')
    expect(document.querySelector(focusSelector(a))).toBe(a)
    expect(focusSelector(twin)).toBe('')
    expect(focusSelector(plain)).toBe('')
    expect(focusSelector(document.body)).toBe('')
  })

  it('opens a new page at its top, and leaves a query change where it is', async () => {
    const { main, router } = shell()
    await router.push('/')
    main.scrollTop = 500
    await router.push('/apps')
    expect(main.scrollTop).toBe(0)
    expect(routeDirection.value).toBe('forward')
    main.scrollTop = 420
    await router.push({ path: '/apps', query: { game: 'a' } })
    expect(main.scrollTop).toBe(420)
  })

  it('returns Back to the scroll position and the control the player left, once the page draws it', async () => {
    const { main, router } = shell()
    await router.push('/')
    const poster = document.querySelector('[data-dashboard-open-app="a"]')
    poster.focus()
    main.scrollTop = 600
    await router.push({ path: '/apps', query: { game: 'a' } })
    expect(main.scrollTop).toBe(0)
    // The page that had the poster unmounts; the game page takes the screen.
    poster.remove()
    const back = settled(router)
    router.back()
    await back
    expect(routeDirection.value).toBe('back')
    // The page draws its shelf after a read; focus and scroll come back once it is there.
    await frames()
    main.insertAdjacentHTML('beforeend', '<button data-dashboard-open-app="a">Open Alpha</button>')
    await frames()
    expect(document.activeElement).toBe(document.querySelector('[data-dashboard-open-app="a"]'))
    expect(main.scrollTop).toBe(600)
  })

  it('lets a player who acts first keep what they did', async () => {
    const { main, router } = shell()
    await router.push('/')
    document.querySelector('[data-dashboard-open-app="a"]').focus()
    main.scrollTop = 300
    await router.push('/plugins')
    document.querySelector('[data-dashboard-open-app="a"]').remove()
    const back = settled(router)
    router.back()
    await back
    window.dispatchEvent(new Event('wheel'))
    main.insertAdjacentHTML('beforeend', '<button data-dashboard-open-app="a">Open Alpha</button>')
    await frames()
    expect(document.activeElement).not.toBe(document.querySelector('[data-dashboard-open-app="a"]'))
  })

  it('leaves everything where it was when a guard cancels the navigation', async () => {
    const { main, router } = shell({ guard: to => to.path !== '/config' })
    await router.push('/')
    main.scrollTop = 300
    const before = routeDirection.value
    await router.push('/config')
    expect(router.currentRoute.value.path).toBe('/')
    expect(main.scrollTop).toBe(300)
    expect(routeDirection.value).toBe(before)
  })
})

describe('the shell mounts each page once', () => {
  async function mountApp(path) {
    vi.stubGlobal('fetch', vi.fn(async () => ({ ok: false, json: async () => null })))
    markWebUiAuthenticated({ status: true, platform: 'linux', version: '1.5.1' })
    const router = track(createRouter({ history: createWebHashHistory(), routes }))
    await router.push(path)
    const wrapper = mount(App, { attachTo: document.body, global: { plugins: [router],
      stubs: { SpaceParticles: true, ThemeToggle: true, Toast: true, SettingsUnreadableBanner: true, PolarisWordmark: true } } })
    await flushPromises()
    return { wrapper, router }
  }

  it('keeps the page and its stage for a query change, and mounts a new page once per path', async () => {
    for (const key of Object.keys(mounts)) delete mounts[key]
    const { wrapper, router } = await mountApp('/apps')
    const stage = () => wrapper.get('[data-route-stage]').element
    const first = stage()
    expect(stage().classList.contains('route-stage')).toBe(true)
    expect(mounts['/apps']).toBe(1)
    await router.push({ path: '/apps', query: { game: 'a' } }); await flushPromises()
    expect(stage()).toBe(first)
    expect(mounts['/apps']).toBe(1)
    await router.push('/plugins'); await flushPromises()
    expect(stage()).not.toBe(first)
    expect(mounts['/plugins']).toBe(1)
    expect(wrapper.findAll('[data-route-stage]')).toHaveLength(1)
    expect(wrapper.get('[data-page]').text()).toBe('/plugins')
    wrapper.unmount()
  })

  it('gives the standalone pages the same entrance', async () => {
    initializeWebUiAuthState()
    vi.stubGlobal('fetch', vi.fn(async () => ({ ok: false, json: async () => null })))
    const router = track(createRouter({ history: createWebHashHistory(), routes }))
    await router.push('/welcome')
    const wrapper = mount(App, { attachTo: document.body, global: { plugins: [router], stubs: { SpaceParticles: true, Toast: true } } })
    await flushPromises()
    expect(wrapper.find('#polaris-sidebar').exists()).toBe(false)
    expect(wrapper.get('[data-route-stage]').classes()).toContain('route-stage')
    expect(wrapper.get('[data-page]').text()).toBe('/welcome')
    wrapper.unmount()
  })

  it('moves only opacity and a small offset, ends without a transform and stills under reduced motion', () => {
    const css = readFileSync('src_assets/common/assets/web/app.css', 'utf8')
    const rule = css.match(/\.route-stage \{([^}]*)\}/)[1]
    expect(rule).toMatch(/animation: route-enter-forward 200ms/)
    for (const name of ['route-enter-forward', 'route-enter-back']) {
      const frames = css.match(new RegExp(`@keyframes ${name} \\{([\\s\\S]*?)\\n\\}`))[1]
      expect(frames).toMatch(/from \{ opacity: 0\.4; transform: translate3d\(0, -?0\.[0-9]+rem, 0\); \}/)
      expect(frames).toMatch(/to \{ opacity: 1; transform: none; \}/)
    }
    const reduced = css.split('@media (prefers-reduced-motion: reduce)').slice(1).map(block => block.split(/\n\}/)[0])
    expect(reduced.some(block => /\.route-stage \{\s*animation: none;\s*\}/.test(block))).toBe(true)
    expect(css).not.toContain('.page-enter')
  })
})
