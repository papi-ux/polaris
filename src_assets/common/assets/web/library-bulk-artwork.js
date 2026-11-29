import { catalogRequest } from './library-catalog.js'
import { localRecordId, matchingMedia, selectedPng } from './local-gamelist.js'

export const names = {description:'Description', developer:'Developer', publisher:'Publisher', genres:'Genres', players:'Players', region:'Region', platform:'Platform', poster:'Portrait Poster', hero:'Hero Backdrop', logo:'Logo'}
export const pageSize = 15
export const roundSize = 30
export const roundBytes = 20 * 1024 * 1024
export const textValue = value => Array.isArray(value) ? value.join(', ') : value
export const sourceId = row => row.provider === 'steamgriddb' ? 'steamgriddb' : row.id
const supported = new Set(['steamgriddb','es-de-library','libretro-artwork','wikimedia','launchbox-library'])

export function sources(packages, hasKey, revision) {
  const rows = packages.filter(p => p.installed && supported.has(sourceId(p))).map(p => {
    const id = sourceId(p), compatible = p.compatible !== false && p.trust !== 'unreviewed', eligible = compatible && !!p.enabled && !!p.granted
    const reason = !compatible ? 'Unavailable on This Host' : !p.enabled ? 'Disabled' : !p.granted ? 'Access Off' : id === 'steamgriddb' && hasKey !== true ? (hasKey === false ? 'Key Needed' : 'Key Status Unknown') : ''
    return {id, name:p.name, ready:!reason, reason, access:{id:p.id,digest:p.digest,revision},
      sets:eligible && p.provider === 'steamgriddb' && hasKey === true, setup:eligible && id === 'steamgriddb' && hasKey === false}
  })
  if (hasKey === true && !rows.some(p => p.id === 'steamgriddb')) rows.push({id:'steamgriddb', name:'SteamGridDB', ready:true, access:{id:'',revision}})
  return rows
}
export function initialSource(options, preferred) {
  if (preferred && options.some(p => p.id === preferred && (p.ready || p.setup))) return preferred
  const ready = options.filter(p => p.ready)
  if (ready.length === 1) return ready[0].id
  return !ready.length && options.some(p => p.setup) ? options.find(p => p.setup).id : ''
}
export function scopedGames(games, scope, ids) {
  const wanted = scope === 'all' ? null : new Set(ids[scope] || [])
  const seen = new Set()
  return games.filter(g => g.uuid && !seen.has(g.uuid) && (!wanted || wanted.has(g.uuid)) && seen.add(g.uuid))
}
// Check a system's rows together even when the visible Library interleaves many systems.
export function nextReviewRound(rows, provider) {
  if(provider!=='libretro-artwork')return rows.slice(0,roundSize)
  const groups=new Map()
  for(const row of rows){
    const system=row.system || (row.game['catalog-source-id']==='rom-folders' && row.game['catalog-rom']?.system) || ''
    if(!groups.has(system))groups.set(system,[])
    groups.get(system).push(row)
  }
  return [...groups.values()].flat().slice(0,roundSize)
}
export function localMatches(game, records) {
  const edition = game['catalog-source-id'] === 'rom-folders' && game['catalog-rom']?.edition
  if (edition) {
    const byEdition = records.filter(r => r.path.split('/').pop().replace(/\.[^.]+$/, '') === edition)
    return byEdition
  }
  return records.filter(r => r.title === game.name)
}
export function newRow(game) {
  return {game, status:null, system:'', edition:game.name, query:game.name, matches:[], match:'', choices:[], notices:[], saved:[], state:'Waiting'}
}
export function gameStatus(uuid) { return catalogRequest({action:'art-import-status', uuid}) }
export function bound(row, provider, batch, action, payload = {}) {
  const s = row.status, source = s.providers.find(p => p.id === provider)
  if (!s.lookup || !source) throw new Error('Source access is off for this game. Its saved artwork and details were kept.')
  return catalogRequest({action:'art-import-' + action, uuid:row.game.uuid, provider, package_digest:source.digest,
    revision:s.revision, row_revision:s.row_revision, media_revision:s.media_revision, batch, ...payload})
}
export async function readChoices(row, id, batch, record, media, current) {
  const local = id === 'es-de-library'
  const ref = local ? {record_id:await localRecordId(record), record_title:record.title} : {record:record.record}
  const result = await bound(row,id,batch,'batch-fields', local ? {...ref,fields:record.fields} : ref)
  if (!current()) return
  row.choices = result.choices.map(c => ({...c, selected:true}))
  const filled = new Set([...(row.status.protected_roles || []), ...(row.status.filled_roles || [])])
  const images = local ? matchingMedia(record, media) : record.images || []
  if (id === 'launchbox-library') {
    const variants = {}
    for (const image of images) {
      if (!filled.has(image.role)) (variants[image.role] ||= []).push(image)
    }
    row.variants = Object.fromEntries(Object.entries(variants).filter(([,list])=>list.length > 1))
    row.picks ||= {}
    for (const role of Object.keys(row.variants)) row.picks[role] ||= ''
  }
  for (const [index, image] of images.entries()) {
    if (id === 'launchbox-library' && row.variants?.[image.role] && row.picks[image.role] !== image.path) continue
    if (!current()) return
    if (filled.has(image.role)) continue
    try {
      const payload = local ? {...ref,role:image.role,image:await selectedPng(image.file)} : {...ref,image_index:index}
      if (!current()) return
      const preview = await bound(row,id,batch,'preview',payload)
      if (!current()) return
      if (!['image/png','image/jpeg','image/webp'].includes(preview.mime_type)) throw new Error('The image format is unsupported.')
      const src = 'data:' + preview.mime_type + ';base64,' + preview.image
      const img = new Image(); img.src = src; await img.decode()
      if (!current()) return
      row.choices.push({...preview, src, selected:true})
      filled.add(image.role)
    } catch (error) {
      if (current()) {
        row.mediaFailed=true
        row.notices.push(names[image.role] + ' · ' + error.message)
        if (error.message.includes('review is full')) { row.capacityBlocked=true; break }
      }
    }
  }
  if (record.media_status) row.notices.push(record.media_status)
  if (current()) {
    row.state = row.choices.length ? 'Ready to Review' : row.mediaFailed ? 'Needs Review' : Object.keys(row.variants || {}).length ? 'Choose a Picture' : 'No Missing Matches'
    const lifetimes=row.choices.map(c=>c.expires_in_ms).filter(Number.isFinite)
    row.deadline=lifetimes.length ? Date.now()+Math.max(0,Math.min(...lifetimes)-2000) : null
  }
}
