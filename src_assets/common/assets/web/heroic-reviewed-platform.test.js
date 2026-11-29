import { flushPromises, mount } from '@vue/test-utils'
import { expect, it, vi } from 'vitest'
import { spawnSync } from 'node:child_process'
import { copyFileSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { join } from 'node:path'
import LibrarySourceReview from './components/LibrarySourceReview.vue'

const fixture = process.env.POLARIS_CATALOG_FIXTURE
const reference = process.env.POLARIS_CATALOG_REPOSITORY_REF

it.runIf(fixture && reference)('shows the reviewed platform and saves it to an already linked game only on confirmation', async () => {
  const root = mkdtempSync(join(tmpdir(), 'heroic-platform-'))
  const apps = join(root, 'apps.json')
  const id = 'heroic-epic'
  const saved = { uuid: '05f39c53-1f1b-4804-a1c5-1db374498095', name: 'Player name', source: 'heroic',
    'heroic-app-name': 'Sample', 'heroic-store': 'epic', 'heroic-runner': 'legendary', 'heroic-install': 'native',
    'catalog-source-id': id, 'catalog-record-id': 'heroic:epic:Sample', 'catalog-region': 'Player region' }
  const original = JSON.stringify({ apps: [saved] })
  const call = body => {
    const p = spawnSync(fixture, [root], { input: JSON.stringify(body), encoding: 'utf8' })
    expect(p.status, p.stderr).toBe(0)
    const response = JSON.parse(p.stdout)
    expect(response.status, response.error).toBe(true)
    return response
  }
  let view
  try {
    writeFileSync(apps, original)
    copyFileSync(reference, join(root, 'apps.json.repository-v1.json'))
    const { index_sha256 } = JSON.parse(readFileSync(reference, 'utf8'))
    const { candidate } = call({ action: 'inspect', repository: id, index_sha256 })
    call({ action: 'install', id, repository: id, index_sha256, confirmed: candidate.digest, grant: false, revision: call({ action: 'list' }).revision })
    call({ action: 'grant', id, revision: call({ action: 'list' }).revision })
    const directory = join(root, 'launcher-home/.config/heroic/legendaryConfig/legendary')
    mkdirSync(directory, { recursive: true })
    writeFileSync(join(directory, 'installed.json'), JSON.stringify({ Sample: { app_name: 'Sample', title: 'Source name', platform: 'Win64', is_dlc: false } }))
    vi.stubGlobal('fetch', async (url, options) => {
      expect(url).toBe('./api/library/catalog')
      return { ok: true, json: async () => call(JSON.parse(options.body)) }
    })
    view = mount(LibrarySourceReview, { global: { stubs: { RouterLink: true } } })
    await flushPromises()
    const press = async label => {
      const button = view.findAll('button').find(b => b.text() === label)
      expect(button, label).toBeDefined()
      await button.trigger('click')
      await flushPromises()
    }
    await press('Review Games')
    expect(view.get('[data-source-record]').text()).toContain('Platform · windows')
    expect(readFileSync(apps, 'utf8')).toBe(original)
    await press('Save Platform')
    expect(JSON.parse(readFileSync(apps, 'utf8')).apps).toEqual([{ ...saved, 'heroic-platform': 'windows' }])
    await press('Review Games')
    expect(view.get('[data-source-record]').text()).toContain('Linked')
    expect(view.get('[data-source-record]').find('button').exists()).toBe(false)
  } finally {
    view?.unmount()
    vi.unstubAllGlobals()
    rmSync(root, { recursive: true, force: true })
  }
})
