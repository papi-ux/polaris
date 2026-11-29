<template>
  <div class="set-review">
    <template v-if="!open">
      <p>Find missing portrait posters, hero backdrops, logos and icons for the games in this scope.</p>
      <button ref="opener" type="button" data-bulk-sets-open class="focus-ring dashboard-action-button dashboard-action-button-primary"
              :disabled="disabled || !games.length" @click="begin">Review Artwork Sets</button>
    </template>
    <template v-else>
      <h3 ref="heading" tabindex="-1" class="section-title">Review Artwork Sets</h3>
      <p>Review missing posters, backdrops, logos and icons from SteamGridDB. Choose an edition when titles match more than once.</p>
      <p role="status" aria-live="polite" data-bulk-sets-status>{{ progress }}</p>
      <button v-if="phase==='search' && pending.length" type="button" class="focus-ring mc-inline-link"
              :disabled="stopping" data-bulk-sets-stop @click="stopping=true">Stop After This Game</button>
      <details v-if="history.length">
        <summary class="focus-ring">Previous Results ({{ history.length }})</summary>
        <p v-for="r in history" :key="r.uuid">{{ r.name }} · {{ r.outcome }}</p>
      </details>
      <article v-for="r in round" :key="r.uuid" :data-bulk-set-game="r.uuid" class="set-game">
        <h4 class="font-semibold">{{ r.name }}</h4>
        <p v-if="r.saved.length" data-bulk-set-saved>Saved {{ r.saved.map(role => roleTitles[role]).join(', ') }}.</p>
        <p v-if="r.note" :role="r.state==='failed' ? 'alert' : undefined">{{ r.note }}</p>
        <template v-if="!settled(r) && r.state!=='reading'">
          <label v-if="r.matches.length">Game or Edition
            <select class="app-editor-input" data-bulk-set-edition :value="r.edition?.token || ''" :disabled="!!phase || r.state==='failed'"
                    @change="changeEdition(r, $event.target.value)">
              <option value="" disabled>Choose an Edition</option>
              <option v-for="(m,index) in r.matches" :key="m.token" :value="m.token">{{ m.title }}{{ m.year ? ' · ' + m.year : '' }}{{ duplicateLabel(r.matches,m) ? ' · Result ' + (index+1) : '' }}</option>
            </select>
          </label>
          <ArtworkSetRoles v-if="r.edition" :rows="r.roles" :edition="r.edition" :disabled="!!phase || r.state==='failed'"
                           @swap="(role, token) => swap(r, role, token)" @include="(role, value) => role.include = value" />
          <details v-if="r.state==='choose' || r.state==='failed' || r.state==='empty'">
            <summary class="focus-ring">Search a Different Title</summary>
            <form @submit.prevent="retry(r)">
              <label>Game or Edition <input v-model="r.query" class="app-editor-input" type="search" maxlength="160" :disabled="!!phase"></label>
              <button type="submit" class="focus-ring mc-inline-link" :disabled="!!phase || !r.query.trim()">Search Again</button>
            </form>
          </details>
          <div class="set-actions">
            <button v-if="r.state==='failed' || r.roles.some(role=>role.failed)" type="button" class="focus-ring mc-inline-link" :disabled="!!phase"
                    data-bulk-set-retry @click="retry(r)">Review This Game Again</button>
            <button type="button" class="focus-ring mc-inline-link" :disabled="!!phase" data-bulk-set-skip @click="skip(r)">Skip This Game</button>
          </div>
        </template>
      </article>
      <div class="set-actions">
        <button type="button" data-bulk-sets-apply class="focus-ring dashboard-action-button dashboard-action-button-primary"
                :disabled="!!phase || !selectionCount" @click="apply">Apply Selected Artwork</button>
        <button v-if="pending.length" type="button" data-bulk-sets-continue class="focus-ring dashboard-action-button"
                :disabled="!!phase || !canContinue" @click="more">Continue Review</button>
        <button type="button" class="focus-ring mc-inline-link" data-bulk-sets-close :disabled="phase==='save'" @click="close">Close Review</button>
      </div>
    </template>
  </div>
</template>

<script setup>
import { computed, nextTick, onBeforeUnmount, ref, watch } from 'vue'
import ArtworkSetRoles from './ArtworkSetRoles.vue'
import { artworkRoles, editionQuery, readEdition, readOriginal, roleTitles, selectedItems, setRequest } from '../artwork-set.js'
import { catalogRequest } from '../library-catalog.js'

