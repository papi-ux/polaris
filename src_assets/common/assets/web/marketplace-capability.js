// What a Marketplace card says a package can do, derived only from what the package declares.
// A source names its stores and installation types; nothing here guesses at launcher coverage.
import { pluginDisplayName } from './plugin-presentation.js'

export const CATEGORIES = { source: 'Game Sources', artwork: 'Art & Metadata', tool: 'Tools' }
export const PURPOSES = { source: 'Game Source', artwork: 'Art & Metadata', tool: 'Tool' }

// Store names as a player reads them in a sentence; an undeclared or unknown store keeps its literal value.
const STORE_NAMES = { epic: 'Epic', gog: 'GOG', amazon: 'Amazon Games', steam: 'Steam' }
const STORE_LABELS = { 'rom-folders': 'ROM Folders', 'linux-game-shortcuts': 'Linux Game Shortcuts', eden: 'Eden', lutris: 'Lutris', epic: 'Epic Games Store', gog: 'GOG', amazon: 'Amazon Games', sideload: 'Sideloaded', steam: 'Steam' }
const HEROIC_STORES = ['epic', 'gog', 'amazon', 'sideload']
const INSTALLATIONS = { native: 'Native', flatpak: 'Flatpak' }

const list = items => items.length < 2 ? items.join('') : `${items.slice(0, -1).join(', ')} and ${items.at(-1)}`

export function declaredStores(row) {
  const stores = Array.isArray(row?.stores) ? row.stores : typeof row?.store === 'string' ? [row.store] : []
  return [...new Set(stores.filter(store => typeof store === 'string' && store))]
}

const LAUNCHER_SOURCES = new Map([
  ['steam', ['steam', 'Steam']], ['heroic-epic', ['epic', 'Heroic']],
  ['lutris', ['lutris', 'Lutris']], ['eden', ['eden', 'Eden']],
])

export function launcherSourceName(row) {
  const launcher = row?.kind === 'source' && LAUNCHER_SOURCES.get(row.id)
  return launcher && declaredStores(row).includes(launcher[0]) ? launcher[1] : ''
}

export function installationLabel(value) {
  return INSTALLATIONS[value] || value
}

// Native before Flatpak whatever order the host lists them in; any other type follows as declared.
export function installationLabels(row) {
  const values = Array.isArray(row?.installations) ? row.installations : []
  const preferred = ['native', 'flatpak']
  const known = preferred.filter(value => values.includes(value))
  const others = values.filter(value => !preferred.includes(value))
  return [...known, ...others].map(installationLabel)
}

export function storeLabel(value) {
  return STORE_LABELS[value] || value
}

// One honest line for a game source. Heroic packages also say which Heroic stores they leave out,
// so the original Epic-only package can't read as a complete Heroic source.
export function sourceCapability(row) {
  if (row?.kind !== 'source') return ''
  const stores = declaredStores(row)
  const installs = installationLabels(row)
  const where = installs.length ? ` (${installs.join(' or ')})` : ''
  const named = stores.filter(store => store !== 'sideload').map(store => STORE_NAMES[store] || store)
  const sideloaded = stores.includes('sideload')
  // API 1's Epic recipe reads Legendary through Heroic. API 5 declares the four Heroic stores.
  if (stores.length && (row.api === 5 || (row.api === 1 && row.store === 'epic'))) {
    const found = named.length
      ? `Finds installed games from ${list(named)}${sideloaded ? ', plus games you sideloaded' : ''} in Heroic${where}.`
      : `Finds games you sideloaded in Heroic${where}.`
    const missing = HEROIC_STORES.filter(store => !stores.includes(store)).map(store => store === 'sideload' ? 'sideloaded games' : STORE_NAMES[store])
    return missing.length ? `${found} Not included: ${list(missing)}.` : found
  }
  if (row.api === 9 && row.id === 'rom-folders' && stores.includes(row.id)) return 'Choose a game folder and an installed emulator, then review SNES, Genesis and other supported games.'
  if (row.api === 9 && row.id === 'linux-game-shortcuts' && stores.includes(row.id)) return 'Review native and Flatpak games that appear in your Linux application menu.'
  if (row.api === 6 && row.id === 'eden' && stores.includes('eden')) {
    return 'Review NRO, NSP and XCI files directly in the game folders you added to native or Flatpak Eden.'
  }
  if (row.api === 15 && row.native_artwork === 'steam-selected-account-grid-v1' && launcherSourceName(row) === 'Steam') {
    return 'Find installed games in native Steam and Flatpak Steam. To import custom artwork, choose one installation and one account.'
  }
  if (row.native_artwork === 'steam-publisher-cache-v1' && launcherSourceName(row) === 'Steam') {
    return 'Import native Steam games with publisher artwork already on this PC. You approve each extra library folder separately.'
  }
  if (row.native_artwork === 'lutris-cover-icon-v1' && launcherSourceName(row) === 'Lutris') {
    return 'Choose games from your native or Flatpak Lutris library. Each game brings its local cover and icon when available.'
  }
  if (row.api === 6 && launcherSourceName(row) === 'Lutris') {
    return 'Choose individual games from your native or Flatpak Lutris library to add to Polaris.'
  }
  if (stores.includes('steam') && row.library_folders) {
    return 'Finds games in your default native Steam library. You approve each extra library folder separately.'
  }
  if (named.length) return `Finds installed games from ${list(named)}${sideloaded ? ', plus sideloaded games' : ''} on this PC${where}.`
  return 'Offers games from the files listed under Access. You review each game before it’s added.'
}

