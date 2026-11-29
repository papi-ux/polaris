<template>
  <section ref="rootEl" class="section-card space-y-4" :aria-labelledby="headingId">
    <h2 :id="headingId" class="section-title focus:outline-none" tabindex="-1">{{ headingText }}</h2>
    <p v-if="error" role="alert" class="text-warning-bright">{{ error }}</p>
    <p v-if="ready && !choices.length && reviewSource !== null" class="text-silver" role="status">{{ $t('guided.source_unavailable') }}</p>
    <p v-else-if="ready && !sources.connected.length" class="text-silver">
      No game sources connected. <RouterLink class="text-ice underline" data-add-source :to="{ path: '/plugins', query: { filter: 'source', from: 'library' } }">Add a Source</RouterLink>
    </p>
    <article v-for="source in choices" :key="source.id" class="surface-subtle space-y-3 p-4" :data-source-choice="source.id">
      <h3 class="font-semibold text-silver" data-source-connection>{{ sourceHeading(source) }}</h3>
      <p v-if="coverage[source.id]" class="text-sm text-support" :data-source-coverage="source.id">
        {{ coverage[source.id].text }}
        <RouterLink v-if="coverage[source.id].partial" class="focus-ring text-ice underline" data-source-coverage-link
          :to="{ path: '/plugins', query: { filter: 'source', from: 'library' } }">See {{ pluginDisplayName(source) }} in the Marketplace</RouterLink>
      </p>
      <CatalogRomFolders v-if="source.id === 'rom-folders'" :disabled="busy" :start-open="openFolders" @changed="foldersChanged" />
      <Button size="sm" variant="outline" :disabled="busy" :data-review-games="source.id" @click="discover(source.id)">Review Games</Button>
      <template v-if="work?.id === source.id">
        <p v-if="!work.records.length" class="text-sm text-silver">{{ emptyReview[work.input_state] || 'Polaris could not verify the source files.' }}</p>
        <p v-for="warning in work.warnings" :key="warning" class="text-sm text-warning-bright">{{ warning }}</p>
        <div v-if="selectable.length > 1" class="library-review-toolbar" role="group" :aria-label="'Choose games from ' + pluginDisplayName(source)">
          <button type="button" class="focus-ring library-review-tool" data-review-select-all :disabled="busy || selectedRows.length === selectable.length" @click="selectAll">Select All</button>
          <button type="button" class="focus-ring library-review-tool" data-review-clear :disabled="busy || !selectedRows.length" @click="clearSelection">Clear Selection</button>
          <Button size="sm" class="min-h-11" data-review-confirm-selected :disabled="busy || !selectedRows.length" @click="confirmSelected">{{ batchLabel }}</Button>
        </div>
        <p v-if="progress" class="text-sm text-support" role="status" data-review-progress>{{ progress }}</p>
        <div v-if="result" :ref="setResultEl" tabindex="-1" class="library-review-result" role="status" data-review-result>
          <p>{{ result.text }}</p>
          <Button v-if="result.saved.length" size="sm" class="min-h-11" :disabled="busy" data-review-artwork @click="emit('artwork', result.saved.map(entry => entry.uuid))">{{ artworkLabel(result.saved.length) }}</Button>
          <Button v-if="result.retry" size="sm" variant="outline" class="min-h-11" :disabled="busy" data-review-again @click="discover(source.id)">Review Games Again</Button>
        </div>
        <ul class="library-import-review-list" :aria-label="'Games from ' + pluginDisplayName(source)">
          <li v-for="game in work.records" :key="game.record_id" class="library-import-review-row" :data-source-record="game.record_id"
            :data-record-outcome="outcomes[game.record_id]?.state">
            <div class="library-review-identity">
            <label v-if="selectable.length > 1 && canSelect(game)" class="library-review-select">
              <input type="checkbox" class="focus-ring" :data-record-select="game.record_id" :checked="selected.has(game.record_id)" :disabled="busy"
                :aria-label="'Select ' + rowName(game)" @change="toggle(game.record_id, $event.target.checked)" />
            </label>
            <div class="min-w-0 flex-1">
              <strong class="break-words">{{ game.title }}</strong>
              <template v-if="recordFacts(game)">
                <div class="text-sm text-silver" data-record-facts>{{ recordFacts(game) }}</div>
                <details class="library-review-technical" data-record-technical>
                  <summary class="focus-ring">Technical Details</summary>
                  <div class="break-all text-sm text-storm">{{ game.record_id }} · {{ game.launch.target }}<span v-if="game.launch.installation"> · {{ game.launch.installation }}</span></div>
                </details>
              </template>
              <div v-else class="break-all text-sm text-storm">{{ game.record_id }} · {{ game.launch.target }}<span v-if="game.launch.installation"> · {{ game.launch.installation }}</span></div>
              <div v-for="(route, index) in game.saved_routes" :key="index" class="break-all text-sm text-storm">Existing Launch · {{ route }}</div>
              <div v-if="game.saved_uuid" class="text-sm text-silver">Saved Game · {{ game.saved_name }} · {{ game.saved_uuid }}</div>
              <div v-if="game.reviewed_platform" class="text-sm text-silver">Platform · {{ game.reviewed_platform }}</div>
              <p v-if="outcomes[game.record_id]?.message" class="mt-1 text-sm text-warning-bright" data-record-error>{{ outcomes[game.record_id].message }}</p>
            </div>
            </div>
            <div class="library-review-row-action">
              <template v-if="done(game)">
                <span class="text-sm font-semibold text-success-bright" data-record-outcome-text>{{ outcomeLabels[outcomes[game.record_id].state] }}</span>
                <button type="button" class="focus-ring dashboard-action-button dashboard-action-button-secondary" :data-record-view="outcomes[game.record_id].uuid"
                  :aria-label="'View ' + rowName(game, outcomes[game.record_id].name) + ' in Library'" @click="emit('view', outcomes[game.record_id].uuid)">View in Library</button>
              </template>
              <span v-else-if="outcomes[game.record_id]" class="text-sm text-storm">{{ outcomeLabels[outcomes[game.record_id].state] }}</span>
              <!-- With several games to choose from, Import Selected leads and each row's own action steps back. -->
              <Button v-else-if="confirmationLabels[game.decision]" size="sm" :variant="selectable.length > 1 ? 'outline' : 'primary'" :disabled="busy"
                :data-record-confirm="game.record_id" @click="confirm(game, $event)">
                {{ confirmationLabels[game.decision] }}
              </Button>
              <span v-else class="text-sm text-storm">{{ game.decision === 'linked' ? 'Linked' : 'Match Unavailable' }}</span>
            </div>
          </li>
        </ul>
      </template>
    </article>
    <Button v-if="reviewSource === null && sources.connected.some(p => p.batch)" variant="outline" size="sm" @click="$emit('batch')">Stage Multiple Launcher Games</Button>
    <div v-for="source in (reviewSource === null ? sources.visibility : [])" :key="source.id" class="surface-subtle space-y-2 p-4" :data-visibility="source.id">
      <h3 class="font-semibold text-silver">{{ pluginDisplayName(source) }} Library Visibility</h3>
      <Button variant="outline" size="sm" :disabled="busy" @click="previewHide(source.id)">Preview Games to Hide</Button>
      <Button v-if="source.hidden" variant="outline" size="sm" :disabled="busy" @click="undo(source.id)">Undo Hide</Button>
      <div v-if="preview?.id === source.id" aria-live="polite">
        <p>{{ preview.games.length }} saved games will be hidden from Library and its clients.</p>
        <ul><li v-for="game in preview.games" :key="game.uuid">{{ game.name }} · {{ game.uuid }}</li></ul>
        <Button v-if="preview.games.length" variant="warning" size="sm" :disabled="busy" @click="hide">Hide These Games</Button>
        <Button variant="ghost" size="sm" @click="preview = null">Cancel</Button>
      </div>
    </div>
  </section>
