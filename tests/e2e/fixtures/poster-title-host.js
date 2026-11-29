// A scripted host for the missing-poster title cards (#739 artwork follow-up) on Library and Mission Control.
// Some games have genuine posters (fictional flat colours with a white bar, so any cover drawn over them shows);
// the rest are missing, as the host reports them in artwork_missing_poster and answers 404. The names include a
// short one, a namesake pair (one with real art), a long multiword one, a long CJK one and an RTL one. A poster
// can be removed mid-run, as a player's removal elsewhere would. Every write is recorded. All names are fictional.
import { expect } from '@playwright/test'
import { inflateSync } from 'node:zlib'
import { syntheticCollection } from './library-collection.js'

const at = (n, fields) => ({ uuid: `7171e000-0000-4000-8000-${String(n).padStart(12, '0')}`, cmd: `run-${n}`, ...fields })
export const games = {
  harbor: at(1, { name: 'Harbor Atlas', source: 'steam', 'last-launched': 1763900000 }),
  longshot: at(2, { name: 'Longshot', 'last-launched': 1763890000 }),
  twinArt: at(3, { name: 'Twin Edition', 'last-launched': 1763880000 }),
  twinMissing: at(4, { name: 'Twin Edition', 'last-launched': 1763870000 }),
  rtl: at(5, { name: 'رحلة نجم الشمال الطويلة', 'last-launched': 1763860000 }),
  cjk: at(6, { name: '星の海をわたる長い旅路の物語 完全版', 'last-launched': 1763850000 }),
  long: at(7, { name: 'The Long Night of the Lantern Keepers: Definitive Anniversary Edition' }),
  short: at(8, { name: 'Ys' }),
  skyline: at(9, { name: 'Skyline FM' }),
  launcher: at(10, { name: 'Steam Big Picture', source: 'steam' }),
  // The same possessive with a straight and a typographic apostrophe, and one token too long for any line.
  // Played most recently, so both lead Jump Back In and Mission Control's shelf.
  clockStraight: at(11, { name: "The Clockmaker's Last Expedition", 'last-launched': 1763910000 }),
  clockCurly: at(12, { name: 'The Clockmaker’s Last Expedition', 'last-launched': 1763905000 }),
  token: at(13, { name: 'Hyperdimensionalchronoarchitectonicexpeditions' }),
}
// Genuine posters, by uuid: a flat colour and a white bar near the bottom.
const genuine = { [games.harbor.uuid]: '#2f5d7a', [games.twinArt.uuid]: '#7a2f4f', [games.launcher.uuid]: '#1b2838' }
export const genuineColors = genuine
const art = fill => `<svg xmlns="http://www.w3.org/2000/svg" width="400" height="600"><rect width="400" height="600" fill="${fill}"/><rect x="0" y="520" width="400" height="20" fill="#ffffff"/></svg>`

export const missingKeys = ['longshot', 'twinMissing', 'rtl', 'cjk', 'long', 'short', 'skyline', 'clockStraight', 'clockCurly', 'token']

