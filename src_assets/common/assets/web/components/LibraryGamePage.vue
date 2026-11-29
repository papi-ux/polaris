<template>
  <!-- One saved game: what it is, the one thing a player usually wants (Launch), then everything else
       they can do with it. Removing it lives at the end of Edit. Back returns to the same card in the collection. -->
  <div class="page-shell operator-console library-view library-game-page" :data-game-page="app.uuid">
    <button type="button" class="focus-ring library-game-back" data-game-page-back @click="$emit('back')">
      <svg class="h-4 w-4" fill="none" stroke="currentColor" viewBox="0 0 24 24" aria-hidden="true"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M15 19l-7-7 7-7"/></svg>
      {{ backLabel }}
    </button>

    <section class="section-card library-game-hero library-game-stage" :class="'has-' + backdropKind" :style="identityStyle"
      aria-labelledby="library-game-title" :data-game-page-backdrop="backdropKind">
      <!-- The stage: the game's hero; else its own poster, softened; else its own colour, from the same
           title hash its fallback cover uses, so a game without art still looks chosen. Decorative only. -->
      <div class="library-game-backdrop" aria-hidden="true">
        <img v-if="heroSrc && heroState !== 'missing'" class="library-game-backdrop-hero" :class="{ 'is-loaded': heroState === 'shown' }" :src="heroSrc" alt=""
          data-game-page-hero @load="heroState = 'shown'" @error="heroState = 'missing'" />
        <img v-else-if="poster && posterBackdropState !== 'missing'" class="library-game-backdrop-poster" :class="{ 'is-loaded': posterBackdropState === 'shown' }"
          :src="poster" alt="" @load="posterBackdropState = 'shown'" @error="posterBackdropState = 'missing'" />
        <span v-else class="library-game-monogram">{{ initials }}</span>
      </div>
      <!-- First row on a phone: a small cover beside the name, its source and Launch. Everything else follows. -->
      <div class="library-game-layout">
        <div class="library-game-cover">
          <PosterImage :name="app.name" :src="poster" />
          <span v-if="running" class="library-game-live">Live</span>
        </div>
        <div class="library-game-head">
          <!-- An optional logo is decoration above the title; the human title is always the heading. -->
          <img v-if="logoSrc && logoState !== 'missing'" v-show="logoState === 'shown'" class="library-game-logo" :src="logoSrc" alt="" aria-hidden="true"
            data-game-page-logo @load="logoState = 'shown'" @error="logoState = 'missing'" />
          <p class="library-game-source" data-game-page-source>{{ sourceText }}</p>
          <h1 id="library-game-title" ref="heading" tabindex="-1" class="page-title library-game-title" data-game-page-title>{{ app.name || 'Untitled App' }}</h1>
          <p class="library-game-status" :class="{ 'text-warning-bright': !launchReady && !running }" data-game-page-status>{{ statusText }}</p>
          <div class="library-game-primary">
            <button v-if="running" type="button" class="focus-ring dashboard-action-button dashboard-action-button-secondary library-game-launch"
              :disabled="actionDisabled || !currentAppAvailable" data-game-page-stop @click="$emit('stop')">
              {{ pendingStop ? 'Confirm Stop' : 'Stop Stream' }}
            </button>
            <a v-else-if="launchReady" class="focus-ring dashboard-action-button dashboard-action-button-primary library-game-launch no-underline"
              :href="currentAppAvailable && !actionDisabled ? launchHref : undefined" :aria-disabled="!currentAppAvailable || actionDisabled"
              :tabindex="currentAppAvailable && !actionDisabled ? 0 : -1" data-game-page-launch @click.prevent="$emit('launch', $event)">
              <svg class="h-5 w-5" fill="currentColor" viewBox="0 0 24 24" aria-hidden="true"><path d="M8 5.14v13.72a1 1 0 0 0 1.52.85l10.98-6.86a1 1 0 0 0 0-1.7L9.52 4.29A1 1 0 0 0 8 5.14Z"/></svg>
              {{ launcher ? 'Open ' + launcher.name : 'Launch' }}
            </a>
            <button v-else type="button" class="focus-ring dashboard-action-button dashboard-action-button-primary library-game-launch" data-game-page-fix @click="$emit('edit')">
              Add a Launch Command
            </button>
          </div>
        </div>
      </div>
    </section>

    <section class="section-card library-game-details" aria-label="More for this game">
      <div class="library-game-layout-more">
        <div class="library-game-more">
          <!-- A shortcut opens the launcher; its game source is separate. Connected only when the host says so. -->
          <p v-if="launcher && platform === 'linux' && launcherConnected" class="library-game-connected" data-game-page-launcher-connected>{{ launcher.sourceName }} games connected</p>
          <div class="library-game-actions" role="group" :aria-label="'Actions for ' + (app.name || 'Untitled App')">
            <RouterLink v-if="launcher && platform === 'linux'" class="focus-ring library-game-action no-underline"
              :data-game-page-launcher-source="launcher.packageId" :data-game-page-lutris-source="source.launcher === 'lutris' ? '' : undefined"
              :to="launcherConnected ? { path: '/apps', query: { import: 'review', source: launcher.packageId } } : { path: '/plugins', query: { filter: 'source', from: 'library', focus: launcher.packageId } }">
              {{ launcherConnected ? `Review ${launcher.sourceName} Games` : `Connect ${launcher.sourceName} games` }}
            </RouterLink>
            <button type="button" class="focus-ring library-game-action" data-game-page-artwork @click="$emit('artwork')">Artwork &amp; Details</button>
            <button type="button" class="focus-ring library-game-action" :disabled="actionDisabled" data-game-page-edit @click="$emit('edit')">Edit</button>
            <button type="button" class="focus-ring library-game-action" data-game-page-history @click="$emit('history')">Play History</button>
            <button v-if="canPin" type="button" class="focus-ring library-game-action" :aria-pressed="pinned" data-game-page-pin @click="$emit('pin', $event)">
              {{ pinned ? 'Unpin from Jump Back In' : 'Pin to Jump Back In' }}
            </button>
          </div>
          <!-- The source and system are already above the title, so the facts add only what is new. -->
          <dl v-if="lastPlayed || position || launchAs || category" class="library-game-facts" data-game-page-facts>
            <div v-if="lastPlayed"><dt>Last Played</dt><dd>{{ lastPlayed }}</dd></div>
            <div v-if="position"><dt>Order on Devices</dt><dd>{{ position }} of {{ total }}</dd></div>
            <div v-if="launchAs"><dt>Launch As</dt><dd>{{ launchAs }}</dd></div>
            <div v-if="category"><dt>Category</dt><dd>{{ category }}</dd></div>
          </dl>
        </div>
      </div>
    </section>

    <!-- Save Backups appears here only when its Marketplace tool is installed; the editor keeps its own entry. -->
    <GameSaveBackups v-if="platform === 'linux' && app.uuid && backupsInstalled" :key="'game-page-save-backups-' + app.uuid" :uuid="app.uuid" :name="app.name" />

  </div>