</template>

<script setup>
import { computed, nextTick, onMounted, ref, watch } from 'vue'
import Button from './Button.vue'
import CatalogRomFolders from './CatalogRomFolders.vue'
import { catalogRequest, watchPluginChanges } from '../library-catalog.js'
import { pluginDisplayName } from '../plugin-presentation.js'
import { launcherSourceName, sourceCapability } from '../marketplace-capability.js'

// The Library's Sources view (#758) shows one source's review in place. startReview counts the player's Find
// presses: a press discovers once, and a review shown by an address alone (0) waits for Review Games.
// heading names the source; openFolders opens ROM Folders' own settings for a source with no folder yet.
const props = defineProps({ reviewSource: { type: String, default: null }, startReview: { type: Number, default: 0 },
  heading: { type: String, default: '' }, headingId: { type: String, default: 'import-source-heading' }, openFolders: Boolean })
const headingText = computed(() => props.heading || 'Import Games')
// view: the player asked to see a game this review saved, by the UUID the host returned for it.
// imported: the host's receipts for one finished review run, [{uuid, isNew}]. confirm-import creates a new
// game; link and platform saves update one already in the Library. artwork: continue to the artwork
// review for exactly those saved games.
const emit = defineEmits(['changed', 'batch', 'view', 'imported', 'artwork'])
const emptyReview = {
  missing: 'Source files were not found.',
  unconfigured: 'Add a folder and choose its emulator under Manage ROM Folders, then review its games.',
  denied: 'Polaris cannot read the source files. Check their permissions and try again.',
  unavailable: 'The source files are unavailable. Check the source and try again.',
  available: 'No games available for review.',
}
const confirmationLabels = { link: 'Confirm Link', import: 'Confirm Import', 'refresh-platform': 'Save Platform' }
const outcomeLabels = { imported: 'Imported', linked: 'Linked', 'platform-saved': 'Platform Saved', failed: 'Not Changed', stopped: 'Not Tried' }
const successFor = { import: 'imported', link: 'linked', 'refresh-platform': 'platform-saved' }
const artworkLabel = count => `Import Artwork & Details for ${count === 1 ? 'This Game' : `These ${count} Games`}`
const sources = ref({ connected: [], visibility: [] }), coverage = ref({})
const choices = computed(() => props.reviewSource === null ? sources.value.connected : sources.value.connected.filter(row => row.id === props.reviewSource))
const busy = ref(false), ready = ref(false), error = ref(''), work = ref(null), preview = ref(null), rootEl = ref(null)
// One review at a time: what the player selected, what each confirmation returned, and the summary.
const selected = ref(new Set()), outcomes = ref({}), result = ref(null), progress = ref(''), resultEl = ref(null)
const canSelect = game => Boolean(confirmationLabels[game.decision]) && !outcomes.value[game.record_id]
const selectable = computed(() => (work.value?.records || []).filter(canSelect))
const selectedRows = computed(() => selectable.value.filter(game => selected.value.has(game.record_id)))
const batchLabel = computed(() => {
  const count = selectedRows.value.length
  return `${selectedRows.value.every(game => game.decision === 'import') ? 'Import' : 'Confirm'} Selected (${count})`
})
const done = game => ['imported', 'linked', 'platform-saved'].includes(outcomes.value[game.record_id]?.state)
// The summary sits inside the per-source loop, where a plain template ref would collect an array.
function setResultEl(el) { resultEl.value = el }

