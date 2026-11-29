// Only File objects explicitly selected in the browser can supply media.
// ROM paths are record labels and matching keys. They are never opened.
const encoder = new TextEncoder()
const safeText = (value, max) => value && encoder.encode(value).length <= max && !/[\u0000-\u001f\u007f]/.test(value)
const allowedImage = /\.(png|jpe?g|webp)$/i
const roles = { poster: { tags: ['image', 'thumbnail'], folders: ['covers'] },
  hero: { tags: ['fanart'], folders: ['screenshots', 'fanart'] }, logo: { tags: ['marquee'], folders: ['marquees'] } }

export function relativeName(raw) {
  const path = raw?.trim().replace(/^(?:\.\/)+/, '')
  if (!safeText(path, 1024) || /[\\:%?#]/.test(path) || path.startsWith('~') ||
      path.split('/').some(part => !part || part === '.' || part === '..')) return ''
  return path
}

export function parseGamelist(text) {
  if (!text || encoder.encode(text).length > 4 * 1024 * 1024) throw new Error('Choose a gamelist.xml up to 4 MiB.')
  const content = text.replace(/^\uFEFF?\s*<\?xml\s[^?]*\?>/i, '')
  if (/<!\s*(?:DOCTYPE|ENTITY)\b|<\?/i.test(content)) throw new Error('Choose a gamelist without external declarations.')
  // ES-DE can serialize alternativeEmulator alongside gameList.
  const xml = new DOMParser().parseFromString('<document>' + content + '</document>', 'application/xml')
  const lists = [...xml.documentElement.children].filter(item => item.tagName === 'gameList')
  if (xml.getElementsByTagName('parsererror').length || lists.length !== 1) throw new Error('This file does not contain a readable game list.')
  const games = [...lists[0].children].filter(item => item.tagName === 'game')
  if (games.length > 12000) throw new Error('Choose a single system gamelist with at most 12,000 games.')
  const records = []
  for (const [index, game] of games.entries()) {
    const data = Object.create(null)
    for (const el of game.children) if (!el.children.length && !(el.tagName in data)) data[el.tagName] = el.textContent.trim()
    const path = relativeName(data.path), title = data.name || path.split('/').pop()?.replace(/\.[^.]+$/, '')
    if (!path || !safeText(title, 240)) continue
    const fields = {}, media = {}
    for (const [tag, name, limit] of [['desc','description',2800],['developer','developer',240],['publisher','publisher',240],['players','players',40],['region','region',80]]) {
      const value = data[tag]?.replace(/\s+/gu, ' ').trim()
      if (safeText(value, limit)) fields[name] = value
    }
    const genres = [...new Set((data.genre || '').split(/\s+\/\s+|\s*;\s*/u).map(v => v.trim()).filter(Boolean))]
    if (genres.length && genres.length <= 20 && genres.every(v => safeText(v, 80))) fields.genres = genres
    for (const [role, spec] of Object.entries(roles)) media[role] = spec.tags.map(tag => relativeName(data[tag])).filter(v => allowedImage.test(v))
    records.push({ index, title, path, fields, media })
  }
  return records
}

export async function localRecordId(record) {
  const bytes = await crypto.subtle.digest('SHA-256', encoder.encode(JSON.stringify([record.index, record.path, record.title])))
  return Array.from(new Uint8Array(bytes), b => b.toString(16).padStart(2, '0')).join('')
}

export function indexMedia(files) {
  if (files.length > 20000) throw new Error('Choose the media folder for just one system.')
  const index = new Map()
  for (const file of files) {
    const path = relativeName(file.webkitRelativePath)
    if (!path || !allowedImage.test(path) || !path.includes('/')) continue
    for (const alias of [path, path.slice(path.indexOf('/') + 1)]) {
      if (index.has(alias) && index.get(alias) !== file) index.set(alias, null)
      else index.set(alias, file)
    }
  }
  return index
}

export function matchingMedia(record, index) {
  const images = []
  const stem = record.path.replace(/\.[^./]+$/, '')
  for (const [role, spec] of Object.entries(roles)) {
    const paths = [...record.media[role]]
    for (const folder of spec.folders) for (const ext of ['png','jpg','jpeg','webp','PNG','JPG','JPEG','WEBP']) paths.push(folder + '/' + stem + '.' + ext)
    const seen = new Set()
    for (const path of paths) {
      const file = index.get(path)
      if (file && !seen.has(file)) { seen.add(file); images.push({role, file, path}) }
    }
  }
  return images
}

function base64(blob) {
  return new Promise((resolve, reject) => {
    const reader = new FileReader()
    reader.onerror = () => reject(new Error('This image could not be read.'))
    reader.onload = () => resolve(reader.result.split(',')[1])
    reader.readAsDataURL(blob)
  })
}
export async function selectedPng(file) {
  if (!file?.size || file.size > 12 * 1024 * 1024) throw new Error('Choose a local image of up to 12 MiB.')
  const head = new Uint8Array(await file.slice(0, 12).arrayBuffer())
  const png = [137,80,78,71,13,10,26,10].every((x,i) => head[i] === x)
  const jpeg = head[0] === 255 && head[1] === 216 && head[2] === 255
  const webp = String.fromCharCode(...head.slice(0,4)) === 'RIFF' && String.fromCharCode(...head.slice(8)) === 'WEBP'
  if (!png && !jpeg && !webp) throw new Error('This file is not a supported PNG, JPEG or WebP image.')
  let bitmap
  try { bitmap = await createImageBitmap(file) } catch { throw new Error('This image could not be decoded. Your saved artwork was kept.') }
  try {
    if (!bitmap.width || !bitmap.height || bitmap.width * bitmap.height > 32000000) throw new Error('Choose an image with at most 32 megapixels.')
    if (png && file.size <= 768 * 1024 && Math.max(bitmap.width, bitmap.height) <= 4096) return await base64(file)
    let edge = 1024
    while (edge >= 256) {
      const scale = Math.min(1, edge / Math.max(bitmap.width, bitmap.height))
      const canvas = document.createElement('canvas')
      canvas.width = Math.max(1, Math.round(bitmap.width * scale))
      canvas.height = Math.max(1, Math.round(bitmap.height * scale))
      canvas.getContext('2d').drawImage(bitmap, 0, 0, canvas.width, canvas.height)
      const blob = await new Promise(resolve => canvas.toBlob(resolve, 'image/png'))
      if (blob && blob.size <= 768 * 1024) return await base64(blob)
      edge = Math.floor(edge * 0.7)
    }
    throw new Error('This image is too large to save. Choose a smaller version.')
  } finally { bitmap.close() }
}
