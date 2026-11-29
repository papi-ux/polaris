<template>
  <!-- The Library's Sources view (#758): where the player's games come from. The cards are the Marketplace's own
       catalog in its Sources mode; Find opens that source's review here, in place of the list. -->
  <section id="library-sources-panel" class="space-y-4" data-library-sources aria-labelledby="library-game-sources-title">
    <div v-show="!reviewing" class="space-y-4" data-library-sources-list>
      <header class="library-sources-head">
        <div class="min-w-0">
          <h2 id="library-game-sources-title" ref="heading" tabindex="-1" class="section-title focus:outline-none" data-library-sources-title>Game Sources</h2>
          <p class="text-sm text-support">Connect the launchers and folders your games come from, then choose the games to add.</p>
        </div>
        <RouterLink class="focus-ring library-sources-browse" data-source-browse :to="{ path: '/plugins', query: { filter: 'source', from: 'library' } }">Browse All Sources</RouterLink>
      </header>
      <LibraryCatalog ref="catalogView" sources @find="find" @changed="emit('sources-changed')" @busy-change="emit('busy-change', $event)">
        <template #after-sources>
          <LibraryEmulatorRuntimes @detected="refresh" />
        </template>
      </LibraryCatalog>
    </div>
    <section v-if="reviewing" class="space-y-3" :data-library-source-review="reviewing">
      <button type="button" class="focus-ring library-sources-back" data-library-source-review-close @click="closeReview">
        <svg class="h-4 w-4" fill="none" stroke="currentColor" viewBox="0 0 24 24" aria-hidden="true"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="m15 18-6-6 6-6"/></svg>
        Back to Sources
      </button>
      <LibrarySourceReview :key="reviewing" :review-source="reviewing" :start-review="startReview" :open-folders="openFolders" :heading="reviewTitle"
        heading-id="library-source-review-title" @changed="emit('changed')" @view="emit('view', $event)" @imported="emit('imported', $event)" @artwork="emit('artwork', $event)" />
    </section>
  </section>
</template>

<script setup>
import { computed, inject, nextTick, ref, watch } from 'vue'
import { routerKey } from 'vue-router'
import LibraryCatalog from './LibraryCatalog.vue'
import LibraryEmulatorRuntimes from './LibraryEmulatorRuntimes.vue'
import LibrarySourceReview from './LibrarySourceReview.vue'

// findSource: the source named by the address (?view=sources&find=<id>). An address shows that source's review
// and waits for its Review Games; only the player's Find press discovers.
const props = defineProps({ findSource: { type: String, default: '' } })
// view, changed, imported, artwork: the source review's own events, for the Library. sources-changed: a source
// was connected, granted or enabled here. busy-change: a catalog change is running.
const emit = defineEmits(['view', 'changed', 'imported', 'artwork', 'sources-changed', 'busy-change'])
const router = inject(routerKey, null)
const catalogView = ref(null), heading = ref(null)
const reviewing = ref(props.findSource || '')
const startReview = ref(0), openFolders = ref(false), pressedTitle = ref('')
const reviewTitle = computed(() => pressedTitle.value || catalogView.value?.titleFor?.(reviewing.value) || 'Find Games')
let presses = 0, pushedAt = null, lastSource = ''

watch(() => props.findSource, id => {
  if ((id || '') === reviewing.value) return
  if (!id) return closed()
  // Back or Forward to a source's review: shown, not discovered.
  show(id, { discover: false })
})
function show(id, { discover = true, folders = false, title = '' } = {}) {
  lastSource = id
  startReview.value = discover && !folders ? ++presses : 0
  openFolders.value = folders
  pressedTitle.value = title
  reviewing.value = id
}
// Find, or Add a ROM Folder: one press opens the review here, with its own address so Back returns to the list.
async function find(id, { heading: title = '', folders = false } = {}) {
  show(id, { folders, title })
  await nextTick()
  const reviewHeading = document.getElementById('library-source-review-title')
  reviewHeading?.scrollIntoView?.({ block: 'start' })
  reviewHeading?.focus({ preventScroll: true })
  if (router && props.findSource !== id) {
    await router.push({ path: '/apps', query: { view: 'sources', find: id } })
    pushedAt = window.history.state?.position ?? null
  }
}
async function closeReview() {
  const ownEntry = pushedAt !== null && window.history.state?.position === pushedAt
  const done = closed()
  if (router) {
    if (ownEntry) router.back()
    else await router.replace({ path: '/apps', query: { view: 'sources' } })
  }
  await done
}
// Back to the list: read the installed sources again (folders or access may have changed in the review), then
// return focus to the same source's card unless the player has moved it.
async function closed() {
  const id = reviewing.value || lastSource
  reviewing.value = ''
  startReview.value = 0
  openFolders.value = false
  pushedAt = null
  await catalogView.value?.reloadInstalled?.()
  await nextTick()
  const active = document.activeElement
  if (active && active !== document.body && active.isConnected) return
  const card = Array.from(document.querySelectorAll('#library-sources-panel [data-source-card]')).find(el => el.dataset.sourceCard === id)
  card?.querySelector('[data-source-find], [data-source-rom-add], [data-source-grant], [data-source-enable], [data-source-connect]')?.focus()
}
// Read everything again: a ROM runtime install or an outside change can add or change a source.
function refresh() { return catalogView.value?.refresh?.() }
function focusHeading() { heading.value?.focus({ preventScroll: true }) }
defineExpose({ refresh, focusHeading })
</script>

<style scoped>
.library-sources-head{display:flex;flex-wrap:wrap;align-items:flex-end;justify-content:space-between;gap:.5rem 1rem}
.library-sources-browse,.library-sources-back{display:inline-flex;align-items:center;gap:.375rem;min-height:2.75rem;color:var(--color-ice);text-decoration:underline;text-underline-offset:.2em}
.library-sources-back{padding-inline:.25rem;text-decoration:none;font-weight:600}
@media (forced-colors:active){.library-sources-browse{color:LinkText}}
</style>
