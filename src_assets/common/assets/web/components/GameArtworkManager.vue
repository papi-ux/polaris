<template>
  <section class="page-shell game-media" :data-game-media="app.uuid" aria-labelledby="game-media-heading">
    <header class="page-header">
      <div class="page-heading">
        <p class="section-kicker">{{ app.name }}</p>
        <h1 id="game-media-heading" ref="heading" tabindex="-1" class="page-title">Artwork &amp; Details</h1>
      </div>
      <button type="button" class="focus-ring dashboard-action-button dashboard-action-button-secondary" data-media-back :disabled="saving || importing || setOpen" @click="emit('back')">{{ backLabel }}</button>
    </header>
    <p v-if="error" role="alert" class="text-warning-bright">{{ error }}
      <button v-if="!saving" type="button" class="focus-ring mc-inline-link" @click="load">Reload Artwork</button>
    </p>
    <p v-if="loading" role="status">Reading artwork…</p>
    <GameDetailsImport :key="app.uuid" :app="app" :current-images="images" :preferred-source="preferredSource" :game-media="info"
                       :disabled="saving || loading || preparing || setOpen || !!proposal || stale"
                       :source-locked="saving || setSaving || loading" @working="importing = $event" @reviewing="importPreview = $event"
                       @source-change="changeSource" @saved="onImport" @refresh-media="load">
      <template #saved-roles>
        <div v-if="info" class="media-roles" role="group" aria-label="Saved artwork" data-media-previews>
          <button v-for="role in roles" :key="role.key" type="button" class="surface-subtle focus-ring media-role"
                  :data-media-role="role.key" :data-artwork-arrived="addedRoles.includes(role.key) || undefined"
                  :aria-pressed="role.key === selected" aria-controls="saved-role-editor" :title="attribution(info.assets[role.key]) || undefined"
                  :disabled="saving || importing || importPreview || setOpen || !!proposal && role.key !== selected" @click="inspectRole(role.key)">
            <span class="media-picture">
              <img v-if="images[role.key]" :src="images[role.key]" :alt="role.label + ' for ' + app.name">
              <span v-else>{{ info.assets[role.key] ? 'Unavailable' : 'No image' }}</span>
            </span>
            <strong>{{ role.short }}</strong>
            <span class="sr-only">{{ attribution(info.assets[role.key]) }}</span>
          </button>
        </div>
        <p v-if="info?.assets[selected]" class="selected-credit" data-media-credit>{{ activeRole.short }} · {{ attribution(info.assets[selected]) }}</p>
        <p data-artwork-added role="status" aria-live="polite" aria-atomic="true" class="artwork-added">{{ addedMessage }}</p>
        <details v-if="info" id="saved-role-editor" class="role-editor" data-media-editor :open="manualOpen" @toggle="manualOpen=$event.currentTarget.open">
          <summary class="focus-ring" data-media-edit>Edit {{ activeRole.short }}</summary>
          <fieldset :disabled="saving || importing || importPreview || setOpen || loading || stale" class="media-choices">
            <label class="text-sm font-medium">
              Choose a Local PNG <span class="text-support">(up to 768 KiB)</span>
              <input ref="fileInput" type="file" accept="image/png,.png" class="focus-ring mt-2 block max-w-full" data-media-local @change="chooseLocal">
            </label>
            <button v-if="info.assets[selected]?.source === 'override'" type="button" class="focus-ring dashboard-action-button dashboard-action-button-secondary"
                    data-media-reset @click="preview({ choice: 'automatic' })">Reset to Automatic</button>
          </fieldset>
          <GameArtworkReview v-if="!sourceReview" :label="label" :selected="selected" :current-image="images[selected]" :asset="info.assets[selected]" :attribution="attribution(info.assets[selected])"
                             :proposal="proposal" :preparing="preparing" :saving="saving" :stale="stale" :message="message" @save="save" @cancel="cancel" />
          <p class="text-sm text-support">Wide header is not supported by this host.</p>
        </details>
      </template>
      <template #default="{ source }">
        <template v-if="info && source.kind === 'online' && online">
          <GameArtworkSet v-if="hasSet" :key="[app.uuid, info.revision, info.media_revision, online.id].join('/')"
                          :app="app" :provider="online" :info="info" :current-images="images"
                          :disabled="saving || loading || preparing || importing || !!proposal || stale"
                          @working="setOpen=$event" @saving="setSaving=$event" @saved="onSetSaved" @reload="load" />
          <component :is="hasSet ? 'details' : 'div'" v-if="!setOpen" class="single-image" :key="online.id">
            <summary v-if="hasSet" class="focus-ring">Find an Individual Image</summary>
            <fieldset :disabled="saving || loading || importing || preparing || stale">
              <label v-if="online.configured !== false">Artwork Role
                <select class="app-editor-input" data-source-role :value="selected" @change="selectRole($event.target.value)">
                  <option v-for="role in roles.filter(r=>online.roles.includes(r.key))" :key="role.key" :value="role.key">{{ role.label }}</option>
                </select>
              </label>
              <OnlineArtworkPicker embedded :key="[app.uuid, selected, info.revision, info.media_revision, online.id].join('/')"
                :provider="online" :uuid="app.uuid" :title="app.name" :role="selected" :revision="info.revision" :media-revision="info.media_revision"
                @invalidate="cancel" @pick="preview($event)" />
            </fieldset>
          </component>
        </template>
        <label v-if="source.kind==='package'">Image to Compare
          <select class="app-editor-input" data-media-candidates :value="selectedCandidate" :disabled="saving || loading || preparing || stale" @change="chooseCandidate($event.target.value)">
            <option value="">Choose an Image</option>
            <optgroup v-for="group in candidateGroups" :key="group.key" :label="group.label">
              <option v-for="(item,index) in group.images" :key="item.record" :value="group.key+'/'+index">{{ item.title }}</option>
            </optgroup>
          </select>
        </label>
        <GameArtworkReview v-if="info && sourceReview" :label="label" :selected="selected" :current-image="images[selected]" :asset="info.assets[selected]" :attribution="attribution(info.assets[selected])"
                           :proposal="proposal" :preparing="preparing" :saving="saving" :stale="stale" :message="message" @save="save" @cancel="cancel" />
      </template>
    </GameDetailsImport>
    <p v-if="setMessage" role="status">{{ setMessage }}</p>
  </section>
