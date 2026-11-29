<template>
  <section class="page-shell" :data-play-history="app.uuid" aria-labelledby="play-history-heading">
    <header class="page-header flex flex-wrap items-start justify-between gap-4">
      <div>
        <p class="text-sm text-storm">{{ app.name }}</p>
        <h1 id="play-history-heading" ref="heading" tabindex="-1" class="page-title">{{ $t('play_history.title') }}</h1>
      </div>
      <button type="button" class="focus-ring dashboard-action-button dashboard-action-button-secondary"
              :disabled="saving" @click="$emit('back')">{{ backLabel || $t('play_history.back') }}</button>
    </header>
    <p v-if="error" role="alert">{{ $t(error) }}</p>
    <p v-if="busy" role="status">{{ $t('play_history.loading') }}</p>
    <template v-if="history">
      <p v-if="history.last_streamed" class="text-lg font-semibold">{{ duration(history.seconds) }} {{ $t('play_history.streamed') }}</p>
      <p v-else>{{ $t('play_history.empty') }}</p>
      <section v-if="history.devices.length" class="max-w-xl border-y border-storm/25 py-4" aria-labelledby="play-history-devices">
        <h2 id="play-history-devices" class="font-semibold">{{ $t('play_history.devices') }}</h2>
        <dl>
          <div v-for="(device, index) in history.devices" :key="index" class="flex justify-between gap-4 py-1">
            <dt class="break-words">{{ device.name || $t('play_history.unnamed') }}</dt><dd>{{ duration(device.seconds) }}</dd>
          </div>
        </dl>
        <p v-if="lastDate" class="text-sm">{{ $t('play_history.last') }} <time :datetime="lastDate.toISOString()">{{ lastDate.toLocaleString() }}</time></p>
      </section>
    </template>
    <p v-if="notice" role="status">{{ $t(notice) }}</p>
    <div v-if="confirming" class="max-w-xl space-y-3">
      <p id="play-history-confirm">{{ $t('play_history.confirm') }}</p>
      <div class="flex flex-wrap gap-3">
        <button ref="cancel" class="focus-ring dashboard-action-button dashboard-action-button-secondary" :disabled="saving"
                @click="cancelClear">{{ $t('play_history.cancel') }}</button>
        <button class="focus-ring dashboard-action-button dashboard-action-button-danger" :disabled="saving"
                aria-describedby="play-history-confirm" @click="clear">{{ $t('play_history.clear') }}</button>
      </div>
    </div>
    <div v-else class="flex flex-wrap gap-3">
      <button ref="refresh" class="focus-ring dashboard-action-button dashboard-action-button-secondary" :disabled="busy"
              @click="read">{{ $t('play_history.refresh') }}</button>
      <button v-if="history?.last_streamed" ref="clearButton" class="focus-ring dashboard-action-button dashboard-action-button-secondary"
              :disabled="busy" @click="askClear">{{ $t('play_history.clear') }}</button>
    </div>
  </section>
</template>

<script setup>
import { computed, nextTick, onMounted, ref } from 'vue'

const props = defineProps({ app: { type: Object, required: true }, backLabel: String })
defineEmits(['back'])
const heading = ref(null), cancel = ref(null), clearButton = ref(null), refresh = ref(null)
const history = ref(null), error = ref(''), notice = ref('')
const busy = ref(false), saving = ref(false), confirming = ref(false)
const endpoint = computed(() => './api/apps/' + encodeURIComponent(props.app.uuid) + '/play-history')
const lastDate = computed(() => {
  const date = new Date(history.value?.last_streamed * 1000)
  return Number.isFinite(date.getTime()) ? date : null
})

function duration(seconds) {
  const locale = document.documentElement.lang || undefined
  const format = (value, unit) => new Intl.NumberFormat(locale, { style: 'unit', unit, unitDisplay: 'long' }).format(value)
  const minutes = Math.floor(seconds / 60)
  if (!minutes) return format(seconds, 'second')
  const hours = Math.floor(minutes / 60)
  if (!hours) return format(minutes, 'minute')
  return minutes % 60 ? format(hours, 'hour') + ' ' + format(minutes % 60, 'minute') : format(hours, 'hour')
}
async function read() {
  busy.value = true
  error.value = ''
  try {
    const result = await fetch(endpoint.value, { credentials: 'include', cache: 'no-store' })
    if (!result.ok) throw new Error()
    history.value = await result.json()
  } catch {
    history.value = null
    error.value = 'play_history.read_error'
  } finally { busy.value = false }
}
async function askClear() {
  notice.value = ''
  confirming.value = true
  await nextTick()
  cancel.value?.focus()
}
async function cancelClear() {
  confirming.value = false
  await nextTick()
  clearButton.value?.focus()
}
async function clear() {
  saving.value = true
  error.value = ''
  try {
    const response = await fetch(endpoint.value + '/clear', { method: 'POST', credentials: 'include' })
    if (!response.ok || !(await response.json()).status) throw new Error()
    confirming.value = false
    notice.value = 'play_history.cleared'
    await read()
    await nextTick()
    refresh.value?.focus()
  } catch { error.value = 'play_history.clear_error' }
  finally { saving.value = false }
}
onMounted(() => { heading.value?.focus(); read() })
</script>
