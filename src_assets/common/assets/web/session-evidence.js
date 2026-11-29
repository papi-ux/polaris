// The one loss figure Doctor grades with and the session status carries:
// video frames the client never received whole, after FEC recovery, over the host's window, with
// the frame counts behind it. Null until the host has judged some, so nothing here grades one second.
export function judgedVideoFrameLoss(stats = {}) {
  const verdict = stats?.network_verdict
  if (!verdict || typeof verdict !== 'object') return null
  const pct = verdict.loss_pct
  if (typeof pct !== 'number' || !Number.isFinite(pct) || pct < 0 || pct > 100) return null
  const count = (value) => (Number.isInteger(value) && value >= 0 ? value : null)
  return {
    pct,
    state: typeof verdict.loss_state === 'string' ? verdict.loss_state : '',
    framesLost: count(verdict.frames_lost),
    framesExpected: count(verdict.frames_expected),
    windowSeconds: Number.isInteger(verdict.window_seconds) && verdict.window_seconds > 0 ? verdict.window_seconds : 20,
  }
}

// Whether the verdict's window still counts any of the client's reports. A stale verdict keeps them
// until they are older than the window, 20 seconds, and the host's own grading reads no loss after.
function verdictWindowHoldsReports(stats) {
  const verdict = stats?.network_verdict
  return (Number.isInteger(verdict?.media_samples) && verdict.media_samples > 0) ||
    (typeof verdict?.frames_expected === 'number' && Number.isFinite(verdict.frames_expected) && verdict.frames_expected > 0)
}

// The newest verdict whose loss the host judged while the stream was live, for the post-session report.
// A client that drops leaves the host streaming until its ping timeout, ten seconds by default, and the
// live payloads before the stream ends call that loss stale, with no figure. The host grades the ended
// session on the verdict its window last reached, and the report reads this one the same way, while the
// window still holds the reports it was judged on. Kept for the whole session, a verdict from reports
// that stopped 40 seconds before the end still named the network, where the host's emptied window
// named nothing. A new stream starts over.
export function rememberJudgedNetworkVerdict(remembered, next, previous) {
  if (!next?.streaming) return remembered ?? null
  if (!previous?.streaming) return judgedVideoFrameLoss(next) ? next.network_verdict : null
  if (judgedVideoFrameLoss(next)) return next.network_verdict
  return verdictWindowHoldsReports(next) ? (remembered ?? null) : null
}

export const finiteMeasurement = (value, minimum = 0, maximum = Infinity) =>
  typeof value === 'number' && Number.isFinite(value) && value >= minimum && value <= maximum
const positiveRevision = (value) => Number.isSafeInteger(value) && value > 0
const currentSample = (revision, age) => positiveRevision(revision) && finiteMeasurement(age, 0, 5000)

// Global quality fields describe the primary client. Only a sole, identified client can own
// them unambiguously; a retained capture-only record cannot supply this missing provenance.
export function captureLiveSessionEvidence({ stats, connected = false, capturedAt, logs = '', previous = null } = {}) {
  const client = stats?.clients?.length === 1 ? stats.clients[0] : null
  const streamId = client?.stream_instance_id
  if (connected !== true || stats?.streaming !== true || typeof streamId !== 'string' || !streamId.trim()) return null
  if (typeof capturedAt !== 'string' || !Number.isFinite(Date.parse(capturedAt))) return null
  const verdict = stats.network_verdict
  const mediaCurrent = currentSample(stats.media_loss_sample_revision, stats.media_loss_last_received_age_ms)
  const networkCurrent = currentSample(stats.network_sample_revision, stats.network_last_received_age_ms)
  const lossCurrent = mediaCurrent && verdict?.loss_basis === 'video_frames_lost_after_fec' &&
    ['clean', 'light', 'elevated'].includes(verdict.loss_state) && Boolean(judgedVideoFrameLoss(stats)) &&
    Number.isInteger(verdict.media_samples) && verdict.media_samples >= 5 &&
    finiteMeasurement(verdict.frames_expected, Number.MIN_VALUE) && finiteMeasurement(verdict.frames_lost, 0, verdict.frames_expected)
  const rttCurrent = networkCurrent && ['clean', 'elevated'].includes(verdict?.rtt_state) &&
    Number.isInteger(verdict?.rtt_samples) && verdict.rtt_samples >= 5 && finiteMeasurement(verdict.rtt_median_ms)
  const sameSession = previous?.streamId === streamId ? previous : null
  const oldNetwork = sameSession?.network
  const remembered = rememberJudgedNetworkVerdict(
    oldNetwork?.lossAvailable ? oldNetwork.verdict : null,
    { ...stats, network_verdict: lossCurrent ? verdict : { ...verdict, loss_pct: null } },
    sameSession?.stats,
  )
  const carried = !lossCurrent && Boolean(remembered)
  // Revisions survive host resets; a positive revision alone is not a sample in this session.
  const videoMeasured = positiveRevision(stats.video_sample_revision) &&
    positiveRevision(stats.video_policy_sample_count) && finiteMeasurement(client.fps, Number.MIN_VALUE)
  // Detach every nested value from Vue's live objects before it can become history.
  return JSON.parse(JSON.stringify({
    origin: 'live-sample', streamId, capturedAt, connectedAtCapture: true, stats, logs,
    network: {
      verdict: carried ? remembered : verdict,
      lossAvailable: lossCurrent || carried,
      rttAvailable: carried ? oldNetwork.rttAvailable : rttCurrent,
      carried,
    },
    availability: {
      encode: videoMeasured && finiteMeasurement(stats.encode_time_ms, Number.MIN_VALUE),
      dropped: videoMeasured && finiteMeasurement(stats.dropped_frame_ratio, 0, 1),
      latency: networkCurrent && verdict?.rtt_state !== 'stale' && finiteMeasurement(stats.latency_ms, Number.MIN_VALUE),
      video: videoMeasured,
    },
  }))
}
