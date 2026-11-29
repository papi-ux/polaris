<script setup>
import { computed, ref } from 'vue'
import { useSystemStats } from '../../../composables/useSystemStats'

const props = defineProps({ outputName: { type: String, default: '' } })
const { displays, readiness } = useSystemStats(30000)
const inspection = ref('')
const id = row => row.device_id || row.name || row.label
const label = row => row.label || row.friendly_name || row.name || row.device_id
const monitors = computed(() => displays.value.filter(row => row && id(row)))
const screen = computed(() => {
  const selected = inspection.value || props.outputName.trim()
  if (selected) return monitors.value.find(row => [id(row), row.name, row.friendly_name].includes(selected))
  return monitors.value.find(row => row.primary) || monitors.value[0]
})
const ratio = computed(() => {
  const row = screen.value
  return row && Number.isFinite(row.width) && row.width > 0 && Number.isFinite(row.height) && row.height > 0
    ? row.width / row.height : null
})
const hertz = computed(() => {
  const hz = screen.value?.refresh_hz
  return Number.isFinite(hz) && hz > 0 ? new Intl.NumberFormat(undefined, { maximumFractionDigits: 3 }).format(hz) : null
})
</script>

<template>
  <section class="monitor-preview" aria-labelledby="reported-screens-heading" data-reported-screens>
    <div>
      <h4 id="reported-screens-heading" class="text-base font-semibold text-silver">{{ $t('config.display_reported_screens') }}</h4>
      <select v-if="monitors.length > 1 || (monitors.length && !screen)" class="settings-input mt-2"
              data-preview-choose-screen :aria-label="$t('config.display_inspect_screen')"
              :value="screen ? id(screen) : ''" @change="inspection = $event.target.value">
        <option v-if="!screen" value="">{{ $t('config.display_missing_output', { name: inspection || outputName }) }}</option>
        <option v-for="row in monitors" :key="id(row)" :value="id(row)">{{ label(row) }}</option>
      </select>
      <strong v-else-if="screen" class="mt-2 block break-words text-sm text-silver" data-preview-screen-name>{{ label(screen) }}</strong>
      <p v-if="screen" class="mt-1 text-sm text-support" data-preview-measurements>
        <span v-if="ratio">{{ screen.width }} × {{ screen.height }}<template v-if="screen.logical_size"> {{ $t('config.display_logical_units') }}</template></span>
        <span v-else>{{ $t('config.display_dimensions_unknown') }}</span>
        · <span>{{ hertz ? $t('config.display_frequency', { hz: hertz }) : $t('config.display_frequency_unknown') }}</span>
      </p>
      <p v-else class="mt-2 text-sm text-support" data-preview-screen-empty>
        {{ readiness.displays === 'pending' ? $t('config.display_reading_screens') :
           (outputName || inspection) ? $t('config.display_missing_output', { name: inspection || outputName }) : $t('config.display_no_screen_report') }}
      </p>
      <p v-if="screen?.private_display" class="mt-1 text-xs text-support">{{ $t('config.display_private_output') }}</p>
      <p v-if="screen && readiness.displays === 'unavailable'" class="mt-1 text-xs text-support">{{ $t('config.display_last_reading') }}</p>
    </div>
    <div v-if="ratio" class="monitor-drawing" aria-hidden="true">
      <div class="monitor-glass" :style="{ '--monitor-ratio': ratio }" data-preview-monitor-shape></div>
    </div>
  </section>
</template>

<style scoped>
.monitor-preview {
  display: grid;
  grid-template-columns: minmax(0, 1fr) minmax(5rem, .8fr);
  align-items: center;
  gap: 1rem;
  padding: .875rem 0;
  border-block-end: 1px solid var(--color-storm, #607487);
}
.monitor-preview select { max-width: 100%; min-height: 2.75rem; }
.monitor-drawing {
  display: grid;
  place-items: center;
  min-width: 0;
  padding: .75rem .5rem;
}
.monitor-glass {
  position: relative;
  box-sizing: border-box;
  width: min(100%, calc(5.5rem * var(--monitor-ratio)));
  aspect-ratio: var(--monitor-ratio);
  border: 2px solid var(--color-ice, #b8dfec);
  border-radius: .3rem;
  background: linear-gradient(145deg, var(--color-deep, #17222c), var(--color-void, #090d13));
}
.monitor-glass::after {
  content: '';
  position: absolute;
  left: 36%;
  bottom: -.45rem;
  width: 28%;
  border-bottom: 2px solid currentColor;
}
@media (max-width: 28rem) {
  .monitor-preview { grid-template-columns: minmax(0, 1fr) minmax(4rem, .55fr); gap: .375rem; }
}
@media (forced-colors: active) { .monitor-glass { border-color: CanvasText; } }
</style>
