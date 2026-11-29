<template>
  <section class="market-repositories" aria-labelledby="repository-heading">
    <header class="repository-header">
      <h2 id="repository-heading" ref="heading" tabindex="-1" class="section-title">Plugin Repositories</h2>
      <button type="button" class="focus-ring repository-link" :disabled="busy" @click="$emit('close')">Back to Marketplace</button>
    </header>
    <form class="repository-form" @submit.prevent="previewSource">
      <label for="market-repository-url">Repository URL</label>
      <div class="repository-input-row">
        <input id="market-repository-url" ref="urlInput" v-model.trim="url" class="app-editor-input" type="url" required
          autocomplete="off" autocapitalize="none" spellcheck="false" placeholder="https://example.org/plugins/index.json"
          data-repository-url :disabled="busy" @input="clearPreview">
        <Button type="submit" variant="outline" :disabled="locked || !url" data-repository-preview>Preview Repository</Button>
      </div>
    </form>
    <div v-if="preview" class="repository-preview" data-repository-preview-result>
      <h3 ref="previewHeading" tabindex="-1">{{ preview.origin }}</h3>
      <p class="repository-address">{{ preview.url }}</p>
      <p>{{ pluginCount(preview.package_count) }} · Catalog {{ preview.version }}</p>
      <details v-if="preview.offers?.length">
        <summary class="focus-ring">View Plugins</summary>
        <ul><li v-for="offer in preview.offers" :key="offer.id">{{ offer.name }} · {{ offer.version }}</li></ul>
      </details>
      <p>Adding this repository makes its plugins available in Marketplace. You choose which ones to install.</p>
      <div class="repository-actions">
        <Button type="button" :disabled="locked || alreadyAdded" data-repository-add @click="addSource">{{ alreadyAdded ? 'Already Added' : 'Add Repository' }}</Button>
        <Button type="button" variant="ghost" :disabled="locked" @click="cancelPreview">Cancel</Button>
      </div>
    </div>
    <ul v-if="repositories.length" class="repository-list" aria-label="Your Plugin Repositories">
      <li v-for="source in repositories" :key="source.source_id" :data-repository-id="source.source_id">
        <div>
          <h3>{{ source.origin }}</h3>
          <p class="repository-address">{{ source.url }}</p>
          <p>{{ pluginCount(source.package_count) }} · Catalog {{ source.version }}</p>
        </div>
        <div v-if="removing !== source.source_id" class="repository-actions">
          <button type="button" class="focus-ring repository-link" :aria-label="'Refresh ' + source.url" :disabled="locked" data-repository-refresh
            @click="refreshSource(source)">Refresh</button>
          <button type="button" class="focus-ring repository-link" :aria-label="'Remove ' + source.url" :disabled="locked" data-repository-remove
            @click="reviewRemoval(source, $event)">Remove</button>
        </div>
        <div v-else class="repository-removal">
          <p>You can still use plugins installed from this repository. Removing it stops future updates from this source.</p>
          <div class="repository-actions">
            <Button type="button" variant="outline" :disabled="locked" data-repository-confirm-remove @click="removeSource(source)">Remove Repository</Button>
            <Button type="button" variant="ghost" :disabled="locked" @click="cancelRemoval(source.source_id)">Cancel</Button>
          </div>
        </div>
      </li>
    </ul>
    <details class="repository-publish" data-repository-publish>
      <summary class="focus-ring">Publish Your Own Repository</summary>
      <p>Download this example to host a working Library plugin. Put the package in a <code>packages/</code> folder beside <code>index.json</code>, then share the HTTPS link to your index.</p>
      <div class="repository-actions">
        <a class="focus-ring repository-link" :href="exampleIndexUrl" download="index.json">Download Example Index</a>
        <a class="focus-ring repository-link" :href="examplePackageUrl" :download="packageName">Download Example Package</a>
        <a class="focus-ring repository-link" :href="guideUrl" download="plugin-repositories.md">Download Author Guide</a>
      </div>
    </details>
    <p v-if="error" class="text-sm text-warning-bright" role="alert">{{ error }}</p>
    <p class="text-sm text-support" role="status">{{ status }}</p>
  </section>
</template>

<script setup>
import { computed, nextTick, onMounted, ref } from 'vue'
import Button from './Button.vue'
import { catalogRequest } from '../library-catalog.js'
import exampleIndex from '../../../../../docs/examples/community-repository/index.json'
import exampleIndexUrl from '../../../../../docs/examples/community-repository/index.json?url'
import examplePackageUrl from '../../../../../docs/examples/community-repository/packages/2cdf67e1d9dca2eb1801c496516e4b5e674c59b5a5f0db56463aac30d990ed1d.json?url'
import guideUrl from '../../../../../docs/plugin-repositories.md?url'

const packageName = exampleIndex.packages[0].path.split('/').pop()

const props = defineProps({
  repositories: { type: Array, required: true }, revision: { type: Number, required: true },
  disabled: Boolean, acceptBrowse: { type: Function, required: true }, reloadCatalog: { type: Function, required: true },
})
const emit = defineEmits(['busy-change', 'close'])
const heading = ref(null), previewHeading = ref(null), urlInput = ref(null)
const url = ref(''), preview = ref(null), previewRevision = ref(null)
const removing = ref(''), status = ref(''), error = ref(''), busy = ref(false)
const locked = computed(() => busy.value || props.disabled)
const alreadyAdded = computed(() => props.repositories.some(source => source.source_id === preview.value?.source_id))
const pluginCount = count => count === 1 ? '1 plugin' : `${count} plugins`

