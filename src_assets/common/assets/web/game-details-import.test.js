import { webcrypto } from 'node:crypto'
import { afterEach, expect, it, vi } from 'vitest'
import { flushPromises, mount } from '@vue/test-utils'
import GameDetailsImport from './components/GameDetailsImport.vue'
import { indexMedia, matchingMedia, parseGamelist, relativeName, selectedPng } from './local-gamelist.js'

const xml = '<?xml version="1.0"?><alternativeEmulator/><gameList><game><name>Signal from iO</name><path>./Edition A/Signal.rom</path><developer>coAST Works</developer><image>./media/explicit.png</image><genre>Adventure</genre></game><game><name>Signal from iO</name><path>./Edition B/Signal.rom</path><developer>Second Edition</developer></game></gameList>'
const provider = id => ({id, name:id, digest:id+'-digest'})
const uuid = 'aa111111-2222-4333-8444-555555555555'
let wrapper
afterEach(() => { wrapper?.unmount(); vi.unstubAllGlobals() })
async function chooseFile(selector, files) {
  const input=wrapper.get(selector)
  Object.defineProperty(input.element,'files',{value:files,configurable:true})
  await input.trigger('change');await flushPromises()
}
async function render(id) {
  const fields={developer:'Saved by Player'},calls=[], state={granted:true}
  vi.stubGlobal('crypto',webcrypto)
  vi.stubGlobal('fetch',vi.fn(async (url,options) => {
    expect(url).toBe('./api/library/catalog')
    const body=JSON.parse(options.body);calls.push(body)
    let answer={}
    switch(body.action) {
      case 'art-import-status':answer={providers:state.granted?[provider(id)]:[], fields:{...fields},credits:{},protected_roles:['poster'],lookup:true,revision:1,media_revision:'current',row_revision:'row'};break
      case 'art-import-preview':answer={field:body.field,value:body.value || 'Wikidata game',credit:{credit:'Fixture attribution'},review:'opaque-choice'};break
      case 'art-import-apply':
        expect(body.review).toBe('opaque-choice');expect(body.value).toBeUndefined();fields.developer='coAST Works'
        answer={field:'developer'};break
      case 'art-import-search':answer={search:'search-result',matches:[{id:'Q123',title:'Signal',detail:'video game'}]};break
      case 'art-import-record':answer={record:'verified-item',title:'Signal',fields:{description:'Wikidata game'},images:[]};break
      default:throw Error('Unexpected action')
    }
    return {ok:true,json:async()=>({status:true,...answer})}
  }))
  wrapper=mount(GameDetailsImport,{props:{app:{uuid,name:'a Player Title'},preferredSource:id},global:{stubs:{RouterLink:true}}})
  await flushPromises()
  return {calls,state}
}
it('reads the two explicitly selected file sets without opening ROMs, URLs or ambiguous matches',()=>{
  const records=parseGamelist(xml)
  expect(records.map(r=>r.path)).toEqual(['Edition A/Signal.rom','Edition B/Signal.rom'])
  const file = webkitRelativePath => ({webkitRelativePath, text:vi.fn(), arrayBuffer:vi.fn()})
  const hero=file('snes/screenshots/Edition A/Signal.png'),poster=file('media/explicit.png')
  const index=indexMedia([hero,poster,file('snes/screenshots/../other.png'),file('snes/Edition A/Signal.rom')])
  expect(matchingMedia(records[0],index).map(x=>x.file)).toEqual([poster,hero])
  expect(matchingMedia(records[1],index)).toEqual([])
  expect(hero.arrayBuffer).not.toHaveBeenCalled()
  expect(matchingMedia(records[0],indexMedia([hero,file(hero.webkitRelativePath)]))).toEqual([])
  for (const path of ['https://example.invalid/x','../outside.png','/outside.png','file://outside.png','C:\\outside.png']) expect(relativeName(path)).toBe('')
  expect(parseGamelist('<gameList/>')).toEqual([])
  expect(()=>parseGamelist('<gameList>')).toThrow(/readable game list/)
  expect(()=>parseGamelist('<!DOCTYPE gameList><gameList/>')).toThrow(/external declarations/)
})
it('stops before a corrupt selected picture can be previewed or saved',async()=>{
  const file={size:28,slice:()=>({arrayBuffer:async()=>new Uint8Array([137,80,78,71,13,10,26,10]).buffer})}
  vi.stubGlobal('createImageBitmap',vi.fn().mockRejectedValue(new Error('bad file')))
  await expect(selectedPng(file)).rejects.toThrow(/could not be decoded/)
})
it('previews the chosen namesake field without touching the host library, cancels, and saves only the reviewed value',async()=>{
  const {calls,state}=await render('es-de-library')
  expect(calls.map(x=>x.action)).toEqual(['art-import-status'])
  await chooseFile('[data-art-import-gamelist]',[{size:xml.length,text:async()=>xml}])
  await wrapper.get('[data-art-import-record]').setValue('0')
  await wrapper.get('[data-art-import-choice]').setValue('field:developer')
  expect(calls).toHaveLength(1)
  await wrapper.get('[data-art-import-preview]').trigger('click')
  await vi.waitFor(()=>expect(wrapper.find('[data-art-import-comparison]').exists()).toBe(true))
  expect(wrapper.get('[data-art-import-comparison]').text()).toContain('Saved by Player')
  expect(wrapper.get('[data-art-import-comparison]').text()).toContain('coAST Works')
  expect(calls.at(-1)).toMatchObject({action:'art-import-preview',uuid,provider:'es-de-library',package_digest:'es-de-library-digest',field:'developer',value:'coAST Works'})
  expect(calls.at(-1).record_id).toMatch(/^[a-f0-9]{64}$/)
  await wrapper.get('[data-art-import-cancel]').trigger('click')
  expect(calls.some(c=>c.action==='art-import-apply')).toBe(false)
  await wrapper.get('[data-art-import-choice]').setValue('field:developer')
  await wrapper.get('[data-art-import-preview]').trigger('click')
  await vi.waitFor(()=>expect(wrapper.find('[data-art-import-apply]').exists()).toBe(true))
  await wrapper.get('[data-art-import-apply]').trigger('click');await flushPromises()
  expect(calls.slice(-2).map(c=>c.action)).toEqual(['art-import-apply','art-import-status'])
  expect(wrapper.text()).toContain('Developer saved to a Player Title.')
  state.granted=false
  await wrapper.get('[data-art-import-refresh]').trigger('click');await flushPromises()
  expect(wrapper.find('[data-art-import-provider]').exists()).toBe(false)
})
it('contacts only the host on explicit search, binds the selected QID, keeps metadata available without images',async()=>{
  const {calls}=await render('wikimedia')
  await wrapper.get('[data-art-import-query]').setValue('Named edition')
  expect(calls.map(c=>c.action)).toEqual(['art-import-status'])
  await wrapper.get('[data-art-import-search]').trigger('click');await flushPromises()
  await wrapper.get('[data-art-import-record]').setValue('Q123');await flushPromises()
  expect(calls.at(-1)).toMatchObject({action:'art-import-record',uuid,item:'Q123',search:'search-result'})
  expect(wrapper.text()).toContain('no supported image')
  await wrapper.get('[data-art-import-choice]').setValue('field:description')
  await wrapper.get('[data-art-import-preview]').trigger('click');await flushPromises()
  expect(calls.at(-1)).toMatchObject({action:'art-import-preview',record:'verified-item',field:'description'})
  expect(wrapper.get('[data-art-import-comparison]').text()).toContain('Wikidata game')
  await wrapper.get('[data-art-import-query]').setValue('new title')
  expect(wrapper.find('[data-art-import-apply]').exists()).toBe(false)
  expect(calls.some(c=>c.action==='art-import-apply')).toBe(false)
})
