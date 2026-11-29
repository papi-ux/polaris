import { readFileSync } from 'node:fs'
import { join } from 'node:path'
import process from 'node:process'
import { describe, expect, it, vi } from 'vitest'

import { createNavSections, flattenNavItems, getNavItemByPath } from './nav-metadata.js'
import {
  createCommandActions,
  executeCommandAction,
  filterCommandActions,
  scoreCommandAction,
} from './command-actions.js'

const labels = {
  'navbar.group_streaming': 'Streaming',
  'navbar.group_host': 'Host',
  'navbar.group_support': 'Support',
  'navbar.group_labs': 'Labs',
  'navbar.dashboard': 'Mission Control',
  'navbar.library': 'Library',
  'navbar.pairing': 'Devices',
  'navbar.spaces': 'Spaces',
  'navbar.browser_stream': 'Browser Stream',
  'navbar.settings': 'Settings',
  'navbar.security': 'Security',
  'navbar.system': 'System & Updates',
  'navbar.troubleshoot': 'Doctor & Support',
  'command_palette.actions.audio': 'Audio Settings',
  'command_palette.actions.display': 'Display Settings',
  'command_palette.actions.ai': 'AI Optimization',
  'command_palette.actions.network': 'Network Access',
  'command_palette.actions.restart': 'Restart Polaris',
  'command_palette.actions.quit': 'Quit Polaris',
  'command_palette.restart_sent': 'Restart requested',
  'command_palette.quit_sent': 'Quit requested',
}

function t(key) {
  return labels[key] || key
}

describe('navigation metadata shell', () => {
  it('builds the sidebar from shared route metadata with Moonlight-friendly streaming language', () => {
    const sections = createNavSections(t)
    const items = flattenNavItems(sections)

    expect(sections.map((section) => section.key)).toEqual(['streaming', 'host', 'support', 'labs'])
    expect(items.every((item) => item.shortcut === undefined)).toBe(true)
    expect(items.map((item) => item.to)).toEqual([
      '/',
      '/apps',
      '/plugins',
      '/pin',
      '/spaces',
      '/config',
      '/password',
      '/info',
      '/troubleshooting',
      '/browser-stream',
    ])

    const browserStream = getNavItemByPath(sections, '/browser-stream')
    expect(browserStream).toMatchObject({
      label: 'Browser Stream',
      sectionLabel: 'Labs',
      commandId: 'browser-stream',
      badge: 'Experimental',
    })
    expect(browserStream.aliases).toEqual(expect.arrayContaining(['moonlight', 'stream', 'streaming', 'webrtc']))
  })

  it('names the Marketplace, keeps plugins searchable, and distinguishes it from the Library on the icon-only rail', () => {
    const sections = createNavSections(t)
    const geometry = (route) => {
      const { icon } = getNavItemByPath(sections, route)
      const svg = new DOMParser().parseFromString(icon, 'image/svg+xml')
      return Array.from(svg.querySelectorAll('path'), (path) => path.getAttribute('d'))
    }
    expect(getNavItemByPath(sections, '/plugins')).toMatchObject({ label: 'Marketplace', aliases: expect.arrayContaining(['plugins']) })
    const library = geometry('/apps')
    const plugins = geometry('/plugins')
    expect(library.length).toBeGreaterThan(0)
    expect(plugins.length).toBeGreaterThan(0)
    expect(plugins).not.toEqual(library)
  })

  it('keeps Labs metadata searchable without repeating the experimental badge in the narrow sidebar', () => {
    const app = readFileSync(join(process.cwd(), 'src_assets/common/assets/web/App.vue'), 'utf8')

    expect(app).toContain("item.badge && section.key !== 'labs'")
    expect(app).toContain(':aria-label="item.badge ? `${item.label}, ${item.badge}` : item.label"')
  })
})

