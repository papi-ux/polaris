<template>
  <section :class="{ 'section-card': !embedded }" :aria-label="displayName + ' Artwork'">
    <h3 v-if="!embedded" class="text-base font-semibold">{{ displayName }}</h3>
    <p v-if="provider.configured === false && provider.id === 'steamgriddb'" class="mt-2 text-sm text-support" data-artwork-key-missing>
      {{ displayName }} needs an API key before it can search. Set it up in the Marketplace to return to this {{ roleLabel }}.
      <RouterLink class="focus-ring mt-2 flex min-h-11 w-fit items-center text-ice underline" data-artwork-key-link :to="keyRoute">Set Up Artwork Key</RouterLink>
    </p>
    <p v-else-if="provider.configured === false" class="mt-2 text-sm text-support">
      {{ displayName }} is not configured. Add its API key in Polaris settings, or choose a local image.
    </p>
    <template v-else>
      <form class="mt-2 flex flex-wrap items-end gap-2" @submit.prevent="search">
        <label class="text-sm font-medium">Game Title
          <input v-model="query" data-online-query type="search" maxlength="160" class="app-editor-input mt-1" @input="clearSearch">
        </label>
        <button type="submit" class="focus-ring dashboard-action-button dashboard-action-button-secondary"
                data-online-search :disabled="busy || !query.trim()">Search {{ displayName }}</button>
      </form>
      <div v-if="matches.length" class="mt-3 flex flex-wrap gap-2" aria-label="Matching Games">
        <button v-for="row in matches" :key="row.token" type="button" :data-online-match="row.token"
                :aria-pressed="selected === row.token" class="focus-ring dashboard-action-button dashboard-action-button-secondary"
                @click="chooseMatch(row.token)">{{ row.title }}<span v-if="row.year"> · {{ row.year }}</span></button>
      </div>
      <div v-if="images.length" class="mt-3 flex flex-wrap gap-2" :aria-label="role + ' alternatives'">
        <button v-for="(image, index) in images" :key="image.token" type="button" :data-online-image="image.token"
                class="surface-subtle focus-ring rounded-lg p-2 text-left" @click="pick(image.token)">
          <img :src="imageSource(image)" :alt="role + ' alternative ' + (index + 1)" class="h-20 w-24 object-contain" @error="removeUnreadable(image.token)">
          <span class="mt-1 block text-xs">{{ image.credit }}</span>
        </button>
      </div>
      <p v-if="notice || busy" aria-live="polite" class="mt-2 text-sm text-support">{{ busy ? 'Looking up artwork…' : notice }}</p>
    </template>
  </section>
</template>

<script setup>
import { computed, inject, onBeforeUnmount, ref } from 'vue'
import { routeLocationKey } from 'vue-router'
import { catalogRequest } from '../library-catalog.js'
import { pluginDisplayName } from '../plugin-presentation.js'
import { artworkKeyRoute } from '../artwork-key-route.js'

const props = defineProps({
  embedded: Boolean, provider: { type: Object, required: true }, uuid: { type: String, required: true }, title: { type: String, required: true },
  role: { type: String, required: true }, revision: { type: Number, required: true }, mediaRevision: { type: String, required: true },
})
const displayName = computed(() => pluginDisplayName(props.provider))
const roleLabel = computed(() => ({ poster: 'portrait poster', hero: 'hero backdrop', logo: 'logo', icon: 'square icon' })[props.role] || 'artwork')
const route = inject(routeLocationKey, null)
const keyRoute = computed(() => artworkKeyRoute({
  return: 'media', game: props.uuid, role: props.role, artworkSource: props.embedded ? 'steamgriddb' : undefined,
  from: route?.query?.game === props.uuid ? 'game' : undefined,
}))
const emit = defineEmits(['pick', 'invalidate'])
const query = ref(props.title), matches = ref([]), images = ref([]), selected = ref(''), busy = ref(false), notice = ref('')
let sequence = 0
onBeforeUnmount(() => { ++sequence })
function clearSearch() {
  ++sequence
  matches.value = []
  images.value = []
  selected.value = ''
  busy.value = false
  notice.value = ''
  emit('invalidate')
}
function request(action, extra) {
  return catalogRequest({ action, uuid: props.uuid, role: props.role, provider: props.provider.id,
    revision: props.revision, media_revision: props.mediaRevision, ...extra })
}
async function search() {
  clearSearch()
  const seq = sequence
  busy.value = true
  try {
    const result = await request('media-search', { query: query.value.trim() })
    if (seq !== sequence) return
    matches.value = result.matches
    notice.value = matches.value.length ? 'Choose a matching game.' : 'No matching games. Try another title.'
  } catch (e) { if (seq === sequence) notice.value = e.message }
  finally { if (seq === sequence) busy.value = false }
}
async function chooseMatch(match) {
  const seq = ++sequence
  emit('invalidate')
  selected.value = match
  images.value = []
  busy.value = true
  try {
    const result = await request('media-choices', { match })
    if (seq !== sequence) return
    images.value = result.choices
    notice.value = images.value.length ? 'Choose an image to compare with your current artwork.' : 'No supported images for this role.'
  } catch (e) { if (seq === sequence) notice.value = e.message }
  finally { if (seq === sequence) busy.value = false }
}
function imageSource(image) {
  return ['image/png','image/jpeg','image/webp'].includes(image.mime_type) ? 'data:' + image.mime_type + ';base64,' + image.image : ''
}
function removeUnreadable(token) {
  if (!images.value.some(image => image.token === token)) return
  images.value = images.value.filter(image => image.token !== token)
  if (!images.value.length) notice.value = 'None of these artwork previews could be displayed.'
}
function pick(selection) {
  emit('pick', { choice: 'online', provider: props.provider.id, match: selected.value, selection })
}
</script>