</template>

<script setup>
import { computed, onBeforeUnmount, onMounted, ref, watch } from 'vue'
import { RouterLink } from 'vue-router'
import PosterImage from './PosterImage.vue'
import GameSaveBackups from './GameSaveBackups.vue'
import { appLastLaunched, isLaunchReadyApp } from '../library-launch-priority'
import { catalogRequest } from '../library-catalog.js'
import { declaredStores } from '../marketplace-capability.js'
import { LAUNCHER_SHORTCUTS } from '../library-collection.js'

const props = defineProps({
  app: { type: Object, required: true },
  poster: { type: String, default: '' },
  source: { type: Object, required: true },
  running: Boolean,
  currentAppAvailable: Boolean,
  actionDisabled: Boolean,
  pendingStop: Boolean,
  launchHref: { type: String, default: '' },
  pinned: Boolean,
  canPin: Boolean,
  missingArt: Boolean,
  position: { type: Number, default: 0 },
  total: { type: Number, default: 0 },
  platform: { type: String, default: '' },
  launchAs: { type: String, default: '' },
  // The host's artwork revision, so a newly chosen hero or logo replaces a cached one.
  artRevision: { type: [Number, String], default: 0 },
  // Where Back goes: the collection, or Mission Control when its shelf opened this page.
  backLabel: { type: String, default: 'Back to Library' },
})
const emit = defineEmits(['back', 'launch', 'stop', 'artwork', 'edit', 'history', 'pin', 'artwork-revision'])