const props=defineProps({games:{type:Array,required:true},access:{type:Object,required:true},disabled:Boolean})
const emit=defineEmits(['busy','open','applied'])
const open=ref(false), phase=ref(''), stopping=ref(false), pending=ref([]), round=ref([]), history=ref([])
const heading=ref(null), opener=ref(null)
let generation=0, tokens=0
const currentIds=computed(()=>new Set(props.games.map(g=>g.uuid)))
const settled=r=>['saved','skipped','protected','deferred'].includes(r.state)
const selected=r=>r.state==='review' ? selectedItems(r.roles) : []
const selectionCount=computed(()=>round.value.reduce((n,r)=>n+selected(r).length,0))
const progress=computed(()=>{
  const remaining=pending.value.length
  if(phase.value==='save')return 'Saving selected artwork…'
  if(phase.value==='search')return 'Checking '+round.value.at(-1)?.name+'…'
  const saved=history.value.filter(r=>r.wrote).length+round.value.filter(r=>r.saved.length).length
  return selectionCount.value+' images selected · '+remaining+' games waiting · '+saved+' games with saved artwork.'
})
// The host retains 256 review tokens. Leave room for four five-choice roles on
// every undecided edition and a full five-edition search on the next game.
const roleReserve=40, gameReserve=25+roleReserve, tokenBudget=240, originalBudget=24*1024*1024
function reserve(except) {
  return round.value.filter(r=>r!==except && r.state==='choose' && r.matches.length).length*roleReserve
}
function hasRoom() {
  const bytes=round.value.reduce((total,r)=>total+r.roles.reduce((n,a)=>n+(a.review?.src.length || 0),0),0)
  return round.value.length<15 && bytes<originalBudget && tokens+reserve()+gameReserve<=tokenBudget
}
// Continuing leaves unselected images and empty results as they are. An unresolved
// edition still needs an explicit choice or Skip, as does a failed save.
const canFinishRound=r=>settled(r) || r.state==='empty' || (r.state==='choose' && !r.matches.length)
  || (r.state==='review' && !selected(r).length && !r.roles.some(role=>role.failed))
