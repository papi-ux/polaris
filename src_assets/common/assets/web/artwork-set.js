import { catalogRequest } from './library-catalog.js'

export const roleTitles = { poster:'Portrait Poster', hero:'Hero Backdrop', logo:'Logo', icon:'Square Icon' }

export function editionQuery(game) {
  return (game['catalog-source-id'] === 'rom-folders' && game['catalog-rom']?.edition) || game.name
}

export function artworkRoles(info) {
  return Object.keys(roleTitles).map(role => ({
    role, kept:Boolean(info.assets[role] || (role === 'poster' && info.configured_poster)),
    choices:[], want:'', review:null, note:'Waiting…', include:true, busy:false, failed:false,
  }))
}

export function setRequest(uuid, provider, info, action, values) {
  return catalogRequest({action, uuid, provider, revision:info.revision, media_revision:info.media_revision, ...values})
}

export function selectedItems(rows) {
  return rows.filter(row => row.include && row.review).map(row => ({role:row.role, selection:row.want, review:row.review.token}))
}

export async function readOriginal(row, token, edition, request, current) {
  row.review = null
  row.want = token
  row.note = 'Reading the original image…'
  const data = await request('media-preview', {role:row.role, match:edition.roles[row.role], choice:'online', selection:token})
  if (!current()) return
  if (!data.image || !data.review || !['image/png','image/jpeg','image/webp'].includes(data.mime_type)) {
    throw Error('The original image is unavailable.')
  }
  const src = 'data:' + data.mime_type + ';base64,' + data.image
  const img = new Image()
  img.src = src
  await img.decode()
  if (!current()) return
  row.review = {token:data.review, src, credit:data.asset?.credit || 'SteamGridDB'}
  row.failed = false
  row.note = ''
}

export async function readEdition(rows, edition, request, current) {
  for (const row of rows) {
    if (!current()) return
    if (row.kept) continue
    if (!edition.roles[row.role]) {
      row.note = 'This source does not offer this role.'
      continue
    }
    try {
      const result = await request('media-choices', {role:row.role, match:edition.roles[row.role]})
      if (!current()) return
      row.choices = result.choices.map(({token,credit}) => ({token,credit}))
      row.note = 'No image available for this role.'
      for (const candidate of row.choices) {
        try {
          await readOriginal(row, candidate.token, edition, request, current)
          break
        } catch (error) {
          if (!current()) return
          row.failed = true
          row.note = error.message || 'The original image could not be displayed.'
        }
      }
    } catch (error) {
      if (current()) {
        row.failed = true
        row.note = error.message
      }
    }
  }
}