const heading = ref(null)
// The host serves each role from its local artwork and answers 404 without a lookup when it has none
// (the same endpoint Mission Control's stage reads). Nothing here asks a provider for anything.
const artUrl = role => {
  if (!props.app?.uuid) return ''
  const url = './api/apps/' + encodeURIComponent(props.app.uuid) + '/artwork/' + role
  return props.artRevision ? url + '?v=' + encodeURIComponent(props.artRevision) : url
}
const heroSrc = computed(() => artUrl('hero'))
const logoSrc = computed(() => artUrl('logo'))
const heroState = ref('loading'), logoState = ref('loading'), posterBackdropState = ref('loading')
watch(() => [props.app?.uuid, props.artRevision, props.poster], () => {
  heroState.value = 'loading'
  logoState.value = 'loading'
  posterBackdropState.value = 'loading'
})
const backdropKind = computed(() => heroState.value !== 'missing' && heroSrc.value ? 'hero'
  : props.poster && posterBackdropState.value !== 'missing' ? 'poster' : 'identity')
// The same two initials its fallback cover shows, drawn large and faint across a stage without art.
const initials = computed(() => {
  const words = (props.app?.name || '').trim().split(/\s+/u).filter(Boolean)
  return words.length ? words.slice(0, 2).map(word => Array.from(word)[0]).join('').toLocaleUpperCase() : '?'
})
// A game's own colour: the same hash and mix its fallback cover uses, so the stage and the cover agree.
const identityStyle = computed(() => {
  let hash = 0
  for (const letter of props.app?.name || '') hash = (hash * 31 + letter.codePointAt(0)) >>> 0
  return { '--game-accent-mix': `${30 + hash % 25}%`, '--game-angle': `${95 + hash % 160}deg` }
})
const installedPackages = ref([])
const backupsInstalled = computed(() => installedPackages.value.some(row => row?.id === 'game-save-backups' || row?.tool === 'ludusavi-save-backups'))
const launcher = computed(() => LAUNCHER_SHORTCUTS[props.source.launcher])
const launcherConnected = computed(() => launcher.value && installedPackages.value.some(row => {
  if (row.kind !== 'source' || row.id !== launcher.value.packageId || row.state !== 'enabled' || !row.enabled || !row.granted) return false
  return declaredStores(row).includes(props.source.launcher === 'heroic' ? 'epic' : props.source.launcher)
}))
let checkingArtwork = false
let active = true
let refreshTimer
async function checkSavedArtwork() {
  const uuid = props.app?.uuid
  if (!uuid || document.hidden || checkingArtwork) return
  checkingArtwork = true
  try {
    const current = await catalogRequest({ action: 'media', uuid })
    if (active && props.app?.uuid === uuid && current.media_revision) emit('artwork-revision', uuid, current.media_revision)
  } catch { /* Keep showing the saved artwork while the host is unavailable. */ }
  finally { checkingArtwork = false }
}
onMounted(() => {
  heading.value?.focus({ preventScroll: true })
  // Nova's Artwork Studio writes to this same host. Only the visible game's local revision is needed.
  document.addEventListener('visibilitychange', checkSavedArtwork)
  window.addEventListener('focus', checkSavedArtwork)
  refreshTimer = window.setInterval(checkSavedArtwork, 30000)
})
onBeforeUnmount(() => {
  active = false
  clearInterval(refreshTimer)
  document.removeEventListener('visibilitychange', checkSavedArtwork)
  window.removeEventListener('focus', checkSavedArtwork)
})

