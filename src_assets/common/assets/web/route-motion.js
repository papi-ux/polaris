import { readonly, ref } from 'vue'

// One short entrance for a new page, shared by the signed-in shell and the standalone pages.
//
// Only a change of page moves: a new path. A query or a hash keeps its page, so the Library's game
// page (/apps?game=<uuid>) and its same-game cover transition, filters and dialogs never replay it.
// The entrance is CSS on the page's own container (app.css, .route-stage), so the new page is live
// and clickable from its first frame, a quick second navigation simply starts the next page, and
// reduced motion shows the page at once. A View Transition was measured and rejected: Chromium sends
// clicks inside a captured region nowhere while it runs, so rapid navigation would lose them.
//
// The shell also keeps each history entry's place: a new page opens at its top, and Back or Forward
// returns to the scroll position and the focused control that entry had, once the page has drawn
// them. A guard that cancels a navigation leaves everything where it was.

const direction = ref('forward')
export const routeDirection = readonly(direction)

// A page is a path. Anything else (query, hash) stays within the page.
export const routeMotionKey = route => route?.path || '/'

const MAX_WAIT_MS = 1500

// A selector that finds the same control again after its page mounts anew, or '' when there is none.
// It uses the control's id or a data attribute with a value, such as [data-dashboard-open-app="<uuid>"],
// and only when that selector is unique on the page.
export function focusSelector(el, doc = document) {
  if (!el || el === doc.body || el === doc.documentElement || typeof el.getAttribute !== 'function') return ''
  const escape = value => (globalThis.CSS?.escape ? globalThis.CSS.escape(value) : String(value).replace(/["\\]/g, '\\$&'))
  const candidates = []
  if (el.id) candidates.push(`#${escape(el.id)}`)
  for (const { name, value } of Array.from(el.attributes || [])) {
    if (name.startsWith('data-') && value) candidates.push(`${el.tagName.toLowerCase()}[${name}="${escape(value)}"]`)
  }
  return candidates.find(selector => { try { return doc.querySelectorAll(selector).length === 1 } catch { return false } }) || ''
}

export function installRouteMotion(router, { container = () => document.querySelector('#polaris-main'), win = window, doc = document } = {}) {
  const places = new Map()
  let leaving = null
  let restoring = null
  const position = () => (Number.isFinite(win.history.state?.position) ? win.history.state.position : null)
  // The entry on screen. By the time a Back or Forward reaches the guards, history.state already
  // names the entry being opened, so the one being left is remembered here instead.
  let current = position()
  // Back and Forward come through the router's history with their direction. A Back that a guard
  // cancels is put back by the router without telling its listeners, so nothing stale is left here.
  let popped = null
  // A router without a history (a test double) still gets the entrance and scroll; Back reads as forward.
  router.options?.history?.listen?.((to, from, info) => { popped = info || { direction: '' } })

  // Before a guard can cancel, note where the player is on the page being left.
  router.beforeEach((to, from) => {
    const pop = popped
    popped = null
    leaving = from?.matched?.length && routeMotionKey(to) !== routeMotionKey(from)
      ? { position: current, pop, scroll: container()?.scrollTop || 0, focus: focusSelector(doc.activeElement, doc) }
      : null
  })

  router.afterEach((to, from, failure) => {
    const left = leaving
    leaving = null
    popped = null
    if (failure) return
    current = position()
    if (!left) return
    if (left.position !== null) places.set(left.position, { scroll: left.scroll, focus: left.focus })
    direction.value = left.pop?.direction === 'back' ? 'back' : 'forward'
    restoring?.cancel()
    restoring = null
    const main = container()
    if (left.pop && current !== null && places.has(current)) {
      restoring = restore(main, places.get(current))
    } else if (main && !to.hash) {
      // Still the old page on screen, but before it paints: the new page starts at its top.
      main.scrollTop = 0
    }
  })

  // Back or Forward: the page draws its content (often after a read), then gets its scroll and focus
  // back. A player who scrolls, types or clicks first keeps what they did.
  function restore(main, place) {
    let cancelled = false
    const stop = () => { cancelled = true }
    const events = ['wheel', 'touchstart', 'keydown', 'pointerdown']
    for (const type of events) win.addEventListener(type, stop, { capture: true, passive: true, once: true })
    const started = Date.now()
    const done = () => { for (const type of events) win.removeEventListener(type, stop, { capture: true }) }
    const step = () => {
      if (cancelled) return done()
      const scrolled = !main || main.scrollHeight - main.clientHeight >= place.scroll
      if (main && scrolled) main.scrollTop = place.scroll
      const target = place.focus ? doc.querySelector(place.focus) : null
      const focusFree = !doc.activeElement || doc.activeElement === doc.body || doc.activeElement === main
      if (target && focusFree) target.focus({ preventScroll: true })
      const settled = scrolled && (!place.focus || target || !focusFree)
      if (settled || Date.now() - started > MAX_WAIT_MS) {
        if (main && !scrolled) main.scrollTop = place.scroll
        return done()
      }
      win.requestAnimationFrame(step)
    }
    win.requestAnimationFrame(step)
    return { cancel: () => { stop(); done() } }
  }
}
