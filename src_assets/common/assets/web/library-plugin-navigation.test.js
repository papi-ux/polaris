import { afterEach, expect, it, vi } from 'vitest'
import { flushPromises } from '@vue/test-utils'
import { spawnSync } from 'node:child_process'
import { createHash } from 'node:crypto'
import { cpSync, mkdirSync, mkdtempSync, readFileSync, writeFileSync } from 'node:fs'
import { join, dirname } from 'node:path'
import { tmpdir } from 'node:os'

const binary = process.env.POLARIS_CATALOG_FIXTURE
const reference = process.env.POLARIS_CATALOG_REPOSITORY_REF
const example = process.env.POLARIS_CATALOG_EXAMPLE
const receipts = process.env.POLARIS_CATALOG_VIEW_RECEIPT
const sha = data => createHash('sha256').update(data).digest('hex')
const pause = ms => new Promise(resolve => setTimeout(resolve, ms))
afterEach(() => {
  document.querySelector('#app')?.__vue_app__?.unmount()
  document.body.innerHTML = ''
  vi.unstubAllGlobals()
})

it.runIf(binary && reference && example)('navigates the same host console through plugin permissions, reviewed identities and reversible visibility', async () => {
  const root = mkdtempSync(join(tmpdir(), 'catalog-navigation-'))
  const write = (file, bytes) => {
    const path = join(root, file)
    mkdirSync(dirname(path), { recursive: true })
    writeFileSync(path, bytes)
  }
  const manual = '01111111-2222-4333-8444-111111111111'
  const steam = '02222222-2222-4333-8444-222222222222'
  const other = '03333333-2222-4333-8444-333333333333'
  const art=Buffer.from('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+aWaEAAAAASUVORK5CYII=','base64')
  const saved = [
    { uuid: manual, name: 'Namesake', source: 'manual', cmd: 'manual-saved-route', 'image-path': '', 'catalog-region': 'Edited' },
    { uuid: steam, name: 'Namesake', source: 'steam', 'steam-appid': '100005', detached: ['saved-steam-shortcut'], 'image-path': '', 'catalog-tags': ['My collection'] },
    { uuid: other, name: 'Another game', source: 'heroic', 'heroic-store': 'epic', 'heroic-app-name': 'Unrelated', 'heroic-install': 'native', 'image-path': join(root,'saved-art.png') },
  ]
  write('apps.json', JSON.stringify({ apps: saved, env: { marker: 'persisted' } }))
  write('saved-art.png',art)
  write('apps.json.repository-v1.json', readFileSync(reference))
  for (const name of ['catalog-inputs','catalog-approved-targets.json']) cpSync(join(example,name),join(root,name),{ recursive: true })
  write('launcher-home/.local/share/Steam/steamapps/appmanifest_100005.acf','"AppState" { "appid" "100005" "name" "Discovered edition" "StateFlags" "4" }')
  write('launcher-home/.config/heroic/legendaryConfig/legendary/installed.json',JSON.stringify({ NewEpic: { app_name: 'NewEpic', title: 'Namesake', is_dlc: false } }))
  write('launcher-home/.config/lutris/games/unrequested.yml','name: Control\nslug: control\n')
  const calls = [], phases = []
  const host = request => {
    const proc = spawnSync(binary,[root],{ cwd: root, input: JSON.stringify(request),encoding: 'utf8' })
    expect(proc.status, proc.error?.message || proc.stderr).toBe(0)
    const reply = JSON.parse(proc.stdout)
    calls.push({ request, reply })
    return reply
  }
  const en = JSON.parse(readFileSync('src_assets/common/assets/web/public/assets/locale/en.json'))
  const nav = path => document.querySelector('#polaris-sidebar a[href$="' + path + '"]')
  const shell = () => document.querySelector('#app').__vue_app__
  const catalog = 'api/library/catalog'
  const requests = []
  vi.stubGlobal('fetch',async (url, opts={}) => {
    const path = new URL(url,window.location.href).pathname.replace(/^\//,'')
    const body = opts.body ? JSON.parse(opts.body) : null
    requests.push(path)
    let data
    if (path === catalog) data = host(body || { action: 'list' })
    else if (path === 'api/apps') data = body ? host({ action: 'save-manual', app: body }) : { ...host({ action:'published' }), current_app:'', current_app_available:true }
    else if (path === 'api/config') data = { status: true, platform: 'linux', locale: 'en' }
    else if (path === 'assets/locale/en.json') data = en
    else if (path === 'api/configLocale') data = { locale:'en' }
    else {
      expect(path).not.toMatch(/(?:launch|pair|stream\/start|games\/import|games\/scan)/)
      data = { status: true }
    }
    return new Response(JSON.stringify(data), { status:data.status === false ? 400 : 200,headers:{'Content-Type':'application/json'} })
  })
  vi.stubGlobal('scrollTo', () => {})
  const previousScroll = HTMLElement.prototype.scrollTo
  HTMLElement.prototype.scrollTo = () => {}
  document.body.innerHTML = '<div id="app"></div>'
  window.history.replaceState({},'', '/#/apps')
  try {
    await import('./main.js')
    const waitFor = async (test, why) => {
      for (let i=0;i<120;i++) {
        await flushPromises()
        if (test()) return
        await pause(10)
      }
      throw new Error(why + ' · ' + document.body.innerText?.slice(-450))
    }
    const findButton = (scope,text) => Array.from(scope.querySelectorAll('button')).find(e => e.textContent.trim() === text)
    const click = async (scope,text) => {
      const button = findButton(scope,text)
      expect(button, text).toBeTruthy()
      expect(button.disabled,text).toBe(false)
      button.click()
      await flushPromises()
    }
    const chooseAddAction = async selector => {
      if (!document.querySelector('[data-library-add-panel]')) await click(document, 'Add games')
      const action = document.querySelector(selector)
      expect(action, selector).toBeTruthy()
      expect(action.disabled).toBe(false)
      action.click()
      await flushPromises()
    }
    await waitFor(() => nav('/plugins') && document.querySelector('[data-library-uuid]'),'Library mount')
    const originalShell = shell()
    const originTargets = host({ action:'targets' }).targets
    expect(originTargets[manual]).not.toBe(originTargets[steam])
    await chooseAddAction('[data-library-add-one]')
    const nameField = document.querySelector('#appName')
    expect(nameField).toBeTruthy()
    nameField.value = 'Manual addition'
    nameField.dispatchEvent(new Event('input',{bubbles:true}))
    await flushPromises()
    await click(document,en._common.save)
    await waitFor(() => !document.querySelector('#appName'),'manual save')
    const baseline = JSON.parse(readFileSync(join(root,'apps.json'))).apps
    expect(baseline.slice(0,3)).toEqual(saved)
    expect(baseline).toHaveLength(4)
    const baselineBytes = readFileSync(join(root,'apps.json'))
    const added = []
    let linked = false
    const checkLibrary = async (phase,connected,hideSteam=false) => {
      if (!document.querySelector('.library-view')) {
        nav('/apps').click()
        await waitFor(() => document.querySelector('.library-view'),'Library navigation')
      }
      if (!document.querySelector('#import-source-heading')) await chooseAddAction('[data-library-add-review]')
      await waitFor(() => document.querySelector('#import-source-heading'),'import controls')
      expect(shell()).toBe(originalShell)
      expect(document.querySelector('#library-sources-title')).toBeNull()
      const choices=Array.from(document.querySelectorAll('[data-source-choice]'),el=>el.dataset.sourceChoice)
      expect(choices,phase).toEqual(connected.slice().sort())
      const expected=baseline.concat(added).filter(a=>!hideSteam || a.uuid!==steam)
      const visible=host({action:'published'}).apps
      expect(visible.map(a=>a.uuid),phase).toEqual(expected.map(a=>a.uuid))
      expect(Array.from(document.querySelectorAll('[data-library-uuid]'),el=>el.dataset.libraryUuid),phase).toEqual(expected.map(a=>a.uuid))
      const targets=host({action:'targets'}).targets
      for (const original of baseline) {
        if (hideSteam && original.uuid===steam) continue
        const row=visible.find(a=>a.uuid===original.uuid)
        const copy={...row}
        if (original.uuid===steam && linked) {
          expect(copy['catalog-source-id']).toBe('steam')
          expect(copy['catalog-record-id']).toBe('steam:100005')
          delete copy['catalog-source-id'];delete copy['catalog-record-id']
        }
        expect(copy,phase).toEqual(original)
        if (originTargets[original.uuid]) expect(targets[original.uuid]).toBe(originTargets[original.uuid])
      }
      for (const row of added) expect(visible.find(a=>a.uuid===row.uuid)).toEqual(row)
      expect(readFileSync(join(root,'saved-art.png'))).toEqual(art)
      phases.push({ phase, choices, uuids:visible.map(a=>a.uuid), targets, saved_sha256:sha(readFileSync(join(root,'apps.json'))), rows:visible })
    }
    const openPlugins = async () => {
      nav('/plugins').click()
      await waitFor(()=>document.querySelector('#library-sources-title'),'Plugins navigation')
      expect(document.querySelector('.library-view')).toBeNull()
    }
    // Cards show the curated title; the declared historical name stays in the card's Details.
    const article = label => Array.from(document.querySelectorAll('article')).find(el=>el.querySelector('[data-plugin-title]')?.textContent===label)
    const install = async (label, action = 'Install') => {
      await waitFor(() => article(label) && findButton(article(label),action) && !findButton(article(label),action).disabled,'installable card')
      expect(document.querySelector('#library-sources-title').textContent).toBe('Marketplace')
      await click(article(label),action)
      await waitFor(() => article(label)?.textContent.includes('Access granted'),'granted after install')
    }
    const change = async (label,action) => { await openPlugins();await waitFor(() => article(label) && findButton(article(label),action) && !findButton(article(label),action).disabled,'installed controls');await click(article(label),action) }
    const discover = async id => {
      await click(document.querySelector('[data-source-choice="'+id+'"]'),'Review Games')
      return calls.filter(c=>c.request.action==='discover').at(-1).reply
    }
    const accept = async (record,action) => {
      await click(document.querySelector('[data-source-record="'+record+'"]'),action)
      expect(calls.filter(c=>['confirm-import','link'].includes(c.request.action)).at(-1).reply.status).toBe(true)
    }
    await checkLibrary('no sources',[])
    await openPlugins();await install('Steam', 'Connect Steam games');await checkLibrary('install grants without importing',['steam'])
    expect(readFileSync(join(root,'apps.json'))).toEqual(baselineBytes)
    await change('Steam','Disconnect Source');await checkLibrary('disconnected before removal',[])
    await change('Steam','Uninstall');await checkLibrary('removed after disconnect',[])
    expect(readFileSync(join(root,'apps.json'))).toEqual(baselineBytes)
    await openPlugins();await install('Steam', 'Connect Steam games');await checkLibrary('reinstall deliberately connects',['steam'])
    await change('Steam','Revoke Access');await checkLibrary('revoke before discovery',[])
    await change('Steam','Grant Access');await checkLibrary('Steam access restored',['steam'])
    expect(calls.every(c=>!c.reply.fixture_launcher_access?.length)).toBe(true)
    const first=await discover('steam')
    expect(first.records).toMatchObject([{ decision:'link',saved_uuid:steam,saved_routes:['saved-steam-shortcut'] }])
    expect(first.fixture_launcher_access.every(p=>p.includes('steamapps'))).toBe(true)
    expect(readFileSync(join(root,'apps.json'))).toEqual(baselineBytes)
    await accept('steam:100005','Confirm Link');linked=true
    await checkLibrary('confirmed exact saved Steam match',['steam'])
    await openPlugins()
    const mirror=JSON.parse(readFileSync(reference)).mirror
    const steamPin='fde2ddf3d2796a2fe7cd834227fba23ffff9d78eddffc5cc574c0600c113124f'
    const { File }=await import('node:buffer')
    const upload=document.querySelector('input[type=file]')
    Object.defineProperty(upload,'files',{value:[new File([readFileSync(join(mirror,'packages',steamPin+'.json'))],'steam.json')]})
    upload.dispatchEvent(new Event('change',{bubbles:true}))
    const pin=document.querySelector('input[maxlength="64"]')
    pin.value=steamPin;pin.dispatchEvent(new Event('input',{bubbles:true}))
    await flushPromises();await click(document,'Review Package')
    const lastWorking=readFileSync(join(root,'apps.json.catalog-v1.json'))
    await click(document,'Update Package')
    expect(document.querySelector('[role=alert]').textContent).toContain('newer version')
    expect(readFileSync(join(root,'apps.json.catalog-v1.json'))).toEqual(lastWorking)
    await checkLibrary('refused update preserves working source',['steam'])
    await openPlugins();await install('Heroic', 'Connect Heroic games');await checkLibrary('both connected',['steam','heroic-epic'])
    const hero=await discover('heroic-epic')
    expect(hero.records).toMatchObject([{ decision:'import',title:'Namesake' }])
    expect(hero.fixture_launcher_access.every(p=>p.includes('heroic'))).toBe(true)
    await accept('heroic:epic:NewEpic','Confirm Import')
    added.push(JSON.parse(readFileSync(join(root,'apps.json'))).apps.at(-1))
    expect(added[0]['heroic-app-name']).toBe('NewEpic')
    expect(added[0].detached[0]).toContain('NewEpic')
    await checkLibrary('confirmed separate Heroic namesake',['steam','heroic-epic'])
    await change('Steam','Disconnect Source');await checkLibrary('disabled',['heroic-epic'])
    await change('Steam','Connect Source');await checkLibrary('enabled',['steam','heroic-epic'])
    await change('Steam','Revoke Access');await checkLibrary('revoked',['heroic-epic'])
    await click(document.querySelector('[data-visibility="steam"]'),'Preview Games to Hide')
    expect(document.querySelector('[data-visibility="steam"] li').textContent).toContain(steam)
    await checkLibrary('preview only',['heroic-epic'])
    await click(document,'Hide These Games');await checkLibrary('hidden',['heroic-epic'],true)
    await change('Steam','Uninstall');await checkLibrary('removed with deliberate hide',['heroic-epic'],true)
    await openPlugins();await install('Steam', 'Connect Steam games');await checkLibrary('reinstall does not undo deliberate hide',['heroic-epic','steam'],true)
    await click(document.querySelector('[data-visibility="steam"]'),'Undo Hide');await checkLibrary('undo restores only reviewed UUID',['heroic-epic','steam'])
    for (const label of ['Launcher Icons','Library by Source']) {
      await openPlugins();await install(label);await checkLibrary(label+' installed',['heroic-epic','steam'])
      await change(label,'Revoke Access');await checkLibrary(label+' revoked',['heroic-epic','steam'])
      await change(label,'Grant Access');await checkLibrary(label+' restored',['heroic-epic','steam'])
    }
    await openPlugins();await install('Workshop Shelf');await checkLibrary('kit example connected',['heroic-epic','steam','workshop-shelf'])
    const portable=await discover('workshop-shelf')
    expect(portable.records.map(g=>g.record_id)).toEqual(['paper-deluxe','paper-standard'])
    expect(portable.fixture_launcher_access).toEqual(['catalog-approved-targets.json','catalog-inputs/workshop-shelf/records.json'])
    await accept('paper-deluxe','Confirm Import')
    added.push(JSON.parse(readFileSync(join(root,'apps.json'))).apps.at(-1))
    expect(added[1]['catalog-launch']).toEqual({action:'desktop-id',target:'org.example.PaperDeluxe.desktop'})
    await checkLibrary('approved typed target imported',['heroic-epic','steam','workshop-shelf'])
    expect((await discover('workshop-shelf')).records.map(g=>g.decision)).toEqual(['linked','import'])
    expect(calls.every(c=>!(c.reply.fixture_launcher_access || []).some(path=>path.includes('lutris')))).toBe(true)
    expect(requests.some(path=>/apps\/launch|games\/launch/.test(path))).toBe(false)
  } finally {
    if (previousScroll) HTMLElement.prototype.scrollTo = previousScroll
    else delete HTMLElement.prototype.scrollTo
    if (receipts) writeFileSync(receipts+'.journey.json',JSON.stringify({root,fixture:binary,fixture_sha256:sha(readFileSync(binary)),requests,calls,phases},null,2))
  }
}, 40000)
