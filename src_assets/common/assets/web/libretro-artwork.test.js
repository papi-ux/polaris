import { mount, flushPromises } from '@vue/test-utils'
import { afterEach, expect, it, vi } from 'vitest'
import GameDetailsImport from './components/GameDetailsImport.vue'
import { sourceLink } from './game-artwork-attribution.js'

const uuid = 'aa111111-2222-4333-8444-555555555555'
const release = 'Signal: Io (USA) (Rev 1)'
const system = 'Nintendo - Super Nintendo Entertainment System'
const db = 'https://github.com/libretro/libretro-database/blob/master/rdb/Nintendo%20-%20Super%20Nintendo%20Entertainment%20System.rdb'
const original = 'https://github.com/libretro-thumbnails/Nintendo_-_Super_Nintendo_Entertainment_System/blob/master/Named_Boxarts/Signal_%20Io%20%28USA%29%20%28Rev%201%29.png'
let wrapper
afterEach(() => { wrapper?.unmount(); vi.unstubAllGlobals() })

async function setup(rom = false, protectedPoster = false) {
  const calls = [], values = {region:'Player Shelf'}
  const host = {granted:true, missing:false, hasBox:false}
  vi.stubGlobal('fetch',vi.fn(async (url, options) => {
    expect(url).toBe('./api/library/catalog')
    const body = JSON.parse(options.body)
    calls.push(body)
    let answer
    if (body.action === 'art-import-status') {
      answer = {providers:host.granted ? [{id:'libretro-artwork',name:'Libretro Artwork & Metadata',digest:'pin'}] : [],
        libretro:{systems:[{id:'snes',name:system}],suggested:rom ? {system:'snes',edition:release} : undefined},
        protected_roles:protectedPoster ? ['poster'] : [], fields:{...values}, credits:{}, lookup:true,
        revision:host.granted ? 1 : 2, row_revision:'row', media_revision:'media'}
    } else if (body.action === 'art-import-record') {
      if (host.missing) return {ok:true,json:async()=>({status:false,error:'No exact edition was found for that system.'})}
      answer = {record:'exact-receipt',title:release,system_name:system,source_url:db,fields:{region:'USA'},
                images:[{role:'poster',title:'Box Art (Check Availability)',source_url:original}]}
    } else if (body.action === 'art-import-preview') {
      if (body.image_index === 0) {
        if (!host.hasBox) return {ok:true,json:async()=>({status:false,error:'Libretro has no box art for this exact edition.'})}
        answer = {review:'box-receipt',role:'poster',image:'aW1hZ2U=',mime_type:'image/png',
                  credit:{credit:'Original box art · Libretro Thumbnails',source_url:original}}
      } else answer = {review:'field-receipt',field:'region',value:'USA',credit:{credit:'Libretro Database · CC BY-SA 4.0',source_url:db}}
    } else if (body.action === 'art-import-apply') {
      if (body.review==='box-receipt') answer={role:'poster',image_digest:'fixture-digest'}
      else {values.region='USA';answer={field:'region'}}
    }
    else throw new Error('Unexpected action')
    return {ok:true,json:async()=>({status:true,...answer})}
  }))
  wrapper = mount(GameDetailsImport,{props:{app:{uuid,name:'My miXeD Shelf Game'},preferredSource:'libretro-artwork'},
                                      global:{stubs:{RouterLink:true}}})
  await flushPromises()
  return {calls,host,values}
}
const get = key => wrapper.get('[' + key + ']')
async function click(key) { await get(key).trigger('click'); await flushPromises() }
async function pick(key,value) { await get(key).setValue(value); await flushPromises() }

