<template>
  <section class="section-card art-import" data-artwork-sources data-art-import aria-labelledby="artwork-source-heading">
    <h2 id="artwork-source-heading" class="section-title"><label :for="sources.length ? 'game-artwork-source' : undefined">Artwork Source</label></h2>
    <template v-if="sources.length">
      <span class="source-select">
        <select id="game-artwork-source" data-artwork-source data-art-import-provider class="focus-ring" :value="provider"
                :disabled="busy || sourceLocked" @change="setProvider($event.target.value)">
          <option value="">Choose a Source</option>
          <option v-for="source in sources" :key="source.id" :value="source.id">{{ source.name }}{{ source.needsKey ? ' · Key needed' : '' }}</option>
        </select>
      </span>
    </template>
    <slot name="saved-roles" />
    <dl v-if="selectedSource" class="source-supplies" data-artwork-supplies>
      <div v-if="selectedSource.roles.length"><dt>Artwork</dt><dd>{{ selectedSource.roles.map(role => roleNames[role]).join(', ') }}</dd></div>
      <div v-if="selectedSource.fields.length"><dt>Game details</dt><dd>{{ selectedSource.fields.join(', ') }}</dd></div>
    </dl>
    <p v-if="error" role="alert" class="text-warning-bright">{{ error }}</p>
    <p v-if="message" role="status">{{ message }}</p>
    <p v-if="info?.lookup === false || gameMedia?.provider_lookup === false">Provider lookup is off for this game. Choose a role to upload a local image.</p>
    <p v-else-if="info && !sources.length">Find an artwork or game details source in the <RouterLink to="/plugins?filter=artwork&amp;from=artwork">Marketplace</RouterLink>, or select a role to upload your own image.</p>
    <slot v-if="selectedSource && selectedSource.kind !== 'import'" :source="selectedSource" />
    <template v-if="info">
      <fieldset v-if="selectedSource?.kind === 'import'" :disabled="busy || disabled">
        <template v-if="local">
          <label>Gamelist
            <input type="file" accept=".xml,application/xml,text/xml" class="focus-ring" data-art-import-gamelist @change="openFile">
          </label>
          <label>System Media Folder (Optional)
            <input type="file" webkitdirectory multiple class="focus-ring" data-art-import-media @change="openMedia">
          </label>
          <p class="text-support">Choose one system’s gamelist.xml and its media folder. A preview sends the chosen field or image and its record label. ROMs stay on your device.</p>
        </template>
        <template v-if="launchbox">
          <button v-if="!choosingFolder" ref="chooseFolder" type="button" class="focus-ring dashboard-action-button dashboard-action-button-secondary"
                  data-launchbox-choose @click="openFolderChooser">{{ library ? 'Change folder' : 'Choose folder' }}</button>
          <section v-else ref="folderPanel" tabindex="-1" aria-label="Choose LaunchBox folder" data-launchbox-configuration @keydown.esc="cancelFolder">
            <LaunchBoxFolder :initial-folder="savedFolder?.folder" :digest="info.providers.find(p => p.id === provider).digest" :revision="info.revision"
                             :disabled="busy || disabled" @library="useLibrary" />
            <button type="button" class="focus-ring mc-inline-link" data-launchbox-cancel @click="cancelFolder">Cancel</button>
          </section>
          <p v-if="savedFolder && !choosingFolder" data-launchbox-current>Platform · {{ savedFolder.platform }}</p>
        </template>
        <template v-if="provider === 'wikimedia' || (launchbox && library)">
          <label>Game Title
            <input class="app-editor-input" v-model="query" data-art-import-query maxlength="120" @input="resetResults" @keydown.enter.prevent="search">
          </label>
          <p v-if="launchbox" class="text-support">Search this platform by title, edition or game filename. Review a picture or missing detail before saving it.</p>
          <p v-else class="text-support">Search sends this title to Wikidata. Choosing a match checks its game details and available image licenses on Wikimedia Commons.</p>
          <button type="button" class="focus-ring dashboard-action-button dashboard-action-button-secondary" data-art-import-search :disabled="!query.trim()" @click="search">{{ launchbox ? 'Find in LaunchBox' : 'Search Wikidata' }}</button>
        </template>
        <template v-if="libretro">
          <label>Game System
            <select class="app-editor-input" data-libretro-system v-model="system" @change="resetResults">
              <option value="">Choose a System</option>
              <option v-for="item in info.libretro.systems" :key="item.id" :value="item.id">{{ item.name }}</option>
            </select>
          </label>
          <p class="text-support" data-libretro-pc-help>For a modern PC game, choose
            <button v-if="info.providers.some(p=>p.id==='wikimedia')" class="focus-ring mc-inline-link" type="button" @click="setProvider('wikimedia')">Wikidata &amp; Wikimedia Commons</button><span v-else>Wikidata &amp; Wikimedia Commons</span>
            or <button v-if="info.providers.some(p=>p.id==='es-de-library')" class="focus-ring mc-inline-link" type="button" @click="setProvider('es-de-library')">an ES-DE gamelist</button><span v-else>an ES-DE gamelist</span>.
            <RouterLink v-if="!info.providers.some(p=>['wikimedia','es-de-library'].includes(p.id))" to="/plugins?filter=artwork">Find a PC Source</RouterLink>
          </p>
          <label>Exact Release Name
            <input class="app-editor-input" data-libretro-edition maxlength="240" v-model="edition" @input="resetResults" @keydown.enter.prevent="lookupEdition">
          </label>
          <p class="text-support">Include the region or revision printed in the Libretro database. Looking up an edition reads the selected system’s database. Box art is requested separately.</p>
          <button type="button" class="focus-ring dashboard-action-button dashboard-action-button-secondary" data-libretro-lookup :disabled="!system || !edition.trim()" @click="lookupEdition">Look Up Edition</button>
        </template>
        <label v-if="records.length">Source Game
          <select class="app-editor-input" data-art-import-record :value="recordKey" @change="openRecord($event.target.value)">
            <option value="">Choose a Match</option>
            <option v-for="row in records" :key="row.id" :value="row.id">{{ row.title }}{{ launchbox ? '' : ' · ' + (local ? row.path : row.id) }}{{ row.detail ? ' · ' + row.detail : '' }}</option>
          </select>
        </label>
        <template v-if="record">
          <p v-if="libretro" data-libretro-match><strong>{{ record.title }}</strong> · {{ record.system_name }}
            <a v-if="sourceLink(record)" :href="sourceLink(record)" target="_blank" rel="noopener noreferrer">Original Database</a>
          </p>
          <p v-if="record.media_status" role="status">{{ record.media_status }}</p>
          <p v-else-if="!imagesForRecord.length" class="text-support">{{ local ? 'No matching image was found in the selected folder.' : 'This item has no supported image with verified attribution.' }}</p>
          <label v-if="choices.length">Field or Image
            <select class="app-editor-input" data-art-import-choice :value="choiceKey" @change="changeChoice($event.target.value)">
              <option value="">Choose What to Preview</option>
              <option v-for="choice in choices" :key="choice.key" :value="choice.key" :disabled="choice.protected">{{ choice.label }}{{ choice.protected ? (choice.field ? ' · Saved or cleared detail kept' : ' · Saved image protected') : '' }}</option>
            </select>
          </label>
          <p v-else>No importable fields or images were found for this entry.</p>
          <p v-if="libretro && choice?.image" class="text-support">Preview Box Art requests this edition’s scan from Libretro Thumbnails.
            <a v-if="sourceLink(choice.image)" :href="sourceLink(choice.image)" target="_blank" rel="noopener noreferrer">Original Box Art</a>
          </p>
          <button v-if="choice && !preview" :disabled="choice.protected" type="button" class="focus-ring dashboard-action-button dashboard-action-button-secondary" data-art-import-preview @click="prepare">{{ libretro && choice.image ? 'Preview Box Art' : 'Preview Choice' }}</button>
        </template>
        <section v-if="preview" aria-label="Review Import" data-art-import-comparison>
          <h3 class="section-title">Review {{ names[preview.field || preview.role] }}</h3>
          <div class="import-comparison">
            <div><strong>Current</strong>
              <p v-if="preview.field">{{ display(info.fields[preview.field]) }}</p>
              <img v-else-if="currentImages[preview.role]" :src="currentImages[preview.role]" alt="Current artwork">
              <p v-else>No saved image</p>
            </div>
            <div><strong>Proposed</strong>
              <p v-if="preview.field">{{ display(preview.value) }}</p>
              <img v-else :src="preview.src" alt="Proposed artwork">
            </div>
          </div>
          <p data-art-import-credit>{{ preview.credit.credit }}
            <a v-if="sourceLink(preview.credit)" :href="sourceLink(preview.credit)" target="_blank" rel="noopener noreferrer">Source</a>
            <a v-if="licenseLink(preview.credit)" :href="licenseLink(preview.credit)" target="_blank" rel="noopener noreferrer">{{ preview.credit.license_name }}</a>
          </p>
          <div class="flex flex-wrap gap-2">
            <button type="button" class="focus-ring dashboard-action-button dashboard-action-button-primary" data-art-import-apply @click="apply">{{ libretro && preview.role === 'poster' ? 'Apply as Poster' : 'Apply to This Game' }}</button>
            <button type="button" class="focus-ring dashboard-action-button dashboard-action-button-secondary" data-art-import-cancel @click="changeChoice('')">Cancel</button>
          </div>
        </section>
      </fieldset>
    </template>
    <details v-if="info && Object.keys(info.credits || {}).length" data-art-import-saved>
      <summary class="focus-ring">Saved game details and credits</summary>
      <dl class="import-credits">
        <template v-for="(credit, key) in info.credits" :key="key">
          <dt>{{ names[key] }}</dt><dd>{{ display(info.fields[key]) }} · {{ credit.credit }}
            <a v-if="sourceLink(credit)" :href="sourceLink(credit)" target="_blank" rel="noopener noreferrer">Source</a>
            <a v-if="licenseLink(credit)" :href="licenseLink(credit)" target="_blank" rel="noopener noreferrer">{{ credit.license_name }}</a>
          </dd>
        </template>
      </dl>
    </details>
    <button v-if="info || error" type="button" class="focus-ring mc-inline-link source-refresh" :disabled="busy || disabled || sourceLocked"
            data-art-import-refresh @click="refreshAll">Refresh Sources</button>
  </section>
