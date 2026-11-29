import { KWIN_VIRTUAL_OUTPUT_BACKEND } from '../../../virtual-display-status.js'

// max_sessions counts the owner and any viewers of the ordinary host stream.
// A display preset neither grants watch access nor provisions a second game.
function secondPlayer(limit, physical, canLaunch) {
  const value = typeof limit === 'string' || typeof limit === 'number' ? String(limit).trim() : ''
  if (value === '1') return 'This host is set to one session. A second player cannot join while the first is playing.'
  if (!canLaunch) return 'A viewer needs a running stream to watch.'
  const picture = physical === 'mirror' || physical === 'takeover' ? 'the same desktop' : 'the same stream'
  if (!/^[0-8]$/.test(value)) {
    return `The session limit is unknown. If another Nova device can join as a viewer, it would show ${picture}.`
  }
  return `With watch access and a free slot, a second Nova device can watch ${picture}. The first player keeps control.`
}

const playerViews = {
  mirror: 'Sees your desktop, including notifications.',
  private: 'Plays the game on a private display.',
  windowed: 'Plays the game on a private display that can also appear in a host window.',
  gamescope: 'Sees the game running in the Gamescope session.',
  virtual: 'Sees an extra screen on your desktop, sized for the stream.',
  takeover: 'Sees your existing desktop on the temporary streaming display.',
}

// The picker reports the provider for the loaded settings. A draft that
// forces a different provider has no readiness result of its own yet.
const providerForPreference = {
  kwin: KWIN_VIRTUAL_OUTPUT_BACKEND,
  evdi: 'EVDI',
  wlr: 'Wayland (headless output)',
  kscreen: 'kscreen-doctor',
}

export function previewDisplayScenario(mode, readout, config, t) {
  const second = secondPlayer(config.max_sessions, readout.physical, mode.available)
  if (!mode.available) {
    return { monitor: 'Monitor behavior is unknown for this choice.', player: mode.unavailableReason, second }
  }

  const { physical } = readout
  const preference = config.linux_virtual_display_backend
  if (physical === 'unknown' || (mode.id === 'host_virtual_display' && preference && preference !== 'auto'
      && providerForPreference[preference] !== readout.provider)) {
    return {
      monitor: 'The host has not confirmed how this display choice would affect your monitor.',
      player: 'The stream output is unknown until the host confirms the display provider.',
      second,
    }
  }

  let monitor = t(`config.launch_mode_screens_${physical}`)
  let player = playerViews[physical]
  if (physical === 'private') {
    monitor = 'You can keep using your desktop while the game runs on a private display.'
  } else if (physical === 'windowed') {
    monitor = 'The game may appear in a window on your desktop. Your monitor keeps its usual power settings.'
  } else if (physical === 'borrowed') {
    const connector = String(config.linux_streaming_output || '').trim()
    player = connector ? `Sees the desktop on ${connector} if that connector is usable.` : 'Choose a spare connector for the player’s screen.'
  } else if (physical === 'dongle') {
    const streaming = String(config.linux_streaming_output || '').trim()
    const primary = String(config.linux_primary_output || '').trim()
    if (!streaming || !primary || streaming === primary) {
      return {
        monitor: 'Panel behavior is unknown until the main monitor and the dummy plug are identified.',
        player: 'Choose two different outputs below to preview which screen the player would see.',
        second,
      }
    }
    player = `Sees the desktop on the dummy plug (${streaming}).`
    if (config.headless_swap_mode === 'off') {
      monitor = 'Your main monitor stays active. The desktop extends onto the dummy plug.'
    } else if (config.headless_swap_mode === 'privacy') {
      monitor = config.capture === 'kms'
        ? 'Privacy mode requests that the main monitor go dark during the stream.'
        : 'Your main monitor stays on for portal approval, then goes dark when the approved stream uses the dummy plug.'
    }
  }
  return { monitor, player, second }
}
