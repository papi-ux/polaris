const prefix = 'polaris.guided-setup.v1.'
const bootstrapKey = prefix + 'bootstrap'
const recoveryKey = prefix + 'pre-pair'
const day = 24 * 60 * 60 * 1000
const hostKey = host => prefix + 'host.' + encodeURIComponent(host)
const stages = ['check', 'play', 'library', 'done']
const volatile = new Map()

function read(key) {
  try { return localStorage.getItem(key) } catch { return volatile.get(key) ?? null }
}
function write(key, value) {
  try {
    if (value === null) localStorage.removeItem(key)
    else localStorage.setItem(key, value)
  } catch {
    if (value === null) volatile.delete(key)
    else volatile.set(key, value)
  }
}

// Public bootstrap cannot read the host UUID. A short-lived origin-local intent survives an
// interrupted credential POST; its first signed-in read binds progress to this host and profile.
export function beginSetupBootstrap(now = Date.now()) { write(bootstrapKey, String(now)) }
export function cancelSetupBootstrap() { write(bootstrapKey, null) }
function readRecovery(now) {
  const raw = read(recoveryKey)
  if (!raw) return null
  try {
    const cue = JSON.parse(raw)
    if (typeof cue.host === 'string' && cue.host && Number.isFinite(cue.started) &&
        cue.started <= now && now - cue.started < day) return cue
  } catch { /* Ignore old or incomplete browser storage. */ }
  write(recoveryKey, null)
  return null
}

export function setupProgress(host, now = Date.now(), pairedCount = null) {
  if (!host) return null
  const key = hostKey(host)
  let saved = read(key)
  const intent = read(bootstrapKey)
  if (intent !== null) {
    cancelSetupBootstrap()
    const started = Number(intent)
    if (!stages.includes(saved) && Number.isFinite(started) && started <= now && now - started < day) {
      saved = 'check'
      write(key, saved)
      write(recoveryKey, JSON.stringify({ host, started, unpaired: pairedCount === 0 }))
    }
  }

  // Until the first device pairs, Polaris may assign a new host UUID at restart.
  // Only the originating browser, after explicit bootstrap and two verified empty
  // device lists, can transfer the unfinished step. This grants no host access.
  const cue = readRecovery(now)
  if (cue) {
    if (pairedCount > 0 || saved === 'done' || (cue.host !== host && stages.includes(saved))) {
      write(recoveryKey, null)
    } else if (pairedCount === 0 && cue.host === host && !cue.unpaired) {
      write(recoveryKey, JSON.stringify({ ...cue, unpaired: true }))
    } else if (pairedCount === 0 && cue.unpaired && cue.host !== host) {
      const previous = read(hostKey(cue.host))
      if (stages.includes(previous) && previous !== 'done') {
        write(key, previous)
        write(hostKey(cue.host), null)
        write(recoveryKey, JSON.stringify({ ...cue, host }))
        saved = previous
      }
    }
  }
  return stages.includes(saved) ? saved : null
}
export function saveSetupProgress(host, stage) {
  if (!host || !stages.includes(stage)) return
  write(hostKey(host), stage)
  if (stage === 'done') write(recoveryKey, null)
}

export async function readSetupFact(path) {
  try {
    const response = await fetch(path, { credentials: 'include' })
    if (!response.ok) return null
    const data = await response.json()
    return data && data.status !== false ? data : null
  } catch { return null }
}

export function guidedEncoderLabel(encoder, translate) {
  const keys = {
    nvenc: 'welcome.encoder_nvenc',
    vaapi: 'welcome.encoder_vaapi',
    vulkan: 'welcome.encoder_vulkan',
    software: 'welcome.encoder_software',
  }
  return keys[encoder] ? translate(keys[encoder]) : String(encoder || '')
}