</template>
<script setup>
import { computed, nextTick, onMounted, onUnmounted, ref, shallowRef, watch } from 'vue'
import { artworkEditorSources, chooseArtworkSource } from '../game-artwork-sources.js'
import LaunchBoxFolder from './LaunchBoxFolder.vue'
import { licenseLink, sourceLink } from '../game-artwork-attribution.js'
import { catalogRequest } from '../library-catalog.js'
import { indexMedia, localRecordId, matchingMedia, parseGamelist, selectedPng } from '../local-gamelist.js'

const props = defineProps({ app: {type: Object, required: true}, currentImages: {type: Object, default: () => ({})}, preferredSource: String, gameMedia: Object, sourceLocked: Boolean, disabled: Boolean })
const emit = defineEmits(['saved', 'working', 'source-change', 'reviewing', 'refresh-media'])
const names = {description:'Description', developer:'Developer', publisher:'Publisher', genres:'Genres', players:'Players', region:'Region', platform:'Platform', poster:'Portrait Poster', hero:'Hero Backdrop', logo:'Logo'}
const roleNames = { poster:'portrait poster', hero:'backdrop', logo:'logo', icon:'square icon' }
const statusRead = ref(false)
const busy = ref(false), info = ref(null), provider = ref(''), query = ref(props.app.name)
const sources = computed(() => artworkEditorSources(info.value, props.gameMedia))
const selectedSource = computed(() => sources.value.find(row => row.id === provider.value))
const records = shallowRef([]), media = shallowRef(new Map()), record = shallowRef(null)
const searchToken = ref('')
const system = ref(''), edition = ref('')
const library = ref('')
const launchbox = computed(() => provider.value === 'launchbox-library')
const choosingFolder = ref(false), chooseFolder = ref(null), folderPanel = ref(null), savedFolder = ref(null)
function openFolderChooser() {
  choosingFolder.value = true
  nextTick(() => folderPanel.value?.focus())
}
function cancelFolder() {
  choosingFolder.value = false
  nextTick(() => chooseFolder.value?.focus())
}
function useLibrary(token, location) {
  if (!token) return
  resetResults()
  library.value = token
  savedFolder.value = location
  cancelFolder()
}
const libretro = computed(() => provider.value === 'libretro-artwork')
const recordKey = ref(''), choiceKey = ref(''), preview = shallowRef(null), error = ref(''), message = ref('')
const local = computed(() => provider.value === 'es-de-library')
const imagesForRecord = computed(() => !record.value ? [] : local.value ? matchingMedia(record.value, media.value) : record.value.images)
const choices = computed(() => !record.value ? [] : [
  ...Object.keys(record.value.fields).filter(key => names[key]).map(key => ({ key:'field:' + key, field:key, protected:launchbox.value && (!!info.value.cleared_fields?.[key] || !!displaySaved(info.value.fields[key])), label:names[key] + ' · ' + display(record.value.fields[key]) })),
  ...imagesForRecord.value.map((image,index) => ({ key:'image:' + index, image, index, label:names[image.role] + ' · ' + (image.path || image.title), protected:info.value.protected_roles.includes(image.role) }))
])
const choice = computed(() => choices.value.find(item => item.key === choiceKey.value))
const displaySaved = value => Array.isArray(value) ? value.length : typeof value === 'string' ? value.trim() : value
const display = value => Array.isArray(value) ? value.join(', ') : value || 'Not set'

