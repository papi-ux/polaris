import { describe, expect, it } from 'vitest'
import { sourceCapability, storeLabel } from './marketplace-capability.js'

describe('Linux game source disclosures', () => {
  it('describes exact Eden formats and both supported installations', () => {
    const text = sourceCapability({ id: 'eden', store: 'eden', api: 6, kind: 'source' })
    expect(text).toContain('NRO, NSP and XCI')
    expect(text).toContain('native or Flatpak Eden')
    expect(storeLabel('eden')).toBe('Eden')
  })

  it('keeps the installed database scope specific to the new Lutris source', () => {
    const row = { id: 'lutris', store: 'lutris', api: 6, kind: 'source' }
    expect(sourceCapability(row)).toBe('Choose individual games from your native or Flatpak Lutris library to add to Polaris.')
    expect(sourceCapability({ ...row, api: 1 })).not.toBe(sourceCapability(row))
    expect(storeLabel('lutris')).toBe('Lutris')
  })

  it.each([
    ['steam', 'steam-publisher-cache-v1', 'publisher artwork already on this PC'],
    ['lutris', 'lutris-cover-icon-v1', 'local cover and icon'],
  ])('names the artwork imported by the reviewed %s source', (id, scope, expected) => {
    const row = { kind: 'source', api: 14, id, store: id, native_artwork: scope }
    expect(sourceCapability(row)).toContain(expected)
    expect(sourceCapability({ ...row, native_artwork: undefined })).not.toContain(expected)
  })
})
