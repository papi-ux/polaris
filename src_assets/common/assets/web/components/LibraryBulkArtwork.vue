<template>
  <section class="section-card bulk-art" aria-labelledby="bulk-art-title" data-bulk-artwork>
    <header><h2 id="bulk-art-title" ref="heading" class="section-title" tabindex="-1">Import Artwork &amp; Details</h2>
      <button type="button" class="mc-inline-link focus-ring" :disabled="busy === 'apply' || steamBusy" @click="close">Close</button>
    </header>
    <div class="bulk-inputs">
      <label>Games to Review
        <select v-model="scope" data-bulk-scope class="app-editor-input" :disabled="working" @change="changeScope">
          <option v-for="(label,id) in scopes" :key="id" :value="id">{{ label }} ({{ scopeGames(id).length }})</option>
        </select>
      </label>
      <label v-if="options.length">Artwork Source
        <select ref="sourceSelect" v-model="provider" class="app-editor-input" data-bulk-source :disabled="working" @change="changeSource">
          <option value="">Choose a Source</option>
          <option v-for="p in orderedOptions" :key="p.id" :value="p.id" :disabled="!p.ready && !p.setup">{{ p.name }} · {{ p.reason || (p.sets ? 'Artwork Sets' : supplies[p.id]) }}</option>
        </select>
      </label>
    </div>
    <p v-if="error" role="alert">{{ error }}</p>
    <p v-if="loaded && !options.some(p => p.ready)">Connect an artwork or game details source in the <RouterLink to="/plugins?filter=artwork&amp;from=artwork">Marketplace</RouterLink>.</p>
    <div v-if="selected?.setup">
      <button v-if="!keyOpen" type="button" class="mc-inline-link focus-ring" data-bulk-key @click="keyOpen=true">Set Up Artwork Key</button>
      <ArtworkKeyEditor v-if="keyOpen" @saved="keySaved" @cancel="keyOpen=false" />
    </div>
    <button v-if="loaded" class="mc-inline-link focus-ring" type="button" :disabled="working" @click="readSources">Refresh Sources</button>
    <template v-if="selected?.ready">
      <p v-if="provider === 'libretro-artwork'">Review the exact release for each game. This reads the selected systems’ Libretro databases and requests missing box art.</p>
      <p v-if="provider==='libretro-artwork'" class="text-support" data-bulk-pc-help>For a modern PC game, use
        <button v-if="options.some(p=>p.id==='wikimedia' && p.ready)" class="focus-ring mc-inline-link" type="button" :disabled="working" @click="switchSource('wikimedia')">Wikidata &amp; Wikimedia Commons</button><span v-else>Wikidata &amp; Wikimedia Commons</span>
        or <button v-if="options.some(p=>p.id==='es-de-library' && p.ready)" class="focus-ring mc-inline-link" type="button" :disabled="working" @click="switchSource('es-de-library')">an ES-DE gamelist</button><span v-else>an ES-DE gamelist</span>.
        <RouterLink v-if="!options.some(p=>['wikimedia','es-de-library'].includes(p.id) && p.ready)" to="/plugins?filter=artwork&amp;from=artwork">Find a PC Source</RouterLink>
      </p>
      <LaunchBoxFolder v-if="launchbox" :digest="selected.access.digest" :revision="selected.access.revision" :disabled="working"
                       @library="setLibrary" />
      <p v-if="provider === 'wikimedia'">Search Wikidata with each game’s title, then choose its entry to review details and licensed images.</p>
      <div v-if="provider === 'es-de-library'" class="bulk-inputs">
        <label>System Gamelist<input type="file" accept=".xml" class="focus-ring" data-bulk-gamelist :disabled="working" @change="openGamelist"></label>
        <label>System Media Folder (Optional)<input type="file" webkitdirectory multiple class="focus-ring" data-bulk-media :disabled="working" @change="openMedia"></label>
      </div>
      <p v-if="!pageGames.length">No games in this selection.</p>
      <div v-if="all.length > pageSize && provider!=='steamgriddb'" class="bulk-actions">
        <button type="button" class="mc-inline-link focus-ring" :disabled="working || page===0" @click="changePage(-1)">Previous Games</button>
        <span>{{ page*pageSize+1 }}–{{ Math.min(all.length,(page+1)*pageSize) }} of {{ all.length }} games</span>
        <button type="button" class="mc-inline-link focus-ring" :disabled="working || (page+1)*pageSize>=all.length" @click="changePage(1)">Next Games</button>
      </div>
      <BulkSteamGridArtwork v-if="provider==='steamgriddb'" :key="scope" :games="all" :access="selected.access" :sets-enabled="selected.sets"
                           @applied="emit('applied')" @busy="steamBusy=$event" />
      <template v-else>
        <div class="bulk-actions">
          <button v-if="!rows.length" class="dashboard-action-button dashboard-action-button-primary focus-ring" type="button" data-bulk-review :disabled="working || !pageGames.length || (local && !records.length) || (launchbox && !library)" @click="review">Review Matches</button>
          <button v-if="busy==='review' || busy==='apply'" type="button" class="mc-inline-link focus-ring" data-bulk-stop @click="stop">Stop After This Game</button>
          <button v-if="outstanding.length && !working && !roundWaiting" type="button" class="mc-inline-link focus-ring" data-bulk-retry @click="retry">{{ rows.some(r=>r.state==='Waiting') ? 'Continue Review' : 'Review Outstanding Games Again' }}</button>
        </div>
        <p role="status" aria-live="polite" data-bulk-status>{{ message }}</p>
        <p v-if="rows.length && remaining.length">Reviewed {{ rows.length - remaining.length }} of {{ rows.length }} games. {{ remaining.length }} still to review.</p>
        <article v-for="r in shownRows" :key="r.game.uuid" :data-bulk-game="r.game.uuid">
          <h3>{{ r.game.name }}</h3>
          <p v-if="r.edition && provider==='libretro-artwork'" class="text-support">{{ r.edition }}</p>
          <p>{{ r.state }}<span v-if="r.saved.length"> · Saved {{ r.saved.map(k=>names[k]).join(', ') }}</span></p>
          <p v-for="(notice,i) in r.notices" :key="i" class="text-support">{{ notice }}</p>
          <div v-if="r.status?.lookup && r.status.providers.some(p=>p.id===provider) && provider==='libretro-artwork' && !r.choices.length && r.state!=='Saved'" class="bulk-inputs">
            <p v-if="!r.status.libretro?.suggested" class="text-support">For modern PC games, <button type="button" class="focus-ring mc-inline-link" @click="sourceSelect?.focus()">choose Wikidata &amp; Wikimedia Commons or ES-DE under Artwork Source</button>.</p>
            <label>Game System<select v-model="r.system" data-bulk-system class="app-editor-input" :disabled="working"><option value="">Choose a System</option><option v-for="s in r.status.libretro?.systems" :key="s.id" :value="s.id">{{ s.name }}</option></select></label>
            <label>Exact Release Name<input v-model="r.edition" data-bulk-edition maxlength="240" class="app-editor-input" :disabled="working"></label>
            <button type="button" class="mc-inline-link focus-ring" data-bulk-recheck :disabled="working || !r.system || !r.edition.trim()" @click="reviewOne(r)">Review This Edition</button>
          </div>
          <div v-if="r.status?.lookup && !r.choices.length && r.state!=='Saved' && (local || launchbox || provider==='wikimedia')" class="bulk-inputs">
            <label>{{ launchbox ? 'LaunchBox Title or Edition' : local ? 'Find a Local Entry' : 'Wikidata Search Title' }}<input v-model="r.query" :disabled="working" class="app-editor-input" maxlength="120" data-bulk-query @keydown.enter.prevent="searchRow(r)"></label>
            <button class="focus-ring mc-inline-link" type="button" :disabled="working || !r.query.trim()" data-bulk-search-row @click="searchRow(r)">{{ launchbox ? 'Find in LaunchBox' : local ? 'Find in Gamelist' : 'Search Wikidata' }}</button>
          </div>
          <label v-if="r.matches.length && !r.choices.length && r.state!=='Saved'">Source Game for {{ r.game.name }}
            <select v-model="r.match" data-bulk-match class="app-editor-input" :disabled="working" @change="reviewOne(r)">
              <option value="">Choose a Match</option><option v-for="m in r.matches" :key="m.id" :value="m.id">{{ m.title }}{{ launchbox ? '' : ' · ' + (m.path || m.id) }}{{ m.detail ? ' · '+m.detail : '' }}</option>
            </select>
          </label>
          <template v-if="launchbox && r.variants && r.state !== 'Saved' && r.state !== 'Skipped'">
            <label v-for="(variants,role) in r.variants" :key="role">Choose {{ names[role] }} for {{ r.game.name }}
              <select v-model="r.picks[role]" class="app-editor-input" :data-launchbox-image="role" :disabled="working" @change="reviewOne(r)">
                <option value="">Skip This Image</option>
                <option v-for="image in variants" :key="image.path" :value="image.path">{{ image.title }}</option>
              </select>
            </label>
          </template>
          <button v-if="r.choices.length" type="button" class="mc-inline-link focus-ring" data-bulk-skip :disabled="working" @click="skip(r)">Skip This Game</button>
          <details v-if="r.choices.length">
            <summary class="focus-ring">{{ r.choices.length }} Proposed {{ r.choices.length===1 ? 'Item' : 'Items' }} for {{ r.game.name }}</summary>
            <div v-for="ch in r.choices" :key="ch.review" class="bulk-choice">
              <label><input v-model="ch.selected" type="checkbox" :data-bulk-choice="ch.field || ch.role" :disabled="working">
                {{ names[ch.field || ch.role] }}<span v-if="ch.field"> · {{ textValue(ch.value) }}</span></label>
              <img v-if="ch.src" :src="ch.src" :alt="r.game.name+' proposed '+names[ch.role]">
              <small>{{ ch.credit.credit }}
                <a v-if="sourceLink(ch.credit)" :href="sourceLink(ch.credit)" target="_blank" rel="noopener noreferrer">Source</a>
                <a v-if="licenseLink(ch.credit)" :href="licenseLink(ch.credit)" target="_blank" rel="noopener noreferrer">{{ ch.credit.license_name }}</a>
              </small>
            </div>
          </details>
        </article>
        <div v-if="rows.length" class="bulk-actions">
          <button type="button" data-bulk-apply class="dashboard-action-button dashboard-action-button-primary focus-ring" :disabled="working || !count" @click="apply">Apply Selected ({{ count }})</button>
          <button v-if="roundWaiting" type="button" class="dashboard-action-button focus-ring" data-bulk-continue :disabled="working" @click="continueRound">{{ count ? 'Apply Selected and Continue' : 'Continue Review' }}</button>
          <button type="button" class="mc-inline-link focus-ring" :disabled="working" @click="reset">Discard Review</button>
        </div>
      </template>
    </template>
  </section>