// Curated purpose lines for exact first-party and reviewed package bytes only. Any other package,
// including a renamed copy, gets the general line for its declared kind.
const KNOWN_PURPOSES = new Map([
  ['mame-machines', {
    text: 'Offers machines from your MAME machine list for you to review and add.',
    digests: [
      'eb41b7f912e45957e6f54ca5eace2ee2e0a6f765fd799faeb4ad96d27105531c',
      '3e3e0cf43f29756fede1d4d6eade300a71bb9142c5fa99380001056cf044cf40',
    ],
  }],
  ['launcher-icons', {
    text: 'Adds icons to the Heroic, Lutris and Steam Big Picture launcher tiles.',
    digests: [
      '7645cc4f3e1ecedb1931043e2ac566fc29ee1421f7803ef0ee992f992969361e',
      '9720f130e9dbe56653085cb2cc18df899e0bb3089cfe41accf2fe229931e7fe7',
    ],
  }],
  ['library-summary', {
    text: 'Counts the games in your Library by where they came from.',
    digests: [
      '9bb91776af707b8e472035a34061fd68b974f9d9e55502128e3af168e39f9971',
      '9fc3d09edcde8aaa953f61349a3ba2af32c0a747eeb1d16b547610469df7a3ca',
    ],
  }],
  ['workshop-shelf', {
    text: 'Offers entries from your Workshop Shelf file for you to review and add.',
    digests: [
      '7476f83fbd07944c919910df47254da0b589a0908ba8d6ee67bd07cd3216ce41',
      '749195c96d0be5037f9295b8097eb0d326d27292f352c47ca0dae5b767102d73',
    ],
  }],
  ['steamgriddb', {
    text: 'Find posters, heroes, logos and icons on SteamGridDB for a game you choose.',
    digests: ['4038f5a5b7b43f73dd20cbc0ca2fda11de70ccddc63518bd6c6c33f4b56441bf'],
  }],
])

export function purposeLine(row) {
  if (row?.kind === 'artwork' && row.api === 13) {
    if (row.provider === 'steamgriddb') return 'Fill missing posters, backdrops, logos and icons for matching saved games using your SteamGridDB key.'
    if (row.import_source === 'libretro') return 'Fill missing posters for exact ROM Folders editions and review game details from Libretro.'
  }
  if (row?.import_source === 'selected-gamelist') return 'Choose a local ES-DE or EmulationStation gamelist to preview game details and artwork, even offline.'
  if (row?.import_source === 'local-launchbox') return 'Use game details and pictures already saved in your LaunchBox folder on this host.'
  if (row?.import_source === 'libretro') return 'Match exact game editions to preview Libretro game details and box art for your Library.'
  if (row?.import_source === 'wikimedia') return 'Find details for PC and console games on Wikidata and credited images on Wikimedia Commons. No API key is needed.'
  if (row?.tool === 'per-game-mangohud') return 'Show frame rate and performance in selected Linux games using MangoHud on your host.'
  if (row?.tool === 'ludusavi-save-backups') return 'Back up and restore one saved game’s save files with the Ludusavi installed on your host.'
  if (row?.id === 'launcher-icons' && row.digest === '7650b65d168e7dc59585736278971f3abc5273e375f778b307f196c0c24ddb2c') {
    return 'Supplies offline posters, backdrops, logos and icons for eight launcher programs.'
  }
  const known = KNOWN_PURPOSES.get(row?.id)
  if (known?.digests.includes(row.digest)) return known.text
  if (row?.kind === 'source') return sourceCapability(row)
  if (row?.kind === 'artwork') return 'Adds pictures and game details to games in your Library.'
  if (row?.kind === 'tool') return 'Works with your saved Library. It doesn’t add or change games.'
  return ''
}

// Search what the player can see on the card, plus the declared package name.
export function searchText(row) {
  const detail = row?.import_source || row?.tool === 'per-game-mangohud' || row?.tool === 'ludusavi-save-backups' ? purposeLine(row) : ''
  return [pluginDisplayName(row), row?.name, row?.publisher, CATEGORIES[row?.kind], PURPOSES[row?.kind],
    detail, ...declaredStores(row).map(storeLabel)].filter(Boolean).join(' ').toLocaleLowerCase()
}