describe('command action registry', () => {
  it('derives navigation commands and aliases from shared nav metadata', () => {
    const router = { push: vi.fn() }
    const actions = createCommandActions({ t, router })

    expect(actions.filter((action) => action.group === 'Navigation').map((action) => action.id)).toEqual([
      'dashboard',
      'apps',
      'plugins',
      'pairing',
      'spaces',
      'config',
      'password',
      'info',
      'troubleshooting',
      'browser-stream',
    ])

    expect(filterCommandActions(actions, 'moonlight')[0]).toMatchObject({ id: 'browser-stream', hint: '/browser-stream' })
    expect(filterCommandActions(actions, 'game library')[0]).toMatchObject({ id: 'apps', hint: '/apps' })
    expect(filterCommandActions(actions, 'docker')[0]).toMatchObject({ id: 'spaces', label: 'Spaces' })
    expect(filterCommandActions(actions, 'pairing')[0]).toMatchObject({ id: 'pairing', label: 'Devices' })
    expect(filterCommandActions(actions, 'doctor')[0]).toMatchObject({ id: 'troubleshooting', label: 'Doctor & Support' })
    expect(scoreCommandAction(actions.find((action) => action.id === 'apps'), 'library')).toBeGreaterThan(0)
    expect(actions.filter((action) => action.group === 'Navigation').every((action) => action.icon === '→')).toBe(true)
  })

  it('requires confirmation before running dangerous host palette actions', async () => {
    const router = { push: vi.fn() }
    const fetchImpl = vi.fn(() => Promise.resolve({ ok: true }))
    const toast = vi.fn()
    const confirmDangerousAction = vi.fn(() => Promise.resolve(false))
    const actions = createCommandActions({ t, router, fetchImpl, toast })

    const restart = actions.find((action) => action.id === 'restart')
    const quit = actions.find((action) => action.id === 'quit')
    expect(restart.dangerous).toBe(true)
    expect(quit.dangerous).toBe(true)

    await expect(executeCommandAction(restart, { confirmDangerousAction })).resolves.toBe(false)
    expect(confirmDangerousAction).toHaveBeenCalledWith(restart)
    expect(fetchImpl).not.toHaveBeenCalled()

    confirmDangerousAction.mockResolvedValueOnce(true)
    await expect(executeCommandAction(restart, { confirmDangerousAction })).resolves.toBe(true)
    expect(fetchImpl).toHaveBeenCalledWith('./api/restart', { method: 'POST' })
    expect(toast).toHaveBeenCalledWith('Restart requested', 'info')
  })

  it('opens existing Spaces flows for management and device access without sending a mutation', async () => {
    const router = { push: vi.fn() }
    const fetchImpl = vi.fn()
    const confirmDangerousAction = vi.fn()
    const actions = createCommandActions({ t, router, fetchImpl })
    const spacesActions = actions.filter(action => action.group === 'Spaces')
    expect(spacesActions.map(action => action.label)).toEqual(['Create or Manage Spaces', 'Spaces Device Access'])

    for (const query of ['create space', 'rename space', 'archive space', 'restore space', 'delete space']) {
      const action = filterCommandActions(actions, query)[0]
      expect(action.id, query).toBe('spaces-manage')
      await expect(executeCommandAction(action, { confirmDangerousAction })).resolves.toBe(true)
      expect(router.push).toHaveBeenLastCalledWith('/spaces')
    }
    const access = filterCommandActions(actions, 'spaces device access')[0]
    expect(access.id).toBe('spaces-device-access')
    await executeCommandAction(access, { confirmDangerousAction })
    expect(router.push).toHaveBeenLastCalledWith('/spaces')
    // Changes stay with the Spaces UI's availability, permission and confirmation guards.
    expect(fetchImpl).not.toHaveBeenCalled()
    expect(confirmDangerousAction).not.toHaveBeenCalled()
  })

  it('exposes lightweight roadmap hooks for fuzzy scoring and recent commands', () => {
    const actions = createCommandActions({ t, router: { push: vi.fn() } })

    expect(scoreCommandAction(actions.find((action) => action.id === 'apps'), 'apps')).toBeGreaterThan(
      scoreCommandAction(actions.find((action) => action.id === 'apps'), 'app'),
    )
    expect(filterCommandActions(actions, '', { recentCommandIds: ['config'] })[0]).toMatchObject({ id: 'config' })
  })
})
