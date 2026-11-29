import { afterEach, expect, it, vi } from 'vitest'
import { flushPromises, mount } from '@vue/test-utils'
import GameArtworkManager from './components/GameArtworkManager.vue'

const id = '17777777-1111-4111-8111-111111111111'
const img = { image: 'cGl4ZWxz', mime_type: 'image/png' }
let wrapper
afterEach(() => { wrapper?.unmount(); vi.unstubAllGlobals() })
async function render({ configured = true, error = '' } = {}) {
  const calls = []
  vi.stubGlobal('fetch', vi.fn(async (_url, options) => {
    const body = JSON.parse(options.body); calls.push(body)
    let data = { status: true }
    if (body.action === 'media') Object.assign(data,{ media_version: 1, revision: 9, media_revision: 'frame', assets: {}, candidates: {},
      online_providers: [{ id: 'steamgriddb', name: 'SteamGridDB', configured, roles: ['poster','hero','logo','icon'] }] })
    if (body.action === 'media-search') Object.assign(data,error ? {status:false,error} : {matches:[{token:'game-a',title:'First edition'},{token:'game-b',title:'Another edition'}]})
    if (body.action === 'media-choices') data.choices=[{...img,token:'item',credit:'An artist'}]
    if (body.action === 'media-preview') Object.assign(data,{...img,review:'verified-full',asset:{provider_name:'SteamGridDB',credit:'An artist'}})
    if (body.action === 'media-save') data.media_revision='new-frame'
    return { ok:data.status, json:async()=>data }
  }))
  wrapper=mount(GameArtworkManager,{ attachTo: document.body, props:{app:{uuid:id,name:'Shared title'}},
    global:{ stubs:{ RouterLink:{ props:['to'], template:'<a :data-to="JSON.stringify(to)"><slot /></a>' } } } })
  await flushPromises();return calls
}
it('searches only on request, reviews a corrected match and saves its bound full-image token',async()=>{
  const calls=await render()
  expect(calls.map(x=>x.action)).toEqual(['media','art-import-status'])
  await wrapper.get('[data-online-query]').setValue('corrected edition')
  expect(calls).toHaveLength(2)
  await wrapper.get('[data-online-search]').trigger('click');await flushPromises()
  expect(calls.at(-1)).toMatchObject({action:'media-search',query:'corrected edition',uuid:id,role:'poster',provider:'steamgriddb'})
  await wrapper.get('[data-online-match="game-b"]').trigger('click');await flushPromises()
  expect(calls.at(-1)).toMatchObject({action:'media-choices',match:'game-b'})
  await wrapper.get('[data-online-image="item"]').trigger('click');await flushPromises()
  expect(wrapper.get('[data-media-proposed]').text()).toContain('An artist')
  expect(calls.some(x=>x.action==='media-save')).toBe(false)
  await wrapper.get('[data-media-cancel]').trigger('click')
  expect(calls.some(x=>x.action==='media-save')).toBe(false)
  await wrapper.get('[data-online-image="item"]').trigger('click');await flushPromises()
  await wrapper.get('[data-media-save]').trigger('click');await flushPromises()
  expect(calls.filter(x=>x.action==='media-save')).toEqual([{action:'media-save',role:'poster',uuid:id,provider:'steamgriddb',choice:'online',
    revision:9,media_revision:'frame',match:'game-b',selection:'item',review:'verified-full'}])
})
it('keeps local artwork available with an unconfigured or unavailable service',async()=>{
  let calls=await render({configured:false})
  // A missing key says so, and links to the key setting for this game and role.
  expect(wrapper.get('[data-artwork-key-missing]').text()).toContain('SteamGridDB needs an API key before it can search.')
  const keyLink=wrapper.get('[data-artwork-key-link]')
  expect(keyLink.text()).toBe('Set Up Artwork Key')
  expect(JSON.parse(keyLink.attributes('data-to'))).toEqual({path:'/plugins',query:{filter:'artwork',focus:'steamgriddb',key:'setup',return:'media',game:id,role:'poster',artworkSource:'steamgriddb'}})
  expect(wrapper.find('[data-online-search]').exists()).toBe(false)
  expect(wrapper.get('[data-media-local]').element.disabled).toBe(false)
  expect(calls.map(x=>x.action)).toEqual(['media','art-import-status'])
  wrapper.unmount();calls=await render({error:'SteamGridDB is rate limiting this host.'})
  await wrapper.get('[data-online-search]').trigger('click');await flushPromises()
  expect(wrapper.text()).toContain('rate limiting')
  expect(wrapper.get('[data-media-local]').element.disabled).toBe(false)
  expect(calls.map(x=>x.action)).toEqual(['media','art-import-status','media-search'])
})

it('removes an image the browser cannot decode and keeps local choices available',async()=>{
  const calls = await render()
  await wrapper.get('[data-online-search]').trigger('click')
  await flushPromises()
  await wrapper.get('[data-online-match="game-b"]').trigger('click')
  await flushPromises()
  await wrapper.get('[data-online-image] img').trigger('error')
  expect(wrapper.find('[data-online-image]').exists()).toBe(false)
  expect(wrapper.text()).toContain('None of these artwork previews could be displayed.')
  expect(wrapper.get('[data-media-local]').element.disabled).toBe(false)
  expect(calls.some(call => call.action === 'media-save')).toBe(false)
})
