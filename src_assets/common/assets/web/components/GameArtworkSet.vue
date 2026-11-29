<template>
  <section class="art-set" aria-label="Artwork Set">
    <template v-if="!open">
      <form class="art-set-actions" @submit.prevent="begin">
        <label>Game or Edition
          <input v-model="query" data-art-set-query type="search" maxlength="160" class="app-editor-input" :disabled="disabled">
        </label>
        <button ref="opener" type="submit" class="focus-ring dashboard-action-button dashboard-action-button-primary"
                data-art-set-open :disabled="disabled || !query.trim()">Find Artwork Set</button>
      </form>
    </template>
    <template v-else>
      <h3 ref="heading" class="section-title" tabindex="-1">Review Artwork Set</h3>
      <p class="text-sm text-support">Choose the matching game or edition.</p>
      <form class="art-set-actions" @submit.prevent="search">
        <label>Game or Edition
          <input v-model="query" data-art-set-query type="search" maxlength="160" class="app-editor-input" :disabled="saving" @input="clear">
        </label>
        <button type="submit" data-art-set-search class="focus-ring dashboard-action-button dashboard-action-button-secondary"
                :disabled="saving || searching || !query.trim()">Search {{ name }}</button>
      </form>
      <div v-if="matches.length" aria-label="Matching Games" class="art-set-actions">
        <button v-for="game in matches" :key="game.token" type="button" :data-art-set-match="game.token"
                :aria-pressed="edition?.token === game.token" :disabled="saving"
                class="focus-ring dashboard-action-button dashboard-action-button-secondary" @click="choose(game)">
          {{ game.title }}<span v-if="game.year"> · {{ game.year }}</span>
        </button>
      </div>
      <ArtworkSetRoles v-if="edition" :rows="rows" :edition="edition" :current-images="currentImages" :disabled="loading || saving"
                      @swap="swap" @include="(row, value) => row.include = value" />
      <p role="status" aria-live="polite" data-art-set-status>{{ status }}</p>
      <div class="art-set-actions">
        <button v-if="edition" type="button" data-art-set-apply class="focus-ring dashboard-action-button dashboard-action-button-primary"
                :disabled="disabled || busy || needsReview || !selected.length" @click="apply">{{ saving ? 'Saving…' : 'Apply Selected Artwork' }}</button>
        <button v-if="needsReview" type="button" class="focus-ring mc-inline-link" data-art-set-reload @click="emit('reload')">Reload Saved Artwork</button>
        <button type="button" data-art-set-cancel class="focus-ring dashboard-action-button dashboard-action-button-secondary"
                :disabled="saving" @click="close">Cancel</button>
      </div>
    </template>
  </section>
</template>

<script setup>
import { computed, nextTick, onBeforeUnmount, ref } from 'vue'
import ArtworkSetRoles from './ArtworkSetRoles.vue'
import { artworkRoles, editionQuery, readEdition, readOriginal, selectedItems, setRequest } from '../artwork-set.js'
import { pluginDisplayName } from '../plugin-presentation.js'

const props = defineProps({
  app:{type:Object,required:true}, provider:{type:Object,required:true}, info:{type:Object,required:true},
  currentImages:{type:Object,required:true}, disabled:Boolean,
})
const emit=defineEmits(['working','saving','saved','reload'])
const name=computed(()=>pluginDisplayName(props.provider))
const defaultTitle=editionQuery(props.app)
const open=ref(false), query=ref(defaultTitle), edition=ref(null), matches=ref([]), rows=ref([])
const searching=ref(false), loading=ref(false), saving=ref(false), needsReview=ref(false), status=ref('')
const heading=ref(null), opener=ref(null)
const selected=computed(()=>selectedItems(rows.value))
const busy=computed(()=>saving.value || loading.value || searching.value || rows.value.some(row=>row.busy))
let generation=0
function clear() {
  ++generation
  edition.value=null; matches.value=[]; rows.value=[]; status.value=''
  needsReview.value=false; searching.value=false; loading.value=false
}
async function begin() {
  clear()
  open.value=true; emit('working',true)
  await nextTick(); heading.value?.focus()
  if(open.value) await search()
}
async function close() {
  clear(); open.value=false; emit('working',false)
  await nextTick(); opener.value?.focus()
}
onBeforeUnmount(()=>{++generation;emit('working',false);emit('saving',false)})
function request(action, values) {
  return setRequest(props.app.uuid,props.provider.id,props.info,action,values)
}
async function search() {
  if (!query.value.trim() || saving.value) return
  clear(); const seq=generation; searching.value=true; status.value='Searching for a matching game…'
  try {
    const result=await request('media-set-search',{query:query.value.trim()})
    if (seq!==generation) return
    matches.value=result.matches
    status.value=matches.value.length?'Choose a matching game or edition.':'No matching game. Try another title.'
  } catch(e) { if(seq===generation) status.value=e.message }
  finally { if(seq===generation) searching.value=false }
}
async function choose(game) {
  const seq=++generation
  searching.value=false; loading.value=true; needsReview.value=false
  edition.value=game; status.value='Checking this edition’s artwork…'
  rows.value=artworkRoles(props.info)
  await readEdition(rows.value,game,request,()=>seq===generation)
  if(seq===generation) {
    loading.value=false
    const count=rows.value.filter(row=>row.review).length
    status.value=count ? count+' of 4 roles have a new image to review.' : 'No new images to apply.'
  }
}
async function swap(row, token) {
  if(busy.value || !row.choices.some(c=>c.token===token))return
  const seq=generation; row.busy=true
  try { await readOriginal(row,token,edition.value,request,()=>seq===generation) }
  catch(e){if(seq===generation)row.note=e.message || 'The original image could not be displayed.'}
  finally{if(seq===generation)row.busy=false}
}
async function apply() {
  if(props.disabled || busy.value || needsReview.value || !selected.value.length)return
  const seq=generation
  const items=selected.value
  saving.value=true; emit('saving',true); status.value='Saving selected artwork…'
  try {
    const result=await request('media-set-apply',{match:edition.value.token,items})
    if(seq!==generation)return
    const saved=result.saved || []
    if(!saved.length)throw new Error('The host could not save the selected artwork. Review the images again.')
    emit('working',false)
    emit('saved',{uuid:props.app.uuid,roles:saved,role:saved.includes('poster')?'poster':saved[0],revision:result.media_revision,
      errors:result.errors || []})
  } catch(e) {if(seq===generation){needsReview.value=true;status.value=e.message}}
  finally {if(seq===generation){saving.value=false;emit('saving',false)}}
}
</script>

<style scoped>
.art-set { display:grid; gap:.7rem; min-width:0 }
.art-set-actions { display:flex; flex-wrap:wrap; align-items:end; gap:.6rem }
.art-set label { display:grid; gap:.3rem; min-width:0 }
.art-set label:has(input[type=checkbox]) { display:flex; align-items:center; gap:.5rem }
</style>
