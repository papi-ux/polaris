import { afterEach, expect, it, vi } from 'vitest'
import { flushPromises, mount } from '@vue/test-utils'
import GameArtworkManager from './components/GameArtworkManager.vue'

const id = '91a369e4-c502-4fc4-a877-01c6097f5a11', roles = ['poster','hero','logo','icon']
let wrapper
afterEach(() => { wrapper?.unmount(); vi.unstubAllGlobals() })
const node = sel => wrapper.get('[data-art-set-' + sel + ']')
const click = async sel => { await node(sel).trigger('click'); await flushPromises() }
async function render({granted=true,occupied={},missing='',decline=false}={}) {
  const calls=[], saved={}, img={image:'YXJ0',mime_type:'image/png'}
  vi.stubGlobal('Image',class {async decode() {}})
  vi.stubGlobal('fetch',vi.fn(async (url,opts)=>{
    if (!opts?.body) return {ok:true,json:async()=>({})}
    const b=JSON.parse(opts.body); calls.push(b)
    let data={status:true}
    if (b.action==='media') Object.assign(data,{media_version:1,revision:1,media_revision:'revision-'+Object.keys(saved).length,
      assets:{...occupied,...saved},configured_poster:false,provider_lookup:true,candidates:{},
      online_providers:granted?[{id:'steamgriddb',name:'SteamGridDB',configured:true,roles,set_review:true}]:[]})
    if (b.action==='art-import-status') data.providers=[]
    if (b.action==='media-set-search') data.matches=[{title:'First',token:'one',roles:{}},{title:'Specific Release',year:2002,token:'two',roles:Object.fromEntries(roles.map(r=>[r,r+'-match']))}]
    if (b.action==='media-choices') data.choices=b.role===missing?[]:[1,2].map(n=>({...img,credit:'Artist '+n,token:b.role+'-'+n}))
    if (b.action==='media-preview') Object.assign(data,img,{review:'review-'+b.selection,asset:{credit:'Credit '+b.selection}})
    if (b.action==='media-set-apply') {
      if (decline) data={status:false,error:'The provider image changed. Review the new image before saving.'}
      else {data.saved=b.items.map(i=>i.role);data.errors=[];for(const role of data.saved)saved[role]={source:'override'}}
    }
    return {ok:data.status,json:async()=>data}
  }))
  wrapper=mount(GameArtworkManager,{attachTo:document.body,props:{app:{uuid:id,name:'MiXed player title','catalog-source-id':'rom-folders','catalog-rom':{edition:'Reviewed Edition (USA)'}}},
    global:{stubs:{RouterLink:true}}})
  await flushPromises();return calls
}
it('opens without a search, searches once, keeps existing roles and applies the chosen originals to one game',async()=>{
  const calls=await render({occupied:{logo:{source:'override'}},missing:'icon'})
  expect(node('query').element.value).toBe('Reviewed Edition (USA)')
  expect(calls.filter(b=>b.action==='media-set-search')).toHaveLength(0)
  await click('open');await click('match="two"')
  expect(calls.filter(b=>b.action==='media-set-search')).toHaveLength(1)
  expect(calls.filter(b=>b.action==='media-choices').map(b=>b.role)).toEqual(['poster','hero','icon'])
  expect(node('role="icon"').text()).toContain('No image')
  expect(node('role="logo"').text()).toContain('Keep')
  await node('role="poster"').get('[data-art-set-swap]').setValue('poster-2');await flushPromises()
  await node('role="hero"').get('input[type="checkbox"]').setValue(false)
  expect(calls.filter(b=>b.action==='media-set-apply')).toHaveLength(0)
  await click('apply')
  expect(calls.filter(b=>b.action==='media-set-apply')).toEqual([{action:'media-set-apply',uuid:id,provider:'steamgriddb',
    revision:1,media_revision:'revision-0',match:'two',items:[{role:'poster',selection:'poster-2',review:'review-poster-2'}]}])
  expect(wrapper.emitted('saved')[0][0]).toMatchObject({uuid:id,roles:['poster']})
})
it('abandons a reviewed edition without a write and restores keyboard focus',async()=>{
  const calls=await render();await click('open');await click('match="two"');await click('cancel')
  expect(calls.some(b=>b.action==='media-set-apply')).toBe(false)
  expect(document.activeElement).toBe(node('open').element)
})
it('keeps a failed apply visible until the player chooses how to continue',async()=>{
  const calls=await render({decline:true});await click('open');await click('match="two"');await click('apply')
  expect(wrapper.text()).toContain('The provider image changed.')
  expect(wrapper.emitted('saved')).toBeUndefined()
  expect(calls.filter(b=>b.action==='media-set-apply')).toHaveLength(1)
})
it('keeps per-role local artwork available when the package has no grant',async()=>{
  const calls=await render({granted:false})
  expect(wrapper.find('[data-art-set-open]').exists()).toBe(false)
  expect(wrapper.get('[data-media-local]').element.disabled).toBe(false)
  expect(calls.map(b=>b.action)).toEqual(['media','art-import-status'])
})
