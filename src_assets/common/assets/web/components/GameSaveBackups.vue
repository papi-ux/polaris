<template>
  <details ref="panel" class="save-backups" data-save-backups @toggle="onToggle">
    <summary class="focus-ring">Save Backups</summary>
    <div v-if="open" class="save-backups-body" :aria-busy="busy">
      <p v-if="error" ref="errorEl" tabindex="-1" role="alert" class="save-backups-error" data-save-backups-error>{{ error }}</p>
      <p v-if="message" ref="messageEl" tabindex="-1" role="status" class="save-backups-message" data-save-backups-result>{{ message }}</p>
      <p v-if="!status && !error" role="status">Checking Game Save Backups…</p>
      <template v-if="status">
        <p class="save-backups-state" data-save-backups-state :data-state="status.state">{{ stateText }}</p>
        <p v-if="status.busy" class="save-backups-note">Another save backup or restore is running. Try again when it finishes.</p>

        <RouterLink v-if="status.state === 'not-installed' || status.state === 'access-off'" class="focus-ring save-backups-link"
          data-save-backups-marketplace :to="{ path: '/plugins', query: { filter: 'tool' } }">Open Game Save Backups in the Marketplace</RouterLink>

        <div v-else-if="status.state === 'ludusavi-missing' || status.state === 'ludusavi-flatpak'" class="save-backups-actions">
          <a class="focus-ring save-backups-link" href="https://github.com/mtkennerly/ludusavi#installation" target="_blank" rel="noopener noreferrer">Ludusavi Installation Guide</a>
          <button type="button" class="focus-ring dashboard-action-button dashboard-action-button-secondary" data-save-backups-recheck :disabled="busy" @click="load">Check Again</button>
        </div>

        <div v-else-if="status.state === 'data-missing'" class="save-backups-section">
          <p>Ludusavi needs its list of where games keep their saves.</p>
          <div class="save-backups-actions">
            <button v-if="status.data?.installed_copy" type="button" class="focus-ring dashboard-action-button dashboard-action-button-primary"
              data-save-backups-data-copy :disabled="busy" @click="getData('installed')">Use My Ludusavi’s Data</button>
            <button type="button" class="focus-ring dashboard-action-button dashboard-action-button-secondary" data-save-backups-data-download
              :disabled="busy" @click="getData('download')">Download Save Locations</button>
          </div>
          <p class="save-backups-note">Downloading asks Ludusavi to fetch its save-location list once. Polaris never updates it on its own.</p>
        </div>

        <template v-else>
          <section class="save-backups-section" aria-labelledby="save-backups-folder-heading">
            <h4 id="save-backups-folder-heading" class="save-backups-heading">Backup Folder</h4>
            <p v-if="status.destination && !editingFolder" data-save-backups-destination>
              <span class="save-backups-path">{{ status.destination }}</span> · Keeps {{ status.keep }} {{ status.keep === 1 ? 'backup' : 'backups' }} per game
              <button type="button" class="focus-ring save-backups-inline" data-save-backups-destination-change :disabled="busy" @click="editFolder">Change Folder</button>
            </p>
            <form v-else class="save-backups-form" @submit.prevent="saveFolder">
              <label class="save-backups-field">Folder on this host
                <input v-model="folder" class="app-editor-input" data-save-backups-destination-input placeholder="~/Game Save Backups"
                  autocomplete="off" spellcheck="false" :disabled="busy">
              </label>
              <label class="save-backups-field">Backups to Keep per Game
                <select v-model.number="keep" class="app-editor-input" data-save-backups-keep :disabled="busy">
                  <option v-for="n in 20" :key="n" :value="n">{{ n }}</option>
                </select>
              </label>
              <p class="save-backups-note">Use a folder in your home folder or on a mounted drive. Keeping fewer backups removes the oldest ones at the next backup.</p>
              <p v-if="status.destination" class="save-backups-note">Backups already in {{ status.destination }} stay there. Polaris lists backups from the folder you choose.</p>
              <div class="save-backups-actions">
                <button type="submit" class="focus-ring dashboard-action-button dashboard-action-button-primary" data-save-backups-destination-save
                  :disabled="busy || !folder.trim()">Save Folder</button>
                <button v-if="status.destination" type="button" class="focus-ring dashboard-action-button dashboard-action-button-secondary"
                  :disabled="busy" @click="editingFolder = false">Cancel</button>
              </div>
            </form>
          </section>

          <section v-if="status.destination" class="save-backups-section" aria-labelledby="save-backups-title-heading">
            <h4 id="save-backups-title-heading" class="save-backups-heading">Ludusavi Title</h4>
            <p v-if="status.game?.title && !choosingTitle" data-save-backups-title>
              {{ status.game.title }}
              <button type="button" class="focus-ring save-backups-inline" data-save-backups-title-change :disabled="busy" @click="choosingTitle = true">Change</button>
            </p>
            <template v-else>
              <p>Ludusavi knows games by its own titles. Find the one for <strong>{{ status.game?.name || name }}</strong>.</p>
              <div class="save-backups-actions">
                <button type="button" class="focus-ring dashboard-action-button dashboard-action-button-secondary" data-save-backups-find
                  :disabled="busy" @click="find">Find This Game</button>
              </div>
              <fieldset v-if="candidates" class="save-backups-choices">
                <legend class="save-backups-heading">Matches</legend>
                <p v-if="!candidates.length" data-save-backups-unknown>Ludusavi doesn’t know this game, so it can’t back up its saves.</p>
                <label v-for="candidate in candidates" :key="candidate.title" class="save-backups-choice">
                  <input v-model="chosenTitle" type="radio" name="save-backups-title" :value="candidate.title"
                    :data-save-backups-title-choice="candidate.title" :disabled="busy">
                  <span>{{ candidate.title }}</span>
                </label>
                <p v-if="candidates.length > 1" class="save-backups-note">Several titles match. Choose the one for this game.</p>
                <div v-if="candidates.length" class="save-backups-actions">
                  <button type="button" class="focus-ring dashboard-action-button dashboard-action-button-primary" data-save-backups-title-use
                    :disabled="busy || !chosenTitle" @click="useTitle">Use This Title</button>
                  <button v-if="status.game?.title" type="button" class="focus-ring dashboard-action-button dashboard-action-button-secondary"
                    :disabled="busy" @click="choosingTitle = false; candidates = null">Cancel</button>
                </div>
              </fieldset>
            </template>
          </section>

          <section v-if="status.state === 'ready' && !choosingTitle" class="save-backups-section" aria-labelledby="save-backups-run-heading">
            <h4 id="save-backups-run-heading" class="save-backups-heading">Back Up and Restore</h4>
            <p v-if="status.game?.running" class="save-backups-note" data-save-backups-running>Close this game before backing up or restoring its saves.</p>
            <div class="save-backups-actions">
              <button type="button" class="focus-ring dashboard-action-button dashboard-action-button-secondary" data-save-backups-preview
                :disabled="busy" @click="previewBackup">Preview Backup</button>
              <button type="button" class="focus-ring dashboard-action-button dashboard-action-button-secondary" data-save-backups-list
                :disabled="busy" @click="listBackups">Show Backups</button>
            </div>

            <div v-if="backupPreview" class="save-backups-review" data-save-backups-backup-review>
              <h5 ref="backupHeading" tabindex="-1" class="save-backups-heading">Files to Back Up</h5>
              <p v-if="!backupPreview.count">Ludusavi found no save files for this game on this host.</p>
              <p v-else-if="backupPreview.change === 'Same'" data-save-backups-unchanged>Nothing changed since the last backup.</p>
              <p v-else>{{ countText(backupPreview) }} from {{ status.game?.title }} go to {{ status.destination }}.</p>
              <ul class="save-backups-files">
                <li v-for="file in backupPreview.files" :key="file.path" data-save-backups-file :data-change="file.change">
                  <span class="save-backups-path">{{ file.path }}</span>
                  <span class="save-backups-change">{{ backupChange(file) }} · {{ size(file.bytes) }}</span>
                </li>
              </ul>
              <p v-if="backupPreview.truncated" class="save-backups-note">Showing the first {{ backupPreview.files.length }} of {{ backupPreview.count }} files.</p>
              <div class="save-backups-actions">
                <button type="button" class="focus-ring dashboard-action-button dashboard-action-button-primary" data-save-backups-backup-now
                  :disabled="busy || status.game?.running || !backupPreview.count || backupPreview.change === 'Same'" @click="backUp">Back Up Now</button>
                <button type="button" class="focus-ring dashboard-action-button dashboard-action-button-secondary" data-save-backups-cancel
                  :disabled="busy" @click="cancel">Cancel</button>
              </div>
            </div>

            <fieldset v-if="backups" class="save-backups-choices" data-save-backups-versions>
              <legend ref="versionsHeading" tabindex="-1" class="save-backups-heading">Backups in {{ status.destination }}</legend>
              <p v-if="!backups.length">There are no backups of this game in this folder yet.</p>
              <label v-for="backup in backups" :key="backup.name" class="save-backups-choice">
                <input v-model="chosenBackup" type="radio" name="save-backups-version" :value="backup.name"
                  :data-save-backups-version="backup.name" :disabled="busy">
                <span>{{ when(backup.when) }}</span>
              </label>
              <div v-if="backups.length" class="save-backups-actions">
                <button type="button" class="focus-ring dashboard-action-button dashboard-action-button-secondary" data-save-backups-restore-preview
                  :disabled="busy || !chosenBackup" @click="previewRestore">Preview Restore</button>
              </div>
            </fieldset>

            <div v-if="restorePreview" class="save-backups-review" data-save-backups-restore-review>
              <h5 ref="restoreHeading" tabindex="-1" class="save-backups-heading">Restore the Backup from {{ when(restoreWhen) }}</h5>
              <p v-if="restorePreview.change === 'Same'">Your current saves already match this backup.</p>
              <ul class="save-backups-files">
                <li v-for="file in restorePreview.files" :key="file.path" data-save-backups-file :data-change="file.change">
                  <span class="save-backups-path">{{ file.path }}</span>
                  <span class="save-backups-change">{{ restoreChange(file) }} · {{ size(file.bytes) }}</span>
                </li>
              </ul>
              <template v-if="restorePreview.change !== 'Same'">
                <p class="save-backups-note">Restoring replaces these save files with the backup’s. Files that aren’t in the backup stay as they are. To keep your current saves too, back them up first.</p>
                <label class="save-backups-choice">
                  <input v-model="restoreConfirmed" type="checkbox" data-save-backups-restore-confirm :disabled="busy">
                  <span>Replace my current saves for {{ status.game?.title }} with this backup</span>
                </label>
              </template>
              <div class="save-backups-actions">
                <button v-if="restorePreview.change !== 'Same'" type="button" class="focus-ring dashboard-action-button dashboard-action-button-primary"
                  data-save-backups-restore-now :disabled="busy || status.game?.running || !restoreConfirmed" @click="restore">Restore This Backup</button>
                <button type="button" class="focus-ring dashboard-action-button dashboard-action-button-secondary" data-save-backups-cancel
                  :disabled="busy" @click="cancel">Cancel</button>
              </div>
            </div>
          </section>
        </template>
      </template>
    </div>
  </details>