</template>
<script setup>
import { computed, onMounted, onBeforeUnmount, ref, shallowRef } from 'vue'
import LaunchBoxFolder from './LaunchBoxFolder.vue'
import ArtworkKeyEditor from './ArtworkKeyEditor.vue'
import BulkSteamGridArtwork from './BulkSteamGridArtwork.vue'
import { readConfigOrNull } from '../config-cache.js'
import { catalogRequest } from '../library-catalog.js'
import { sourceLink, licenseLink } from '../game-artwork-attribution.js'
import { indexMedia, parseGamelist } from '../local-gamelist.js'
import { bound, gameStatus, initialSource, localMatches, names, newRow, nextReviewRound, pageSize, roundSize, roundBytes, readChoices, scopedGames, sources, textValue } from '../library-bulk-artwork.js'
const props = defineProps({games:{type:Array,required:true}, lastImport:{type:Array,default:()=>[]}, visibleIds:{type:Array,default:()=>[]}, selectedIds:{type:Array,default:()=>[]}, preferredSource:String, initialScope:{type:String,default:'all'}})
const emit = defineEmits(['close','applied','scope-change'])
const scopes = {selected:'Selected Games',last:'Last Import',filtered:'Filtered Games',all:'All Games'}
const scope = ref(Object.hasOwn(scopes,props.initialScope) ? props.initialScope : 'all')
const sourceSelect=ref(null)
const provider = ref(''), options = ref([]), keyOpen = ref(false), loaded = ref(false), heading = ref(null)
const error = ref(''), message = ref(''), busy = ref(''), steamBusy = ref(false), page = ref(0)
const rows = ref([]), records = shallowRef([]), media = shallowRef(new Map())
const scopeGames = id => scopedGames(props.games,id,{last:props.lastImport,filtered:props.visibleIds,selected:props.selectedIds})
const all = computed(()=>scopeGames(scope.value)), pageGames = computed(()=>all.value.slice(page.value*pageSize,(page.value+1)*pageSize))
const shownRows = computed(()=>rows.value.slice(page.value*pageSize,(page.value+1)*pageSize))
const library = ref('')
const launchbox = computed(() => provider.value === 'launchbox-library')
function setLibrary(token) { reset(); library.value = token }
const supplies = {'launchbox-library':'Local Pictures and Game Details','libretro-artwork':'Exact Editions and Box Art','es-de-library':'Local Gamelist and Media',wikimedia:'Game Details and Licensed Images',steamgriddb:'Missing Posters'}
const orderedOptions = computed(()=>{
  const hasRom=all.value.some(g=>g['catalog-source-id']==='rom-folders' && g['catalog-rom']?.edition)
  const order=hasRom?['libretro-artwork','es-de-library','launchbox-library','wikimedia','steamgriddb']:['wikimedia','steamgriddb','launchbox-library','es-de-library','libretro-artwork']
  return [...options.value].sort((a,b)=>Number(b.ready)-Number(a.ready) || order.indexOf(a.id)-order.indexOf(b.id))
})
const selected = computed(()=>options.value.find(p=>p.id===provider.value)), local = computed(()=>provider.value==='es-de-library')
const count = computed(()=>rows.value.reduce((n,r)=>n+r.choices.filter(c=>c.selected).length,0))
const budgetReached=ref(false)
const remaining = computed(()=>rows.value.filter(r=>r.state==='Waiting'))
const roundWaiting = computed(()=>remaining.value.length>0 && (rows.value.length>roundSize || budgetReached.value))
const outstanding = computed(()=>rows.value.filter(r=>r.state==='Needs Review' || r.state==='Waiting'))
const working = computed(()=>!!busy.value || steamBusy.value)
let alive=true, generation=0, batch='', stopRequested=false, timer=null
function discardReceipts(list){
  const active=list.filter(r=>r.status && r.choices.length)
  for(const r of active) {
    Promise.resolve().then(()=>bound(r,r.provider,r.batch,'batch-release')).catch(()=>{})
  }
}
function expire(){
  if(working.value)return
  for(const r of rows.value)if(r.deadline && r.choices.length && Date.now()>=r.deadline){
    r.deadline=null;r.choices=[];r.state='Needs Review';r.notices=['This preview expired. Review this game again before applying.']
  }
}
function reset() { generation++; discardReceipts(rows.value); rows.value=[]; error.value=''; message.value=''; batch=''; stopRequested=false; budgetReached.value=false }
function changeScope() { page.value=0; reset(); emit('scope-change',scope.value) }
function changePage(by) { page.value+=by }
function switchSource(id){provider.value=id;changeSource()}
function changeSource() { setLibrary(''); keyOpen.value=false; records.value=[]; media.value=new Map() }
function close() { generation++; emit('close') }
function stop() { stopRequested=true; message.value='Finishing the current game…' }
onBeforeUnmount(()=>{alive=false;generation++;clearInterval(timer);discardReceipts(rows.value)})
async function readSources() {
  busy.value='sources'; error.value=''
  try {
    const [catalog,config] = await Promise.all([catalogRequest(), fetch('./api/config',{credentials:'include'}).then(readConfigOrNull).catch(()=>null)])
    if (!alive) return
    options.value=sources(catalog.packages,config?.has_steamgriddb_api_key,catalog.revision)
    const next=initialSource(options.value,provider.value || props.preferredSource)
    if(provider.value!==next && rows.value.length)reset()
    provider.value=next
  } catch (e) {if(alive) error.value=e.message}
  finally {if(alive){busy.value='';loaded.value=true}}
}
async function keySaved() { keyOpen.value=false; await readSources() }
onMounted(()=>{heading.value?.focus();readSources();timer=setInterval(expire,1500)})
async function openGamelist(event) {
  reset(); records.value=[]
  const f=event.target.files?.[0]; if (!f) return
  busy.value='file'
  try {
    if(f.size>4*1024*1024) throw new Error('Choose a gamelist.xml up to 4 MiB.')
    const parsed=parseGamelist(await f.text()); if(alive){records.value=parsed;message.value=parsed.length+' local records.'}
  } catch(e){ if(alive) error.value=e.message }
  finally {if(alive)busy.value=''}
}
function openMedia(event){reset();try{media.value=indexMedia(event.target.files || [])}catch(e){media.value=new Map();error.value=e.message}}
async function prepare(r,current) {
  r.state='Checking';r.notices=[];r.choices=[];r.capacityBlocked=false;r.deadline=null;r.mediaFailed=false;r.provider=provider.value;r.batch=batch
  try {
    const status=await gameStatus(r.game.uuid);if(!current())return
    r.status=status
    if(!status.lookup || !status.providers.some(p=>p.id===provider.value))throw new Error('Source access or lookup is off. Saved artwork and removals were kept.')
    let record
    if(provider.value==='libretro-artwork'){
      const suggested=status.libretro?.suggested
      if(!r.system && suggested){r.system=suggested.system;r.edition=suggested.edition}
      if(!r.system){r.state='Choose a System and Edition';return}
      record=await bound(r,provider.value,batch,'record',{system:r.system,edition:r.edition.trim()})
    }else if(local.value){
      if(!r.localSearch)r.matches=localMatches(r.game,records.value).map(m=>({...m,id:String(m.index)}))
      record=r.matches.find(m=>m.id===r.match) || (!r.localSearch && r.matches.length===1 ? r.matches[0] : null)
      if(!record){r.state=r.matches.length ? 'Choose a Match' : 'No Matching Local Entry';return}
    }else{
      if(!r.match || !r.search){
        const res=await bound(r,provider.value,batch,'search',{query:r.query,...(launchbox.value ? {library:library.value} : {})})
        if(!current())return
        r.matches=res.matches;r.search=res.search
        if(res.more)r.notices.push('Showing the first 40 matches. Refine the title or edition.')
        if(launchbox.value && !r.match && r.matches.length===1 && r.matches[0].title===r.query)r.match=r.matches[0].id
        if(!r.matches.some(m=>m.id===r.match)){r.match='';r.state=r.matches.length?'Choose a Match':launchbox.value?'No Matching LaunchBox Entry':'No Matching Wikidata Entry';return}
      }
      record=await bound(r,provider.value,batch,'record',{item:r.match,search:r.search})
    }
    if(current()) await readChoices(r,provider.value,batch,record,media.value,current)
  }catch(e){if(current()){if(provider.value==='wikimedia' || launchbox.value)r.search='';r.capacityBlocked=e.message.includes('review is full');r.state='Needs Review';r.notices.push(e.message)}}
}
async function walk(list,mode,visit){
  if(working.value)return
  const id=++generation,current=()=>alive && id===generation
  busy.value=mode;stopRequested=false
  try{
    for(const [i,r] of list.entries()){
      if(!current() || stopRequested)break
      message.value=(mode==='apply'?'Saving ':'Reviewing ')+(i+1)+' of '+list.length+' · '+r.game.name
      await visit(r,current)
      if(mode==='review' && current()){
        const footprint=rows.value.reduce((n,row)=>n+row.choices.reduce((m,c)=>m+(c.image?.length || 0)*.75,0),0)
        if(footprint>=roundBytes || r.capacityBlocked){budgetReached.value=true;break}
      }
    }
  }finally{if(current()){busy.value='';message.value=stopRequested?'Stopped. Completed games are shown below.': mode==='apply'?'Save finished. Each game shows its result.':'Review finished. Choose which items to save.'}}
}
function review(){
  if(working.value || !pageGames.value.length)return
  reset();batch=crypto.randomUUID();rows.value=all.value.map(newRow)
  return walk(nextReviewRound(rows.value,provider.value),'review',prepare)
}
function reviewOne(r){return walk([r],'review',prepare)}
function searchRow(r){
  if(working.value || !r.query.trim())return
  r.match='';r.search='';r.notices=[];r.picks={};r.variants=null
  if(!local.value)return reviewOne(r)
  const needle=r.query.trim().toLowerCase()
  r.localSearch=true
  r.matches=records.value.filter(m=>(m.title+' '+m.path).toLowerCase().includes(needle)).slice(0,40).map(m=>({...m,id:String(m.index)}))
  r.state=r.matches.length?'Choose a Match':'No Matching Local Entry'
  if(r.matches.length===40)r.notices=['Showing the first 40 matches. Refine the title to narrow the list.']
}
function retry(){const waiting=outstanding.value.filter(r=>r.state==='Waiting')
  return walk(nextReviewRound(waiting.length ? waiting : outstanding.value,provider.value),'review',prepare)}