let alive = true
let pendingSource = props.preferredSource
watch(preview, value => emit('reviewing', !!value), { flush:'sync' })
function resetRecord() { record.value = null; recordKey.value = ''; changeChoice('') }
function resetResults() { records.value = []; searchToken.value = ''; resetRecord(); message.value = ''; error.value = '' }
function changeChoice(key) { choiceKey.value = key; preview.value = null; error.value = ''; message.value = '' }
function setProvider(id) {
  if (id === provider.value) return
  pendingSource = undefined
  choosingFolder.value = false; savedFolder.value = null; library.value = ''; resetResults(); provider.value = id; media.value = new Map(); query.value = props.app.name
  system.value = info.value?.libretro?.suggested?.system || ''
  edition.value = info.value?.libretro?.suggested?.edition || props.app.name
  emit('source-change', id)
}
async function work(label, fn) {
  if (busy.value) return
  busy.value = true; emit('working', true); error.value = ''; message.value = label
  try { await fn() } catch (e) { if (alive) { preview.value = null; error.value = e.message; message.value = '' } }
  finally { if (alive) { busy.value = false; emit('working', false) } }
}
const request = (action, body = {}) => catalogRequest({ action:'art-import-' + action, uuid:props.app.uuid, ...body })
function bound(action, body) {
  const selected = info.value.providers.find(p => p.id === provider.value)
  if (!selected) throw new Error('Refresh sources to check access.')
  return request(action, {provider:selected.id, package_digest:selected.digest, revision:info.value.revision,
    media_revision:info.value.media_revision, row_revision:info.value.row_revision, ...body})
}
function acceptStatus(state) {
  if (info.value && info.value.revision !== state.revision && (provider.value === 'wikimedia' || libretro.value || launchbox.value)) {
    resetResults()
    if (launchbox.value) { library.value = ''; savedFolder.value = null; choosingFolder.value = false }
  }
  info.value = state
}
async function readStatus() {
  let state
  try { state = await request('status') } finally { if (alive) statusRead.value = true }
  if (alive) acceptStatus(state)
}
// Wait for both local inventories. A preferred deep link can arrive while a save is in flight.
function syncSource() {
  if (!statusRead.value || props.gameMedia === null || busy.value || props.sourceLocked) return
  const next = chooseArtworkSource(sources.value, pendingSource ?? provider.value)
  pendingSource = undefined
  if (next !== provider.value) setProvider(next)
}
watch([sources, busy, statusRead, () => props.sourceLocked], syncSource)
watch(() => props.preferredSource, id => { pendingSource = id; syncSource() })
function refresh() {
  return work('Reading saved values…', async () => { changeChoice(''); await readStatus(); if (alive) message.value = '' })
}
function refreshAll() {
  emit('refresh-media')
  return refresh()
}
onMounted(refresh)
watch(() => props.gameMedia?.media_revision, async revision => {
  const previous = info.value
  if (!revision || !previous?.media_revision || previous.media_revision === revision || busy.value) return
  // A background image must not disable the player's focused source or clear a local choice.
  const current = () => alive && info.value === previous && props.gameMedia?.media_revision === revision && !busy.value
  try {
    const state = await request('status')
    if (current() && state.media_revision === revision) acceptStatus(state)
  } catch {
    if (current()) error.value = 'Saved values could not be read. Refresh Sources to try again.'
  }
})
onUnmounted(() => { alive = false })
function openFile(event) {
  const file = event.target.files?.[0]
  resetResults()
  if (!file) return
  return work('Reading gamelist…', async () => {
    if (file.size > 4 * 1024 * 1024) throw new Error('Choose a gamelist.xml up to 4 MiB.')
    const entries = parseGamelist(await file.text())
    if (alive) { records.value = entries.map(r => ({ ...r, id:String(r.index) })); message.value = entries.length ? entries.length + ' local entries found.' : 'No games with a usable relative path were found.' }
  })
}
function openMedia(event) {
  changeChoice('')
  try { media.value = indexMedia(event.target.files || []) } catch (e) { media.value = new Map(); error.value = e.message }
}
function search() {
  if (busy.value || !query.value.trim()) return
  resetResults()
  return work(launchbox.value ? 'Searching this LaunchBox platform…' : 'Searching Wikidata…', async () => {
    const result = await bound('search', {query:query.value.trim(), ...(launchbox.value ? {library:library.value} : {})})
    if (alive) { records.value = result.matches; searchToken.value = result.search; message.value = result.more ? 'Showing the first 40 games. Refine the title or edition for more matches.' : records.value.length ? 'Choose the matching game.' : 'No matches found. Try part of the title or another platform.' }
  })
}
function lookupEdition() {
  if (busy.value || !system.value || !edition.value.trim()) return
  resetResults()
  return work('Looking up the exact edition…', async () => {
    const result = await bound('record', {system:system.value, edition:edition.value.trim()})
    if (alive) { record.value = result; message.value = 'Exact edition found. Choose a field or box art to preview.' }
  })
}
function openRecord(id) {
  resetRecord()
  const selected = records.value.find(r => r.id === id)
  if (!selected) return
  recordKey.value = id
  if (local.value) { record.value = selected; return }
  return work(launchbox.value ? 'Reading the selected LaunchBox entry…' : 'Checking game details and image licenses…', async () => {
    const result = await bound('record', {item:id, search:searchToken.value})
    if (alive) { record.value = result; message.value = '' }
  })
}
function prepare() {
  const item = choice.value, row = record.value
  if (!item || !row || item.protected) return
  return work('Preparing preview…', async () => {
    const pick = item.field ? {field:item.field} : {image_index:item.index}
    let body = {record:row.record, ...pick}
    if (local.value) body = {record_id:await localRecordId(row), record_title:row.title, ...(item.field
      ? { field:item.field, value:row.fields[item.field] } : { role:item.image.role, image:await selectedPng(item.image.file) })}
    if (!alive) return
    const result = await bound('preview', body)
    if (result.role) {
      if (!['image/png','image/jpeg','image/webp'].includes(result.mime_type)) throw new Error('This preview has an unsupported image format.')
      result.src = 'data:' + result.mime_type + ';base64,' + result.image
      const image = new Image(); image.src = result.src
      try { await image.decode() } catch { throw new Error('The proposed image could not be decoded. Your saved artwork was kept.') }
    }
    if (alive) { preview.value = result; message.value = '' }
  })
}
function apply() {
  const reviewed = preview.value
  if (!reviewed) return
  return work('Saving your choice…', async () => {
    const result = await bound('apply', {review:reviewed.review})
    if (!alive) return
    changeChoice('')
    emit('saved', {uuid:props.app.uuid, field:result.field, role:result.role, revision:result.image_digest})
    await readStatus()
    if (alive && result.field && JSON.stringify(info.value.fields[result.field]) !== JSON.stringify(reviewed.value)) throw new Error('The saved field differs from the preview. Refresh to check the current value.')
    if (alive) message.value = names[result.field || result.role] + ' saved to ' + props.app.name + '.'
  })
}
</script>
<style scoped>
.art-import, .art-import fieldset { display:grid; gap:.8rem; min-width:0; }
.art-import summary { cursor:pointer; }
.art-import h2 { margin:0 }
.source-select { display:grid; position:relative; width:min(100%,32rem) }
.source-select select { appearance:none; width:100%; min-height:2.8rem; padding:.55rem 2.35rem .55rem .8rem; border:1px solid var(--color-storm,#8193ab); border-radius:.45rem; background:var(--surface-card-base); color:inherit; font:inherit; cursor:pointer }
.source-select::after { content:''; position:absolute; right:1rem; top:43%; width:.5rem; height:.5rem; transform:rotate(45deg); border:solid currentColor; border-width:0 2px 2px 0; pointer-events:none }
.source-select select:focus-visible { outline:2px solid var(--color-ice,#8acbea); outline-offset:3px }
.source-supplies { display:grid; gap:.2rem; margin:0; font-size:.875rem }
.source-supplies div { display:flex; flex-wrap:wrap; column-gap:.45rem }
.source-supplies dt { font-weight:600 } .source-supplies dd { margin:0 }
.source-refresh { min-height:2.75rem }
[data-launchbox-configuration] { display:grid; gap:.6rem }
[data-launchbox-cancel] { min-height:2.75rem }
.art-import label { display:grid; gap:.35rem; min-width:0; max-width:42rem; }
.art-import input, .art-import select { max-width:100%; min-width:0; }
.art-import button { justify-self:start; }
.art-import a { color:var(--color-ice); text-decoration:underline; }
.import-comparison { display:grid; grid-template-columns:repeat(auto-fit,minmax(min(100%,12rem),1fr)); gap:1rem; margin-block:.75rem; }
.import-comparison img { display:block; max-height:12rem; max-width:100%; object-fit:contain; }
.art-import p, .import-credits dd { overflow-wrap:anywhere; }
.import-credits dt { font-weight:600; }
</style>
