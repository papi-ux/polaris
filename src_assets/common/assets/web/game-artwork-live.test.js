import { afterEach, expect, it, vi } from 'vitest'
import { flushPromises, mount } from '@vue/test-utils'
import GameArtworkManager from './components/GameArtworkManager.vue'

const game = { uuid:'11881188-1234-4321-8765-000000000001', name:'Glass Harbor' }
const provider = { id:'launchbox-library', digest:'installed', name:'LaunchBox Library', roles:['poster','hero','logo'] }
const automatic = { selection:'automatic', provider_id:'steamgriddb', provider_name:'SteamGridDB', image_digest:'icon-1', credit:'Image artist' }
const png = { mime_type:'image/png', image:'c2F2ZWQ=' }
let editor
afterEach(() => { editor?.unmount(); vi.useRealTimers(); vi.unstubAllGlobals(); vi.restoreAllMocks() })

async function open(assets = {}, response) {
  const calls = []
  const state = { media_version:1, revision:1, media_revision:'first', assets, candidates:{} }
  vi.stubGlobal('fetch',async (_url,options) => {
    const request = JSON.parse(options.body)
    calls.push(request)
    let result = await response?.(request)
    if (!result) {
      if (request.action==='media') result={...state}
      else if (request.action==='art-import-status') result={...state, providers:[provider], credits:{}, fields:{}, protected_roles:[], lookup:true}
      else if (request.action==='media-preview') result=png
      else throw Error('Unexpected action '+request.action)
    }
    return {ok:true,json:async()=>({status:true,...result})}
  })
  editor = mount(GameArtworkManager,{props:{app:game,preferredSource:provider.id},attachTo:document.body,
    global:{stubs:{RouterLink:true}}})
  await flushPromises()
  return {calls,state}
}
const notice = () => editor.get('[data-artwork-added]')
async function focusWindow() { window.dispatchEvent(new Event('focus')); await flushPromises() }

it('puts four saved role buttons right after the source and opens host folder configuration only on request',async()=>{
  const {calls}=await open()
  const source=editor.get('[data-artwork-source]')
  const strip=editor.get('[data-media-previews]')
  expect(source.element.parentElement.nextElementSibling).toBe(strip.element)
  expect(strip.findAll('button strong').map(node=>node.text())).toEqual(['Poster','Backdrop','Logo','Icon'])
  expect(editor.find('[data-launchbox-folder]').exists()).toBe(false)
  await editor.get('[data-launchbox-choose]').trigger('click')
  expect(editor.get('[data-launchbox-folder]').exists()).toBe(true)
  await editor.get('[data-launchbox-folder]').setValue('/my/mount')
  await editor.get('[data-launchbox-cancel]').trigger('click')
  expect(editor.find('[data-launchbox-folder]').exists()).toBe(false)
  expect(document.activeElement).toBe(editor.get('[data-launchbox-choose]').element)
  expect(calls.map(c=>c.action)).toEqual(['media','art-import-status'])
})


it('reveals the touched role’s local controls and one visible saved credit, apart from automatic announcements',async()=>{
  await open({poster:{source:'override',selection:'local'},icon:automatic})
  const strip=editor.get('[data-media-previews]')
  const credit=editor.get('[data-media-credit]')
  expect(strip.element.nextElementSibling).toBe(credit.element)
  expect(credit.text()).toBe('Poster · Local Image')
  expect(editor.get('[data-media-editor]').element.open).toBe(false)
  await strip.get('[data-media-role="icon"]').trigger('click')
  expect(strip.get('[data-media-role="icon"]').attributes('aria-pressed')).toBe('true')
  expect(editor.get('[data-media-editor]').element.open).toBe(true)
  expect(editor.get('[data-media-edit]').text()).toBe('Edit Icon')
  expect(editor.get('[data-media-editor] [data-media-local]').exists()).toBe(true)
  expect(credit.text()).toBe('Icon · Automatic · SteamGridDB · Image artist')
  expect(notice().text()).toBe('')
})

