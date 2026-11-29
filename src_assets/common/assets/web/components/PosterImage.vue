<script setup>
import { computed, nextTick, onMounted, ref, watch } from 'vue'
import { TITLE_SIZES, titleCardSize, titleWords } from '../poster-title.js'

const props = defineProps({
  name: { type: String, default: '' },
  src: { type: String, default: '' },
})
const failed = ref(false)
const loaded = ref(false)
watch(() => props.src, () => { failed.value = false; loaded.value = false })
// A poster fades in once it has decoded, so the fade never runs over a half-drawn image. A decode
// that settles after the artwork changed reveals nothing; one that fails still shows the image,
// which the browser then decodes as it paints.
function imageLoaded(event) {
  const src = props.src
  const show = () => { if (props.src === src) loaded.value = true }
  if (typeof event.target.decode === 'function') event.target.decode().then(show, show)
  else show()
}
const title = computed(() => props.name.trim() || 'Untitled App')
// Kana mark a Japanese title, so the browser can break it between phrases rather than inside a word.
const titleLang = computed(() => /[\u3040-\u30ff]/u.test(title.value) ? 'ja' : undefined)
const shown = computed(() => !props.src || failed.value)

// A missing poster is a title card (cover-design.md): the whole name, at a size its estimated lines fit. Once
// drawn, a title that still reaches above its space, or an ordinary word wider than a line (which would break
// inside the word), steps down; at the smallest size the mark gives way. A token longer than a line even at the
// smallest size keeps the emergency break.
const size = ref(titleCardSize(title.value))
const crowded = ref(false)
const caption = ref(null), titleText = ref(null)
let measurer = null
function wordTooWide(room) {
  measurer ||= document.createElement('canvas').getContext('2d')
  if (!measurer) return false
  const style = getComputedStyle(titleText.value)
  measurer.font = `${style.fontStyle} ${style.fontWeight} ${style.fontSize} ${style.fontFamily}`
  if ('letterSpacing' in measurer) measurer.letterSpacing = style.letterSpacing === 'normal' ? '0px' : style.letterSpacing
  const atSmallest = TITLE_SIZES.at(-1) / size.value
  return titleWords(title.value).some(word => {
    const width = measurer.measureText(word).width
    return width > room.width + 0.5 && width * atSmallest <= room.width
  })
}
async function fit() {
  await nextTick()
  for (let step = 0; step <= TITLE_SIZES.length; step++) {
    if (!shown.value || !caption.value || !titleText.value) return
    const room = caption.value.getBoundingClientRect(), drawn = titleText.value.getBoundingClientRect()
    if (!room.height || (drawn.top >= room.top - 0.5 && !wordTooWide(room))) return
    const smaller = TITLE_SIZES.find(value => value < size.value)
    if (smaller) size.value = smaller
    else if (!crowded.value) crowded.value = true
    else return
    await nextTick()
  }
}
watch(title, value => { size.value = titleCardSize(value); crowded.value = false; fit() })
watch(shown, value => { if (value) fit() })
onMounted(() => {
  fit()
  document.fonts?.ready?.then(fit)
})
</script>

<template>
  <div class="poster-image" data-poster-image>
    <div class="poster-fallback" :class="{ 'is-covered': !shown, 'is-crowded': crowded }" role="img" :aria-label="`${title} artwork unavailable`" :aria-hidden="shown ? undefined : 'true'" data-poster-fallback>
      <span class="polaris-mascot poster-mark" aria-hidden="true" data-poster-mark></span>
      <!-- The caption takes the title's direction, so the rule and the lines start on the title's own side. -->
      <span ref="caption" class="poster-caption" dir="auto" aria-hidden="true" :style="{ '--poster-title-size': `${size}cqi` }">
        <span class="poster-rule" data-poster-rule></span>
        <span ref="titleText" class="poster-title" :lang="titleLang" data-poster-title>{{ title }}</span>
      </span>
    </div>
    <Transition name="poster-reveal">
      <div v-if="src && !failed && !loaded" class="poster-loading skeleton-shimmer" aria-hidden="true"></div>
    </Transition>
    <img v-if="src && !failed" :class="{ 'is-loaded': loaded }" :src="src" :alt="`${name || 'Untitled App'} artwork`" loading="lazy"
      @load="imageLoaded" @error="failed = true" />
  </div>
