const collectionSources = new Set(['es-de-library', 'wikimedia', 'libretro-artwork', 'steamgriddb', 'launchbox-library'])

export function libraryArtworkSource({ artworkSource, media } = {}) {
  if (collectionSources.has(artworkSource)) return artworkSource
  // Individual games can also have matching images from installed record-based packages.
  if (typeof media === 'string' && /^[0-9A-Za-z-]{1,64}$/.test(media) &&
      typeof artworkSource === 'string' && /^[a-z0-9][a-z0-9-]{0,63}$/.test(artworkSource)) return artworkSource
}

export function artworkKeyReturn(query = {}) {
  if (query.return === 'media' && typeof query.game === 'string' && /^[0-9A-Za-z-]{1,64}$/.test(query.game) &&
      ['poster', 'hero', 'logo', 'icon'].includes(query.role)) {
    const target = { media: query.game, role: query.role }
    if (query.from === 'game') target.game = query.game
    if (query.artworkSource === 'steamgriddb') target.artworkSource = 'steamgriddb'
    return { path: '/apps', query: target }
  }
  return null
}

export function artworkKeyRoute(query = {}) {
  const media = artworkKeyReturn(query)
  const target = { filter: 'artwork', focus: 'steamgriddb', key: 'setup' }
  if (media) {
    Object.assign(target, { return: 'media', game: media.query.media, role: media.query.role })
    if (media.query.game) target.from = 'game'
    if (media.query.artworkSource) target.artworkSource = media.query.artworkSource
  }
  return { path: '/plugins', query: target }
}
