import { describe, expect, it } from 'vitest'
import en from './public/assets/locale/en.json'
import enGB from './public/assets/locale/en_GB.json'
import enUS from './public/assets/locale/en_US.json'
import { appPayloadForSave } from './app-launch-as.js'

describe('English console editorial labels', () => {
  it.each([
    [en.pin.pairing_access_title, 'Access for This Device'],
    [en.pin.recording_authorized, 'Approve Recordings for This Device'],
    [en.pin.unpair_single_action, 'Unpair This Device'],
    [en.config.pyrowave_card_route, 'Route to the Encoder'],
    [en.config.ai_reset_defaults, 'Reset Defaults'],
    [en.config.ai_refresh_list, 'Refresh List'],
    [en.config.ai_test_explanation, 'Test Explanation'],
    [en.index.check_again, 'Check Again'],
    [en.index.update_details, 'Update Details'],
    [en.dashboard.open_priority_fix, 'Open Priority Fix'],
    [en.dashboard.docs_link, 'Mission Control Guide'],
    [en.spaces.download, 'Download and Prepare'],
    [en.spaces.guide_docker, 'Docker Setup Guide'],
    [en.troubleshooting.report_problem, 'Report a Problem'],
    [en.welcome.ai_refresh_models, 'Refresh List'],
  ])('uses the published English label %s → %s', (actual, expected) => {
    expect(actual).toBe(expected)
  })

  it.each([enGB, enUS])('uses the first-run instructions and names in regional English', locale => {
    expect(locale.welcome.create_creds).toBe(en.welcome.create_creds)
    expect(locale.welcome.confirm_password).toBe('Confirm Password')
    expect(locale.navbar.pin).toBe('PIN')
  })

  it.each(['Player shelf', 'Player Shelf', 'pLaYeR sHeLf'])('keeps the exact saved region %s', (region) => {
    const entry = { name: 'My Flatpak name', 'catalog-region': region, source: 'catalog' }
    expect(appPayloadForSave(entry)).toEqual(entry)
  })
})
