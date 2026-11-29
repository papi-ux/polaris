<template>
  <span class="plugin-mark" :class="`mark-${kind}`" aria-hidden="true">
    <svg viewBox="0 0 32 32" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round">
      <g v-if="id === 'steam'"><path d="m6 21 7 3 7-7m-10 4 6-8"/><circle cx="21" cy="11" r="5.5"/><circle cx="21" cy="11" r="2.5"/><circle cx="12" cy="23" r="3.5"/></g>
      <g v-else-if="/^heroic(-|$)/.test(id)"><path d="m16 4 10 5v7c0 5-6 10-10 12C12 26 6 21 6 16V9z"/><path d="m11 12 2 7 3-5 3 5 2-7"/></g>
      <g v-else-if="id === 'workshop-shelf'"><path d="M5 25h22M7 22V10h4v12m3 0V7h4v15m6 0-4-11 3-1 4 11"/></g>
      <g v-else-if="id === 'browser-stream'"><rect x="4" y="6" width="24" height="17" rx="2.5"/><path d="M4 10.5h24M12 27h8m-4-4v4"/><path d="m14 14 5 2.8-5 2.8z"/></g>
      <g v-else-if="id === 'spaces'"><rect x="5" y="5" width="9" height="9" rx="2"/><rect x="18" y="5" width="9" height="9" rx="2"/><rect x="5" y="18" width="9" height="9" rx="2"/><rect x="18" y="18" width="9" height="9" rx="2"/></g>
      <g v-else-if="kind === 'artwork'"><rect x="5" y="6" width="22" height="20" rx="3"/><circle cx="12" cy="12" r="2"/><path d="m7 23 6-6 3 3 4-6 5 7"/></g>
      <g v-else-if="kind === 'tool'"><path d="M6 26h20M9 21v-5m7 5V8m7 13V12"/><circle cx="9" cy="13" r="1"/><circle cx="16" cy="5" r="1"/><circle cx="23" cy="9" r="1"/></g>
      <g v-else><path d="M6 12c1-3 4-5 8-3h4c4-2 7 0 8 3l2 9c1 4-3 6-6 3l-4-4h-4l-4 4c-3 3-7 1-6-3z"/><path d="M9 15h5m-2.5-2.5v5m9-2.5h.1m3 3h.1"/></g>
    </svg>
  </span>
</template>
<script setup>
defineProps({ id: { type: String, required: true }, kind: { type: String, required: true } })
</script>
<style scoped>
/* A quiet mark on the theme's own surface; purpose shows as a light tint of the icon, not a colored tile. */
.plugin-mark{--mark:var(--color-info);display:grid;place-items:center;flex:none;width:2.75rem;height:2.75rem;border-radius:.65rem;
  color:color-mix(in srgb,var(--mark) 35%,var(--color-ice));border:1px solid var(--edge-raised);background:var(--surface-chip)}
.plugin-mark svg{width:1.6rem;height:1.6rem}
.mark-artwork{--mark:var(--color-accent)}.mark-tool{--mark:var(--color-success)}.mark-builtin{--mark:var(--color-ice)}
@media (forced-colors:active){.plugin-mark{border-color:CanvasText;color:CanvasText;background:Canvas}}
</style>
