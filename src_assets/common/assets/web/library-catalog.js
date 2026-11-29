import { ref, watch } from 'vue'
import { notifyArtworkChanged } from './composables/useLibraryArtwork.js'

const pluginChanges = ref(0)

export function notifyPluginChange() {
  pluginChanges.value++
  notifyArtworkChanged()
}

// If a previous view finishes a change during a read, refresh after that read finishes.
export function watchPluginChanges(busy, reload) {
  let seen = pluginChanges.value
  watch([pluginChanges, busy], ([current, working]) => {
    if (current !== seen && !working) {
      seen = current
      reload()
    }
  })
}

export async function catalogRequest(body) {
  const options = { credentials: 'include' }
  if (body) Object.assign(options, {
    method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body),
  })
  const response = await fetch('./api/library/catalog', options)
  const data = await response.json()
  if (!response.ok || data.status !== true) throw new Error(data.error || 'The host could not read the catalog.')
  return data
}

export async function packageBytes(file) {
  if (!file || file.size > 768 * 1024) throw new Error('Choose a JSON package up to 768 KiB.')
  const bytes = new Uint8Array(await file.arrayBuffer())
  let raw = ''
  for (let i = 0; i < bytes.length; i += 8192) raw += String.fromCharCode(...bytes.subarray(i, i + 8192))
  return btoa(raw)
}

export const trustLabels = {
  'community-pinned': 'Matches the community repository digest',
  'repository-pinned': 'Verified against the configured repository',
  reviewed: 'Host-Reviewed Bytes',
  pinned: 'Matches your external SHA-256 pin',
  unreviewed: 'Unreviewed Package',
}