const canContinue=computed(()=>round.value.every(canFinishRound) || (stopping.value && hasRoom()))
function fresh(game) {
  return {uuid:game.uuid,name:game.name,query:editionQuery(game),info:null,matches:[],edition:null,roles:[],saved:[],state:'reading',note:''}
}
function duplicateLabel(matches, match) {
  return matches.some(other=>other.token!==match.token && other.title===match.title && other.year===match.year)
}
const active=(r,run)=>run===generation && open.value && currentIds.value.has(r.uuid)
function request(r,run) {
  return async (action,values)=>{
    if(!active(r,run))throw Error('This game is no longer selected.')
    const allowance={'media-set-search':25,'media-choices':5,'media-preview':1}[action] || 0
    if(allowance && tokens+reserve(r)+allowance>tokenBudget)throw Error('This review is full. Apply or skip the other games, then review this game again.')
    // Reserve before the response. A failed response can still have issued tokens.
    tokens+=allowance
    const data=await setRequest(r.uuid,props.access.id,r.info,action,values)
    if(run===generation && allowance){
      const used=action==='media-set-search' ? data.matches.reduce((n,m)=>n+1+Object.keys(m.roles).length,0)
        : action==='media-choices' ? data.choices.length : 1
      tokens-=allowance-used
    }
    return data
  }
}
async function preview(r,match,run) {
  r.edition=match; r.roles=artworkRoles(r.info); r.state='reading'; r.note='Reading this edition’s artwork…'
  await readEdition(r.roles,match,request(r,run),()=>active(r,run))
  if(!active(r,run))return
  const count=r.roles.filter(role=>role.review).length
  const failed=r.roles.some(role=>role.failed)
  r.state=count?'review':failed?'failed':'empty'
  if(count)r.note=count+' of 4 roles have new artwork to review.'
  else r.note=failed?'Artwork could not be loaded. Review this game again to retry.':'No new images are available for this edition.'
}
async function read(r,run) {
  r.state='reading'; r.note='Checking saved artwork…'; r.roles=[]; r.matches=[]; r.edition=null
  try {
    const info=await catalogRequest({action:'media',uuid:r.uuid})
    if(!active(r,run))return
    r.info=info
    if(!info.provider_lookup)throw Error('Provider lookup is off for this game. Its artwork was kept.')
    const provider=info.online_providers.find(p=>p.id===props.access.id && p.digest===props.access.digest)
    if(!provider?.set_review || provider.configured!==true)throw Error('Artwork sets are unavailable for this game with the current source access or key.')
    if(artworkRoles(info).every(a=>a.kept)){r.state='protected';r.note='All four roles already have artwork. Kept as saved.';return}
    const data=await request(r,run)('media-set-search',{query:r.query.trim()})
    if(!active(r,run))return
    r.matches=data.matches
    const query=r.query.trim().normalize('NFC')
    const namesakes=r.matches.filter(m=>m.title.trim().normalize('NFC').toLowerCase()===query.toLowerCase())
    // A full five-result response may omit another edition. Never use similarity or list order.
    if(namesakes.length===1 && namesakes[0].title.normalize('NFC')===query && r.matches.length<5)await preview(r,namesakes[0],run)
    else {r.state='choose';r.note=r.matches.length?'Choose the matching game or edition.':'No matching game. Search a different title or skip this game.'}
  } catch(error) {if(active(r,run)){r.state='failed';r.note=error.message}}
}
async function work(mode,fn) {
  if(phase.value)return
  const run=generation
  phase.value=mode;emit('busy',true)
  try {await fn(run)}
  finally {if(run===generation){phase.value='';emit('busy',false)}}
}
async function more() {
  if(phase.value)return
  if(round.value.length && round.value.every(canFinishRound)){
    for(const r of round.value)if(r.state==='review')r.note='Kept the current artwork.'
    history.value.push(...round.value.filter(r=>r.state!=='deferred').map(r=>({uuid:r.uuid,name:r.name,wrote:!!r.saved.length,
      outcome:[r.saved.length?'Saved '+r.saved.map(role=>roleTitles[role]).join(', '):'',r.note].filter(Boolean).join('. ')})))
    round.value=[];tokens=0
  } else {
    round.value=round.value.filter(r=>r.state!=='deferred')
  }
  stopping.value=false
  await work('search',async run=>{
    while(pending.value.length && run===generation && !stopping.value && hasRoom()){
      const r=pending.value.shift()
      if(!currentIds.value.has(r.uuid))continue
      round.value.push(r)
      await read(round.value.at(-1),run)
    }
  })
}
async function begin() {
  if(props.disabled || open.value)return
  generation++; tokens=0; history.value=[];round.value=[]
  pending.value=[...new Map(props.games.map(g=>[g.uuid,g])).values()].map(fresh)
  open.value=true;emit('open',true)
  await nextTick(); heading.value?.focus()
  if(open.value)await more()
}
async function close() {
  generation++;phase.value='';open.value=false;round.value=[];pending.value=[];history.value=[]
  emit('busy',false);emit('open',false)
  await nextTick();opener.value?.focus()
}
watch(()=>JSON.stringify([props.games.map(g=>g.uuid),props.access.id,props.access.digest,props.access.revision]),()=>{if(open.value)close()})
onBeforeUnmount(()=>{generation++})
async function changeEdition(r,token) {
  const match=r.matches.find(m=>m.token===token)
  if(match)await work('preview',run=>preview(r,match,run))
}
async function swap(r,role,token) {
  if(!role.choices.some(c=>c.token===token))return
  await work('preview',async run=>{
    try {await readOriginal(role,token,r.edition,request(r,run),()=>active(r,run))}
    catch(error){if(active(r,run)){role.failed=true;role.note=error.message || 'The original image could not be displayed.'}}
  })
}
function release(r){r.roles=[];r.edition=null;r.matches=[];r.info=null}
function skip(r){r.state='skipped';r.note='Skipped.';release(r)}
async function retry(r) {
  if(tokens+reserve(r)+gameReserve>tokenBudget){
    pending.value.push({...fresh(r),query:r.query,saved:[...r.saved]});r.state='deferred';r.note='Queued for the next review.';release(r)
  } else await work('preview',run=>read(r,run))
}
async function apply() {
  await work('save',async run=>{
    let wrote=false
    for(const r of round.value){
      if(run!==generation)break
      const items=selected(r)
      if(!items.length || !active(r,run))continue
      try {
        const result=await request(r,run)('media-set-apply',{match:r.edition.token,items})
        const saved=result.saved || []
        wrote ||= saved.length>0
        if(!active(r,run))break
        r.saved=[...new Set([...r.saved,...saved])]
        if(!saved.length || result.errors?.length){
          r.state='failed'
          r.note=result.errors?.map(e=>roleTitles[e.role]+' · '+e.message).join(' ') || 'No artwork was saved. Review this game again.'
        } else if(r.roles.some(role=>role.failed)){
          r.state='failed';r.note='Some images could not be previewed. Review this game again to retry them.'
        } else {r.state='saved';r.note=''}
        release(r)
      } catch(error){if(active(r,run)){r.state='failed';r.note=error.message;release(r)}}
    }
    if(wrote)emit('applied')
  })
}
</script>

<style scoped>
.set-review,.set-game,.set-game label { display:grid; gap:.55rem; min-width:0 }
.set-game { border-top:1px solid var(--color-border,currentColor); padding-block:.8rem; overflow-wrap:anywhere }
.set-review button,.set-game select { max-width:100%; justify-self:start }
.set-actions { display:flex; flex-wrap:wrap; align-items:center; gap:.75rem }
@media (max-width:30rem) {
  [data-bulk-sets-open] { width:100%; justify-self:stretch }
}
</style>