onMounted(() => urlInput.value?.focus())

function clearPreview() {
  preview.value = null
  previewRevision.value = null
  error.value = ''
  status.value = ''
}
async function cancelPreview() {
  clearPreview()
  await nextTick()
  urlInput.value?.focus()
}
async function reviewRemoval(source, event) {
  removing.value = source.source_id
  status.value = ''
  error.value = ''
  const row = event.currentTarget.closest('li')
  await nextTick()
  row?.querySelector('[data-repository-confirm-remove]')?.focus()
}
async function cancelRemoval(id) {
  removing.value = ''
  await nextTick()
  const row = Array.from(heading.value?.closest('section')?.querySelectorAll('[data-repository-id]') || []).find(item => item.dataset.repositoryId === id)
  row?.querySelector('[data-repository-remove]')?.focus()
}

async function run(message, operation) {
  if (locked.value) return
  busy.value = true
  emit('busy-change', true)
  error.value = ''
  status.value = message
  try {
    await operation()
  } catch (cause) {
    status.value = ''
    error.value = cause.message || 'The host could not read this repository.'
  } finally {
    busy.value = false
    emit('busy-change', false)
  }
}
async function previewSource() {
  if (!url.value || locked.value) return
  clearPreview()
  removing.value = ''
  await run('Reading repository…', async () => {
    const response = await catalogRequest({ action: 'repository-preview', url: url.value })
    preview.value = response.repository
    previewRevision.value = response.revision
    status.value = ''
    await nextTick()
    previewHeading.value?.focus()
  })
}
async function changeSource(action, body, message) {
  await run('Updating repositories…', async () => {
    try {
      const result = await catalogRequest({ action, ...body })
      await props.acceptBrowse(result)
    } catch (cause) {
      // Read the host state after an interrupted response. Never repeat a change on the player's behalf.
      try { await props.reloadCatalog() } catch { /* The original error remains visible. */ }
      preview.value = null
      removing.value = ''
      throw cause
    }
    clearPreview()
    removing.value = ''
    url.value = ''
    status.value = message
    await nextTick()
    heading.value?.focus()
  })
}
function addSource() {
  if (!preview.value || alreadyAdded.value) return
  return changeSource('repository-add', { url: preview.value.url, index_sha256: preview.value.index_sha256, revision: previewRevision.value },
    `Added ${preview.value.origin}.`)
}
function refreshSource(source) {
  return changeSource('repository-refresh', { source_id: source.source_id, revision: props.revision }, `Refreshed ${source.origin}.`)
}
function removeSource(source) {
  return changeSource('repository-remove', { source_id: source.source_id, revision: props.revision }, `Removed ${source.origin}.`)
}
</script>

<style scoped>
.market-repositories{display:grid;gap:1rem;padding-block:.75rem 1rem;border-bottom:1px solid var(--edge-raised);color:var(--color-silver)}
.repository-header,.repository-actions,.repository-input-row{display:flex;flex-wrap:wrap;gap:.4rem .9rem;align-items:center}
.repository-header{justify-content:space-between}
.repository-form{display:grid;gap:.35rem}
.repository-form label,.market-repositories h3{color:var(--color-ice);font-weight:600}
.repository-input-row input{flex:1 1 18rem;min-width:0;min-height:2.75rem}
.repository-preview,.repository-removal{display:grid;gap:.5rem}
.repository-preview{padding-inline-start:1rem;border-inline-start:2px solid var(--color-accent)}
.repository-preview h3:focus-visible,.repository-header h2:focus-visible{text-decoration:underline;text-underline-offset:.2em;outline:none}
.repository-list{display:grid;list-style:none;margin:0;padding:0}
.repository-list>li{display:flex;flex-wrap:wrap;gap:.5rem 1.5rem;justify-content:space-between;align-items:center;border-top:1px solid var(--edge-card);padding-block:.65rem}
.repository-list>li>div,.repository-preview{min-width:0}
.repository-address{overflow-wrap:anywhere;color:var(--color-support);font-size:.875rem}
.repository-link,.repository-preview summary{display:inline-flex;align-items:center;min-height:2.75rem;color:var(--color-ice);text-decoration:underline;text-underline-offset:.2em;cursor:pointer}
.repository-actions :deep(button),.repository-input-row :deep(button){min-height:2.75rem}
.repository-preview details ul{display:grid;gap:.2rem;max-height:12rem;overflow:auto}
.repository-publish { border-top: 1px solid var(--edge-card); padding-block-start: .5rem; }
.repository-publish summary { width: fit-content; min-height: 2.75rem; align-content: center; cursor: pointer; }
.repository-publish p { max-width: 62ch; color: var(--color-support); }
.market-repositories p[role=status]:empty{display:none}
@media(forced-colors:active){.repository-link{color:LinkText}.repository-preview{border-color:Highlight}.repository-list>li{border-color:CanvasText}}
</style>
