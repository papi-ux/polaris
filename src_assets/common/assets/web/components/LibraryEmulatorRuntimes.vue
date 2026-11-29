<template>
  <details class="min-w-0 rounded-lg border border-storm/40 p-3" data-library-runtimes @toggle="toggled">
    <summary class="w-fit cursor-pointer rounded-sm py-2 text-base font-semibold text-silver focus-visible:outline focus-visible:outline-2 focus-visible:outline-ice">Emulators</summary>
    <div class="mt-2 space-y-3">
      <p v-if="error" role="alert" class="text-sm text-warning-bright">{{ error }}</p>
      <p v-if="!runtime && !error" role="status" class="text-sm text-support">Checking this PC for emulators…</p>
      <section v-if="runtime" data-runtime-id="mgba" aria-label="mGBA" class="min-w-0 space-y-2">
        <h3 class="font-semibold text-silver">mGBA</h3>
        <p class="text-sm text-support">{{ runtime.system }}</p>
        <p ref="status" tabindex="-1" role="status" aria-live="polite" class="w-fit text-sm text-silver">{{ stateLabel }}<template v-if="jobMessage"> · {{ jobMessage }}</template></p>
        <div v-if="reviewing && runtime.state === 'available' && !active" class="space-y-2 border-l-2 border-ice pl-3" data-runtime-install-review>
          <h4 ref="reviewTitle" tabindex="-1" class="w-fit font-semibold text-silver">Install mGBA on This PC?</h4>
          <p class="text-sm text-support">Polaris will install the stable <code>io.mgba.mGBA</code> package and its required runtimes for the host account. It will add the official Flathub repository for that account if needed.</p>
          <p class="text-sm text-support">Flathub’s mGBA app requests access to host files, devices and the network when it runs. You choose which ROM folders Polaris can review separately.</p>
          <div class="flex flex-wrap gap-2">
            <Button type="button" size="sm" class="min-h-11" data-runtime-confirm :disabled="busy || disabled" @click="install">Install mGBA</Button>
            <Button type="button" size="sm" variant="outline" class="min-h-11" data-runtime-cancel-review :disabled="busy" @click="closeReview">Cancel</Button>
          </div>
        </div>
        <Button v-else-if="runtime.state === 'available' && !active" ref="reviewButton" type="button" size="sm" variant="outline" class="min-h-11" data-runtime-review
          :disabled="busy || disabled" @click="openReview">Review Install</Button>
        <Button v-if="active" type="button" size="sm" variant="outline" class="min-h-11" data-runtime-cancel-install
          :disabled="busy || disabled || job.state === 'cancelling'" @click="cancelInstall">Cancel Installation</Button>
      </section>
      <details v-if="others.length" class="text-sm">
        <summary class="w-fit cursor-pointer rounded-sm py-2 text-silver focus-visible:outline focus-visible:outline-2 focus-visible:outline-ice">Other Emulator Presets</summary>
        <ul class="mt-1 space-y-1 text-support">
          <li v-for="row in others" :key="row.id" :data-runtime-id="row.id" class="py-1">
            <span class="font-medium text-silver">{{ row.system }} · {{ row.name }}</span>
            <span class="block">{{ row.state === 'detected' ? installationLabel(row) : row.requires_core ? 'Install the emulator and its listed core separately, then check again.' : 'Install separately, then check again.' }}</span>
          </li>
        </ul>
      </details>
      <Button type="button" size="sm" variant="outline" class="min-h-11" data-runtime-refresh :disabled="busy" @click="refresh">Check Again</Button>
    </div>
  </details>
</template>

<script setup>
import { computed, nextTick, onActivated, onBeforeUnmount, onDeactivated, onMounted, ref } from 'vue'
import Button from './Button.vue'

defineProps({ disabled: { type: Boolean, default: false } })
const emit = defineEmits(['detected'])
const rows = ref([])
const runtime = computed(() => rows.value.find(row => row.id === 'mgba'))
const others = computed(() => rows.value.filter(row => row.id !== 'mgba'))
const job = computed(() => runtime.value?.job)
const jobMessage = computed(() => job.value?.state === 'installed' && runtime.value.state !== 'detected' ? '' : job.value?.message)
const active = computed(() => ['installing', 'cancelling'].includes(job.value?.state))
const installationLabel = row => row.installation === 'native' ? 'Detected · Native' : 'Detected · Flatpak'
const stateLabel = computed(() => {
  if (runtime.value?.state === 'detected') return installationLabel(runtime.value)
  if (active.value) return job.value.state === 'cancelling' ? 'Cancelling' : 'Installing'
  if (runtime.value?.state === 'available') return 'Available to install'
  return runtime.value?.unavailable_reason ? `Unavailable · ${runtime.value.unavailable_reason}` : 'Unavailable · This host needs a Linux user account with Flatpak.'
})
const busy = ref(false)
const reviewing = ref(false)
const error = ref('')
const reviewTitle = ref(null)
const reviewButton = ref(null)
const status = ref(null)
let timer
let controller
let mounted = false
let suspended = false

async function request(action = '', body) {
  if (!mounted || suspended || busy.value) return
  clearTimeout(timer)
  busy.value = true
  error.value = ''
  controller = new AbortController()
  try {
    const options = { credentials: 'include', cache: 'no-store', signal: controller.signal }
    if (body) Object.assign(options, { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body) })
    const response = await fetch('./api/library/emulators' + action, options)
    const result = await response.json()
    if (!response.ok || !result.status || !Array.isArray(result.runtimes)) throw new Error(result.error || 'The host could not check the emulators.')
    if (!mounted) return
    const previous = runtime.value?.state
    rows.value = result.runtimes
    if (!runtime.value) throw new Error('This host did not report mGBA availability.')
    if (body || active.value || runtime.value.state !== 'available') reviewing.value = false
    if (previous && previous !== 'detected' && runtime.value.state === 'detected') emit('detected', 'mgba')
    if (body) {
      await nextTick()
      status.value?.focus()
    }
  } catch (cause) {
    if (mounted && cause?.name !== 'AbortError') error.value = cause?.message || 'The host could not be reached. Check again to see the current installation.'
  } finally {
    busy.value = false
    if (mounted && !suspended && active.value && !error.value) timer = setTimeout(refresh, 1250)
  }
}
const refresh = () => request()
const install = () => request('/install', { emulator: 'mgba', confirm: true })
const cancelInstall = () => request('/cancel', { emulator: 'mgba', generation: job.value.generation })
async function openReview() {
  reviewing.value = true
  await nextTick()
  reviewTitle.value?.focus()
}
async function closeReview() {
  reviewing.value = false
  await nextTick()
  reviewButton.value?.$el?.focus()
}
function toggled(event) { if (event.target.open) refresh() }
function visible() { if (document.visibilityState === 'visible') refresh() }
onMounted(() => {
  mounted = true
  document.addEventListener('visibilitychange', visible)
  window.addEventListener('pageshow', refresh)
  refresh()
})
onDeactivated(() => { suspended = true; clearTimeout(timer) })
onActivated(() => { if (suspended) { suspended = false; refresh() } })
onBeforeUnmount(() => {
  mounted = false
  clearTimeout(timer)
  controller?.abort()
  window.removeEventListener('pageshow', refresh)
  document.removeEventListener('visibilitychange', visible)
})
</script>
