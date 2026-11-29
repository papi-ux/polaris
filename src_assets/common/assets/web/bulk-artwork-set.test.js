import { mount, flushPromises } from '@vue/test-utils'
import { afterEach, expect, it, vi } from 'vitest'
import LibraryBulkArtwork from './components/LibraryBulkArtwork.vue'

const roles = ['poster', 'hero', 'logo', 'icon']
const games = ['Fixture edition one', 'Twin Shelf', 'Twin Shelf'].map((name, i) => ({
  name, uuid: '51a9d044-b001-48ed-9966-' + String(i + 1).padStart(12, '0'),
}))
const [first, twin, control] = games
const plugin = {id:'fixture-art', provider:'steamgriddb', name:'SteamGridDB', digest:'pack', installed:true, enabled:true, granted:true}
const reply = data => ({ok:data.status !== false, json:async () => ({status:true, ...data})})
let view
afterEach(() => { view?.unmount(); vi.unstubAllGlobals() })
const click = async (root, selector) => { await root.get(selector).trigger('click'); await flushPromises() }
const row = g => view.get('[data-bulk-set-game="' + g.uuid + '"]')
const role = (r, name) => r.get('[data-art-set-role="' + name + '"]')
const open = () => click(view, '[data-bulk-sets-open]')
const apply = () => click(view, '[data-bulk-sets-apply]')

async function setup({rows=games, ids=[first.uuid, twin.uuid], packages=[plugin], key=true}={}) {
  const calls=[], assets=new Map(), paused={}, state={grant:true,failUuid:'',lookupOff:new Set(),responses:new Map(),previewFailures:new Set()}
  assets.set(first.uuid, {logo:{source:'override',credit:'Player logo'}})
  const count = action => calls.filter(c => c.action === action)
  vi.stubGlobal('Image', class { async decode() {} })
  vi.stubGlobal('fetch', async (url, init={}) => {
    if (url === './api/config') return reply({has_steamgriddb_api_key:key})
    if (!init.body) return reply({packages,revision:7})
    const b=JSON.parse(init.body)
    calls.push(b)
    const g=rows.find(g=>g.uuid===b.uuid)
    if (b.action === 'media') return reply({revision:7, media_revision:'v'+Object.keys(assets.get(b.uuid)||{}).length,
      provider_lookup:state.grant && !state.lookupOff.has(b.uuid), assets:assets.get(b.uuid)||{}, online_providers:state.grant ? [{...plugin,configured:true,set_review:true}] : []})
    if (!state.grant) return reply({status:false,error:'Source access changed. Review again.'})
    if (b.action === 'media-set-search') {
      if (paused[b.uuid]) await paused[b.uuid]
      const names=state.responses.get(b.uuid) || (b.query==='Twin Shelf'?['Twin Shelf','Twin Shelf']:[b.query, 'Other edition'])
      return reply({matches:names.map((title,i)=>({title,year:2001+i,token:g.uuid+'-'+i,roles:Object.fromEntries(roles.map(role=>[role,g.uuid+'-'+i+'-'+role]))}))})
    }
    if (b.action === 'media-choices') return reply({choices:b.role==='icon'?[]:[1,2].map(n=>({token:b.match+'-'+n,credit:'Artist '+n}))})
    if (b.action === 'media-preview' && state.previewFailures.has(b.role))return reply({status:false,error:'The original is temporarily unavailable.'})
    if (b.action === 'media-preview') return reply({review:'r-'+b.selection,asset:{credit:'Credit '+b.selection},mime_type:'image/png',image:'YXJ0'})
    if (b.action === 'media-set-apply') {
      if (b.uuid===state.failUuid) return reply({status:false,error:'The provider image changed. Review again.'})
      const original=assets.get(b.uuid)||{}, saved=b.items.map(i=>i.role)
      if (b.media_revision!=='v'+Object.keys(original).length) return reply({status:false,error:'Artwork changed. Review again.'})
      expect(saved.every(role=>!original[role])).toBe(true)
      assets.set(b.uuid,{...original,...Object.fromEntries(saved.map(r=>[r,{source:'override'}]))})
      return reply({saved,errors:[],media_revision:'saved'})
    }
    throw Error('Unexpected action '+b.action)
  })
  view=mount(LibraryBulkArtwork,{attachTo:document.body,props:{games:rows,initialScope:'selected',selectedIds:ids,preferredSource:'steamgriddb'},
    global:{stubs:{RouterLink:true,ArtworkKeyEditor:true}}})
  await flushPromises()
  return {calls,count,assets,state,paused}
}

