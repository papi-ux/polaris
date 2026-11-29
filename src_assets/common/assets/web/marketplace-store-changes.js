// What an offered source update changes about where it finds games, from the two declarations alone.
// Both versions must declare their stores; otherwise nothing is claimed.
import { declaredStores } from './marketplace-capability.js'

const STORE_NAMES = { epic: 'Epic', gog: 'GOG', amazon: 'Amazon Games', steam: 'Steam' }
const list = items => items.length < 2 ? items.join('') : `${items.slice(0, -1).join(', ')} and ${items.at(-1)}`
const named = stores => {
  const shown = stores.filter(store => store !== 'sideload').map(store => STORE_NAMES[store] || store)
  if (stores.includes('sideload')) shown.push('sideloaded games')
  return shown
}

export function storeChanges(installed, offered) {
  if (installed?.kind !== 'source' || offered?.kind !== 'source' || installed.id !== offered.id) return { added: [], removed: [] }
  const before = declaredStores(installed), after = declaredStores(offered)
  if (!before.length || !after.length) return { added: [], removed: [] }
  return { added: after.filter(store => !before.includes(store)), removed: before.filter(store => !after.includes(store)) }
}

// Player sentences, one per direction: what the update starts finding, and what it stops finding.
export function storeChangeLines(installed, offered) {
  const { added, removed } = storeChanges(installed, offered)
  const lines = []
  if (added.length) lines.push(`The update adds ${list(named(added))}.`)
  if (removed.length) lines.push(`The update stops finding ${list(named(removed))}. Games you already imported stay in your Library.`)
  return lines
}
