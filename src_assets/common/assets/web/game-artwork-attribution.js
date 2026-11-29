// Only links emitted by the host's reviewed game-details adapters are shown.
export function sourceLink(credit) {
  const url = credit?.source_url || ''
  if (/^https:\/\/(?:www\.wikidata\.org|commons\.wikimedia\.org)\/wiki\//.test(url)) return url
  if (/^https:\/\/github\.com\/libretro\/libretro-database\/blob\/master\/rdb\/[^/?#]+\.rdb$/.test(url)) return url
  if (/^https:\/\/github\.com\/libretro-thumbnails\/[A-Za-z0-9_-]+\/blob\/master\/Named_Boxarts\/[^/?#]+\.png$/.test(url)) return url
  return ''
}

export function licenseLink(credit) {
  const url = credit?.license_url || ''
  return /^https:\/\/creativecommons\.org\/(?:licenses|publicdomain)\//.test(url) ? url : ''
}
