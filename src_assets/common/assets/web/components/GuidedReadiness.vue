<template>
  <div class="space-y-3" data-setup-checks>
    <p v-if="loading" role="status" class="text-support">{{ $t('guided.checking') }}</p>
    <template v-else>
      <details class="surface-subtle p-4" :open="encoderProblem" data-setup-encoder>
        <summary class="focus-ring cursor-pointer text-silver">
          <strong>{{ $t('guided.encoder') }}</strong>
          <span v-if="encoder" class="ml-2 text-support">
            <span v-if="gpu?.model">{{ gpu.model }} · </span>
            <span class="sr-only">{{ $t('welcome.gpu_encoder_label') }}: </span>
            <span data-setup-encoder-value>{{ guidedEncoderLabel(encoder, t) }}</span>
            · {{ $t(hardware?.encoder?.active ? 'guided.active' : 'guided.planned') }}
          </span>
          <span v-else class="ml-2 text-support">{{ $t('guided.unknown') }}</span>
        </summary>
        <div class="mt-4"><WelcomeGpuStep :hardware="hardware" :config-data="config" :patch-config="patchConfig" @saved="$emit('saved', $event)" /></div>
      </details>
      <details class="surface-subtle p-4" :open="displayProblem" data-setup-display>
        <summary class="focus-ring cursor-pointer text-silver"><strong>{{ $t('guided.display') }}</strong><span class="ml-2 text-support">{{ displaySummary }}</span></summary>
        <WelcomeLaunchModeStep v-if="config?.platform === 'linux'" class="mt-4" :config-data="config" :hardware="hardware" :patch-config="patchConfig" @saved="$emit('saved', $event)" />
        <p v-else class="mt-3 text-support">{{ $t('guided.display_settings') }} <RouterLink class="text-ice underline" to="/config#audio-video">{{ $t('guided.open_settings') }}</RouterLink></p>
      </details>
      <details class="surface-subtle p-4" :open="!config || !network?.classification" data-setup-network>
        <summary class="focus-ring cursor-pointer text-silver"><strong>{{ $t('guided.network') }}</strong><span class="ml-2 text-support">{{ networkSummary }}</span></summary>
        <div v-if="config" class="surface-subtle my-3 p-3">
          <strong>{{ $t('guided.ports') }}</strong>
          <p>TCP: HTTP {{ port }}, HTTPS {{ port - 5 }}, RTSP {{ port + 21 }}</p>
          <p>UDP: {{ port + 9 }}-{{ port + 11 }} {{ $t('guided.port_media') }}</p>
          <p>{{ $t('guided.console_port') }}: {{ port + 1 }}</p>
        </div>
        <WelcomeTrustedNetwork v-if="config" :config-data="config" :patch-config="patchConfig" @saved="$emit('saved', $event)" />
        <p v-else class="mt-3 text-support">{{ $t('guided.settings_unavailable') }}</p>
      </details>
    </template>
  </div>
</template>

<script setup>
import { computed, getCurrentInstance } from 'vue'
import { guidedEncoderLabel } from '../guided-setup.js'
import WelcomeGpuStep from './WelcomeGpuStep.vue'
import WelcomeLaunchModeStep from './WelcomeLaunchModeStep.vue'
import WelcomeTrustedNetwork from './WelcomeTrustedNetwork.vue'
import { isTruthySetting, resolveStreamDisplayMode } from '../client-settings-sync.js'

const props = defineProps({ config: Object, hardware: Object, network: Object, loading: Boolean, patchConfig: { type: Function, required: true } })
defineEmits(['saved'])
const instance = getCurrentInstance()
const t = (key, params) => instance.proxy.$t(key, params)
const port = computed(() => Number(props.config?.port) || 47989)
const encoder = computed(() => props.hardware?.encoder?.active || props.hardware?.encoder?.expected || props.hardware?.encoder?.planned || '')
const encoderProblem = computed(() => !encoder.value || !props.config || props.hardware?.advice?.some(item => ['warn', 'fail', 'warning', 'error', 'danger'].includes(item.severity)))
const gpu = computed(() => props.hardware?.gpus?.find(item => item.selected))
const mode = computed(() => props.config && resolveStreamDisplayMode(props.config))
const option = computed(() => props.config?.stream_display_mode_options?.find(item => item.value === mode.value))
const displayProblem = computed(() => !props.config || (props.config.platform === 'linux' && option.value?.available !== true))
const displaySummary = computed(() => {
  if (!mode.value) return t('guided.unknown')
  if (props.config.platform !== 'linux' && !props.config.stream_display_mode && !props.config.linux_stream_mode) return t('guided.system_display')
  const key = 'config.av_mode_' + mode.value + '_title'
  const label = t(key)
  return label === key ? mode.value : label
})
const networkSummary = computed(() => {
  if (!props.network?.classification || !props.config) return t('guided.unknown')
  const key = 'guided.network_' + props.network.classification
  const label = t(key)
  return [label === key ? t('guided.unknown') : label,
    isTruthySetting(props.config.trusted_subnet_auto_pairing) ? t('guided.trust_on') : t('guided.trust_off')].join(' · ')
})
</script>
