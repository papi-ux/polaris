// The missing-poster title card's type size (#739 artwork follow-up, cover-design.md). Sizes are in cqi of the
// poster's width, so every tile follows the 400×600 reference: 13cqi is the reference's 52px. A long or wide
// (CJK, emoji) name steps down until its estimated lines fit the space between the mark and the bottom clear
// area; PosterImage then checks the drawn lines and steps down again if the estimate was short.
export const TITLE_SIZES = [13, 11.5, 10, 8.75, 7.5, 6.5]
// The block runs from just below the mark to 77.5% of the height: 150 − 33.75 − 45 cqi, less the rule and its gap.
const TITLE_HEIGHT = 150 - 33.75 - 45 - 6.25
const LINE_WIDTH = 80
const LINE_HEIGHT = 1.08
const wide = /[ᄀ-ᅟ⺀-꓏가-힣豈-﫿︰-﹏＀-｠￠-￦\p{Extended_Pictographic}]/u
const segmenter = typeof Intl !== 'undefined' && Intl.Segmenter ? new Intl.Segmenter(undefined, { granularity: 'grapheme' }) : null
const graphemes = text => segmenter ? Array.from(segmenter.segment(text), part => part.segment) : Array.from(text)

// The name's width in ems at the title's weight: wide scripts a full em, spaces narrow, the rest about 0.6.
export function titleEms(name) {
  return graphemes(name).reduce((sum, part) => sum + (wide.test(part) ? 1 : /\s/u.test(part) ? 0.3 : 0.6), 0)
}

// The words a line may only break between: runs between spaces, hyphens and slashes, without wide characters
// (those break between characters or phrases anyway).
export function titleWords(name) {
  return (name || '').split(/[\s\-‐–—/]+/u).filter(word => word && !wide.test(word))
}

// The largest size whose estimated lines fit and whose longest word fits a line, so a word stays whole while a
// smaller size can hold it. A token too long for a line even at the smallest size is left to break.
export function titleCardSize(name) {
  const ems = titleEms(name || '')
  const smallest = TITLE_SIZES.at(-1)
  const longest = Math.max(0, ...titleWords(name).map(titleEms).filter(word => word * smallest <= LINE_WIDTH))
  for (const size of TITLE_SIZES) {
    const lines = Math.max(1, Math.ceil((ems * size) / (LINE_WIDTH * 0.9)))
    if (lines * size * LINE_HEIGHT <= TITLE_HEIGHT && longest * size <= LINE_WIDTH) return size
  }
  return smallest
}
