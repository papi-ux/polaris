<template>
  <details ref="panel" class="mangohud-games" data-mangohud-games @toggle="onToggle">
    <summary class="focus-ring">{{ uuid ? 'MangoHud Overlay' : 'Choose Games' }}</summary>
    <div v-if="open" class="mangohud-controls" :aria-busy="busy">
      <p v-if="error" role="alert">{{ error }} <button class="focus-ring" type="button" :disabled="busy" @click="load">Refresh</button></p>
      <p v-else-if="!state" role="status">Loading overlay settings…</p>
      <template v-if="state === 'enabled'">
        <p>Choose which games request the performance overlay on their next launch.</p>
        <p v-if="hostCommand === false" data-mangohud-runtime>The host could not find the MangoHud command. Install MangoHud for your game’s graphics runtime.</p>
        <details class="mangohud-help">
          <summary class="focus-ring">Runtime Requirements</summary>
          <p v-if="hostCommand === true" data-mangohud-runtime>The MangoHud command is available on this host.</p>
          <p>Vulkan games use the MangoHud layer. Flatpak games need the matching runtime extension. An already running launcher or an OpenGL game may need its own MangoHud launch option. <a href="https://github.com/flightlessmango/MangoHud#normal-usage" target="_blank" rel="noopener noreferrer">MangoHud Setup Guide</a></p>
        </details>
        <template v-if="games.length">
          <label v-if="!uuid" :for="fieldId">Game</label>
          <select v-if="!uuid" :id="fieldId" v-model="choice" class="app-editor-input" :disabled="busy">
            <option v-for="game in games" :key="game.uuid" :value="game.uuid">{{ choiceLabels.get(game.uuid) }}</option>
          </select>
          <label v-if="selected?.eligible" class="mangohud-choice">
            <input type="checkbox" data-mangohud-choice :checked="selected.selected" :disabled="busy" @change="change" />
            Use MangoHud for {{ selected.name }}
          </label>
          <p v-else-if="selected?.custom">This game has a saved MANGOHUD setting. You can edit it in Environment Variables.</p>
          <p v-else>This entry does not support a game overlay.</p>
        </template>
        <p v-else>{{ uuid ? 'This game is no longer published.' : 'There are no published games available for this overlay. Games with their own MANGOHUD setting keep that setting.' }}</p>
      </template>
      <p v-else-if="state">Install MangoHud and grant access in <RouterLink :to="{ path: '/plugins', query: { filter: 'tool' } }">Marketplace</RouterLink> to choose games.</p>
      <p v-if="notice" role="status">{{ notice }}</p>
    </div>
  </details>
</template>

<script setup>
import { computed, onBeforeUnmount, ref, useId, watch } from 'vue'
import { catalogRequest } from '../library-catalog.js'
import { sourceLabel } from '../library-source-names.js'

const props = defineProps({ uuid: { type: String, default: '' } })
const emit = defineEmits(['saved'])
const panel = ref(null), open = ref(false), busy = ref(false), fieldId = useId()
const state = ref(''), revision = ref(0), games = ref([]), choice = ref(''), error = ref(''), notice = ref('')
const hostCommand = ref(null)
const selected = computed(() => games.value.find(game => game.uuid === choice.value))
const choiceLabels = computed(() => {
  const names = new Map(), positions = new Map(), labels = new Map()
  for (const game of games.value) {
    names.set(game.name, (names.get(game.name) || 0) + 1)
  }
  for (const game of games.value) {
    let label = game.name
    const count = names.get(game.name)
    if (count > 1) {
      const position = (positions.get(game.name) || 0) + 1
      positions.set(game.name, position)
      const source = game.source ? sourceLabel(game.source) : 'Library'
      label = `${game.name} · ${source} · ${position} of ${count}`
    }
    labels.set(game.uuid, label)
  }
  return labels
})
let generation = 0
onBeforeUnmount(() => { generation++ })
watch(() => props.uuid, () => { if (open.value) load() })

function onToggle() {
  if (!panel.value || panel.value.open === open.value) return
  open.value = panel.value.open
  if (open.value) load()
  else generation++
}
async function load() {
  const current = ++generation
  busy.value = true
  error.value = ''
  notice.value = ''
  state.value = ''
  games.value = []
  try {
    const data = await catalogRequest({ action: 'mangohud-games', ...(props.uuid ? { uuid: props.uuid } : {}) })
    if (current !== generation) return
    state.value = data.state
    hostCommand.value = data.host_command_found ?? null
    revision.value = data.revision
    games.value = data.games
    if (!games.value.some(game => game.uuid === choice.value)) choice.value = games.value[0]?.uuid || ''
  } catch (e) {
    if (current === generation) error.value = e.message
  } finally {
    if (current === generation) busy.value = false
  }
}
async function change(event) {
  const game = selected.value
  const enabled = event.target.checked
  event.target.checked = game.selected
  if (busy.value || !game.eligible) return
  const current = ++generation
  busy.value = true
  error.value = ''
  notice.value = ''
  try {
    const previousRevision = revision.value
    const data = await catalogRequest({ action: 'mangohud-set', uuid: game.uuid, enabled, revision: previousRevision })
    const saved = data.games.find(row => row.uuid === game.uuid)
    if (!saved || saved.selected !== enabled) throw new Error('The host could not confirm the overlay setting.')
    emit('saved', previousRevision, data.revision)
    if (current !== generation) return
    game.selected = saved.selected
    revision.value = data.revision
    notice.value = enabled ? `MangoHud is on for the next launch of ${game.name}.` : `MangoHud is off for the next launch of ${game.name}.`
  } catch (e) {
    if (current === generation) {
      state.value = ''
      error.value = e.message
    }
  } finally {
    if (current === generation) busy.value = false
  }
}
</script>

<style scoped>
.mangohud-games{min-width:0;color:var(--color-support)}
.mangohud-games summary{width:fit-content;min-height:44px;align-content:center;color:var(--color-ice);cursor:pointer;font-weight:600}
.mangohud-controls{display:grid;gap:.65rem;max-width:48ch;padding:.6rem 0;border-top:1px solid var(--color-storm);font-size:.9rem}
.mangohud-controls select{max-width:100%;min-width:0}
.mangohud-choice{display:flex;align-items:center;gap:.55rem;min-height:44px;color:var(--color-ice);overflow-wrap:anywhere}
.mangohud-choice input{accent-color:var(--color-accent)}
.mangohud-controls a,.mangohud-controls button{color:var(--color-ice);text-decoration:underline}
</style>
