// Synthetic, fictional artwork for the Library design checks: posters, wide heroes and transparent logos
// drawn as SVG, served for chosen games only. No real game, store or provider artwork is used.
import { collectionUuid, syntheticCollection } from './library-collection.js'

// Three art-led games with every role, one with a poster only, one with no art at all.
export const artGames = [
  { uuid: collectionUuid(7001), name: 'Neon Drift', hue: 292, source: 'steam', 'steam-appid': '970001', cmd: 'steam-run 970001', 'last-launched': 1780000000 },
  { uuid: collectionUuid(7002), name: 'Lantern Keep', hue: 32, source: 'heroic', 'heroic-platform': 'windows', detached: ['heroic-run 7002'] },
  { uuid: collectionUuid(7003), name: 'Quiet Orbit', hue: 200, source: 'catalog', 'catalog-source-id': 'rom-folders', 'catalog-record-id': 'rom-7003',
    'catalog-rom': { system: 'snes', edition: 'Quiet Orbit (USA)' }, cmd: 'rom-run 7003' },
  { uuid: collectionUuid(7004), name: 'Paper Harbor', hue: 150, posterOnly: true, source: 'lutris', 'lutris-slug': 'paper-harbor', detached: ['lutris-run 7004'] },
  { uuid: collectionUuid(7005), name: 'Untitled Signal Experiment', noArt: true, source: 'manual', cmd: 'manual-run 7005' },
]

/** The art-led games first, then synthetic games so the grid is full at every width. */
export function artCollection(filler = 19) {
  return [...artGames.map(({ hue, posterOnly, noArt, ...app }) => app), ...syntheticCollection(filler)]
}

const esc = text => text.replace(/[&<>"]/g, char => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' })[char])

export function posterSvg(game) {
  const h = game.hue
  return `<svg xmlns="http://www.w3.org/2000/svg" width="600" height="900" viewBox="0 0 600 900">
<defs><linearGradient id="s" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="hsl(${h} 70% 22%)"/><stop offset=".65" stop-color="hsl(${(h + 40) % 360} 65% 40%)"/><stop offset="1" stop-color="hsl(${(h + 70) % 360} 60% 12%)"/></linearGradient></defs>
<rect width="600" height="900" fill="url(#s)"/>
<circle cx="420" cy="260" r="150" fill="hsl(${(h + 180) % 360} 85% 70%)" opacity=".55"/>
<path d="M0 640 L140 520 L260 600 L380 470 L600 620 L600 900 L0 900Z" fill="hsl(${h} 50% 9%)"/>
<path d="M0 720 L180 610 L330 690 L470 600 L600 680 L600 900 L0 900Z" fill="hsl(${h} 45% 6%)"/>
<text x="50" y="820" font-family="sans-serif" font-size="64" font-weight="800" fill="#fff" letter-spacing="2">${esc(game.name.toUpperCase())}</text>
</svg>`
}

export function heroSvg(game) {
  const h = game.hue
  return `<svg xmlns="http://www.w3.org/2000/svg" width="1920" height="620" viewBox="0 0 1920 620">
<defs><linearGradient id="k" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="hsl(${h} 75% 18%)"/><stop offset=".5" stop-color="hsl(${(h + 30) % 360} 70% 38%)"/><stop offset="1" stop-color="hsl(${(h + 60) % 360} 65% 16%)"/></linearGradient></defs>
<rect width="1920" height="620" fill="url(#k)"/>
<circle cx="1420" cy="190" r="140" fill="hsl(${(h + 170) % 360} 90% 72%)" opacity=".6"/>
<g fill="#fff" opacity=".7"><circle cx="300" cy="80" r="2"/><circle cx="520" cy="140" r="1.5"/><circle cx="880" cy="60" r="2"/><circle cx="1120" cy="120" r="1.5"/><circle cx="1700" cy="70" r="2"/></g>
<path d="M0 430 L260 300 L520 400 L780 260 L1080 390 L1360 280 L1640 380 L1920 300 L1920 620 L0 620Z" fill="hsl(${h} 50% 10%)"/>
<path d="M0 520 L320 420 L640 500 L960 410 L1300 500 L1620 430 L1920 500 L1920 620 L0 620Z" fill="hsl(${h} 45% 6%)"/>
</svg>`
}

export function logoSvg(game) {
  return `<svg xmlns="http://www.w3.org/2000/svg" width="900" height="220" viewBox="0 0 900 220">
<text x="10" y="150" font-family="sans-serif" font-size="128" font-weight="900" font-style="italic" fill="hsl(${game.hue} 95% 78%)" stroke="#0b0b14" stroke-width="6" paint-order="stroke" letter-spacing="4">${esc(game.name.toUpperCase())}</text>
</svg>`
}

/** The SVG for one role of one saved game, or null when the host has none (it answers 404). */
export function artFor(uuid, role) {
  const game = artGames.find(entry => entry.uuid === uuid)
  if (!game || game.noArt) return null
  if (role === 'poster') return posterSvg(game)
  if (game.posterOnly) return null
  if (role === 'hero') return heroSvg(game)
  if (role === 'logo') return logoSvg(game)
  return null
}
