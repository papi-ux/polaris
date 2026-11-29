// Synthetic Library collections for the collection checks and the Hub's signed-in runs. Fictional titles
// only, and fixed UUIDs so every run names the same games. Nothing here reads a real library.
export const collectionUuid = n => `c0110000-0000-4000-8000-${String(n).padStart(12, '0')}`

const SYSTEMS = ['snes', 'genesis', 'gba']
const SOURCES = [
  i => ({ source: 'steam', 'steam-appid': String(900000 + i), cmd: `steam-run ${900000 + i}` }),
  i => ({ source: 'heroic', 'heroic-platform': 'windows', 'heroic-store': 'gog', detached: [`heroic-run ${i}`] }),
  i => ({ source: 'lutris', 'lutris-slug': `synthetic-${i}`, detached: [`lutris-run ${i}`] }),
  i => ({ source: 'catalog', 'catalog-source-id': 'rom-folders', 'catalog-record-id': `rom-${i}`,
    'catalog-rom': { system: SYSTEMS[i % SYSTEMS.length], edition: `Synthetic Game ${i} (USA)` }, cmd: `rom-run ${i}` }),
  i => ({ source: 'catalog', 'catalog-source-id': 'eden', 'catalog-record-id': `eden-${i}`, cmd: `eden-run ${i}` }),
  i => ({ source: 'catalog', 'catalog-source-id': 'linux-game-shortcuts', 'catalog-record-id': `desktop-${i}`, detached: [`shortcut ${i}`] }),
  i => ({ source: 'manual', cmd: `manual-run ${i}` }),
]
export const SOURCE_COUNT = SOURCES.length

/** `count` saved games in published order, cycling through seven real source shapes. */
export function syntheticCollection(count) {
  return Array.from({ length: count }, (_, k) => {
    const i = k + 1
    return { uuid: collectionUuid(i), name: `Synthetic Game ${String(i).padStart(3, '0')}`, ...SOURCES[k % SOURCES.length](i) }
  })
}

/** Two different games with one title: a ROM Folders SNES edition and a Heroic PC game. */
export const namesakes = [
  { uuid: collectionUuid(9001), name: 'Namesake Quest', source: 'catalog', 'catalog-source-id': 'rom-folders', 'catalog-record-id': 'rom-9001',
    'catalog-rom': { system: 'snes', edition: 'Namesake Quest (USA)' }, cmd: 'rom-run 9001' },
  { uuid: collectionUuid(9002), name: 'Namesake Quest', source: 'heroic', 'heroic-platform': 'windows', detached: ['heroic-run 9002'] },
]

/**
 * One finished ROM Folders review of 15 games: 12 new editions and 3 games already in the Library that the
 * review linked. `records` is what discover returns; `uuidFor` is what each confirmation returns.
 */
export function recentImport(collection) {
  const fresh = Array.from({ length: 12 }, (_, k) => ({
    uuid: collectionUuid(8001 + k), name: `Imported Edition ${String(k + 1).padStart(2, '0')}`, source: 'catalog',
    'catalog-source-id': 'rom-folders', 'catalog-record-id': `import-${k + 1}`,
    'catalog-rom': { system: 'snes', edition: `Imported Edition ${k + 1} (Europe)` }, cmd: `rom-run import-${k + 1}`,
  }))
  const owned = collection.slice(0, 3)
  const record = (id, title, decision, extra = {}) => ({ source_id: 'rom-folders', record_id: id, title, decision, review: `review-${id}`,
    launch: { action: 'local-game', target: `/synthetic/roms/${id}.sfc` }, ...extra })
  const records = [
    ...fresh.map(game => record(game['catalog-record-id'], game.name, 'import')),
    ...owned.map((game, k) => record(`owned-${k + 1}`, game.name, 'link', { saved_uuid: game.uuid, saved_name: game.name, saved_routes: [] })),
  ]
  const uuidFor = Object.fromEntries([...fresh.map(game => [game['catalog-record-id'], game.uuid]), ...owned.map((game, k) => [`owned-${k + 1}`, game.uuid])])
  return { fresh, owned, records, uuidFor, saved: [...fresh.map(game => ({ uuid: game.uuid, isNew: true })), ...owned.map(game => ({ uuid: game.uuid, isNew: false }))] }
}