it('gates collection sets on the active configured package and leaves the legacy poster action available',async()=>{
  let h=await setup({packages:[]})
  expect(view.find('[data-bulk-review]').exists()).toBe(true)
  expect(view.find('[data-bulk-sets-open]').exists()).toBe(false)
  view.unmount();h=await setup({packages:[{...plugin,granted:false}]})
  expect(view.find('[data-bulk-sets-open]').exists()).toBe(false)
  view.unmount();h=await setup({key:false})
  expect(view.find('[data-bulk-sets-open]').exists()).toBe(false)
  view.unmount();h=await setup()
  expect(view.get('[data-bulk-sets-open]').text()).toBe('Review Artwork Sets')
  expect(view.get('[data-bulk-sets-open]').classes()).toContain('dashboard-action-button-primary')
  expect(view.get('[data-bulk-review]').classes()).toContain('dashboard-action-button-secondary')
  expect(view.text()).toContain('portrait posters, hero backdrops, logos and icons')
  expect(view.get('[data-bulk-source] option:checked').text()).toBe('SteamGridDB · Artwork Sets')
  expect(h.calls).toEqual([])
})
it('reviews exactly two selected UUIDs, resolves one exact title, waits for a namesake edition and saves only checked originals',async()=>{
  const h=await setup()
  await open()
  expect(h.count('media-set-search').map(b=>b.uuid)).toEqual([first.uuid,twin.uuid])
  expect(h.calls.some(b=>b.uuid===control.uuid)).toBe(false)
  expect(h.count('media-choices').filter(b=>b.uuid===twin.uuid)).toEqual([])
  expect(role(row(first),'logo').text()).toContain('Keep')
  expect(role(row(first),'icon').text()).toContain('No image')
  const pick=row(twin).get('[data-bulk-set-edition]')
  expect(pick.element.value).toBe('')
  await pick.setValue(twin.uuid+'-1');await flushPromises()
  const poster=role(row(first),'poster')
  await poster.get('[data-art-set-swap]').setValue(first.uuid+'-0-poster-2');await flushPromises()
  await role(row(first),'hero').get('input[type=checkbox]').setValue(false)
  await role(row(twin),'logo').get('input[type=checkbox]').setValue(false)
  expect(h.count('media-set-apply')).toHaveLength(0)
  await apply()
  expect(h.count('media-set-apply').map(b=>[b.uuid,b.match,b.items.map(i=>i.role)])).toEqual([
    [first.uuid,first.uuid+'-0',['poster']],[twin.uuid,twin.uuid+'-1',['poster','hero']]])
  expect(h.count('media-set-apply')[0].items[0].selection).toBe(first.uuid+'-0-poster-2')
  expect(h.assets.get(first.uuid).logo.credit).toBe('Player logo')
  expect(h.assets.has(control.uuid)).toBe(false)
  expect(row(first).text()).toContain('Saved Portrait Poster')
  expect(view.emitted('applied')).toHaveLength(1)
})
it('retains a partial collection result and requires a fresh preview and another decision after a failed save',async()=>{
  const h=await setup({ids:[first.uuid,control.uuid]})
  await open()
  await row(control).get('[data-bulk-set-edition]').setValue(control.uuid+'-0');await flushPromises()
  h.state.failUuid=control.uuid
  await apply()
  expect(row(control).text()).toContain('provider image changed')
  expect(h.assets.has(control.uuid)).toBe(false)
  h.state.failUuid=''
  h.assets.set(control.uuid,{hero:{source:'override'}})
  await click(row(control),'[data-bulk-set-retry]')
  await row(control).get('[data-bulk-set-edition]').setValue(control.uuid+'-0');await flushPromises()
  expect(role(row(control),'hero').text()).toContain('Keep')
  expect(h.count('media-set-apply')).toHaveLength(2)
  await apply()
  expect(h.count('media-set-apply').map(b=>b.uuid)).toEqual([first.uuid,control.uuid,control.uuid])
  expect(h.assets.get(control.uuid).hero.source).toBe('override')
})

it('finishes the current search on Stop, resumes once and cancels all staged work without a save',async()=>{
  const h=await setup()
  let release
  h.paused[first.uuid]=new Promise(resolve=>{release=resolve})
  await view.get('[data-bulk-sets-open]').trigger('click');await flushPromises()
  await click(view,'[data-bulk-sets-stop]');release();await flushPromises()
  expect(h.count('media-set-search').map(b=>b.uuid)).toEqual([first.uuid])
  await click(view,'[data-bulk-sets-continue]')
  expect(h.count('media-set-search').map(b=>b.uuid)).toEqual([first.uuid,twin.uuid])
  await click(view,'[data-bulk-sets-close]')
  expect(h.count('media-set-apply')).toHaveLength(0)
  expect(document.activeElement).toBe(view.get('[data-bulk-sets-open]').element)
})

it('preserves a deliberate Remove Artwork, handles revoked access at Apply, and keeps out-of-scope rows untouched',async()=>{
  const h=await setup()
  h.state.lookupOff.add(twin.uuid)
  await open()
  expect(row(twin).text()).toContain('Provider lookup is off')
  expect(h.count('media-set-search').map(b=>b.uuid)).toEqual([first.uuid])
  h.state.grant=false;await apply()
  expect(row(first).text()).toContain('Source access changed')
  await click(row(first),'[data-bulk-set-retry]')
  expect(h.count('media-set-search')).toHaveLength(1)
  expect(h.assets.get(first.uuid)).toEqual({logo:{source:'override',credit:'Player logo'}})
  expect(h.assets.has(control.uuid)).toBe(false)
  expect(view.emitted('applied')).toBeUndefined()
})

