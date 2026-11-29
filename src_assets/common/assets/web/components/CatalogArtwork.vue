<template>
  <details class="app-editor-inline-disclosure app-editor-field-wide" @toggle="toggle">
    <summary class="focus-ring cursor-pointer">Image Sources and Match Corrections</summary>
    <p v-if="error" class="mt-2 text-sm text-warning-bright" role="alert">{{ error }}</p>
    <p v-if="loading" class="mt-2 text-sm text-storm" role="status">Reading saved artwork…</p>
    <template v-else-if="info">
      <dl class="mt-3 mb-3 grid gap-3 sm:grid-cols-2">
        <div v-for="(roleLabel, kind) in roleLabels" :key="kind" class="surface-subtle p-3">
          <dt class="font-medium text-silver">{{ roleLabel }}</dt>
          <dd v-if="info.manifest.assets[kind]" class="mt-1 text-sm text-storm">
            <img :alt="roleLabel + ' for ' + app.name" class="mb-2 h-12 max-w-full rounded object-contain"
                 :src="'./api/apps/' + encodeURIComponent(app.uuid) + '/artwork/' + kind + '?v=' + info.manifest.revision" />
            {{ pluginDisplayName(info.manifest.assets[kind]) || labels[info.manifest.assets[kind].source] || info.manifest.assets[kind].source }}
            <span v-if="info.manifest.assets[kind].credit" class="block">{{ info.manifest.assets[kind].credit }}</span>
          </dd>
          <dd v-else class="text-sm text-storm">No saved image</dd>
        </div>
      </dl>
      <div v-for="provider in info.providers" :key="provider.id" class="mt-2 mb-2">
        <label class="block text-sm text-silver">Match for {{ pluginDisplayName(provider) }}
          <select class="app-editor-input mt-1" :value="provider.selected" :disabled="loading || lookupOff" @change="correct(provider, $event.target.value)">
            <option value="">Automatic · Match the Published Title</option>
            <option v-if="provider.selected && !provider.records.some(r => r.id === provider.selected)" :value="provider.selected" disabled>Saved Match Unavailable</option>
            <option v-for="r in provider.records" :key="r.id" :value="r.id">{{ r.title }}</option>
          </select>
        </label>
      </div>
    </template>
  </details>
</template>

<script setup>
import { ref, watch } from 'vue'
import { catalogRequest } from '../library-catalog.js'
import { pluginDisplayName } from '../plugin-presentation.js'
const emit = defineEmits(['metadata'])
const props = defineProps({ app: { type: Object, required: true }, lookupOff: Boolean })
const roleLabels = { poster: 'Poster', hero: 'Hero', logo: 'Logo', icon: 'Icon' }
const labels = { override: 'Artwork Studio Selection', local: 'Library Image', host: 'Host Cover', steam: 'Steam', steamgriddb: 'SteamGridDB' }
const info = ref(null), error = ref(''), loading = ref(false), open = ref(false)
let sequence = 0
async function load() {
  const rev = ++sequence
  loading.value = true
  error.value = ''
  try {
    const result = await catalogRequest({ action: 'artwork', uuid: props.app.uuid })
    if (rev === sequence) { info.value = result; emit('metadata', result.metadata || {}) }
  } catch (e) {
    if (rev === sequence) { info.value = null; error.value = e.message }
  } finally { if (rev === sequence) loading.value = false }
}
function toggle(event) {
  open.value = event.target.open
  if (open.value) load()
}
watch(() => [props.app.uuid, props.lookupOff], () => { if (open.value) load() })
async function correct(provider, record) {
  const uuid = props.app.uuid
  loading.value = true
  let message = ''
  try { await catalogRequest({ action: 'match', id: provider.id, uuid, record, revision: info.value.revision }) }
  catch (e) { message = e.message }
  await load()
  if (uuid === props.app.uuid && message) error.value = message
}
</script>