// Eden and Lutris records can share a title. They are told apart by what the player recognises: the
// installation, Eden's file type and game folder, and Lutris's slug and game ID. Every other source
// keeps its record ID and launch target line. Only declared, well-formed values are shown.
const INSTALLS = { native: 'Native', flatpak: 'Flatpak' }
const shortText = value => typeof value === 'string' && value.trim() && value.length <= 64 ? value.trim() : ''
function recordFacts(game) {
  const legacy = game?.legacy && typeof game.legacy === 'object' ? game.legacy : {}
  if (legacy.source === 'rom-folders') return [shortText(legacy.preset_label), INSTALLS[game.launch?.installation],
    legacy.folder_number && `Folder ${legacy.folder_number} · ${legacy.folder_name}`, shortText(legacy.file_type),
    legacy.readable === false && 'File read permission is required'].filter(Boolean).join(' · ')
  if (legacy.source === 'linux-game-shortcuts') return [INSTALLS[game.launch?.installation], legacy.desktop_id].filter(Boolean).join(' · ')
  if (!['eden', 'lutris'].includes(legacy.source)) return ''
  const install = INSTALLS[game.launch?.installation] || ''
  const facts = [legacy.source === 'eden' ? `Eden${install ? ` (${install})` : ''}` : `Lutris${install ? ` (${install})` : ''}`]
  if (legacy.source === 'eden') {
    const type = shortText(legacy.file_type)
    if (type && type.length <= 8) facts.push(`${type.toUpperCase()} file`)
    if (Number.isSafeInteger(legacy.folder_number) && legacy.folder_number >= 1) facts.push(`Game folder ${legacy.folder_number}`)
  } else {
    const slug = shortText(legacy.slug)
    if (slug) facts.push(`Slug ${slug}`)
    const id = Number.isSafeInteger(legacy.game_id) ? String(legacy.game_id) : shortText(legacy.game_id)
    if (id) facts.push(`Game ID ${id}`)
  }
  return facts.join(' · ')
}
// The accessible name of a row's controls: the literal title, plus what tells namesakes apart.
const rowName = (game, title = game.title) => recordFacts(game) ? `${title} (${recordFacts(game)})` : title

