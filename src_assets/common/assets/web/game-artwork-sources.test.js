import { afterEach, describe, expect, it, vi } from 'vitest'
import { flushPromises, mount } from '@vue/test-utils'
import GameArtworkManager from './components/GameArtworkManager.vue'
import { artworkEditorSources, chooseArtworkSource } from './game-artwork-sources.js'

const game = { uuid:'acacacac-2222-4222-8222-222222222222', name:'Harbor' }
const local = { id:'launchbox-library', name:'LaunchBox Library', roles:['poster','hero','logo'], digest:'installed-local' }
const steam = { id:'steamgriddb', name:'SteamGridDB', roles:['poster','hero','logo','icon'], configured:true, set_review:true }
const packaged = { provider_id:'launcher-icons', provider_name:'Launcher Icons', title:'Harbor icon', record:'harbor',
  package_digest:'installed-icons', image_digest:'bound-image' }
const iconMedia = { candidates:{icon:[packaged]} }
const data = { status:true, media_version:1, revision:4, media_revision:'frame', assets:{}, candidates:{} }
let editor
afterEach(() => { editor?.unmount(); vi.unstubAllGlobals() })

async function open({providers=[], media={}, preferredSource, answer}={}) {
  const calls = []
  vi.stubGlobal('fetch',async (_url,options) => {
    const body=JSON.parse(options.body)
    calls.push(body)
    let result = {status:true}
    if (body.action==='media') result={...data,...media}
    else if (body.action==='art-import-status') result={...data,providers,fields:{},credits:{},protected_roles:[],lookup:true}
    else result=await answer(body)
    return {ok:result.status!==false,json:async()=>({status:true,...result})}
  })
  editor=mount(GameArtworkManager,{props:{app:game,preferredSource},attachTo:document.body,
    global:{stubs:{RouterLink:true}}})
  await flushPromises()
  return calls
}
const selector = () => editor.get('[data-artwork-source]')
const top = () => editor.get('[data-artwork-sources]')