// The saved game and the host configuration arrive from independent requests.
watch(() => props.platform, async (platform, _previous, onCleanup) => {
  installedPackages.value = []
  if (platform !== 'linux') return
  let current = true
  onCleanup(() => { current = false })
  const list = await catalogRequest().catch(() => null)
  if (current && Array.isArray(list?.packages)) installedPackages.value = list.packages
}, { immediate: true })
const launchReady = computed(() => isLaunchReadyApp(props.app))
const sourceText = computed(() => props.source.detail ? `${props.source.label} · ${props.source.detail}` : props.source.label)
const statusText = computed(() => {
  if (!props.currentAppAvailable) return 'Checking whether a game is running.'
  if (props.running) return 'Live for connected devices.'
  if (!launchReady.value) return 'This game has no launch command yet, so devices cannot start it.'
  if (launcher.value) return `Opens ${props.source.launcher === 'steam' ? 'Steam Big Picture' : 'the ' + launcher.value.name + ' launcher'} on this PC for streaming.`
  if (props.missingArt) return 'Ready to launch. It has no cover yet.'
  return 'Ready to launch on your paired devices.'
})
// Saved times are seconds since the epoch; a millisecond value is read as such.
const lastPlayed = computed(() => {
  const value = appLastLaunched(props.app)
  if (!value) return ''
  const date = new Date(value < 1e12 ? value * 1000 : value)
  return Number.isNaN(date.getTime()) ? '' : new Intl.DateTimeFormat(undefined, { dateStyle: 'medium' }).format(date)
})
const category = computed(() => {
  const value = typeof props.app['game-category'] === 'string' ? props.app['game-category'] : ''
  if (!value || ['unknown', 'game'].includes(value)) return ''
  return value.replaceAll('_', ' ').replace(/\b\w/g, letter => letter.toUpperCase())
})
</script>