</template>

<script setup>
import { computed, onBeforeUnmount, onMounted, ref, watch } from 'vue'
import { catalogRequest } from '../library-catalog.js'
import { pluginDisplayName } from '../plugin-presentation.js'
import GameArtworkReview from './GameArtworkReview.vue'
import GameDetailsImport from './GameDetailsImport.vue'
import GameArtworkSet from './GameArtworkSet.vue'
import OnlineArtworkPicker from './OnlineArtworkPicker.vue'

const props = defineProps({
  app: { type: Object, required: true }, preferredSource: String,
  initialRole: { type: String, default: '' }, backLabel: { type: String, default: 'Back to Library' },
})
const importing = ref(false), setOpen = ref(false), setMessage = ref('')
const sourceId = ref(''), setSaving = ref(false), importPreview = ref(false)
const online = computed(() => info.value?.online_providers?.find(p => p.id === sourceId.value))
const hasSet = computed(() => online.value?.set_review && online.value.configured === true)
function changeSource(id) {
  sourceId.value = id
  manualOpen.value = false
  setOpen.value = false
  setMessage.value = ''
  cancel()
}
async function onSetSaved(result) {
  const uuid=props.app.uuid
  emit('saved',result)
  await load()
  if (props.app.uuid !== uuid) return
  const saved=result.roles.map(key=>roles.find(role=>role.key===key)?.label || key)
  const failed=result.errors.map(item=>roles.find(role=>role.key===item.role)?.label || item.role)
  setMessage.value='Saved '+saved.join(', ')+'.'+(failed.length?' Could not save '+failed.join(', ')+'.':'')
  heading.value?.focus()
}
function onImport(result) {
  emit('saved', result)
  load()
}
const emit = defineEmits(['back', 'saved'])
const roles = [
  { key:'poster', short:'Poster', label:'Portrait Poster' }, { key:'hero', short:'Backdrop', label:'Hero Backdrop' },
  { key:'logo', short:'Logo', label:'Logo' }, { key:'icon', short:'Icon', label:'Square Icon' },
]
const sources = { local: 'Library Image', host: 'Host', steam: 'Steam', steamgriddb: 'SteamGridDB', override: 'Artwork Studio Selection' }
const selected = ref('poster'), info = ref(null), images = ref({}), proposal = ref(null), selectedCandidate = ref('')
const heading = ref(null), fileInput = ref(null), loading = ref(false), saving = ref(false), stale = ref(false), preparing = ref(false)
const error = ref(''), message = ref('')
const activeRole = computed(() => roles.find(role => role.key === selected.value))
const label = computed(() => activeRole.value.label)
const manualOpen = ref(false)
const sourceReview = ref(false)
const candidateGroups = computed(() => roles.map(role => ({
  ...role, images:(info.value?.candidates?.[role.key] || []).filter(item => item.provider_id === sourceId.value),
})).filter(group => group.images.length))
let generation = 0, choiceGeneration = 0
function attribution(asset, markAutomatic = true) {
  if (!asset) return ''
  const provider = ['steam', 'steamgriddb'].includes(asset.provider_name) ? sources[asset.provider_name] : pluginDisplayName(asset)
  const origin = provider || (asset.selection === 'local' ? 'Local Image' : sources[asset.source]) || 'Saved Image'
  return [markAutomatic && asset.selection === 'automatic' ? 'Automatic' : '', origin, asset.credit].filter(Boolean).join(' · ')
}
function imageSource(data) {
  if (!data?.image) return ''
  if (!['image/png','image/jpeg','image/webp'].includes(data.mime_type)) throw new Error('Unsupported preview format.')
  return 'data:' + data.mime_type + ';base64,' + data.image
}
function request(action, values = {}) {
  return catalogRequest({ action, uuid: props.app.uuid, revision: info.value?.revision, media_revision: info.value?.media_revision, ...values })
}
function cancel() {
  ++choiceGeneration
  preparing.value = false
  sourceReview.value = false
  proposal.value = null
  selectedCandidate.value = ''
  if (fileInput.value) fileInput.value.value = ''
  message.value = ''
}
function inspectRole(kind) {
  selectRole(kind)
  manualOpen.value = true
}
function selectRole(kind) {
  if (selected.value === kind) return
  cancel()
  selected.value = kind
}
const addedRoles = ref([]), addedMessage = ref('')
let noticeTimer, refreshTimer, checking = false