// What each connected source's installed declaration finds. Read-only and local: this never browses
// the repository, and a missing answer only leaves the line out.
async function readCoverage() {
  try {
    const list = await catalogRequest()
    const next = {}
    for (const row of Array.isArray(list?.packages) ? list.packages : []) {
      const text = sourceCapability(row)
      if (text) next[row.id] = { text, partial: /Not included:/.test(text), digest: row.digest, launcher: launcherSourceName(row) }
    }
    coverage.value = next
  } catch { coverage.value = {} }
}
function sourceHeading(source) {
  const info = coverage.value[source.id]
  return source.digest && info?.digest === source.digest && info.launcher
    ? `${info.launcher} games connected` : pluginDisplayName(source)
}
async function load() {
  sources.value = await catalogRequest({ action: 'library-sources' })
  ready.value = true
  readCoverage()
}
async function attempt(fn) {
  if (busy.value) return
  busy.value = true
  error.value = ''
  try { await fn() } catch (e) {
    error.value = e.message
    work.value = null
    preview.value = null
  } finally { busy.value = false }
}
function resetReview() {
  selected.value = new Set()
  outcomes.value = {}
  result.value = null
  progress.value = ''
}
watchPluginChanges(busy, () => attempt(load))
// Arriving from a source's Review Games link: focus waits on this source's own Review Games, which the
// player still presses. A focus the player already moved stays where it is.
onMounted(async () => {
  await attempt(load)
  if (props.reviewSource && props.startReview > 0 && !props.openFolders) return discover(props.reviewSource)
  if (props.reviewSource === null || document.activeElement !== document.body) return
  await nextTick()
  Array.from(rootEl.value?.querySelectorAll('[data-review-games]') || []).find(el => el.dataset.reviewGames === props.reviewSource)?.focus()
})
watch(() => props.reviewSource, () => { work.value = null; preview.value = null; resetReview() })
function foldersChanged() {
  work.value = null
  resetReview()
  return attempt(load)
}
function discover(id) {
  if (!choices.value.some(source => source.id === id)) return
  return attempt(async () => {
    resetReview()
    work.value = { id, ...await catalogRequest({ action: 'discover', id }) }
  })
}
function toggle(record, checked) {
  const next = new Set(selected.value)
  if (checked) next.add(record)
  else next.delete(record)
  selected.value = next
}
function selectAll() { selected.value = new Set(selectable.value.map(game => game.record_id)) }
function clearSelection() { selected.value = new Set() }

