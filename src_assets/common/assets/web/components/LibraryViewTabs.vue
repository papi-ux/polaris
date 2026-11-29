<template>
  <!-- Games and Sources (#758): the Library's two views, one tab stop. Each has its own address, so Back moves
       between them. On a phone the tabs share the title row with Add games, so the first row of games still
       fits the first screen. -->
  <div class="library-tabs" :class="{ 'library-tabs-compact': compact }" role="tablist" aria-label="Library" @keydown="move">
    <button v-for="item in TABS" :id="`library-tab-${item.id}`" :key="item.id" type="button" role="tab" class="focus-ring library-tab"
      :data-library-view-tab="item.id" :aria-selected="current === item.id ? 'true' : 'false'" :tabindex="current === item.id ? 0 : -1"
      :aria-controls="item.id === 'games' ? 'library-games-panel' : current === 'sources' ? 'library-sources-tabpanel' : undefined"
      @click="emit('select', item.id, $event)">{{ item.label }}</button>
  </div>
</template>

<script setup>
defineProps({ current: { type: String, default: 'games' }, compact: Boolean })
// select: (view, event) the player pressed a tab, by pointer or by Enter or Space.
const emit = defineEmits(['select'])
const TABS = [{ id: 'games', label: 'Games' }, { id: 'sources', label: 'Sources' }]
const STEPS = { ArrowRight: 1, ArrowDown: 1, ArrowLeft: -1, ArrowUp: -1 }
// Arrows, Home and End move between the tabs; Enter or Space opens one.
function move(event) {
  const tabs = Array.from(event.currentTarget.querySelectorAll('[role="tab"]'))
  const index = tabs.indexOf(document.activeElement)
  if (index < 0) return
  let next = -1
  if (event.key in STEPS) next = (index + STEPS[event.key] + tabs.length) % tabs.length
  else if (event.key === 'Home') next = 0
  else if (event.key === 'End') next = tabs.length - 1
  if (next < 0) return
  event.preventDefault()
  for (const [i, tab] of tabs.entries()) tab.tabIndex = i === next ? 0 : -1
  tabs[next].focus()
}
</script>

<style scoped>
/* Text tabs on one shared rule, the current one underlined in the theme accent (as the Marketplace's). */
.library-tabs { display: flex; gap: .25rem; border-bottom: 1px solid var(--edge-raised); }
.library-tabs-compact { gap: 0; border-bottom: 0; }
.library-tab {
  min-height: 2.75rem; min-width: 2.75rem; margin-bottom: -1px; padding: .5rem 1rem; border: 0; border-bottom: 2px solid transparent; border-radius: 0;
  background: none; color: var(--color-support); font-size: .9375rem; font-weight: 500;
}
.library-tabs-compact .library-tab { margin-bottom: 0; padding-inline: .625rem; }
.library-tab:hover { color: var(--color-ice); }
.library-tab[aria-selected="true"] { color: var(--color-ice); font-weight: 650; border-bottom-color: var(--color-accent); }
@media (forced-colors: active) {
  .library-tabs { border-bottom-color: CanvasText; }
  .library-tab[aria-selected="true"] { border-bottom: 3px solid Highlight; color: Highlight; }
}
</style>