it('requires a manual system choice and an explicit exact edition lookup, and saves just the reviewed field',async()=>{
  const {calls,values,host} = await setup()
  expect(get('data-libretro-system').element.value).toBe('')
  expect(get('data-libretro-edition').element.value).toBe('My miXeD Shelf Game')
  expect(get('data-libretro-lookup').element.disabled).toBe(true)
  await pick('data-libretro-system','snes')
  await pick('data-libretro-edition',release)
  expect(calls.map(c=>c.action)).toEqual(['art-import-status'])
  await get('data-libretro-edition').trigger('keydown.enter'); await flushPromises()
  expect(calls.at(-1)).toMatchObject({action:'art-import-record',uuid,provider:'libretro-artwork',system:'snes',edition:release})
  expect(get('data-libretro-match').text()).toContain(release)
  await pick('data-art-import-choice','field:region'); await click('data-art-import-preview')
  expect(calls.at(-1)).toMatchObject({action:'art-import-preview',uuid,record:'exact-receipt',field:'region'})
  expect(calls.at(-1)).not.toHaveProperty('value')
  expect(get('data-art-import-comparison').text()).toContain('Player Shelf')
  expect(get('data-art-import-comparison').text()).toContain('USA')
  expect(get('data-art-import-credit').get('a').attributes('href')).toBe(db)
  await click('data-art-import-cancel')
  expect(values.region).toBe('Player Shelf')
  await pick('data-art-import-choice','field:region'); await click('data-art-import-preview'); await click('data-art-import-apply')
  expect(calls.slice(-2).map(c=>c.action)).toEqual(['art-import-apply','art-import-status'])
  expect(calls.at(-2)).toMatchObject({uuid,review:'field-receipt'})
  expect(wrapper.text()).toContain('Region saved to My miXeD Shelf Game.')
  host.granted=false; await click('data-art-import-refresh')
  expect(wrapper.find('[data-libretro-lookup]').exists()).toBe(false)
})

it('shows the ROM release without contacting the provider and protects the existing portrait',async()=>{
  const {calls,host}=await setup(true,true)
  expect(get('data-libretro-edition').element.value).toBe(release)
  expect(get('data-libretro-system').element.value).toBe('snes')
  expect(calls.map(c=>c.action)).toEqual(['art-import-status'])
  await click('data-libretro-lookup')
  expect(get('data-art-import-choice').get('option[value="image:0"]').element.disabled).toBe(true)
  host.missing=true; await pick('data-libretro-edition','Another Edition')
  expect(wrapper.find('[data-art-import-choice]').exists()).toBe(false)
  await click('data-libretro-lookup')
  expect(wrapper.get('[role=alert]').text()).toContain('No exact edition')
  expect(calls.some(c=>c.action==='art-import-apply')).toBe(false)
})

it('requests box art only on Preview Box Art, preserves fields when it is missing, and applies a successful preview by receipt',async()=>{
  const {calls,host}=await setup(true)
  await click('data-libretro-lookup'); await pick('data-art-import-choice','image:0')
  expect(wrapper.get('a[href="'+original+'"]').text()).toBe('Original Box Art')
  expect(get('data-art-import-preview').text()).toBe('Preview Box Art')
  expect(get('data-art-import-preview').element.disabled).toBe(false)
  expect(calls.map(c=>c.action)).toEqual(['art-import-status','art-import-record'])
  await click('data-art-import-preview')
  expect(calls.at(-1)).toMatchObject({image_index:0,record:'exact-receipt',uuid})
  expect(calls.at(-1)).not.toHaveProperty('permission_to_use')
  expect(wrapper.get('[role=alert]').text()).toContain('no box art')
  await pick('data-art-import-choice','field:region'); await click('data-art-import-preview')
  expect(calls.some(c=>c.action==='art-import-apply')).toBe(false)
  host.hasBox=true
  vi.stubGlobal('Image',class { async decode() {} })
  await pick('data-art-import-choice','image:0');await click('data-art-import-preview')
  expect(get('data-art-import-apply').text()).toBe('Apply as Poster')
  expect(get('data-art-import-credit').get('a').attributes('href')).toBe(original)
  const previews=calls.filter(c=>c.image_index===0).length
  await click('data-art-import-apply')
  expect(calls.at(-2)).toMatchObject({action:'art-import-apply',review:'box-receipt',uuid})
  expect(calls.filter(c=>c.image_index===0)).toHaveLength(previews)
  expect(wrapper.text()).toContain('Portrait Poster saved to My miXeD Shelf Game.')
  expect(sourceLink({source_url:'https://example.invalid/box.png'})).toBe('')
})