it('does not preselect a truncated list, case variants, or a match for a different ROM edition',async()=>{
  const rows=games.map((g,i)=>({...g,'catalog-source-id':'rom-folders','catalog-rom':{edition:'MiXed edition '+i}}))
  const h=await setup({rows,ids:rows.map(g=>g.uuid)})
  h.state.responses.set(first.uuid,['MiXed edition 0','unrelated A','B','C','D'])
  h.state.responses.set(twin.uuid,['MiXed edition 1','mixed edition 1'])
  h.state.responses.set(control.uuid,['other edition'])
  await open()
  expect(h.count('media-set-search').map(b=>b.query)).toEqual(rows.map(g=>g['catalog-rom'].edition))
  expect(h.count('media-choices')).toHaveLength(0)
  expect(view.findAll('[data-bulk-set-edition]').every(s=>s.element.value==='')).toBe(true)
  expect(view.get('[data-bulk-sets-apply]').element.disabled).toBe(true)
})

it('protects the first review in a large scope and continues until every chosen UUID has exactly one result',async()=>{
  const rows=Array.from({length:32},(_,i)=>({name:'Edition '+i,uuid:'09876453-a015-4aa3-bc70-'+String(i).padStart(12,'0')}))
  const h=await setup({rows,ids:rows.map(g=>g.uuid)})
  await open()
  const firstRound=h.count('media-set-search').length
  expect(firstRound).toBeGreaterThan(1);expect(firstRound).toBeLessThan(rows.length)
  expect(role(row(rows[0]),'poster').get('input').element.checked).toBe(true)
  expect(view.get('[data-bulk-sets-continue]').element.disabled).toBe(true)
  await click(row(rows[1]),'[data-bulk-set-skip]')
  for(let group=0;group<10;group++){
    await apply()
    if(!view.find('[data-bulk-sets-continue]').exists())break
    await click(view,'[data-bulk-sets-continue]')
  }
  expect(h.count('media-set-search').map(b=>b.uuid)).toEqual(rows.map(g=>g.uuid))
  expect(h.count('media-set-apply').map(b=>b.uuid)).toEqual(rows.filter((_,i)=>i!==1).map(g=>g.uuid))
  expect(h.assets.has(rows[1].uuid)).toBe(false)
})

it('drops staged reviews when the active collection selection changes during a request',async()=>{
  const h=await setup()
  let release
  h.paused[first.uuid]=new Promise(resolve=>{release=resolve})
  await view.get('[data-bulk-sets-open]').trigger('click');await flushPromises()
  await view.setProps({selectedIds:[control.uuid]})
  release();await flushPromises()
  expect(h.count('media-choices')).toHaveLength(0)
  expect(view.get('[data-bulk-sets-open]').exists()).toBe(true)
  expect(h.count('media-set-apply')).toHaveLength(0)
})

it('continues past a round of empty results and unchecked roles while a genuine edition choice stays pending',async()=>{
  const rows=Array.from({length:18},(_,i)=>({...first,name:'Entry '+i,uuid:first.uuid.slice(0,-3)+String(i).padStart(3,'0')}))
  const h=await setup({rows,ids:rows.map(g=>g.uuid)})
  for(const g of rows.slice(1,15))h.state.responses.set(g.uuid,[])
  await open()
  for(const box of row(rows[0]).findAll('input[type=checkbox]'))await box.setValue(false)
  expect(view.get('[data-bulk-sets-continue]').element.disabled).toBe(false)
  await click(view,'[data-bulk-sets-continue]')
  expect(h.count('media-set-search')).toHaveLength(18)
  expect(h.count('media-set-apply')).toHaveLength(0)
  expect(view.text()).toContain('Kept the current artwork.')
  await apply()
  expect(h.count('media-set-apply').map(b=>b.uuid)).toEqual(rows.slice(15).map(g=>g.uuid))
})

it('keeps a failed image read retryable after saving the other roles and never repeats the saved role',async()=>{
  const h=await setup({ids:[first.uuid]})
  h.state.previewFailures.add('poster')
  await open()
  expect(role(row(first),'poster').text()).toContain('temporarily unavailable')
  await apply()
  expect(h.count('media-set-apply').map(b=>b.items.map(i=>i.role))).toEqual([['hero']])
  expect(row(first).get('[data-bulk-set-retry]').exists()).toBe(true)
  h.state.previewFailures.clear()
  await click(row(first),'[data-bulk-set-retry]')
  expect(role(row(first),'hero').text()).toContain('Keep Current Image')
  await apply()
  expect(h.count('media-set-apply').map(b=>b.items.map(i=>i.role))).toEqual([['hero'],['poster']])
})