</template>

<script setup>
import { computed, nextTick, onBeforeUnmount, ref } from 'vue'
import { catalogRequest } from '../library-catalog.js'

// One saved game's saves, backed up and restored with the host's own Ludusavi (catalog API 11).
// Every change waits for an explicit button; previews and Cancel change nothing on the host.
const props = defineProps({ uuid: { type: String, required: true }, name: { type: String, default: '' } })
const panel = ref(null), open = ref(false), busy = ref(false), status = ref(null), error = ref(''), message = ref('')
const errorEl = ref(null), messageEl = ref(null), backupHeading = ref(null), restoreHeading = ref(null), versionsHeading = ref(null)
const folder = ref(''), keep = ref(5), editingFolder = ref(false)
const candidates = ref(null), chosenTitle = ref(''), choosingTitle = ref(false)
const backupPreview = ref(null), backups = ref(null), chosenBackup = ref(''), restorePreview = ref(null), restoreConfirmed = ref(false)
let generation = 0
onBeforeUnmount(() => { generation++ })

const STATES = {
  'not-installed': 'Install Game Save Backups in the Marketplace and grant access to back up this game’s saves.',
  'access-off': 'Game Save Backups is installed, but its access is off.',
  'ludusavi-missing': 'Ludusavi isn’t installed on this host. Install it yourself; Polaris never installs it.',
  'ludusavi-flatpak': 'Ludusavi is installed only as a Flatpak. Polaris works with the native ludusavi command.',
  'data-missing': 'Ludusavi is ready, but it doesn’t have its save-location list yet.',
  'destination-missing': 'Choose a folder on this host for the backups.',
  'title-missing': 'Choose this game’s Ludusavi title.',
  ready: 'Ready.',
}
const stateText = computed(() => {
  const base = STATES[status.value?.state] || 'Game Save Backups is unavailable.'
  const version = status.value?.ludusavi?.version
  return status.value?.state === 'ready' && version ? `Ready, with Ludusavi ${version}.` : base
})
const restoreWhen = computed(() => backups.value?.find(b => b.name === restorePreview.value?.backup)?.when || '')

