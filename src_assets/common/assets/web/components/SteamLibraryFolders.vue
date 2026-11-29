<template>
  <section class="space-y-2" aria-label="Additional Steam Folders">
    <Button data-steam-folders type="button" variant="outline" size="sm" :disabled="busy || disabled"
      :aria-expanded="open" @click="toggle">Manage Steam Folders</Button>
    <div v-if="open" class="space-y-2">
      <p v-if="error" role="alert" class="text-sm text-warning-bright">{{ error }}</p>
      <p v-else-if="busy" role="status" class="text-sm text-support">Checking folder access…</p>
      <p v-else-if="!rows.length" role="status" class="text-sm text-support">
        {{ registryAvailable ? 'Steam has no additional registered native folders.' : 'The native Steam folder registry is unavailable.' }}
      </p>
      <ul v-if="rows.length" class="space-y-2">
        <li v-for="row in rows" :key="row.id" :data-steam-folder="row.id" :data-state="row.state" class="space-y-1">
          <p class="text-sm text-silver">{{ row.label }}</p>
          <p data-steam-folder-location class="break-all text-sm text-silver">Location · <bdi>{{ row.location }}</bdi></p>
          <p class="text-xs text-support">{{ states[row.state] }}</p>
          <Button v-if="row.approved" data-steam-folder-remove type="button" variant="ghost" size="sm"
            :disabled="busy || disabled" @click="change(row)">Remove Access</Button>
          <Button v-else-if="row.state === 'available'" data-steam-folder-allow type="button" variant="outline" size="sm"
            :disabled="busy || disabled" @click="change(row)">Allow Folder</Button>
        </li>
      </ul>
      <Button type="button" variant="ghost" size="sm" :disabled="busy || disabled" @click="load">Refresh Folders</Button>
    </div>
  </section>
</template>

<script setup>
import { onBeforeUnmount, ref, watch } from 'vue'
import Button from './Button.vue'
import { catalogRequest, notifyPluginChange } from '../library-catalog.js'

const props = defineProps({ revision: { type: Number, required: true }, disabled: Boolean,
  refreshCatalog: { type: Function, required: true } })
const emit = defineEmits(['working'])
const states = { available: 'Access Off', approved: 'Access Granted', unavailable: 'Folder unavailable' }
const rows = ref([]), open = ref(false), busy = ref(false), error = ref(''), registryAvailable = ref(false)
let reviewedRevision = -1, mounted = true
onBeforeUnmount(() => { mounted = false })
watch(() => props.revision, value => {
  if (open.value && !busy.value && value !== reviewedRevision) {
    rows.value = []
    error.value = 'The catalog changed. Refresh folders to review current access.'
  }
})
async function request(body, mutation = false) {
  if (busy.value || props.disabled) return
  busy.value = true
  error.value = ''
  if (mutation) emit('working', true)
  try {
    const result = await catalogRequest({ ...body, id: 'steam' })
    if (!Number.isSafeInteger(result.revision) || !Array.isArray(result.folders)) throw new Error('The host could not confirm folder access.')
    reviewedRevision = result.revision
    if (mounted) {
      rows.value = result.folders
      registryAvailable.value = result.registry_state === 'available'
      if (props.revision !== reviewedRevision) await props.refreshCatalog()
    }
  } catch (e) {
    rows.value = []
    error.value = e.message
  } finally {
    busy.value = false
    if (mutation) {
      if (mounted) emit('working', false)
      else notifyPluginChange()
    }
  }
}
function load() { return request({ action: 'steam-folders' }) }
function toggle() { open.value = !open.value; if (open.value) load() }
function change(row) {
  return request({ action: row.approved ? 'remove-steam-folder' : 'approve-steam-folder',
    revision: reviewedRevision, folder: row.id, choice: row.choice }, true)
}
</script>
