import { computed } from 'vue'
import { buildPostSessionStreamReport } from '../diagnostics-export.js'
import { useCompletedSessionSnapshot } from './useCompletedSessionSnapshot.js'

export function usePostSessionReport(stats, connected, logs, options) {
  const completed = useCompletedSessionSnapshot(stats, connected, logs, options)
  return computed(() => buildPostSessionStreamReport({ snapshot: completed.value, lastSession: stats.value?.last_session }))
}