function onToggle() {
  if (!panel.value || panel.value.open === open.value) return
  open.value = panel.value.open
  if (open.value) load()
  else generation++
}
function request(action, values = {}) {
  return catalogRequest({ action: 'save-backups-' + action, uuid: props.uuid, revision: status.value?.revision, ...values })
}
async function focusOn(target) {
  await nextTick()
  target?.value?.focus?.()
}
// Runs one step. A failure keeps everything the player had and says why; the status is read again.
async function step(fn, { reload = true } = {}) {
  if (busy.value) return
  const current = generation
  busy.value = true
  error.value = ''
  message.value = ''
  try {
    await fn(current)
  } catch (e) {
    if (current !== generation) return
    error.value = e.message
    if (reload) await readStatus(current).catch(() => {})
    focusOn(errorEl)
  } finally {
    if (current === generation) busy.value = false
  }
}
async function readStatus(current) {
  const data = await catalogRequest({ action: 'save-backups-status', uuid: props.uuid })
  if (current !== generation) return
  status.value = data
  if (!editingFolder.value) {
    folder.value = data.destination || ''
    keep.value = data.keep || 5
  }
}
function resetSteps() {
  backupPreview.value = null
  restorePreview.value = null
  restoreConfirmed.value = false
}
function load() {
  resetSteps()
  backups.value = null
  candidates.value = null
  return step(readStatus, { reload: false })
}
function getData(source) {
  return step(async current => {
    await request('data', { source })
    await readStatus(current)
    message.value = source === 'installed' ? 'Polaris is using your Ludusavi’s save-location list.' : 'Ludusavi downloaded its save-location list.'
    focusOn(messageEl)
  })
}
function editFolder() {
  editingFolder.value = true
  folder.value = status.value?.destination || ''
  keep.value = status.value?.keep || 5
}
function saveFolder() {
  return step(async current => {
    const saved = await request('destination', { path: folder.value, keep: keep.value })
    editingFolder.value = false
    resetSteps()
    backups.value = null
    await readStatus(current)
    message.value = `Backups go to ${saved.destination}.`
    focusOn(messageEl)
  })
}
function find() {
  return step(async () => {
    const found = await request('find')
    candidates.value = found.candidates
    chosenTitle.value = found.candidates.length === 1 ? found.candidates[0].title : ''
  })
}
function useTitle() {
  return step(async current => {
    await request('title', { title: chosenTitle.value })
    choosingTitle.value = false
    candidates.value = null
    resetSteps()
    backups.value = null
    await readStatus(current)
    message.value = `Polaris will back up the saves Ludusavi knows for ${chosenTitle.value}.`
    focusOn(messageEl)
  })
}
function previewBackup() {
  return step(async () => {
    restorePreview.value = null
    const data = await request('preview')
    backupPreview.value = data.preview
    focusOn(backupHeading)
  })
}
function backUp() {
  return step(async current => {
    const done = await request('backup', { review: backupPreview.value.review })
    backupPreview.value = null
    backups.value = done.backups
    await readStatus(current)
    message.value = done.result === 'unchanged' ? 'Nothing changed since the last backup, so no new backup was made.'
      : done.result === 'partial' ? `Backed up, but ${done.files.failed} ${done.files.failed === 1 ? 'file' : 'files'} couldn’t be copied.`
        : `Backed up ${countText(done.files)}.`
    focusOn(messageEl)
  })
}
function listBackups() {
  return step(async () => {
    restorePreview.value = null
    backupPreview.value = null
    const data = await request('list')
    backups.value = data.backups
    chosenBackup.value = data.backups[0]?.name || ''
    focusOn(versionsHeading)
  })
}
function previewRestore() {
  return step(async () => {
    restoreConfirmed.value = false
    const data = await request('restore-preview', { backup: chosenBackup.value })
    restorePreview.value = { ...data.preview, backup: data.backup }
    focusOn(restoreHeading)
  })
}
function restore() {
  return step(async current => {
    const done = await request('restore', { backup: restorePreview.value.backup, review: restorePreview.value.review })
    const restoredFrom = when(restoreWhen.value)
    restorePreview.value = null
    restoreConfirmed.value = false
    await readStatus(current)
    message.value = done.result === 'unchanged' ? 'Your saves already matched that backup.'
      : done.result === 'partial' ? `Restored, but ${done.files.failed} ${done.files.failed === 1 ? 'file' : 'files'} couldn’t be written.`
        : `Restored the backup from ${restoredFrom}.`
    focusOn(messageEl)
  })
}
// Cancel only closes the review. Nothing was changed on the host.
function cancel() {
  resetSteps()
  message.value = 'Nothing was changed.'
  focusOn(messageEl)
}
function countText(files) {
  return `${files.count} ${files.count === 1 ? 'file' : 'files'} (${size(files.bytes)})`
}
function size(bytes) {
  if (bytes < 1024) return `${bytes} B`
  if (bytes < 1024 * 1024) return `${(bytes / 1024).toFixed(1)} KB`
  return `${(bytes / 1024 / 1024).toFixed(1)} MB`
}
function backupChange(file) {
  if (file.failed) return file.error ? `Can’t read: ${file.error}` : 'Can’t read'
  if (file.ignored) return 'Skipped'
  return { New: 'New', Different: 'Changed', Same: 'Unchanged', Removed: 'No longer present' }[file.change] || 'Unknown'
}
function restoreChange(file) {
  if (file.ignored) return 'Skipped'
  return { Different: 'Replaces your current file', New: 'Restores a missing file', Same: 'Already the same', Removed: 'Not in this backup' }[file.change] || 'Unknown'
}
function when(value) {
  const date = new Date(value)
  return Number.isNaN(date.getTime()) ? value : date.toLocaleString(undefined, { dateStyle: 'medium', timeStyle: 'short' })
}
</script>