function clearAdded() {
  clearTimeout(noticeTimer)
  addedRoles.value = []
  addedMessage.value = ''
}
function announceAdded(roles, assets) {
  clearAdded()
  addedRoles.value = roles.map(role => role.key)
  addedMessage.value = roles.map(role => {
    const asset = assets[role.key]
    return role.short + ' added · ' + (pluginDisplayName(asset) || asset.provider_id)
  }).join('. ')
  noticeTimer = window.setTimeout(clearAdded, 6000)
}
async function savedImage(uuid, state, role) {
  const result = await catalogRequest({ action:'media-preview', uuid, revision:state.revision,
    media_revision:state.media_revision, role, choice:'current' })
  return imageSource(result)
}
function canRefresh() {
  return !document.hidden && info.value && !loading.value && !stale.value && !saving.value && !preparing.value &&
    !proposal.value && !importing.value && !importPreview.value && !setOpen.value
}
// Keep a review bound to the version the player saw. The next visible idle check can pick up a newer host revision.
async function checkSavedArtwork() {
  if (checking || !canRefresh()) return
  const uuid = props.app.uuid, previous = info.value, seq = generation
  const current = () => seq === generation && props.app.uuid === uuid && info.value === previous && canRefresh()
  checking = true
  try {
    const state = await catalogRequest({ action:'media', uuid })
    if (!current() || state.media_version !== 1 || state.media_revision === previous.media_revision) return
    const changed = roles.filter(({key}) => {
      const asset = state.assets[key]
      return asset && (!images.value[key] || !asset.image_digest || asset.image_digest !== previous.assets[key]?.image_digest)
    })
    const refreshed = { ...images.value }
    await Promise.all(changed.map(async ({key}) => { refreshed[key] = await savedImage(uuid, state, key) }))
    if (!current()) return
    const added = roles.filter(({key}) => !previous.assets[key] && state.assets[key]?.selection === 'automatic' &&
      state.assets[key].provider_id && refreshed[key])
    for (const {key} of roles) if (!state.assets[key]) delete refreshed[key]
    images.value = refreshed
    info.value = state
    if (added.length) announceAdded(added, state.assets)
  } catch { /* Keep the displayed snapshot while the host is unavailable or changes again. */ }
  finally { checking = false }
}