export async function posterHost(page, { theme = 'polaris', extra = 14 } = {}) {
  await page.addInitScript(skin => {
    localStorage.setItem('polaris-theme', skin)
    window.EventSource = class { constructor() { this.timer = setInterval(() => { this.onopen?.({}); this.onmessage?.({ data: '{"streaming":false}' }) }, 250) } close() { clearInterval(this.timer) } }
  }, theme)
  const filler = syntheticCollection(extra)
  for (const app of filler) genuine[app.uuid] ||= `hsl(${(parseInt(app.uuid.slice(-4), 10) * 47) % 360} 45% 38%)`
  const host = { writes: [], missing: new Set(missingKeys.map(key => games[key].uuid)), revision: 1, posterReads: {} }
  const apps = () => [...Object.values(games), ...filler]
  host.remove = uuid => { host.missing.add(uuid); host.revision++ }
  await page.route('**/api/**', async route => {
    const request = route.request(), url = new URL(request.url()), path = url.pathname
    const json = (body, status = 200) => route.fulfill({ status, json: body })
    if (path === '/api/library/catalog') {
      const body = request.method() === 'POST' ? request.postDataJSON() : {}
      if (body.action === 'library-sources') return json({ status: true, revision: 3, visibility: [], connected: [] })
      if (body.action === 'media') return json({ status: true, media_version: 1, revision: 3, media_revision: 'observed', assets: {}, candidates: {} })
      if (!body.action || body.action === 'list') return json({ status: true, revision: 3, packages: [], order: [], available: [], host_api: 14, error: '', repositories: [] })
      host.writes.push({ path, body })
      return json({ status: false, error: 'Fixture host refuses this change' }, 409)
    }
    if (request.method() !== 'GET') { host.writes.push({ path, method: request.method() }); return json({ status: false }, 409) }
    if (path === '/api/configLocale') return json({ locale: 'en' })
    if (path === '/api/config') return json({ status: true, platform: 'linux', version: '1.5.1', sunshine_name: 'Fixture Host', configuration_revision: 'a'.repeat(64),
      linux_stream_mode: 'headless_stream', enable_pairing: 'enabled', enable_discovery: 'enabled' })
    if (path === '/api/apps') {
      const revisions = Object.fromEntries(apps().map(app => [app.uuid, `r${host.revision}`]))
      return json({ status: true, apps: apps(), current_app: '', current_app_available: true, host_name: 'Fixture Host', host_uuid: 'fixture-host',
        artwork_revisions: revisions, artwork_missing_poster: [...host.missing] })
    }
    const poster = path.match(/^\/api\/apps\/([^/]+)\/artwork\/poster$/)
    if (poster) {
      const uuid = decodeURIComponent(poster[1])
      host.posterReads[uuid] = (host.posterReads[uuid] || 0) + 1
      if (host.missing.has(uuid) || !genuine[uuid]) return route.fulfill({ status: 404, body: '' })
      return route.fulfill({ contentType: 'image/svg+xml', headers: { 'cache-control': 'no-store' }, body: art(genuine[uuid]) })
    }
    if (/^\/api\/apps\/[^/]+\/artwork\//.test(path)) return route.fulfill({ status: 404, body: '' })
    if (path === '/api/clients/list') return json({ status: true, platform: 'linux', named_certs: [{ uuid: 'device', name: 'Fixture handheld', client_family: 'nova' }] })
    if (path === '/api/stats/stream') return json({ streaming: false })
    if (path === '/api/multiseat/profiles') return json({ enabled: false, available: true, changing: false, failed: false, profiles: [], activity: [] })
    if (path === '/api/covers/image') return route.fulfill({ status: 404, body: '' })
    if (path === '/api/settings/metadata') return json({ status: false }, 404)
    if (path === '/api/logs') return route.fulfill({ body: '' })
    if (path === '/api/ai/history' || path === '/api/ai/cache') return json([])
    return json({ status: true, streaming: false })
  })
  return host
}

// Chromium's composited screenshot as RGB samples (8-bit RGB or RGBA, no interlace), as polaris-look-feel reads it.
export function pixels(png) {
  expect(png.subarray(0, 8).equals(Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]))).toBe(true)
  const chunks = []; let width, height, channels
  for (let at = 8; at < png.length;) {
    const size = png.readUInt32BE(at), kind = png.toString('ascii', at + 4, at + 8), data = png.subarray(at + 8, at + 8 + size)
    if (kind === 'IHDR') {
      width = data.readUInt32BE(0); height = data.readUInt32BE(4)
      expect(data[8]).toBe(8); expect([2, 6]).toContain(data[9]); expect(data[12]).toBe(0)
      channels = data[9] === 6 ? 4 : 3
    } else if (kind === 'IDAT') chunks.push(data)
    at += size + 12
  }
  const raw = inflateSync(Buffer.concat(chunks)), stride = width * channels, out = Buffer.alloc(height * stride)
  const paeth = (a, b, c) => { const p = a + b - c, x = Math.abs(p - a), y = Math.abs(p - b), z = Math.abs(p - c); return x <= y && x <= z ? a : y <= z ? b : c }
  for (let y = 0; y < height; y++) {
    const filter = raw[y * (stride + 1)]; expect(filter).toBeLessThanOrEqual(4)
    for (let x = 0; x < stride; x++) {
      const i = y * stride + x, a = x >= channels ? out[i - channels] : 0, b = y ? out[i - stride] : 0,
        c = y && x >= channels ? out[i - stride - channels] : 0
      out[i] = raw[y * (stride + 1) + x + 1] + [0, a, b, Math.floor((a + b) / 2), paeth(a, b, c)][filter]
    }
  }
  const sample = (x, y) => [...out.subarray(Math.round(y) * stride + Math.round(x) * channels, Math.round(y) * stride + Math.round(x) * channels + 3)]
  return Object.assign(sample, { width, height })
}
export const hex = rgb => '#' + rgb.map(v => v.toString(16).padStart(2, '0')).join('')
const linear = v => { const n = v / 255; return n <= 0.04045 ? n / 12.92 : ((n + 0.055) / 1.055) ** 2.4 }
const luminance = rgb => rgb.map(linear).reduce((sum, n, i) => sum + n * [0.2126, 0.7152, 0.0722][i], 0)
export const contrast = (a, b) => { const x = luminance(a), y = luminance(b); return (Math.max(x, y) + 0.05) / (Math.min(x, y) + 0.05) }
export const near = (a, b, tolerance = 3) => a.every((v, i) => Math.abs(v - b[i]) <= tolerance)

