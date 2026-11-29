import { flushPromises, mount } from '@vue/test-utils'
import { afterEach, expect, it, vi } from 'vitest'
import SteamArtworkAccounts from './components/SteamArtworkAccounts.vue'
import { sourceCapability } from './marketplace-capability.js'

it('describes the Steam installations and custom-art consent supported by each package', () => {
  const steam = { id: 'steam', kind: 'source', store: 'steam', library_folders: true }
  const older = { ...steam, installations: ['native'] }
  expect(sourceCapability({ ...older, api: 4 })).toBe(
    'Finds games in your default native Steam library. You approve each extra library folder separately.')
  expect(sourceCapability({ ...older, api: 14, native_artwork: 'steam-publisher-cache-v1' })).toBe(
    'Import native Steam games with publisher artwork already on this PC. You approve each extra library folder separately.')
  const current = { ...steam, api: 15, installations: ['native', 'flatpak'],
    native_artwork: 'steam-selected-account-grid-v1', steam_account_artwork: true }
  expect(sourceCapability(current)).toBe(
    'Find installed games in native Steam and Flatpak Steam. To import custom artwork, choose one installation and one account.')
  expect(sourceCapability({ ...current, native_artwork: undefined })).not.toContain('custom artwork')
})

let view
const sent = () => fetch.mock.calls.map(([, options]) => JSON.parse(options.body))
const answer = (data) => ({ ok: true, json: async () => ({ status: true, ...data }) })
const options = [{ number: '110001', choice: 'first' }, { number: '220002', choice: 'second' }]
async function start(responses) {
  vi.stubGlobal('fetch', vi.fn(async () => answer(responses.shift())))
  view = mount(SteamArtworkAccounts, { props: { revision: 4, refreshCatalog: vi.fn() } })
  expect(sent()).toEqual([])
  await view.get('[data-steam-art-open]').trigger('click')
  await flushPromises()
}
afterEach(() => { view?.unmount(); vi.unstubAllGlobals() })

it('names the installation and offers two account folders without choosing either automatically', async () => {
  await start([{revision:4,selected:null},{revision:4,accounts:options,available:true,selected:null},
    {revision:5,selected:{installation:'flatpak',number:'220002'}},{revision:6,selected:null}])
  expect(sent()).toEqual([{id:'steam',action:'steam-art-status'}])
  await view.get('[data-steam-art-install]').setValue('flatpak')
  expect(sent()).toHaveLength(1)
  await view.get('[data-steam-art-accounts]').trigger('click');await flushPromises()
  expect(view.get('[data-steam-art-account]').element.value).toBe('')
  expect(view.get('[data-steam-art-allow]').element.disabled).toBe(true)
  await view.get('[data-steam-art-account]').setValue('220002')
  expect(sent()).toHaveLength(2)
  await view.get('[data-steam-art-allow]').trigger('click');await flushPromises()
  expect(sent().at(-1)).toEqual({id:'steam',action:'approve-steam-art-account',installation:'flatpak',number:'220002',choice:'second',revision:4})
  expect(view.get('[data-steam-art-current]').text()).toContain('Flatpak Steam · Account 220002')
  await view.get('[data-steam-art-remove]').trigger('click');await flushPromises()
  expect(sent().at(-1)).toEqual({id:'steam',action:'remove-steam-art-account',revision:5})
  expect(view.get('[data-steam-art-current]').text()).toContain('off')
  expect(view.find('[data-steam-art-account]').exists()).toBe(false)
})

it('retains an offline selection, and refreshes only the explicitly chosen namesake UUID', async () => {
  const selected={installation:'native',number:'110001'}
  const games=[{uuid:'first',name:'MiXeD Name',appid:'10101'},{uuid:'second',name:'MiXeD Name',appid:'10102'}]
  await start([{revision:4,selected},{revision:4,selected,available:false,accounts:[]},{revision:4,games},
    {revision:4,uuid:'second',roles:[]}])
  await view.get('[data-steam-art-accounts]').trigger('click');await flushPromises()
  expect(view.text()).toContain('installation is unavailable')
  expect(view.find('[data-steam-art-remove]').exists()).toBe(true)
  await view.get('[data-steam-art-saved]').trigger('click');await flushPromises()
  await view.get('[data-steam-art-refresh="second"]').trigger('click');await flushPromises()
  expect(sent().at(-1)).toEqual({id:'steam',action:'refresh-steam-art-game',uuid:'second',revision:4})
  expect(view.text()).toContain('No new local artwork for MiXeD Name')
})