it('announces a newly saved automatic role once after the photo loads, without a focus change or write',async()=>{
  vi.useFakeTimers({toFake:['setInterval','clearInterval','setTimeout','clearTimeout']})
  const {state,calls}=await open({poster:{...automatic,image_digest:'historic'}})
  const chooser=editor.get('[data-artwork-source]')
  chooser.element.focus()
  expect(notice().text()).toBe('')
  state.assets={...state.assets, icon:automatic}
  state.media_revision='second'
  await vi.advanceTimersByTimeAsync(10000)
  await flushPromises()
  expect(editor.get('[data-media-role="icon"] img').attributes('src')).toMatch(/^data:image\/png/)
  expect(editor.get('[data-media-role="poster"]').attributes('data-artwork-arrived')).toBeUndefined()
  expect(notice().text()).toBe('Icon added · SteamGridDB')
  expect(notice().attributes('aria-live')).toBe('polite')
  expect(document.activeElement).toBe(chooser.element)
  await vi.advanceTimersByTimeAsync(6000)
  await focusWindow()
  expect(notice().text()).toBe('')
  expect(calls.filter(c=>c.action==='media-preview' && c.role==='icon')).toHaveLength(1)
  expect(calls.every(c=>['media','art-import-status','media-preview'].includes(c.action))).toBe(true)
})

it('keeps the focused source usable while importing fresh protection and credit values in the background',async()=>{
  let lateStatus, statusReads=0
  const {state}=await open({},request=>{
    if (request.action==='art-import-status' && ++statusReads===2) return new Promise(resolve=>{lateStatus=resolve})
  })
  const source=editor.get('[data-artwork-source]')
  source.element.focus()
  state.assets={icon:automatic}
  state.media_revision='updated'
  await focusWindow()
  expect(lateStatus).toBeTypeOf('function')
  expect(source.element.disabled).toBe(false)
  expect(document.activeElement).toBe(source.element)
  lateStatus({...state,providers:[provider],protected_roles:['icon'],fields:{},credits:{},lookup:true})
  await flushPromises()
  expect(source.element.disabled).toBe(false)
  expect(notice().text()).toBe('Icon added · SteamGridDB')
})

it('keeps initial history, manual changes, removals and replacement images quiet',async()=>{
  const {state}=await open({logo:automatic})
  for (const assets of [
    {...state.assets,icon:{source:'override',selection:'local'}},
    {logo:{...automatic,image_digest:'new-logo'},icon:{source:'override',selection:'local'}},
    {},
  ]) {
    state.assets=assets
    state.media_revision+='x'
    await focusWindow()
    expect(notice().text()).toBe('')
    expect(editor.find('[data-artwork-arrived]').exists()).toBe(false)
  }
  expect(editor.find('[data-media-role="logo"] img').exists()).toBe(false)
})

it('ignores a late automatic image for a previously opened saved game',async()=>{
  let finish
  const {state}=await open({},request=>request.action==='media-preview' && request.uuid===game.uuid ?
    new Promise(resolve=>{finish=resolve}) : undefined)
  state.assets={icon:automatic}
  state.media_revision='second'
  await focusWindow()
  expect(finish).toBeTypeOf('function')
  state.assets={}
  state.media_revision='other'
  await editor.setProps({app:{...game,uuid:'11881188-1234-4321-8765-000000000002'}})
  await flushPromises()
  finish(png)
  await flushPromises()
  expect(notice().text()).toBe('')
  expect(editor.find('[data-media-role="icon"] img').exists()).toBe(false)
})

it('leaves a review bound to its original host revision until the player cancels',async()=>{
  const {state,calls}=await open({poster:{source:'override',selection:'local'}})
  await editor.get('[data-media-reset]').trigger('click')
  await flushPromises()
  expect(editor.find('[data-media-proposed]').exists()).toBe(true)
  state.assets={...state.assets,icon:automatic}
  state.media_revision='second'
  const count=calls.length
  await focusWindow()
  expect(calls).toHaveLength(count)
  expect(editor.find('[data-media-proposed]').exists()).toBe(true)
  await editor.get('[data-media-cancel]').trigger('click')
  await focusWindow()
  expect(notice().text()).toBe('Icon added · SteamGridDB')
  expect(calls.some(c=>c.action==='media-save')).toBe(false)
})
