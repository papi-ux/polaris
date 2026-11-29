import { pluginDisplayName } from './plugin-presentation.js'

const fields = {
  'launchbox-library': ['description', 'developer', 'publisher', 'genres', 'players', 'region', 'platform'],
  'es-de-library': ['description', 'developer', 'publisher', 'genres', 'players', 'region'],
  'libretro-artwork': ['description', 'developer', 'publisher', 'genres', 'players', 'region', 'platform'],
  wikimedia: ['description', 'developer', 'publisher', 'genres', 'platform'],
}

export function artworkEditorSources(status, media) {
  if (status?.lookup === false || media?.provider_lookup === false) return []
  const sources = new Map()
  for (const row of status?.providers || []) {
    sources.set(row.id, { id:row.id, name:pluginDisplayName(row), kind:'import', roles:row.roles || [], fields:fields[row.id] || [] })
  }
  for (const row of media?.online_providers || []) {
    sources.set(row.id, { id:row.id, name:pluginDisplayName(row), kind:'online', roles:row.roles || [], fields:[], needsKey:row.configured===false })
  }
  for (const [role, images] of Object.entries(media?.candidates || {})) {
    for (const image of images) {
      const id = image.provider_id
      if (!sources.has(id)) sources.set(id, { id, name:pluginDisplayName(image), kind:'package', roles:[], fields:[] })
      const source = sources.get(id)
      if (source.kind === 'package' && !source.roles.includes(role)) source.roles.push(role)
    }
  }
  return [...sources.values()]
}

export function chooseArtworkSource(sources, preferred) {
  if (sources.some(row => row.id === preferred)) return preferred
  const ready = sources.filter(row => !row.needsKey)
  if (ready.length === 1) return ready[0].id
  return sources.length === 1 ? sources[0].id : ''
}
