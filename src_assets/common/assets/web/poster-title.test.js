import { describe, expect, it } from 'vitest'
import { mount } from '@vue/test-utils'
import PosterImage from './components/PosterImage.vue'
import { TITLE_SIZES, titleCardSize, titleEms, titleWords } from './poster-title.js'

// The missing-poster title card (cover-design.md): the reference 52px on 400 is 13cqi, and longer or wider
// names step down so the whole name fits between the mark and the clear bottom.
describe('title card sizes', () => {
  it('keeps the reference size for ordinary names', () => {
    for (const name of ['Ys', 'Longshot', 'Twin Edition', 'Skyline FM', 'Harbor Atlas']) expect(titleCardSize(name)).toBe(13)
  })
  it('steps down for long and wide names, never below the smallest size', () => {
    const long = titleCardSize('The Long Night of the Lantern Keepers: Definitive Anniversary Edition')
    // Eighteen CJK characters wrap to four reference lines; twice as many step down.
    expect(titleCardSize('星の海をわたる長い旅路の物語 完全版')).toBe(13)
    const cjk = titleCardSize('星の海をわたる長い旅路の物語 完全版 星の海をわたる長い旅路の物語 完全版')
    expect(long).toBeLessThan(13)
    expect(cjk).toBeLessThan(13)
    expect(TITLE_SIZES).toContain(long)
    expect(titleCardSize('W'.repeat(400))).toBe(TITLE_SIZES.at(-1))
  })
  it('keeps an ordinary word whole by stepping down, and leaves an over-long token to break', () => {
    // "Clockmaker's" is about 7.2em: too wide for a line at 13 and 11.5cqi, whole at 10.
    for (const name of ["The Clockmaker's Last Expedition", 'The Clockmaker’s Last Expedition']) expect(titleCardSize(name)).toBe(10)
    expect(titleWords('Half-Life / Blue Shift 星の海')).toEqual(['Half', 'Life', 'Blue', 'Shift'])
    // No size holds this 46-letter token on one line, so it breaks; its size follows its line count alone.
    expect(titleCardSize('Hyperdimensionalchronoarchitectonicexpeditions')).toBe(11.5)
  })
  it('counts wide scripts and emoji as full ems and graphemes once', () => {
    expect(titleEms('ab')).toBeCloseTo(1.2)
    expect(titleEms('星星')).toBe(2)
    expect(titleEms('👩‍🚀')).toBe(1)
    expect(titleEms('')).toBe(0)
  })
})

describe('the title card', () => {
  it('draws the mark, the rule and the whole name, in the name’s own direction, with no tint of its own', () => {
    const view = mount(PosterImage, { props: { name: 'رحلة نجم الشمال الطويلة' } })
    const card = view.get('[data-poster-fallback]')
    expect(card.attributes('role')).toBe('img')
    expect(card.attributes('aria-label')).toBe('رحلة نجم الشمال الطويلة artwork unavailable')
    expect(card.find('[data-poster-mark]').attributes('aria-hidden')).toBe('true')
    expect(card.find('[data-poster-rule]').exists()).toBe(true)
    expect(card.get('[data-poster-title]').text()).toBe('رحلة نجم الشمال الطويلة')
    // The title inherits the caption's direction, so dir=auto on the caption sees the name's own text.
    expect(card.get('[data-poster-title]').attributes('dir')).toBeUndefined()
    expect(card.get('.poster-caption').attributes('dir')).toBe('auto')
    expect(card.get('[data-poster-title]').attributes('lang')).toBeUndefined()
    // No per-name colour mix or angle: the field is the theme's own.
    expect(view.get('[data-poster-image]').attributes('style') || '').toBe('')
    expect(card.findAll('[tabindex], a, button')).toHaveLength(0)
    view.unmount()
  })
  it('marks a kana title as Japanese, so it breaks between phrases', () => {
    const view = mount(PosterImage, { props: { name: '星の海をわたる長い旅路の物語 完全版' } })
    expect(view.get('[data-poster-title]').attributes('lang')).toBe('ja')
    view.unmount()
  })
  it('hides the whole card under a genuine poster, and the name is its only text', async () => {
    const view = mount(PosterImage, { props: { name: 'Harbor Atlas', src: '/poster.png' } })
    expect(view.get('[data-poster-fallback]').classes()).toContain('is-covered')
    expect(view.get('[data-poster-fallback]').attributes('aria-hidden')).toBe('true')
    expect(view.get('[data-poster-fallback]').text()).toBe('Harbor Atlas')
    view.unmount()
  })
  it('sizes a long name below the reference', () => {
    const view = mount(PosterImage, { props: { name: 'The Long Night of the Lantern Keepers: Definitive Anniversary Edition' } })
    expect(view.get('.poster-caption').attributes('style')).toMatch(/--poster-title-size: (\d+(\.\d+)?)cqi/)
    expect(Number(view.get('.poster-caption').attributes('style').match(/([\d.]+)cqi/)[1])).toBeLessThan(13)
    view.unmount()
  })
})