<style scoped>
.library-game-back {
  display: inline-flex; align-self: flex-start; min-height: 2.75rem; align-items: center; gap: .375rem; padding: 0 .75rem 0 .5rem;
  border-radius: .5rem; border: 1px solid var(--edge-raised); color: var(--color-silver); font-size: .875rem;
}
.library-game-back:hover { border-color: var(--edge-raised-hover); }
/* The stage: art behind the cover and title, fading into the card so text always sits on a scrim. */
.library-game-page .library-game-stage { --stage-art: 9.5rem; position: relative; overflow: hidden; container-type: inline-size; padding: 0; }
.library-game-backdrop {
  position: absolute; inset: 0 0 auto 0; height: calc(var(--stage-art) + 3rem); overflow: hidden;
  background: linear-gradient(var(--game-angle),
    color-mix(in srgb, var(--color-accent) var(--game-accent-mix), var(--color-void)),
    color-mix(in srgb, var(--color-ice) 10%, var(--color-void)));
  /* The card itself is translucent, so the art fades out rather than into a fixed colour: no seam. */
  -webkit-mask-image: linear-gradient(to bottom, #000 50%, transparent);
  mask-image: linear-gradient(to bottom, #000 50%, transparent);
}
.library-game-backdrop img { position: absolute; inset: 0; width: 100%; height: 100%; object-fit: cover; object-position: center 30%; opacity: 0; }
.library-game-backdrop img.is-loaded { opacity: 1; }
.library-game-backdrop-poster { filter: blur(18px) saturate(1.15); transform: scale(1.15); }
.library-game-monogram {
  position: absolute; right: -.04em; bottom: -.2em; font-size: clamp(6rem, 34cqi, 15rem); font-weight: 800; line-height: 1;
  letter-spacing: .02em; color: var(--color-ice); opacity: .08; user-select: none;
}
.library-game-backdrop-poster.is-loaded { opacity: .55; }
.library-game-backdrop::after {
  content: ''; position: absolute; inset: 0;
  background: linear-gradient(to bottom, color-mix(in srgb, var(--color-void) 10%, transparent) 0%,
    color-mix(in srgb, var(--color-void) 50%, transparent) 70%);
}
.library-game-layout {
  position: relative; display: grid; gap: .75rem 1rem; padding: calc(var(--stage-art) - 3.5rem) 1rem 1rem;
  grid-template-columns: minmax(0, 1fr); grid-template-areas: "cover" "head";
}
.library-game-cover { grid-area: cover; position: relative; width: min(100%, 8rem); border-radius: .5rem; box-shadow: 0 10px 28px rgba(0, 0, 0, .45); }
.library-game-cover :deep(.poster-image) { width: 100%; }
.library-game-live {
  position: absolute; bottom: .375rem; left: .375rem; padding: .125rem .5rem; border-radius: .25rem; font-size: .75rem; font-weight: 600;
  color: var(--color-success); background: color-mix(in srgb, var(--color-success) 20%, var(--color-deep));
}
.library-game-head { grid-area: head; display: flex; min-width: 0; flex-direction: column; gap: .375rem; align-self: end; }
.library-game-logo {
  display: block; max-width: min(100%, 16rem); max-height: 3rem; margin-bottom: .25rem; object-fit: contain; object-position: left bottom;
  filter: drop-shadow(0 1px 2px rgba(0, 0, 0, .7));
}
.library-game-more { display: flex; min-width: 0; flex-direction: column; gap: 1rem; }
.library-game-source { font-size: .8125rem; font-weight: 600; letter-spacing: .04em; color: var(--color-support); text-shadow: 0 1px 2px color-mix(in srgb, var(--color-void) 70%, transparent); }
.library-game-title { overflow-wrap: anywhere; text-decoration-thickness: 2px; text-underline-offset: .2em; text-shadow: 0 1px 3px color-mix(in srgb, var(--color-void) 70%, transparent); }
/* A focused heading is underlined in the accent colour rather than boxed like a field. */
.library-game-title:focus { outline: none; }
.library-game-title:focus-visible { text-decoration-line: underline; text-decoration-color: var(--color-accent); }
.library-game-status { font-size: .875rem; color: var(--color-support); }
.library-game-primary { display: flex; flex-wrap: wrap; gap: .5rem; margin-top: .25rem; }
.library-game-launch { min-height: 2.75rem; min-width: min(10rem, 100%); gap: .5rem; padding-inline: 1.25rem; font-size: 1rem; font-weight: 600; }
.library-game-actions { display: flex; flex-wrap: wrap; gap: .5rem; }
.library-game-action {
  display: inline-flex; min-height: 2.75rem; align-items: center; padding: 0 .875rem; border-radius: .5rem;
  border: 1px solid var(--edge-raised); color: var(--color-silver); font-size: .875rem;
}
.library-game-action:hover:not(:disabled) { border-color: var(--edge-raised-hover); }
.library-game-action[aria-pressed="true"] { border-color: var(--color-ice); color: var(--color-ice); }
.library-game-action:disabled { opacity: .5; cursor: not-allowed; }
.library-game-connected { margin-bottom: .5rem; font-size: .875rem; font-weight: 600; color: var(--color-success, var(--color-ice)); }
.library-game-facts { display: grid; grid-template-columns: repeat(auto-fill, minmax(min(100%, 9rem), 1fr)); gap: .75rem 1.25rem; }
.library-game-facts dt { font-size: .75rem; color: var(--color-storm); }
.library-game-facts dd { font-size: .875rem; color: var(--color-silver); overflow-wrap: anywhere; }
/* A phone pairs a small cover with the name and Launch; very narrow or very large text stacks them. */
@container (min-width: 17rem) {
  .library-game-layout { grid-template-columns: 6.5rem minmax(0, 1fr); grid-template-areas: "cover head"; align-items: end; }
  .library-game-cover { width: 100%; }
  .library-game-head .library-game-title { font-size: clamp(1.25rem, 5cqi, 2rem); }
}
@container (min-width: 36rem) {
  .library-game-page .library-game-stage { --stage-art: 15rem; }
  .library-game-layout { grid-template-columns: minmax(9rem, 11rem) minmax(0, 1fr); column-gap: 1.5rem; padding: calc(var(--stage-art) - 7rem) 1.5rem 1.5rem; }
  .library-game-logo { max-height: 4.5rem; max-width: min(100%, 22rem); }
}
/* Motion: the art fades in and the stage settles in once, briefly, and never under reduced motion. */
@media (prefers-reduced-motion: no-preference) {
  .library-game-backdrop img { transition: opacity .35s ease-out; }
  .library-game-stage { animation: library-game-arrive .2s ease-out both; }
  .library-game-cover { view-transition-name: library-game-cover; }
}
@keyframes library-game-arrive { from { opacity: 0; transform: translateY(.375rem); } to { opacity: 1; transform: none; } }
@media (forced-colors: active) {
  .library-game-backdrop { display: none; }
  .library-game-cover { box-shadow: none; }
  .library-game-title:focus-visible { outline: 2px solid Highlight; outline-offset: 4px; }
  .library-game-back, .library-game-action { border-color: CanvasText; }
  .library-game-action[aria-pressed="true"] { border-color: Highlight; }
}
</style>