<style scoped>
.save-backups{min-width:0;color:var(--color-support)}
.save-backups summary{width:fit-content;min-height:44px;align-content:center;color:var(--color-ice);cursor:pointer;font-weight:600}
.save-backups-body{display:grid;gap:.85rem;padding:.6rem 0;border-top:1px solid var(--edge-raised);font-size:.9rem}
.save-backups-section{display:grid;gap:.5rem;min-width:0}
.save-backups-heading{font-weight:600;color:var(--color-silver)}
.save-backups-state{color:var(--color-silver)}
.save-backups-note{font-size:.85rem;color:var(--color-storm)}
.save-backups-error{color:var(--color-warning-bright)}
.save-backups-message{color:var(--color-silver)}
.save-backups-actions{display:flex;flex-wrap:wrap;gap:.5rem}
.save-backups-actions :deep(button),.save-backups-actions button{min-height:2.75rem}
.save-backups-form{display:grid;gap:.6rem;max-width:40rem}
.save-backups-field{display:grid;gap:.3rem;color:var(--color-silver)}
.save-backups-inline{min-height:2.75rem;padding:0 .4rem;color:var(--color-ice);text-decoration:underline}
.save-backups-link{display:inline-flex;min-height:2.75rem;align-items:center;color:var(--color-ice);text-decoration:underline}
.save-backups-choices{display:grid;gap:.35rem;border:0;padding:0;margin:0;min-width:0}
.save-backups-choice{display:flex;align-items:center;gap:.6rem;min-height:2.75rem;color:var(--color-silver);overflow-wrap:anywhere}
.save-backups-choice input{width:1.15rem;height:1.15rem;accent-color:var(--color-accent);flex:none}
.save-backups-review{display:grid;gap:.5rem;padding:.75rem;border-left:2px solid var(--color-accent);background:var(--surface-chip)}
.save-backups-files{display:grid;gap:.35rem;list-style:none;margin:0;padding:0}
.save-backups-files li{display:grid;gap:.1rem;min-width:0}
.save-backups-path{overflow-wrap:anywhere;font-family:ui-monospace,SFMono-Regular,Menlo,monospace;font-size:.82rem;color:var(--color-silver)}
.save-backups-change{font-size:.8rem;color:var(--color-storm)}
[tabindex="-1"]:focus-visible{outline:2px solid var(--color-accent);outline-offset:2px}
@media (forced-colors: active){
  .save-backups-review{border-left-color:CanvasText}
  [tabindex="-1"]:focus-visible{outline-color:Highlight}
}
</style>