async function load() {
  const seq = ++generation, uuid = props.app.uuid
  clearAdded()
  setOpen.value = false
  setMessage.value = ''
  cancel()
  loading.value = true
  stale.value = false
  error.value = ''
  info.value = null
  images.value = {}
  try {
    const data = await request('media')
    if (seq !== generation) return
    if (data.media_version !== 1) throw new Error('This host does not support per-game media editing.')
    info.value = data
    await Promise.all(roles.filter(({key}) => data.assets[key]).map(async ({key}) => {
      const src = await savedImage(uuid, data, key)
      if (seq === generation) images.value = { ...images.value, [key]: src }
    }))
  } catch (e) {
    if (seq === generation) {
      stale.value = true
      error.value = !info.value && /json\.exception|unknown.*action/i.test(e.message)
        ? 'Per-game media editing is unavailable on this host.' : e.message
    }
  } finally { if (seq === generation) loading.value = false }
}
async function chooseLocal(event) {
  const file = event.target.files?.[0]
  if (!file) return
  cancel()
  const seq = choiceGeneration
  error.value = ''
  if (file.size === 0 || file.size > 768 * 1024 || (file.type && file.type !== 'image/png')) {
    error.value = 'Choose a PNG image up to 768 KiB.'
    return
  }
  preparing.value = true
  try {
    const src = await new Promise((resolve, reject) => {
      const reader = new FileReader()
      reader.onload = () => resolve(reader.result)
      reader.onerror = () => reject(new Error('The local image could not be read.'))
      reader.readAsDataURL(file)
    })
    if (seq !== choiceGeneration) return
    const bytes = src.slice(src.indexOf(',') + 1)
    proposal.value = { label: 'Local Image', src: 'data:image/png;base64,' + bytes, request: { choice: 'local', image: bytes } }
  } catch (e) { if (seq === choiceGeneration) error.value = e.message }
  finally { if (seq === choiceGeneration) preparing.value = false }
}
function chooseCandidate(value) {
  if (value === '') { cancel(); return }
  const [role,index] = value.split('/')
  const candidate = candidateGroups.value.find(group => group.key === role)?.images[Number(index)]
  if (!candidate) return
  selectRole(role)
  preview({ choice: 'provider', provider: candidate.provider_id, record: candidate.record,
    package_digest: candidate.package_digest, image_digest: candidate.image_digest }, value)
}
async function preview(selection, index = '') {
  cancel()
  const seq = choiceGeneration
  selectedCandidate.value = index
  sourceReview.value = ['provider', 'online'].includes(selection.choice)
  error.value = ''
  preparing.value = true
  try {
    const result = await request('media-preview', { role: selected.value, ...selection })
    if (seq !== choiceGeneration) return
    const origin = attribution(result.asset, selection.choice !== 'automatic')
    const reviewed = { ...selection }
    if (selection.choice === 'automatic') reviewed.automatic_review = result.automatic_review
    if (selection.choice === 'online') reviewed.review = result.review
    proposal.value = { label: selection.choice === 'automatic' ? 'Automatic' + (origin ? ' · ' + origin : '') : origin,
      src: imageSource(result), request: reviewed }
  } catch (e) { if (seq === choiceGeneration) { stale.value = selection.choice !== 'online'; error.value = e.message } }
  finally { if (seq === choiceGeneration) preparing.value = false }
}
async function save() {
  if (!proposal.value || saving.value || preparing.value || stale.value) return
  const uuid = props.app.uuid, role = selected.value
  saving.value = true
  try {
    const result = await request('media-save', { role, ...proposal.value.request })
    if (uuid !== props.app.uuid) return
    emit('saved', { uuid, role, revision: result.media_revision })
    await load()
    if (!error.value) message.value = label.value + ' saved.'
  } catch (e) {
    if (uuid === props.app.uuid) {
      if (proposal.value?.request.choice === 'online') await load()
      else stale.value = true
      error.value = e.message
    }
  }
  finally { saving.value = false }
}
watch(() => props.app.uuid, () => {
  manualOpen.value = false
  selected.value = roles.some(role => role.key === props.initialRole) ? props.initialRole : 'poster'
  load()
}, { immediate: true })
onMounted(() => {
  heading.value?.focus()
  document.addEventListener('visibilitychange', checkSavedArtwork)
  window.addEventListener('focus', checkSavedArtwork)
  refreshTimer = window.setInterval(checkSavedArtwork, 10000)
})
onBeforeUnmount(() => {
  ++generation
  ++choiceGeneration
  clearAdded()
  window.clearInterval(refreshTimer)
  document.removeEventListener('visibilitychange', checkSavedArtwork)
  window.removeEventListener('focus', checkSavedArtwork)
})
</script>