// Sends one reviewed confirmation exactly as the player saw it: the host checks the revision, the
// record's review token and the saved match again under its inventory lock.
async function send(game, revision) {
  const reply = await catalogRequest({ action: game.decision === 'import' ? 'confirm-import' : 'link', id: game.source_id,
    record_id: game.record_id, review: game.review, revision })
  return { state: successFor[game.decision], uuid: typeof reply.uuid === 'string' ? reply.uuid : '', name: typeof reply.name === 'string' ? reply.name : game.title }
}
// After a refusal, a read-only check of whether this source's access is unchanged. When it changed, no
// remaining confirmation can pass, so they are not sent. The shown sources stay as they are so every
// row keeps its result; Review Games reads them again.
async function accessUnchanged(id, revision) {
  try {
    const now = await catalogRequest({ action: 'library-sources' })
    return now.revision === revision && (now.connected || []).some(row => row.id === id)
  } catch { return false }
}
async function run(games, focusTarget) {
  const { id, revision } = work.value
  const name = pluginDisplayName(sources.value.connected.find(row => row.id === id) || { id, name: id })
  let changed = false, stopped = false
  for (const [index, game] of games.entries()) {
    if (work.value?.id !== id) return
    if (stopped) {
      outcomes.value = { ...outcomes.value, [game.record_id]: { state: 'stopped', message: `Not tried because access to ${name} changed. Review Games again to continue.` } }
      continue
    }
    if (games.length > 1) progress.value = `Saving ${index + 1} of ${games.length}: ${game.title}`
    try {
      const saved = await send(game, revision)
      changed = true
      outcomes.value = { ...outcomes.value, [game.record_id]: saved }
    } catch (e) {
      outcomes.value = { ...outcomes.value, [game.record_id]: { state: 'failed', message: `${e.message} Review Games again to continue.` } }
      stopped = !(await accessUnchanged(id, revision))
    }
    const next = new Set(selected.value)
    next.delete(game.record_id)
    selected.value = next
  }
  progress.value = ''
  result.value = summarize(games)
  if (result.value.saved.length) emit('imported', result.value.saved)
  if (changed) {
    try { await load() } catch { /* The Library reload below still shows the saved games. */ }
    emit('changed')
  }
  await nextTick()
  focusTarget(games)
}
function summarize(games) {
  const count = state => games.filter(game => outcomes.value[game.record_id]?.state === state).length
  const plural = n => `${n} ${n === 1 ? 'game' : 'games'}`
  const parts = []
  if (count('imported')) parts.push(`Imported ${plural(count('imported'))}.`)
  if (count('linked')) parts.push(`Linked ${plural(count('linked'))} to saved games.`)
  if (count('platform-saved')) parts.push(`Saved the platform for ${plural(count('platform-saved'))}.`)
  const unchanged = count('failed') + count('stopped')
  if (unchanged) parts.push(`${plural(unchanged)} ${unchanged === 1 ? 'was' : 'were'} not changed. The reason is shown with ${unchanged === 1 ? 'it' : 'each one'}.`)
  // Only what the host confirmed, by the UUID it returned: no guess from titles or list position.
  const saved = games.map(game => outcomes.value[game.record_id]).filter(outcome => outcome?.uuid && ['imported', 'linked', 'platform-saved'].includes(outcome.state))
    .map(outcome => ({ uuid: outcome.uuid, isNew: outcome.state === 'imported' }))
  return { text: parts.join(' '), retry: unchanged > 0, saved }
}
// A single confirmation keeps the list: focus moves to the game's own result.
function confirm(game, event) {
  const opener = event?.currentTarget
  return attempt(() => run([game], () => {
    if (opener?.isConnected && document.activeElement !== document.body) return
    const row = Array.from(rootEl.value?.querySelectorAll('[data-source-record]') || []).find(el => el.dataset.sourceRecord === game.record_id)
    ;(row?.querySelector('[data-record-view]') || resultEl.value)?.focus()
  }))
}
// Several confirmations send in list order; the summary takes focus once they finish.
function confirmSelected() {
  const games = selectedRows.value
  if (!games.length) return
  return attempt(() => run(games, () => resultEl.value?.focus()))
}
function previewHide(id) {
  return attempt(async () => { preview.value = { id, ...await catalogRequest({ action: 'preview-hide', id }) } })
}
async function updateVisibility(body) {
  await catalogRequest(body)
  work.value = null
  preview.value = null
  resetReview()
  await load()
  emit('changed')
}
function hide() {
  const { id, revision, review } = preview.value
  return attempt(() => updateVisibility({ action: 'hide', id, revision, review }))
}
function undo(id) {
  return attempt(() => updateVisibility({ action: 'undo-hide', id, revision: sources.value.revision }))
}
</script>

<style scoped>
.library-review-toolbar{display:flex;flex-wrap:wrap;align-items:center;gap:.5rem}
.library-review-tool{min-height:2.75rem;padding:0 .75rem;border-radius:.5rem;border:1px solid var(--edge-raised);color:var(--color-silver);font-size:.875rem}
.library-review-tool:hover:not(:disabled){border-color:var(--edge-raised-hover)}
.library-review-tool:disabled{opacity:.5;cursor:not-allowed}
.library-review-result{display:flex;flex-wrap:wrap;align-items:center;gap:.75rem;padding:.75rem;border-left:2px solid var(--color-accent);background:var(--surface-chip);font-size:.875rem;color:var(--color-silver)}
.library-review-result:focus-visible{outline:2px solid var(--color-accent);outline-offset:2px}
.library-review-select{display:flex;align-items:center;justify-content:center;min-width:2.75rem;min-height:2.75rem;cursor:pointer}
.library-review-select input{width:1.25rem;height:1.25rem;accent-color:var(--color-accent)}
.library-review-identity{display:flex;min-width:0;flex:1 1 auto;align-items:flex-start;gap:.5rem}
.library-review-row-action{display:flex;flex-wrap:wrap;align-items:center;gap:.5rem}
.library-review-technical summary{display:inline-flex;min-height:2.75rem;align-items:center;cursor:pointer;font-size:.875rem;color:var(--color-storm)}
.library-import-review-list{list-style:none;padding:0;margin:0}
@media (forced-colors: active){
  .library-review-tool,.library-review-result{border-color:CanvasText}
  .library-review-result:focus-visible{outline-color:Highlight}
}
</style>
