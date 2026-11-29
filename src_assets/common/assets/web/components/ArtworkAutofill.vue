<template>
  <section ref="panel" tabindex="-1" class="space-y-1 rounded-lg border border-edge-raised p-3 focus-ring"
    :aria-labelledby="heading" data-artwork-autofill>
    <h2 :id="heading" class="text-base font-semibold text-ice">Automatic Artwork</h2>
    <p class="text-sm text-support">Connected providers can fill empty image slots for games on this PC. Pictures you chose or removed stay as you left them.</p>
    <label v-if="status" class="inline-flex min-h-11 items-center gap-2 text-sm text-ice">
      <input type="checkbox" class="focus-ring" data-artwork-autofill-toggle :checked="pendingEnabled ?? status.enabled" :disabled="saving || disabled" @change="toggle">
      Fill missing artwork automatically
    </label>
    <p v-if="error" class="text-sm text-warning-bright" role="alert">{{ error }}</p>
    <p v-else class="text-sm text-support" role="status" data-artwork-autofill-status>{{ stateLabel }}</p>
    <Button v-if="error" type="button" variant="outline" :disabled="saving || disabled" @click="read">Refresh Artwork Status</Button>
  </section>
</template>

<script setup>
import { computed, onBeforeUnmount, onMounted, ref, useId, watch } from 'vue'
import Button from './Button.vue'
import { catalogRequest, notifyPluginChange } from '../library-catalog.js'

const props = defineProps({ revision: Number, keyReady: Boolean, disabled: Boolean })
const emit = defineEmits(['working', 'saved'])
const heading = useId(), panel = ref(null), status = ref(null), error = ref('')
const pendingEnabled = ref(null)
const saving = computed(() => pendingEnabled.value !== null)
const providers = { steamgriddb: 'SteamGridDB', 'libretro-artwork': 'Libretro' }
let currentRevision = -1, generation = 0, mounted = true, timer
defineExpose({ focus: () => panel.value?.focus() })
const stateLabel = computed(() => {
  if (saving.value) return 'Saving artwork preference…'
  if (!status.value) return 'Reading artwork status…'
  if (!status.value.enabled) return 'Off on this PC. You can still choose artwork in the Library.'
  if (status.value.state === 'working') return 'Filling missing artwork…'
  const ready = status.value.providers.filter(p => p.mode === 'automatic' && p.ready).map(p => providers[p.id] || p.id)
  if (ready.length) return 'Ready · ' + ready.join(', ')
  return 'Waiting for a connected provider with automatic artwork access.'
})

function accept(result) {
  const value = result.autofill
  if (!Number.isSafeInteger(result.revision) || typeof value?.enabled !== 'boolean' || !Array.isArray(value.providers)) {
    throw new Error('The host could not confirm its artwork settings.')
  }
  currentRevision = result.revision
  status.value = value
}
async function read() {
  if (saving.value || !mounted) return
  const request = ++generation
  try {
    const result = await catalogRequest({ action: 'artwork-autofill-status' })
    if (mounted && request === generation) {
      accept(result)
      error.value = ''
    }
  } catch (e) {
    if (mounted && request === generation) { status.value = null; error.value = e.message }
  }
}
async function toggle(event) {
  if (saving.value || props.disabled) return
  const enabled = event.target.checked
  ++generation
  const previous = currentRevision
  pendingEnabled.value = enabled
  emit('working', true)
  try {
    const result = await catalogRequest({ action: 'artwork-autofill-set', revision: previous, enabled })
    if (!mounted) return
    accept(result)
    if (status.value.enabled !== enabled) throw new Error('The host did not confirm that change.')
    error.value = ''
    emit('saved', previous, currentRevision)
  } catch (e) {
    if (mounted) { status.value = null; error.value = e.message }
  } finally {
    pendingEnabled.value = null
    if (mounted) emit('working', false)
    else notifyPluginChange()
  }
}
function readVisible() { if (!document.hidden && !props.disabled) read() }
watch(() => [props.revision, props.keyReady], read)
onMounted(() => {
  read()
  document.addEventListener('visibilitychange', readVisible)
  timer = window.setInterval(readVisible, 15000)
})
onBeforeUnmount(() => {
  mounted = false
  clearInterval(timer)
  document.removeEventListener('visibilitychange', readVisible)
})
</script>
