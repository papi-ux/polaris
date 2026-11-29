import { afterEach, expect, it, vi } from 'vitest'
import { flushPromises, mount } from '@vue/test-utils'
import LibraryCatalog from './components/LibraryCatalog.vue'

let view
let container
afterEach(() => {
  view?.unmount()
  container?.remove()
  vi.unstubAllGlobals()
})

function source(host, digit) {
  return { source_id: host, origin: 'https://' + host, url: 'https://' + host + '/plugins/index.json',
    version: '1.0.0', index_sha256: digit.repeat(64), package_count: 1 }
}
const first = source('first.test', '1'), second = source('second.test', '2')
function listed(repo) {
  return { id: 'game-counts', name: 'Game Counts', version: '1.0.0', kind: 'tool', api: 1, compatible: true,
    origin: 'community', trust: 'community-pinned', source_id: repo.source_id, repository_url: repo.url,
    repository_origin: repo.origin, index_sha256: repo.index_sha256, digest: (repo === first ? 'a' : 'b').repeat(64) }
}
const inspected = repo => ({ ...listed(repo), access: 'Count saved games by source.', publisher: 'A community author' })

async function open(sources = []) {
  let repositories = [...sources], packages = [], revision = 3
  const calls = []
  const listing = () => ({ status: true, packages, repositories, revision, host_api: 11, order: [] })
  const browse = () => ({ ...listing(), available: repositories.map(listed) })
  vi.stubGlobal('fetch', vi.fn(async (url, opts = {}) => {
    if (!url.endsWith('api/library/catalog')) return { ok: true, json: async () => ({ platform: 'linux' }) }
    const req = opts.body ? JSON.parse(opts.body) : { action: 'list' }
    calls.push(req)
    const repo = [first, second].find(item => req.source_id === item.source_id || req.url === item.url)
    let result = listing()
    switch (req.action) {
      case 'browse': result = browse(); break
      case 'repository-preview':
        result = { status: true, revision, repository: { ...repo, offers: [listed(repo)] } }
        break
      case 'repository-add':
        repositories = [...repositories, repo]
        revision++
        result = browse()
        break
      case 'repository-remove':
        repositories = repositories.filter(item => item.source_id !== req.source_id)
        revision++
        result = browse()
        break
      case 'repository-refresh':
        result = { status: false, error: 'Repository is offline.' }
        break
      case 'inspect': result = { status: true, candidate: inspected(repo) }; break
      case 'install':
        packages = [{ ...inspected(repo), installed: true, enabled: true, state: 'denied', granted: false }]
        revision++
        result = listing()
        break
    }
    return { ok: result.status, json: async () => result }
  }))
  container = document.body.appendChild(document.createElement('div'))
  view = mount(LibraryCatalog, { attachTo: container, global: { mocks: { $t: key => key }, stubs: { RouterLink: { template: '<a><slot /></a>' } } } })
  await flushPromises()
  return calls
}

async function click(selector) {
  await view.get(selector).trigger('click')
  await flushPromises()
}

it('previews one URL and only adds its offers after the owner chooses Add Repository', async () => {
  const calls = await open()
  await click('[data-repository-manager]')
  const input = view.get('[data-repository-url]')
  expect(document.activeElement).toBe(input.element)
  await input.setValue(first.url)
  await view.get('.repository-form').trigger('submit')
  await flushPromises()
  expect(calls.at(-1)).toEqual({ action: 'repository-preview', url: first.url })
  expect(view.get('[data-repository-preview-result]').text()).toContain(first.url)
  expect(view.find('[data-plugin="game-counts"]').exists()).toBe(false)
  await click('[data-repository-add]')
  expect(calls.at(-1)).toEqual({ action: 'repository-add', url: first.url, index_sha256: first.index_sha256, revision: 3 })
  expect(view.get('[data-community-origin]').text()).toContain(first.url)
  expect(view.get('[data-plugin-group="discover"]').text()).toBe('Discover')
  expect(view.get('[data-community-review]').text()).toBe('Review Plugin')
  expect(calls.some(req => ['inspect', 'install', 'grant'].includes(req.action))).toBe(false)
})

it('reviews the chosen repository when two publishers offer the same ID and keeps the installed origin after removing it', async () => {
  const calls = await open([first, second])
  expect(view.findAll('[data-plugin="game-counts"]')).toHaveLength(2)
  expect(calls.some(req => req.action === 'inspect')).toBe(false)
  await click('[data-source-id="second.test"] [data-community-review]')
  expect(calls.at(-1)).toEqual({ action: 'inspect', repository: 'game-counts', source_id: second.source_id,
    index_sha256: second.index_sha256, package_sha256: listed(second).digest })
  expect(view.get('[data-package-review]').text()).toContain(second.url)
  expect(view.get('[data-update-access]').text()).toContain('Count saved games by source.')
  await view.get('[data-package-review]').findAll('button').find(b => b.text() === 'Install Package').trigger('click')
  await flushPromises()
  expect(calls.at(-1)).toMatchObject({ action: 'install', source_id: second.source_id, grant: false, confirmed: listed(second).digest })
  expect(view.get('[data-source-id="first.test"]').text()).toContain('View Installed Plugin')
  expect(view.get('[data-source-id="second.test"]').text()).toContain('Grant Access')
  await click('[data-repository-manager]')
  await click('[data-repository-id="second.test"] [data-repository-remove]')
  expect(calls.some(req => req.action === 'repository-remove')).toBe(false)
  await click('[data-repository-confirm-remove]')
  expect(calls.at(-1)).toMatchObject({ action: 'repository-remove', source_id: second.source_id, revision: 4 })
  await click('[data-filter="installed"]')
  expect(view.findAll('article[data-plugin]')).toHaveLength(1)
  expect(view.get('[data-community-origin]').text()).toContain(second.url)
})

it('keeps the saved repository available when refreshing it fails', async () => {
  const calls = await open([first])
  await click('[data-repository-manager]')
  await click('[data-repository-refresh]')
  expect(view.get('[role="alert"]').text()).toContain('Repository is offline.')
  expect(view.get('[data-repository-id]').text()).toContain(first.url)
  expect(view.get('[data-community-review]').exists()).toBe(true)
  expect(calls.filter(req => req.action === 'repository-refresh')).toHaveLength(1)
})
