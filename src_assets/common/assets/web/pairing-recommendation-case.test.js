import { shallowMount } from '@vue/test-utils'
import { routeLocationKey, routerKey } from 'vue-router'
import { describe, expect, it, vi } from 'vitest'
import en from './public/assets/locale/en.json'
import PinView from './views/PinView.vue'

describe('recommendations in the saved device editor', () => {
  it('keeps the native low-confidence fallback neutral for both default and custom saved profiles', () => {
    const client = { uuid: 'fixture-device', name: 'my device NAME' }
    const fallback = {
      status: true, source: 'device_db', confidence: 'low', signals_used: ['safe_defaults'],
      reasoning: "Unknown device 'my device NAME' — using client defaults",
    }
    const t = key => key.split('.').reduce((value, part) => value?.[part], en) ?? key
    vi.stubGlobal('fetch', vi.fn().mockResolvedValue({ ok: true, json: async () => ({}) }))
    let wrapper
    try {
      wrapper = shallowMount(PinView, { global: { mocks: { $t: t }, provide: {
        i18n: { t }, [routeLocationKey]: { query: {}, path: '/pin' }, [routerKey]: { replace: vi.fn() },
      }, stubs: { 'router-link': true } } })
      wrapper.vm.recommendationSuggestions = { [client.uuid]: fallback }
      for (const saved of [{}, { display_mode: '1280x720x60', hdr: true, color_range: 1 }]) {
        wrapper.vm.profiles = { [client.name]: saved }
        expect(wrapper.vm.clientRecommendationState(client)).toEqual({ label: 'No Recommendation', tone: 'neutral' })
      }
      wrapper.vm.recommendationSuggestions = { [client.uuid]: { ...fallback, confidence: 'high', reasoning: 'Known device' } }
      expect(wrapper.vm.clientRecommendationState(client)).toEqual({ label: 'Custom Profile', tone: 'warn' })
    } finally {
      wrapper?.unmount()
      vi.unstubAllGlobals()
    }
  })
})