<style scoped>
.game-media { display: grid; gap: 1rem; }
.media-roles { display:grid; grid-template-columns:repeat(4,minmax(0,1fr)); gap:clamp(.25rem,1vw,.65rem); max-width:37rem; }
.media-role { min-width:0; display:grid; grid-template-columns:minmax(0,1fr); align-content:start; gap:.3rem; padding:.35rem; border-radius:.55rem; text-align:center; font-size:.875rem; }
.media-role strong { justify-self:center; white-space:nowrap; }
@media (max-width:30rem) {
  .media-roles { grid-template-columns:minmax(0,1fr) minmax(0,1.3fr) repeat(2,minmax(0,1fr)); }
}
@media (max-width:23rem) {
  .media-role { padding:.25rem .075rem; font-size:.75rem; }
}
.media-role[aria-pressed="true"] { outline:2px solid var(--color-ice); outline-offset:-2px; }
.media-role:focus-visible { outline:2px solid var(--color-ice); outline-offset:2px; }
.media-picture { display:grid; place-items:center; width:100%; height:clamp(2.8rem,9vw,4.5rem); overflow:hidden; border-radius:.3rem; background:var(--surface-chip); font-size:.72rem; }
.media-picture img { display:block; width:100%; height:100%; object-fit:contain; }
.selected-credit { margin:0; font-size:.875rem; overflow-wrap:anywhere; }
.role-editor { min-width:0; }
.role-editor summary { min-height:2.75rem; padding-block:.65rem; width:fit-content; cursor:pointer; font-weight:600; }
.role-editor[open] .media-choices { margin-block:.25rem .75rem; }
.artwork-added { margin:0; font-size:.875rem; }
.artwork-added:empty { position:absolute; width:1px; height:1px; padding:0; overflow:hidden; clip-path:inset(50%); }
@media (prefers-reduced-motion: no-preference) {
  [data-artwork-arrived] img { animation:saved-art-in .36s ease-out; }
  @keyframes saved-art-in { from { opacity:.2 } to { opacity:1 } }
}
.single-image { min-width:0 }
.single-image summary { cursor:pointer; padding-block:.65rem }
.single-image fieldset { display:grid; gap:.6rem; min-width:0 }
.single-image label { display:grid; gap:.3rem; max-width:32rem }
.media-choices { display: flex; align-items: end; flex-wrap: wrap; gap: 1rem; }
</style>
