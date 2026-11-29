<template>
  <div class="artwork-review">
    <div class="media-comparison">
      <figure>
        <figcaption>Current Image</figcaption>
        <div class="media-picture" :class="'media-' + selected">
          <img v-if="currentImage" :src="currentImage" :alt="'Current ' + label">
          <span v-else>{{ asset ? 'Preview unavailable' : 'No saved image' }}</span>
        </div>
        <p class="text-sm text-support">{{ attribution }}</p>
        <p v-if="sourceLink(asset)" class="text-sm">
          <a class="focus-ring underline" :href="sourceLink(asset)" target="_blank" rel="noopener noreferrer">Image Source</a>
          <a v-if="licenseLink(asset)" class="focus-ring underline ml-2" :href="licenseLink(asset)" target="_blank" rel="noopener noreferrer">{{ asset.license_name }}</a>
        </p>
      </figure>
      <figure v-if="proposal" data-media-proposed>
        <figcaption>Proposed Image</figcaption>
        <div class="media-picture" :class="'media-' + selected">
          <img v-if="proposal.src" :src="proposal.src" :alt="'Proposed ' + label">
          <span v-else>No automatic image</span>
        </div>
        <p class="text-sm text-support">{{ proposal.label }}</p>
      </figure>
    </div>
    <p v-if="preparing || message" aria-live="polite" class="mt-3 text-sm text-support">{{ preparing ? 'Reading preview…' : message }}</p>
    <div v-if="proposal" class="mt-4 flex flex-wrap gap-2">
      <button type="button" class="focus-ring dashboard-action-button dashboard-action-button-primary" data-media-save :disabled="saving || preparing || stale" @click="emit('save')">{{ saving ? 'Saving…' : 'Save Artwork' }}</button>
      <button type="button" class="focus-ring dashboard-action-button dashboard-action-button-secondary" data-media-cancel :disabled="saving" @click="emit('cancel')">Cancel</button>
    </div>
  </div>
</template>
<script setup>
import { licenseLink, sourceLink } from '../game-artwork-attribution.js'
defineProps({ label:String, selected:String, currentImage:String, asset:Object, attribution:String, proposal:Object, preparing:Boolean, saving:Boolean, stale:Boolean, message:String })
const emit = defineEmits(['save','cancel'])
</script>
<style scoped>
.media-picture { display: grid; place-items: center; overflow: hidden; width: 100%; margin-bottom: .3rem; border-radius: .45rem; background: rgb(0 0 0 / .25); color: inherit; font-size: .8rem; }
.media-picture img { width: 100%; height: 100%; object-fit: contain; min-height: 0; }
.media-hero { aspect-ratio: 16/9; --preview-width: 32rem; }
.media-poster { aspect-ratio: 2/3; --preview-width: 12rem; }
.media-logo { aspect-ratio: 3/1; --preview-width: 36rem; }
.media-icon { aspect-ratio: 1; --preview-width: 18rem; }
.media-comparison { display: grid; grid-template-columns: repeat(auto-fit, minmax(min(100%, 13rem), 1fr)); gap: 1rem; margin: 1rem 0; }
.media-comparison .media-picture { max-width: var(--preview-width); }
.media-comparison figcaption { margin-bottom: .4rem; font-weight: 600; }
</style>