// Every poster on screen: its box, what it shows (image or title card), and the title card's own geometry.
export function readPosters(page, scope = 'body') {
  return page.evaluate(selector => Array.from(document.querySelectorAll(`${selector} [data-poster-image]`)).map(el => {
    const box = el.getBoundingClientRect()
    // Only posters wholly on screen and not scrolled out of their own row are read. The tile around the poster
    // (its link, Play) may sit over it; anything else over a corner (a sticky bar) marks it obstructed.
    if (!box.width || box.left < 0 || box.top < 0 || box.right > innerWidth || box.bottom > innerHeight) return null
    const tile = el.closest('[data-quick-launch-app], [data-library-uuid], [data-game-page], li') || el.parentElement || el
    if (!tile.contains(document.elementFromPoint(box.left + box.width / 2, box.top + box.height * 0.3))) return null
    const inset = Math.min(9, box.width * 0.08)
    const obstructed = [[inset, inset], [box.width - inset - 1, inset], [inset, box.height - inset - 1], [box.width - inset - 1, box.height - inset - 1]]
      .some(([x, y]) => !tile.contains(document.elementFromPoint(box.left + x, box.top + y)))
    const fallback = el.querySelector('[data-poster-fallback]'), img = el.querySelector('img')
    const shown = fallback && getComputedStyle(fallback).visibility !== 'hidden' && !fallback.classList.contains('is-covered')
    const title = el.querySelector('[data-poster-title], .poster-title'), mark = el.querySelector('[data-poster-mark]')
    const rect = node => { if (!node) return null; const r = node.getBoundingClientRect(); return { x: r.x - box.x, y: r.y - box.y, w: r.width, h: r.height } }
    const titleStyle = title ? getComputedStyle(title) : null
    // Each drawn line of the title, against its caption's room and the card.
    const lines = () => { const range = document.createRange(); range.selectNodeContents(title); return Array.from(range.getClientRects()) }
    const room = (title?.parentElement || el).getBoundingClientRect()
    // A line's rectangle is the font's whole content area, taller than the 1.08 line box (most in CJK fonts).
    const slack = titleStyle ? parseFloat(titleStyle.fontSize) * 0.25 + 1 : 1
    const outside = line => line.left < Math.max(room.left, box.left) - 1 || line.right > Math.min(room.right, box.right) + 1 ||
      line.top < Math.max(room.top, box.top) - slack || line.bottom > Math.min(room.bottom, box.bottom) + slack
    return {
      name: fallback?.getAttribute('aria-label')?.replace(/ artwork unavailable$/, '') || img?.alt?.replace(/ artwork$/, ''),
      box: { x: box.x, y: box.y, w: box.width, h: box.height }, obstructed,
      card: shown ? 'title' : img?.classList.contains('is-loaded') ? 'image' : 'loading',
      title: shown && title ? { text: title.textContent, rect: rect(title), visible: titleStyle.visibility !== 'hidden' && titleStyle.display !== 'none' && rect(title).h > 0,
        fontSize: parseFloat(titleStyle.fontSize), direction: titleStyle.direction, lines: lines().length, clipped: lines().some(outside),
        // Words (between spaces, hyphens and slashes) whose letters land on more than one line. Runs in wide scripts
        // (CJK) break between characters or phrases by design, so only other words count.
        splitWords: (() => {
          const text = title.firstChild, found = []
          const wide = /[\u1100-\u115f\u2e80-\ua4cf\uac00-\ud7a3\uf900-\ufaff\ufe30-\ufe4f\uff00-\uff60\uffe0-\uffe6]/u
          if (!text) return found
          for (const match of title.textContent.matchAll(/[^\s\-‐–—/]+/gu)) {
            if (wide.test(match[0])) continue
            const range = document.createRange()
            range.setStart(text, match.index); range.setEnd(text, match.index + match[0].length)
            const tops = new Set(Array.from(range.getClientRects()).map(r => Math.round(r.top)))
            if (tops.size > 1) found.push(match[0])
          }
          return found
        })(),
        opacity: Number(titleStyle.opacity), color: titleStyle.color } : null,
      mark: shown && mark ? rect(mark) : null,
      rule: shown && el.querySelector('[data-poster-rule]') ? rect(el.querySelector('[data-poster-rule]')) : null,
      fieldBackground: shown ? getComputedStyle(fallback).backgroundImage : null,
    }
  }).filter(Boolean), scope)
}