describe('source-led per-game artwork',() => {
  it('selects the one ready source, respects an explicit keyless source, and offers a choice for several ready sources',() => {
    const sources=artworkEditorSources({providers:[local]},{online_providers:[{...steam,configured:false}]})
    expect(chooseArtworkSource(sources)).toBe(local.id)
    expect(chooseArtworkSource(sources,'steamgriddb')).toBe('steamgriddb')
    expect(chooseArtworkSource(sources,'removed-source')).toBe(local.id)
    expect(chooseArtworkSource(sources.slice(1))).toBe('steamgriddb')
    expect(chooseArtworkSource(artworkEditorSources({providers:[local]},{...iconMedia,online_providers:[steam]}))).toBe('')
    expect(artworkEditorSources({providers:[local]},{...iconMedia,provider_lookup:false})).toEqual([])
  })

  it('puts one labelled native picker above the role buttons, and leaves manual uploads available without a source',async() => {
    await open()
    expect(editor.find('[data-artwork-source]').exists()).toBe(false)
    expect(top().text()).toContain('select a role to upload your own image')
    await editor.get('[data-media-role="poster"]').trigger('click')
    expect(editor.get('[data-media-local]').element.matches(':disabled')).toBe(false)
    expect(top().element.compareDocumentPosition(editor.get('[data-media-role]').element) & Node.DOCUMENT_POSITION_FOLLOWING).toBeTruthy()
  })

  it('keeps only relevant artwork and detail types visible as installed sources change',async()=>{
    const calls=await open({providers:[local,{id:'wikimedia',name:'Wikimedia',roles:['hero','logo'],digest:'wiki'}],media:{online_providers:[steam],...iconMedia}})
    expect(selector().element.labels[0].textContent).toBe('Artwork Source')
    expect(editor.findAll('[data-art-import-provider]')).toHaveLength(1)
    expect(selector().element.value).toBe('')
    await selector().setValue('wikimedia')
    expect(top().get('[data-artwork-supplies]').text()).toContain('backdrop, logo')
    expect(top().get('[data-artwork-supplies]').text()).not.toMatch(/poster|players|region/)
    await selector().setValue('steamgriddb')
    expect(top().get('[data-art-set-open]').text()).toBe('Find Artwork Set')
    expect(top().get('[data-artwork-supplies]').text()).not.toContain('Game details')
    await selector().setValue('launcher-icons')
    expect(top().get('[data-artwork-supplies]').text()).toBe('Artworksquare icon')
    expect(top().get('[data-media-candidates] optgroup').attributes('label')).toBe('Square Icon')
    expect(calls.map(c=>c.action)).toEqual(['media','art-import-status'])
  })


  it('opens an installed packaged-image deep link and leaves a missing package unselected among several ready sources',async()=>{
    const calls=await open({providers:[local],media:iconMedia,preferredSource:packaged.provider_id})
    expect(selector().element.value).toBe(packaged.provider_id)
    expect(top().get('[data-media-candidates]').text()).toContain('Harbor icon')
    await editor.setProps({preferredSource:'absent-covers'})
    expect(selector().element.value).toBe('')
    expect(top().find('[data-media-candidates]').exists()).toBe(false)
    expect(calls.map(body=>body.action)).toEqual(['media','art-import-status'])
  })

  it('drops a packaged image already being fetched when switching to the preferred local source',async() => {
    let finish
    const calls=await open({providers:[local],media:iconMedia,preferredSource:'launcher-icons',
      answer:()=>new Promise(resolve=>{finish=resolve})})
    await top().get('[data-media-candidates]').setValue('icon/0')
    expect(top().text()).toContain('Reading preview')
    expect(calls.at(-1)).toMatchObject({action:'media-preview',choice:'provider',role:'icon',
      provider:packaged.provider_id,package_digest:packaged.package_digest,image_digest:packaged.image_digest})
    await editor.setProps({preferredSource:local.id})
    finish({image:'cGl4ZWxz',mime_type:'image/png',asset:{provider_name:'Launcher Icons'}})
    await flushPromises()
    expect(top().get('[data-launchbox-choose]').exists()).toBe(true)
    expect(editor.find('[data-media-save]').exists()).toBe(false)
    expect(editor.find('[data-media-proposed]').exists()).toBe(false)
    expect(calls.map(c=>c.action)).not.toContain('media-save')
  })


  it('credits the automatic provider on the role and lets the player review and replace that image',async()=>{
    const automatic={source:'provider',selection:'automatic',provider_name:'Library Covers',provider_id:'automatic-covers',
      image_digest:'automatic-bytes',credit:'Library artist'}
    const media={assets:{icon:automatic}}
    const png='iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+aWaEAAAAASUVORK5CYII='
    const calls=await open({media,answer:body=>{
      if (body.action==='media-save') {
        media.assets.icon={source:'override',selection:'local'}
        return {media_revision:'manual-frame'}
      }
      return {image:png,mime_type:'image/png',asset:media.assets.icon}
    }})
    const icon=editor.get('[data-media-role="icon"]')
    expect(icon.text()).toContain('Automatic · Library Covers · Library artist')
    await icon.trigger('click')
    const input=editor.get('[data-media-local]')
    const file=new File([Uint8Array.from(atob(png),c=>c.charCodeAt(0))],'chosen.png',{type:'image/png'})
    Object.defineProperty(input.element,'files',{value:[file],configurable:true})
    await input.trigger('change')
    await vi.waitFor(()=>expect(editor.find('[data-media-proposed]').exists()).toBe(true))
    expect(editor.get('.media-comparison').text()).toContain('Automatic · Library Covers · Library artist')
    expect(editor.get('[data-media-proposed]').text()).toContain('Local Image')
    expect(calls.some(c=>c.action==='media-save')).toBe(false)
    await editor.get('[data-media-save]').trigger('click')
    await flushPromises()
    expect(calls.filter(c=>c.action==='media-save')).toEqual([{action:'media-save',uuid:game.uuid,role:'icon',choice:'local',
      image:png,revision:4,media_revision:'frame'}])
    expect(icon.text()).toContain('Local Image')
    expect(icon.text()).not.toContain('Library artist')
  })

  it('discards the previous SteamGridDB request when the player changes sources',async()=>{
    let finish
    await open({providers:[local],media:{online_providers:[steam]},preferredSource:'steamgriddb',
      answer:()=>new Promise(resolve=>{finish=resolve})})
    await top().get('[data-art-set-open]').trigger('click')
    await flushPromises()
    expect(top().get('[data-art-set-cancel]').exists()).toBe(true)
    await selector().setValue(local.id)
    finish({matches:[{token:'superseded',title:'Old edition',roles:{}}]})
    await flushPromises()
    expect(top().get('[data-launchbox-choose]').exists()).toBe(true)
    expect(editor.find('[data-art-set-match]').exists()).toBe(false)
    expect(editor.get('[data-media-role="poster"]').element.disabled).toBe(false)
  })

  it('locks the source during a reviewed write and applies a pending preferred source only after completion',async()=>{
    let finish
    const calls=await open({providers:[local],media:iconMedia,preferredSource:'launcher-icons',answer:body=>
      body.action==='media-save' ? new Promise(resolve=>{finish=resolve}) :
        {image:'cGl4ZWxz',mime_type:'image/png',asset:{provider_name:'Launcher Icons'}}})
    await top().get('[data-media-candidates]').setValue('icon/0')
    await flushPromises()
    expect(top().get('[data-media-proposed]').text()).toContain('Launcher Icons')
    await top().get('[data-media-save]').trigger('click')
    expect(selector().element.disabled).toBe(true)
    await editor.setProps({preferredSource:local.id})
    expect(selector().element.value).toBe('launcher-icons')
    finish({media_revision:'new-frame'})
    await flushPromises()
    expect(selector().element.value).toBe(local.id)
    expect(editor.emitted('saved')).toEqual([[{uuid:game.uuid,role:'icon',revision:'new-frame'}]])
    expect(calls.filter(row=>row.action==='media-save')).toHaveLength(1)
  })
})
