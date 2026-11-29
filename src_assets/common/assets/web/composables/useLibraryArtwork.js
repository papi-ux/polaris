import { onBeforeUnmount, onMounted, shallowRef } from 'vue'
import { appCoverSrc } from '../mission-control.js'

const artworkChange = 'polaris-library-artwork-changed'

// Send only an invalidation. Each signed-in tab reads the winning images from its own host.
export function notifyArtworkChanged() {
  try { localStorage.setItem(artworkChange, crypto.randomUUID()) } catch { /* Focus also revalidates. */ }
}

export function useLibraryArtwork() {
  const revisions = shallowRef({})
  const catalogRevision = shallowRef('')
  const missingPosters = shallowRef(null)
  let generation = 0
  let timer
  let request
  let refreshAgain = false
  let active = false

  function accept(list) {
    generation++
    revisions.value = list.artwork_revisions || {}
    catalogRevision.value = list.catalog_art_revision || ''
    missingPosters.value = Array.isArray(list.artwork_missing_poster) ? new Set(list.artwork_missing_poster) : null
  }

  async function refresh() {
    if (!active || document.hidden) return
    if (request) {
      refreshAgain = true
      return
    }
    const start = generation
    request = new AbortController()
    try {
      const response = await fetch('./api/apps', { credentials: 'include', cache: 'no-store', signal: request.signal })
      if (!response.ok) return
      const list = await response.json()
      if (active && generation === start && Array.isArray(list.apps)) accept(list)
    } catch { /* Keep the last visible images while the host is unavailable. */ }
    finally {
      request = null
      if (refreshAgain) {
        refreshAgain = false
        void refresh()
      }
    }
  }

  function storage(event) {
    if (event.key === artworkChange) void refresh()
  }
  onMounted(() => {
    active = true
    window.addEventListener('storage', storage)
    window.addEventListener('focus', refresh)
    document.addEventListener('visibilitychange', refresh)
    // Changes from another device or a host-side provider have no browser notification.
    timer = window.setInterval(refresh, 15000)
  })
  onBeforeUnmount(() => {
    active = false
    request?.abort()
    clearInterval(timer)
    window.removeEventListener('storage', storage)
    window.removeEventListener('focus', refresh)
    document.removeEventListener('visibilitychange', refresh)
  })
  const revision = uuid => revisions.value[uuid] || catalogRevision.value
  function poster(app, version = revision(app?.uuid)) {
    return missingPosters.value?.has(app?.uuid) ? '' : appCoverSrc(app, version)
  }
  return { accept, revision, poster, missingPosters }
}