async function continueRound(){
  if(working.value)return
  await apply()
  if(!alive || stopRequested)return
  const first=remaining.value[0]
  if(first){page.value=Math.floor(rows.value.indexOf(first)/pageSize);await retry()}
}
function skip(r){discardReceipts([r]);r.choices=[];r.state='Skipped'}
async function apply(){
  expire()
  let changed=false
  for(const row of rows.value) if(row.choices.length && !row.choices.some(c=>c.selected)) skip(row)
  await walk(rows.value.filter(r=>r.choices.some(c=>c.selected)),'apply',async(r,current)=>{
    const selected=r.choices.filter(c=>c.selected)
    try{
      const result=await bound(r,provider.value,batch,'batch-apply',{reviews:selected.map(c=>c.review)})
      changed ||= !!(result.fields.length || result.roles.length)
      if(!current())return
      const saved=[...result.fields,...result.roles]
      r.saved.push(...saved);r.choices=r.choices.filter(c=>!saved.includes(c.field||c.role))
      const fresh=await gameStatus(r.game.uuid);if(!current())return
      for(const ch of selected){
        if(ch.field && saved.includes(ch.field) && JSON.stringify(fresh.fields[ch.field])!==JSON.stringify(ch.value))throw new Error('A saved field differs from its preview. Review this game again.')
        if(ch.role && saved.includes(ch.role) && (!fresh.filled_roles.includes(ch.role) ||
          (ch.credit.image_digest && fresh.role_digests?.[ch.role]!==ch.credit.image_digest)))throw new Error('The saved image could not be verified. Review this game again.')
      }
      r.notices=[...(r.mediaFailed ? r.notices : []),...result.errors.map(e=>e.message)]
      r.state=r.notices.length || r.capacityBlocked?'Needs Review':'Saved'
      if(r.capacityBlocked)r.notices.push('Review the remaining images after saving this round.')
      r.choices=[]
    }catch(e){if(current()){r.choices=[];r.notices=[e.message];r.state='Needs Review'}}
  })
  if(changed && alive)emit('applied')
}
</script>
<style scoped>
.bulk-art {display:grid;gap:1rem;min-width:0;overflow-wrap:anywhere}
header,.bulk-actions {display:flex;align-items:center;justify-content:space-between;gap:.75rem;flex-wrap:wrap}
.bulk-inputs {display:grid;grid-template-columns:repeat(auto-fit,minmax(min(100%,15rem),1fr));align-items:end;gap:.8rem}
.bulk-art label {display:grid;gap:.3rem;min-width:0}
.bulk-art input,.bulk-art select {min-width:0;max-width:100%}
.bulk-art button {justify-self:start}
.bulk-art article {border-block-start:1px solid var(--color-border,currentColor);padding-block-start:.85rem;display:grid;gap:.4rem;min-width:0}
.bulk-art h3 {font-weight:650}.bulk-art summary {cursor:pointer}.bulk-choice {display:grid;gap:.25rem;margin-block:.7rem}
.bulk-choice label {display:flex;align-items:baseline;gap:.5rem}.bulk-choice img {max-height:8rem;max-width:100%;object-fit:contain}
.bulk-art a {text-decoration:underline;color:var(--color-ice,currentColor)}
</style>
