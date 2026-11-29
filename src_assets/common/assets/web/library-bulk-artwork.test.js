import { webcrypto } from 'node:crypto'
import { mount, flushPromises } from '@vue/test-utils'
import { afterEach, beforeEach, expect, it, vi } from 'vitest'
import Bulk from './components/LibraryBulkArtwork.vue'
import { initialSource, scopedGames, sources, localMatches, newRow, nextReviewRound } from './library-bulk-artwork.js'

let wrapper
const id='libretro-artwork', credit={credit:'Libretro Database · CC BY-SA 4.0'}
const scope={name:'Libretro Artwork & Metadata',id,installed:true,enabled:true,granted:true}
const saved=Array.from({length:25},(_,i)=>({uuid:'12345678-1234-4612-b312-'+String(i+1).padStart(12,'0'), name:i<2?'Tide of Io':'Library Game '+i,
  'catalog-rom':{system:'snes',edition:(i<2?'Tide of Io':'Game '+i)+(i===1?' (Europe)':' (USA)')},'catalog-source-id':'rom-folders'}))
const ok = obj => ({ok:true,json:async()=>({status:true,...obj})})
const fail = msg => ({ok:false,json:async()=>({status:false,error:msg})})
beforeEach(()=>vi.stubGlobal('crypto',webcrypto))
afterEach(()=>{wrapper?.unmount();vi.unstubAllGlobals()})
const click=async key=>{await wrapper.get('['+key+']').trigger('click');await flushPromises()}
function mountBulk(props={}){
  wrapper=mount(Bulk,{props:{games:saved,initialScope:'all',...props},global:{stubs:{RouterLink:{template:'<a><slot/></a>'},ArtworkKeyEditor:true}}})
  return flushPromises()
}
function host(options={}) {
  const games=options.games || saved
  const calls=[], fields=new Map(), rowRev=new Map(), filled=new Set(), packages=options.packages || [scope]
  const state={grant:true, pause:null, once:false,failed:new Set()}
  vi.stubGlobal('Image',class {decode(){return Promise.resolve()}})
  vi.stubGlobal('fetch',vi.fn(async (path,opt={})=>{
    if(path==='./api/config')return ok({has_steamgriddb_api_key:!!options.key})
    if(path==='./api/covers/sweep'){
      const b=JSON.parse(opt.body);calls.push({action:'sweep',...b});return ok({nothing_to_do:true})
    }
    expect(path).toBe('./api/library/catalog')
    if(!opt.body)return ok({packages,revision:1})
    const b=JSON.parse(opt.body),i=games.findIndex(g=>g.uuid===b.uuid),g=games[i]
    calls.push(b)
    if(b.action==='art-import-status')return ok({providers:state.grant?packages.filter(p=>p.granted).map(p=>({...p,digest:'test-pin'})):[],
      lookup:i!==5,revision:state.grant?1:2,row_revision:rowRev.get(b.uuid)||'original',media_revision:'media',
      fields:{...fields.get(b.uuid),...(i===2?{region:'Player Shelf'}:{})},protected_roles:i===4?['poster']:[],filled_roles:filled.has(b.uuid)?['poster']:[],
      libretro:{systems:[{id:'snes',name:'SNES'}],suggested:g['catalog-rom']}})
    if(b.action==='art-import-batch-release')return ok({})
    if(!state.grant)return fail('Access is off.')
    if(b.action==='art-import-search')return ok({search:'search-'+i,matches:[{id:'Q978',title:g.name,detail:'first edition'},{id:'Q979',title:g.name,detail:'second edition'}]})
    if(b.action==='art-import-record'){
      if(state.pause && !state.once){state.once=true;await state.pause}
      if(i===14 || state.failed.has(i))return fail('No exact edition was found.')
      return ok({record:'record'+i,images:[{role:'poster'}]})
    }
    if(b.action==='art-import-batch-fields')return ok({choices:['developer','region'].filter(key=>!(fields.get(b.uuid)||{})[key] && (key!=='region'||i!==2)).map(key=>({field:key,value:key==='developer'?'coAST '+i:i===1?'Europe':'USA',review:i+'-'+key,credit}))})
    if(b.action==='art-import-preview')return i===12? fail('No box art for this edition.') : ok({role:'poster',review:i+'-poster',mime_type:'image/png',image:'eA==',credit:{credit:'Original Box Art'}})
    if(b.action==='art-import-batch-apply'){
      if(b.row_revision!==(rowRev.get(b.uuid)||'original'))return fail('Game changed. Review again.')
      const picks=b.reviews.map(t=>t.split('-')[1]),sf=picks.filter(k=>k!=='poster')
      fields.set(b.uuid,{...fields.get(b.uuid),...Object.fromEntries(sf.map(k=>[k,k==='developer'?'coAST '+i:i===1?'Europe':'USA']))})
      if(picks.includes('poster'))filled.add(b.uuid)
      rowRev.set(b.uuid,'saved')
      return ok({fields:sf,roles:picks.filter(k=>k==='poster'),errors:[]})
    }
    throw Error(b.action)
  }))
  return {calls,fields,rowRev,state,filled}
}
it('checks interleaved system databases in one pass per system without changing visible order',()=>{
  const systems=['dos','snes','genesis','atari2600','amiga']
  const rows=saved.map((g,i)=>newRow({...g,'catalog-rom':{...g['catalog-rom'],system:systems[i%5]}}))
  const order=rows.map(r=>r.game.uuid)
  const work=nextReviewRound(rows,id).map(r=>r.game['catalog-rom'].system)
  expect(work.filter((s,i)=>i===0 || s!==work[i-1])).toEqual(systems)
  expect(rows.map(r=>r.game.uuid)).toEqual(order)
  expect(nextReviewRound(rows,'wikimedia')).toEqual(rows)
})
it('retains the whole 25-game review and choices across pages; skips and retries without duplicate writes',async()=>{
  const h=host();await mountBulk()
  expect(wrapper.get('[data-bulk-source]').element.value).toBe(id);expect(h.calls).toEqual([])
  await click('data-bulk-review')
  expect(h.calls.filter(a=>a.action==='art-import-status')).toHaveLength(25)
  expect(h.calls.filter(a=>a.action==='art-import-record')).toHaveLength(24)
  expect(h.fields.size).toBe(0)
  const row=i=>wrapper.get('[data-bulk-game="'+saved[i].uuid+'"]')
  expect(row(0).text()).toContain('Tide of Io (USA)');expect(row(1).text()).toContain('Tide of Io (Europe)')
  expect(row(2).find('[data-bulk-choice=region]').exists()).toBe(false)
  expect(row(4).find('[data-bulk-choice=poster]').exists()).toBe(false)
  expect(row(5).find('[data-bulk-choice]').exists()).toBe(false)
  expect(row(12).find('[data-bulk-choice=developer]').exists()).toBe(true)
  expect(row(12).text()).toContain('No box art');expect(row(14).text()).toContain('No exact edition')
  await row(1).get('[data-bulk-skip]').trigger('click')
  await row(0).get('[data-bulk-choice=region]').setValue(false)
  const navigate=async label=>{await wrapper.findAll('button').find(b=>b.text()===label).trigger('click');await flushPromises()}
  await navigate('Next Games');expect(row(24).text()).toContain('coAST 24')
  await navigate('Previous Games');expect(row(0).get('[data-bulk-choice=region]').element.checked).toBe(false);expect(row(1).text()).toContain('Skipped')
  h.rowRev.set(saved[3].uuid,'changed-by-player'); await click('data-bulk-apply')
  expect(h.fields.size).toBe(21);expect(h.fields.get(saved[0].uuid)).toEqual({developer:'coAST 0'})
  expect(h.fields.has(saved[1].uuid)).toBe(false);expect(h.fields.has(saved[3].uuid)).toBe(false);expect(row(3).text()).toContain('Game changed')
  const written=new Set(h.fields.keys())
  await click('data-bulk-retry');await click('data-bulk-apply')
  expect(h.fields.size).toBe(22)
  expect(h.calls.filter(b=>b.action==='art-import-batch-apply' && written.has(b.uuid))).toHaveLength(21)
  expect(wrapper.emitted('applied')).toHaveLength(2)
})
it('keeps the first preview of a 150-game scope until Apply and Continue, and never revisits a completed UUID',async()=>{
  const games=Array.from({length:150},(_,i)=>({...saved[i%saved.length],uuid:'12345678-1234-4612-b312-'+String(i+1).padStart(12,'0')}))
  const h=host({games});await mountBulk({games})
  await click('data-bulk-review')
  expect(h.calls.filter(c=>c.action==='art-import-status')).toHaveLength(30)
  const first=wrapper.get('[data-bulk-game="'+games[0].uuid+'"]')
  expect(first.get('[data-bulk-choice=poster]').element.checked).toBe(true)
  expect(h.fields.size).toBe(0)
  await click('data-bulk-continue')
  expect(h.fields.size).toBe(28)
  for(let i=0;i<3;i++)await click('data-bulk-continue')
  await click('data-bulk-apply')
  const applied=h.calls.filter(c=>c.action==='art-import-batch-apply')
  expect(applied).toHaveLength(148)
  expect(new Set(applied.map(c=>c.uuid)).size).toBe(148)
  expect(h.fields.get(games[0].uuid)).toMatchObject({developer:'coAST 0',region:'USA'})
})
it('stops at the current game, resumes untouched rows, and never applies a revoked preview',async()=>{
  const h=host();let release;h.state.pause=new Promise(resolve=>{release=resolve})
  await mountBulk({selectedIds:saved.slice(0,3).map(g=>g.uuid),initialScope:'selected'})
  await wrapper.get('[data-bulk-review]').trigger('click');await flushPromises()
  await click('data-bulk-stop');release();await flushPromises()
  expect(h.calls.filter(b=>b.action==='art-import-record')).toHaveLength(1)
  await click('data-bulk-retry');expect(h.calls.filter(b=>b.action==='art-import-record')).toHaveLength(3)
  h.state.grant=false;await click('data-bulk-apply');expect(h.fields.size).toBe(0)
  expect(wrapper.text()).toContain('Access is off');expect(wrapper.emitted('applied')).toBeUndefined()
})
it('keeps one folder edition distinct and requires the player to choose a Wikidata entry before requesting its details',async()=>{
  expect(localMatches(saved[0],[{title:saved[0].name,path:'one/Tide of Io (USA).zip'},{title:saved[0].name,path:'two/Tide of Io (Europe).zip'}])).toHaveLength(1)
  expect(localMatches(saved[1],[{title:saved[1].name,path:'one/Tide of Io (USA).zip'}])).toEqual([])
  const h=host({packages:[scope,{...scope,id:'wikimedia',name:'Wikidata and Wikimedia Commons'}]})
  await mountBulk({selectedIds:[saved[0].uuid],initialScope:'selected',preferredSource:'wikimedia'})
  expect(wrapper.get('[data-bulk-source]').element.value).toBe('wikimedia');expect(h.calls).toEqual([])
  await click('data-bulk-review');expect(h.calls.map(b=>b.action)).toEqual(['art-import-status','art-import-search'])
  await wrapper.get('[data-bulk-match]').setValue('Q979');await flushPromises()
  expect(h.calls.find(b=>b.action==='art-import-record')).toMatchObject({item:'Q979',search:'search-0'})
  expect(h.fields.size).toBe(0)
})
it('honors installed grants, key-only profiles and the entire UUID scope in an ordinary poster sweep',async()=>{
  const grid={id:'steamgriddb',provider:'steamgriddb',installed:true,enabled:true,granted:true,name:'SteamGridDB'}
  expect(sources([{...grid,granted:false}],true)[0]).toMatchObject({ready:false,setup:false})
  expect(sources([grid],false)[0]).toMatchObject({ready:false,setup:true})
  expect(sources([],false)).toEqual([]);expect(initialSource([scope,grid].map(p=>({...p,ready:true})),'')).toBe('')
  expect(scopedGames([...saved,saved[0]],'last',{last:[saved[0].uuid,saved[0].uuid]})).toEqual([saved[0]])
  const h=host({key:true,packages:[]});await mountBulk()
  expect(wrapper.get('[data-bulk-source]').element.value).toBe('steamgriddb')
  await click('data-bulk-review');expect(h.calls).toEqual([{action:'sweep',uuids:saved.map(g=>g.uuid),artwork_access:{id:'',revision:1}}])
})