</template>

<style scoped>
.poster-image {
  position: relative;
  container-type: inline-size;
  flex-shrink: 0;
  aspect-ratio: 2 / 3;
  overflow: hidden;
  border-radius: 0.5rem;
  background: var(--color-deep);
}
.poster-image img, .poster-fallback, .poster-loading {
  position: absolute;
  inset: 0;
  width: 100%;
  height: 100%;
}
.poster-image img { object-fit: cover; }
/* The title card. Positions are cqi of the poster's width (its height is 150cqi), from the 400×600 reference:
   an opaque field to every corner, the Polaris icon at x40 y56 112 wide, a 36×3 rule 22 above the title, and the
   title from x40 to the matching far margin, ending by y465 so the bottom 22.5% stays clear. A shelf whose own
   control rides the cover's lower edge raises that clear space with --poster-bottom-padding. Like a genuine
   poster, the card keeps its own colours in every console theme: Deep Indigo, Light Cyan and Medium Purple, the
   same as the host's generated cover for Moonlight. */
.poster-fallback {
  --title-card-field: #2a2840;
  --title-card-ink: #c8d6e5;
  --title-card-rule: #7c73ff;
  background: var(--title-card-field);
  color: var(--title-card-ink);
  /* A hairline from the surrounding interface keeps the tile's edge where the page shares the field's colour. */
  border-radius: inherit;
  box-shadow: inset 0 0 0 1px color-mix(in srgb, var(--title-card-ink) 16%, transparent);
}
.poster-mark {
  position: absolute;
  left: 10cqi;
  top: 14cqi;
  width: 28cqi;
  background-color: var(--title-card-ink);
}
.poster-caption {
  position: absolute;
  left: 10cqi;
  right: 10cqi;
  top: 45cqi;
  bottom: max(33.75cqi, var(--poster-bottom-padding, 0px));
  display: flex;
  flex-direction: column;
  justify-content: flex-end;
  align-items: flex-start;
}
.poster-rule {
  flex: none;
  width: 9cqi;
  height: max(.75cqi, 1px);
  margin-bottom: 5.5cqi;
  background: var(--title-card-rule);
}
.poster-title {
  max-width: 100%;
  font-size: max(var(--poster-title-size, 13cqi), 6px);
  font-weight: 650;
  line-height: 1.08;
  /* Natural breaks and balanced lines; a word longer than the line still breaks, so the whole name shows. */
  overflow-wrap: break-word;
  text-wrap: balance;
  text-align: start;
}
.poster-title:lang(ja) { word-break: auto-phrase; }
/* Tracking tightens Latin and CJK; cursive scripts keep their joins. */
.poster-title:dir(ltr) { letter-spacing: -0.025em; }
.poster-fallback.is-crowded .poster-mark { display: none; }
.poster-fallback.is-crowded .poster-caption { top: 10cqi; }
/* A thumbnail beside its own name (the list view) keeps the mark alone, centred. */
@container (max-width: 63.98px) {
  .poster-caption { display: none; }
  .poster-mark { left: 25cqi; top: 52cqi; width: 50cqi; }
}
@media (forced-colors: active) {
  .poster-fallback { background: Canvas; color: CanvasText; }
  .poster-mark, .poster-rule { forced-color-adjust: none; background-color: CanvasText; }
}
.poster-image img {
  opacity: 0;
  transition: opacity 0.3s ease-out;
}
.poster-image img.is-loaded { opacity: 1; }
.poster-reveal-leave-active { transition: opacity 0.3s ease-out; }
.poster-reveal-leave-to { opacity: 0; }
.poster-fallback.is-covered { visibility: hidden; }
@media (prefers-reduced-motion: reduce) {
  .poster-image img, .poster-reveal-leave-active { transition: none; }
}
</style>
