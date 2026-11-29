<template>
  <div class="space-y-4">
    <section class="surface-subtle space-y-3 p-4" aria-labelledby="setup-device-title">
      <h3 id="setup-device-title" class="text-lg font-semibold text-silver">{{ $t('guided.pair_device') }}</h3>
      <p v-if="!pairingAllowed" role="status" class="text-support">{{ $t(config ? 'guided.pairing_off' : 'guided.settings_unavailable') }}</p>
      <div v-else class="flex flex-wrap gap-3">
        <button type="button" class="focus-ring settings-action-button settings-action-button-secondary" data-setup-nova :aria-pressed="method === 'OTP'" @click="method = 'OTP'">{{ $t('guided.nova') }}</button>
        <button type="button" class="focus-ring settings-action-button settings-action-button-secondary" data-setup-trusted :aria-pressed="method === 'TOFU'" @click="method = 'TOFU'">{{ $t('guided.trusted_pair') }}</button>
        <button type="button" class="focus-ring settings-action-button settings-action-button-secondary" data-setup-moonlight :aria-pressed="method === 'PIN'" @click="method = 'PIN'">{{ $t('guided.moonlight') }}</button>
      </div>
      <WelcomeTrustedNetwork v-if="pairingAllowed && method === 'TOFU'" :config-data="config" :patch-config="patchConfig" @saved="emit('saved', $event)" />
      <PinView v-else-if="pairingAllowed && method" :key="method" :setup-method="method" />
    </section>
    <section class="surface-subtle space-y-3 p-4" aria-labelledby="setup-browser-title">
      <h3 id="setup-browser-title" class="text-lg font-semibold text-silver">{{ $t('guided.play_browser') }}</h3>
      <p role="status" class="text-support" data-setup-browser-status>{{ message }}</p>
      <button v-if="state === 'disabled'" type="button" data-setup-browser class="focus-ring settings-action-button settings-action-button-secondary" :disabled="saving || !config?.configuration_revision" @click="enable">{{ $t('guided.enable_browser') }}</button>
      <RouterLink v-if="state === 'ready' || state === 'pending'" data-setup-browser class="focus-ring settings-action-button settings-action-button-secondary no-underline" to="/browser-stream">{{ $t('guided.open_browser') }}</RouterLink>
      <p v-if="result" role="status" class="text-support">{{ result }}</p>
    </section>
  </div>
</template>

<script setup>
import { computed, defineAsyncComponent, getCurrentInstance, onMounted, ref } from 'vue'
import { browserStreamUnsupportedReasons, detectBrowserStreamSupport } from '../browser-stream-support.js'
import { isTruthySetting } from '../client-settings-sync.js'
import { readSetupFact } from '../guided-setup.js'
import WelcomeTrustedNetwork from './WelcomeTrustedNetwork.vue'

const PinView = defineAsyncComponent(() => import('../views/PinView.vue'))
const props = defineProps({ config: Object, network: Object, patchConfig: { type: Function, required: true } })
const emit = defineEmits(['saved'])
const instance = getCurrentInstance()
const t = (key, params) => instance.proxy.$t(key, params)
const method = ref(''), status = ref(null), loading = ref(true), saving = ref(false), result = ref('')
const missing = browserStreamUnsupportedReasons(detectBrowserStreamSupport())
const pairingAllowed = computed(() => props.config && (props.config.enable_pairing === undefined || isTruthySetting(props.config.enable_pairing)))
const state = computed(() => {
  if (loading.value) return 'loading'
  if (!status.value || typeof status.value.build_enabled !== 'boolean') return 'unknown'
  if (!status.value.build_enabled) return 'not_built'
  if (window.isSecureContext !== true || missing.length) return 'unsupported'
  if (!props.network?.classification) return 'network_unknown'
  if (!['pc', 'lan'].includes(props.network.classification)) return 'remote'
  if (status.value.config_enabled === false && status.value.state === 'disabled') {
    return isTruthySetting(props.config?.browser_streaming) ? 'awaiting' : 'disabled'
  }
  if (status.value.config_enabled === true && status.value.available === true) return 'ready'
  if (status.value.config_enabled === true && status.value.state === 'backend_pending') return 'pending'
  return 'unknown'
})
const message = computed(() => t('guided.browser_' + state.value, { requirements: [window.isSecureContext !== true ? 'HTTPS' : '', ...missing].filter(Boolean).join(', ') }))
async function refresh() {
  status.value = await readSetupFact('./api/browser-stream/status')
  loading.value = false
}
async function enable() {
  if (saving.value || state.value !== 'disabled' || !props.config?.configuration_revision) return
  saving.value = true
  try {
    const outcome = await props.patchConfig({ browser_streaming: true })
    if (!outcome.ok) { result.value = outcome.error; return }
    emit('saved', outcome)
    await refresh()
    result.value = t(outcome.restartRequired ? 'guided.restart_needed' : 'guided.enable_saved')
  } finally { saving.value = false }
}
onMounted(refresh)
</script>
