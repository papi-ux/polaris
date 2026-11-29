<template>
  <div class="grid gap-3" data-bulk-steamgrid>
    <BulkArtworkSets v-if="setsEnabled" :games="games" :access="access" :disabled="starting || applying || searching"
                     @open="setsOpen=$event" @busy="emit('busy',$event)" @applied="emit('applied')" />
    <template v-if="!setsOpen">
    <p v-if="!setsEnabled">SteamGridDB searches for missing posters for these games. Review the matches and choose which posters to save.</p>
    <button type="button" class="focus-ring dashboard-action-button justify-self-start" :class="{'dashboard-action-button-secondary':setsEnabled}"
            data-bulk-review :disabled="!games.length || starting || applying || searching" @click="start">Review Missing Posters</button>
    <button v-if="own && searching" type="button" class="focus-ring mc-inline-link" data-bulk-stop @click="stop">Stop Search</button>
    <p v-if="error" role="alert">{{ error }}</p>
    <p role="status">{{ status }}</p>
    <p v-for="(part,index) in completed" :key="index">{{ part }}</p>
    <button v-if="remaining.length && !searching && !starting" type="button" class="focus-ring mc-inline-link" data-bulk-continue :disabled="applying" @click="nextGroup">Apply Selected and Continue</button>
    <article v-for="r in visible" :key="r.uuid" :data-bulk-game="r.uuid">
      <h4>{{ r.name }}</h4>
      <p v-if="r.note">{{ r.note }}</p>
      <template v-if="r.outcome === 'proposed' && !r.applied">
        <button type="button" class="focus-ring mc-inline-link" :disabled="applying || r.postersLoading" @click="open(r)">Preview Posters</button>
        <fieldset v-if="r.posters.length" :disabled="applying">
          <legend>{{ r.name }} Posters</legend>
          <label v-for="(p,i) in r.posters" :key="p.token">
            <input v-model="r.chosenIndex" type="radio" :name="'poster-'+r.uuid" :value="i">
            <img :src="p.preview" :alt="r.name + ' poster ' + (i+1)" width="72">
          </label>
          <label><input v-model="r.keep" type="checkbox" data-bulk-choice="poster"> Apply This Poster</label>
        </fieldset>
      </template>
      <p v-if="r.applied">Poster saved.</p>
      <p v-if="r.postersError || r.applyError" role="alert">{{ r.postersError || r.applyError }}</p>
    </article>
    <button v-if="own && visible.length" type="button" data-bulk-apply class="focus-ring dashboard-action-button dashboard-action-button-primary" :disabled="searching || applying || !chosen" @click="apply">Apply Selected ({{ chosen }})</button>
    </template>
  </div>
</template>
<script setup>
import { computed, ref } from 'vue'
import { useCoverSweep } from '../composables/useCoverSweep.js'
import BulkArtworkSets from './BulkArtworkSets.vue'
const props = defineProps({games:{type:Array,required:true},access:{type:Object,required:true},setsEnabled:Boolean})
const setsOpen = ref(false)
const emit = defineEmits(['applied','busy'])
const api = useCoverSweep()
const {sweep, rows, starting, applying, error, nothingToDo} = api
const run = ref(''), viewed = ref(new Set()), remaining=ref([]),completed=ref([])
const own = computed(() => !!run.value && run.value === sweep.value?.id)
const ids = computed(() => new Set(props.games.map(g => g.uuid)))
const visible = computed(() => own.value ? rows.value.filter(r => ids.value.has(r.uuid)) : [])
const searching = computed(() => own.value && sweep.value?.state === 'searching')
const chosen = computed(() => visible.value.filter(r => viewed.value.has(r.uuid) && r.keep && !r.applied && r.outcome === 'proposed').length)
const status = computed(() => searching.value ? 'Searching for missing posters…' : nothingToDo.value ? 'These games have no missing posters.' : own.value ? visible.value.length + ' games checked.' : '')
async function start() {
  remaining.value=[]; completed.value=[]
  await search([...ids.value])
}
async function search(scopeIds) {
  run.value = ''; viewed.value = new Set(); emit('busy',true)
  try {
    await api.start({uuids:scopeIds,access:props.access})
    if(!error.value)remaining.value=scopeIds.slice(500)
    if (!error.value && !nothingToDo.value) run.value = sweep.value?.id || ''
  } finally { emit('busy',false) }
}
async function nextGroup() {
  if(chosen.value)await apply()
  if(error.value || visible.value.some(r=>r.keep && r.applyError))return
  const done=visible.value.filter(r=>r.applied).length
  completed.value.push(done+' posters saved from the previous group.')
  await search(remaining.value)
}
async function open(row) {
  await api.loadPosters(row,{force:true,runId:run.value})
  if (row.posters.length) viewed.value.add(row.uuid)
}
async function stop() { if (own.value && searching.value) await api.stop() }
async function apply() {
  if (!own.value || !chosen.value) return
  for (const r of rows.value) if (!ids.value.has(r.uuid) || !viewed.value.has(r.uuid)) r.keep = false
  emit('busy',true)
  try {
    await api.apply(undefined,{runId:run.value,isCurrent:() => own.value,reviewedOnly:true})
    if (api.applied.value) emit('applied')
  } finally { emit('busy',false) }
}
</script>
