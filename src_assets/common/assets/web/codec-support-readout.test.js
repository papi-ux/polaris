import { readFileSync } from 'node:fs'
import { join } from 'node:path'
import { describe, expect, it } from 'vitest'

import { describePyroWave, describePyroWaveStream, describeYuv444, listPhrase, mbps } from './codec-support-readout.js'

const enLocale = JSON.parse(readFileSync(join(process.cwd(), 'src_assets/common/assets/web/public/assets/locale/en.json'), 'utf8'))

// The console's English, so an assertion reads what a host sees and a missing key shows as itself.
function t(key, params = {}) {
  const message = key.split('.').reduce((node, part) => node?.[part], enLocale)
  if (typeof message !== 'string') return key
  return message.replace(/\{(\w+)\}/g, (whole, name) => (name in params ? String(params[name]) : whole))
}

// What a Linux build serves: no GPU encoder table carries 4:4:4, the software encoder does for H.264.
const LINUX_ENCODERS = [
  { encoder: 'nvenc', codecs: [] },
  { encoder: 'vulkan', codecs: [] },
  { encoder: 'vaapi', codecs: [] },
  { encoder: 'software', codecs: ['h264'] },
]

const AVAILABLE = { available: true, hdr: false, reason: null, message: null, host_mode_refusal: null }
const NOT_BUILT = {
  available: false,
  hdr: false,
  reason: 'not_built',
  message: 'This Polaris build has no PyroWave encoder. Install a Polaris release that includes PyroWave on the host to use it.',
  host_mode_refusal: null,
}

function support({ yuv444 = { h264: false, hevc: false, av1: false, encoders: LINUX_ENCODERS }, pyrowave = AVAILABLE } = {}) {
  return { ready: true, encoder: 'nvenc', hevc_supported: true, av1_supported: true, yuv444, pyrowave }
}

// Every string the readout writes, in one place, so the style rules are checked on all of it.
function everyLine(row) {
  return [
    row?.heading, row?.message, row?.refusal?.lead,
    ...(row?.values || []).flatMap((item) => [item.label, item.value]),
    ...(row?.lines || []), ...(row?.details || []),
  ].filter(Boolean)
}

// A labelled value by its id, or every one with that id when a stream has several (one route each).
function value(stream, id) {
  return stream.values.filter((item) => item.id === id).map((item) => `${item.label}: ${item.value}`)
}

function expectHouseStyle(lines) {
  for (const line of lines) {
    expect(line).not.toMatch(/[\u2013\u2014]/)
    expect(line).not.toContain(' - ')
    expect(line).not.toContain('config.codec_support_')
    expect(line).not.toContain('config.pyrowave_card_')
    expect(line).not.toContain('Play Setup')
  }
}

describe('describeYuv444', () => {
  it('says plainly that on Linux only software H.264 and PyroWave carry 4:4:4', () => {
    const row = describeYuv444(t, support())
    expect(row.status).toBe('pyrowave_only')
    expect(row.lines).toEqual([
      'The active encoder streams 4:2:0 only, so it offers clients no 4:4:4.',
      'Of the encoders Polaris can choose in this build, only H.264 from the software encoder on the CPU can deliver 4:4:4. NVENC, Vulkan Video and VA-API stream 4:2:0.',
      'This host can encode PyroWave in 4:4:4 on the GPU for Nova Beta on Android.',
    ])
    expectHouseStyle(row.lines)
  })

  it('names the codecs the active encoder offers in 4:4:4', () => {
    const row = describeYuv444(t, support({ yuv444: { h264: true, hevc: false, av1: false, encoders: LINUX_ENCODERS } }))
    expect(row.status).toBe('supported')
    expect(row.codecs).toEqual(['h264'])
    expect(row.lines[0]).toBe('The active encoder offers clients 4:4:4 in H.264.')
  })

  it('says 4:4:4 is out of reach when neither the encoder nor PyroWave can give it', () => {
    const row = describeYuv444(t, support({ pyrowave: NOT_BUILT }))
    expect(row.status).toBe('unsupported')
    expect(row.lines).toContain('PyroWave, which also carries 4:4:4, is not available on this host.')
    expect(row.lines.join(' ')).not.toContain('PyroWave in 4:4:4 on the GPU')
  })

  it('words a build whose encoders carry nothing, or everything, in 4:4:4', () => {
    const none = describeYuv444(t, support({ yuv444: { h264: false, hevc: false, av1: false, encoders: [{ encoder: 'vaapi', codecs: [] }] } }))
    expect(none.lines).toContain('No encoder Polaris can choose in this build delivers 4:4:4.')
    const all = describeYuv444(t, support({
      yuv444: { h264: true, hevc: true, av1: false, encoders: [{ encoder: 'nvenc', codecs: ['h264', 'hevc', 'av1'] }] },
    }))
    expect(all.lines).toContain('In this build 4:4:4 can come from H.264, HEVC and AV1 from NVENC.')
    expect(all.lines[0]).toBe('The active encoder offers clients 4:4:4 in H.264 and HEVC.')
  })

  it('stays silent on a host that predates the 4:4:4 report', () => {
    expect(describeYuv444(t, { ready: true, encoder: 'vaapi' })).toBeNull()
    expect(describeYuv444(t, null)).toBeNull()
  })

  it('leaves PyroWave out of the row when the host does not report it', () => {
    // null, not undefined: undefined would take the helper's default, an available PyroWave.
    const row = describeYuv444(t, support({ pyrowave: null }))
    expect(row.status).toBe('unsupported')
    expect(row.lines.join(' ')).not.toContain('PyroWave')
  })
})

describe('describePyroWave', () => {
  it('lists the standard codecs stock Moonlight can use with Polaris', () => {
    const row = describePyroWave(t, support())
    expect(row.available).toBe(true)
    expect(row.hdr).toBe(false)
    expect(row.lines).toEqual(['Stock Moonlight can stream from Polaris using H.264, HEVC or AV1, depending on the device.'])
    expect(row.reason).toBe('')
    expect(row.message).toBe('')
    expect(row.refusal).toBeNull()
    expect(describePyroWave(t, support({ pyrowave: { ...AVAILABLE, hdr: true } })).hdr).toBe(true)
  })

  it('shows the host reason and message, as the host words them, when PyroWave is not available', () => {
    const row = describePyroWave(t, support({ pyrowave: NOT_BUILT }))
    expect(row.available).toBe(false)
    expect(row.reason).toBe('not_built')
    expect(row.message).toBe(NOT_BUILT.message)
    expect(row.refusal).toBeNull()

    const fp16 = describePyroWave(t, support({
      pyrowave: {
        available: false,
        hdr: true,
        reason: 'fp16_capture',
        message: "The host's display is scanned out in sixteen bit float, which is how KDE shows HDR, and PyroWave cannot read that format. Turn HDR off on the host's display to use PyroWave, or choose another codec.",
        host_mode_refusal: null,
      },
    }))
    expect(fp16.reason).toBe('fp16_capture')
    expect(fp16.message).toContain('sixteen bit float')
    // HDR belongs to a codec the host can run at all.
    expect(fp16.hdr).toBe(false)
    expectHouseStyle(everyLine(fp16))
  })

  it('says the host gave no reason rather than rendering an empty line', () => {
    const row = describePyroWave(t, support({ pyrowave: { available: false, reason: null, message: '' } }))
    expect(row.message).toBe('The host did not say why PyroWave is not available.')
  })

  it('says which launch is refused when PyroWave is offered only to modes with their own compositor', () => {
    const row = describePyroWave(t, support({
      pyrowave: {
        ...AVAILABLE,
        host_mode_refusal: {
          code: 'pyrowave_capture_unreadable',
          message: "PyroWave cannot stream this host's desktop.",
          action: 'Turn HDR off on the host\'s display, choose another codec, or use Private Stream, which captures its own session rather than the desktop.',
        },
      },
    }))
    expect(row.available).toBe(true)
    expect(row.refusal.lead).toBe("It is offered because a stream mode with its own compositor can carry it. A PyroWave launch into this host's own stream mode is refused:")
    expect(row.refusal.message).toBe("PyroWave cannot stream this host's desktop.")
    expect(row.refusal.action).toContain('Private Stream')
  })

  it('stays silent on a host that predates the PyroWave report', () => {
    expect(describePyroWave(t, { ready: true })).toBeNull()
  })
})

const PYROWAVE_BITRATE = {
  version: 1,
  model: 'psnr-hvs-m',
  target_db: 35,
  far_target_db: 31,
  width: 1920,
  height: 1080,
  fps: 60,
  chroma: '420',
  advice_far_kbps: 100148,
  advice_near_kbps: 245904,
  raise_goal_kbps: 100148,
  cap_kbps: 300000,
  encoder_kbps: 20000,
  request_kbps: 23347,
  ceiling_frame_share: 0.929,
  starved: true,
  rule: 'model',
  raise_goal_limited_by: 'advice',
  live_tuning_floor_encoder_kbps: 44560,
  request_cap: null,
  cap_set_aside: { kbps: 15000, source: 'stability_preset_selected' },
  assumes: { fec_percentage: 10, audio_kbps: 512 },
}

function streaming(overrides = {}) {
  return {
    streaming: true,
    codec: 'pyrowave',
    width: 1920,
    height: 1080,
    stream_chroma: '420',
    fec_protection: { fec_percentage: 0, oversized_frames_total: 0 },
    clients: [{ name: 'Retroid Pocket 6', codec: 'pyrowave', pyrowave_route: 'zero_copy' }],
    pyrowave_bitrate: PYROWAVE_BITRATE,
    ...overrides,
  }
}

describe('describePyroWaveStream', () => {
  it('shows the running stream with labelled rates and route, the advice, and its conditions in details', () => {
    const stream = describePyroWaveStream(t, streaming())
    expect(stream.running).toBe(true)
    expect(stream.idle).toBe(false)
    expect(stream.heading).toBe('PyroWave stream running: 1920x1080 at 60 fps, 4:2:0.')
    expect(stream.clients).toEqual(['Retroid Pocket 6'])
    // The request a client set and the encoder's own rate stay apart: one read against the other looks
    // a tenth short when it is not.
    expect(value(stream, 'requested')).toEqual(['Requested Bitrate: 23 Mbps'])
    expect(value(stream, 'encoded')).toEqual(['Bitrate at the Encoder: 20 Mbps'])
    expect(value(stream, 'route')).toEqual(['Route to the Encoder: Zero Copy'])
    expect(stream.lines).toEqual([
      'The route says how frames reach the encoder, not how capture produced them.',
      "PyroWave's model for this stream: 101 Mbps on a device's own screen, 246 Mbps on a television or monitor.",
      "The host reads this stream as starved: as a request, the rate it is set to is more than a tenth below where Doctor's raise would take it.",
    ])
    expect(stream.details).toEqual([
      'Route: zero copy. Captured DMA-BUF frames are imported and their colour is converted on the GPU, with no CPU upload at the encoder input.',
      "Each figure is a request, what a client sets, with 10% FEC and the stream's audio included, for 31 dB of PSNR-HVS-M-H on a device's own screen and 35 dB on a television or monitor, in PyroWave's own bitrate model at this size, frame rate and chroma. The own screen target comes from one check by eye on a Retroid Pocket 6, and the model is an objective estimate from four game clips on SDR.",
      "93% of about the last 240 frames hit PyroWave's byte budget.",
      "Doctor's PyroWave raise, for a starved stream on a clean network, goes to 101 Mbps, the own screen figure.",
      'A launch cap of 15 Mbps (stability_preset_selected), sized for H.264, was set aside for this stream.',
    ])
    expectHouseStyle(everyLine(stream))
  })

  it('says a rate the host did not report is not reported, never 0', () => {
    const stream = describePyroWaveStream(t, streaming({
      pyrowave_bitrate: { ...PYROWAVE_BITRATE, request_kbps: 0, encoder_kbps: undefined },
    }))
    expect(value(stream, 'requested')).toEqual(['Requested Bitrate: Not reported'])
    expect(value(stream, 'encoded')).toEqual(['Bitrate at the Encoder: Not reported'])
    expect(everyLine(stream).join(' ')).not.toContain('0 Mbps')

    const noAdvice = describePyroWaveStream(t, streaming({ pyrowave_bitrate: undefined }))
    expect(value(noAdvice, 'requested')).toEqual(['Requested Bitrate: Not reported'])
    expect(value(noAdvice, 'encoded')).toEqual(['Bitrate at the Encoder: Not reported'])
  })

  it('names what limits the raise and which rule gave the figures', () => {
    const stream = describePyroWaveStream(t, streaming({
      pyrowave_bitrate: {
        ...PYROWAVE_BITRATE,
        width: 1920,
        height: 1200,
        chroma: '444',
        fps: 120,
        rule: 'model_not_16_9',
        raise_goal_kbps: 300000,
        raise_goal_limited_by: 'cap',
        starved: false,
        ceiling_frame_share: null,
        request_cap: { kbps: 250000, source: 'max_bitrate' },
        cap_set_aside: null,
      },
    }))
    expect(stream.heading).toBe('PyroWave stream running: 1920x1200 at 120 fps, 4:4:4.')
    expect(stream.details).toContain('The model was fitted on 16:9 pictures, so for this shape it is keyed on the pixel count.')
    expect(stream.details).toContain("Doctor's PyroWave raise, for a starved stream on a clean network, goes to 300 Mbps, the most Polaris raises PyroWave to.")
    expect(stream.details).toContain("A cap of 250 Mbps (max_bitrate) applied to this stream's request.")
    expect(everyLine(stream).join(' ')).not.toContain('starved:')
    expect(everyLine(stream).join(' ')).not.toContain('byte budget.')

    const limited = describePyroWaveStream(t, streaming({
      pyrowave_bitrate: { ...PYROWAVE_BITRATE, raise_goal_kbps: 120000, raise_goal_limited_by: 'max_bitrate' },
    }))
    expect(limited.details).toContain("Doctor's PyroWave raise, for a starved stream on a clean network, goes to 120 Mbps, this host's Maximum Bitrate.")
  })

  it('gives one route per client when more than one watches PyroWave', () => {
    const stream = describePyroWaveStream(t, streaming({
      clients: [
        { name: 'Retroid Pocket 6', codec: 'pyrowave', pyrowave_route: 'gpu_upload' },
        { name: 'Pixel 10 Pro', codec: 'pyrowave' },
      ],
    }))
    expect(stream.clients).toEqual(['Retroid Pocket 6', 'Pixel 10 Pro'])
    expect(value(stream, 'route')).toEqual([
      'Route to the Encoder, Retroid Pocket 6: GPU Upload',
      'Route to the Encoder, Pixel 10 Pro: Not known until the first captured frame is encoded',
    ])
    expect(stream.details.slice(0, 2)).toEqual([
      'Retroid Pocket 6: Route: GPU upload. Frames are copied from host memory to the GPU and their colour is converted there.',
      'Pixel 10 Pro: Route: not known until the first captured frame is encoded.',
    ])
  })

  it('says there is no advice yet rather than inventing figures', () => {
    const stream = describePyroWaveStream(t, streaming({ pyrowave_bitrate: undefined, fec_protection: undefined }))
    expect(stream.lines).toEqual([
      'The route says how frames reach the encoder, not how capture produced them.',
      'No bitrate advice yet: the stream has not reported a size and frame rate the model can answer for.',
    ])
  })

  it('words the FEC the host grossed the advice up for, never the oversized frame telemetry', () => {
    const conditions = (stream) => stream.details.find((line) => line.startsWith('Each figure is a request'))
    const configured = describePyroWaveStream(t, streaming({
      pyrowave_bitrate: { ...PYROWAVE_BITRATE, assumes: { fec_percentage: 20, audio_kbps: 1536 } },
    }))
    expect(conditions(configured)).toContain('with 20% FEC and the stream\'s audio included')
    // Once a frame outgrows FEC, fec_protection carries that frame's percentage; the advice is unchanged.
    const oversized = describePyroWaveStream(t, streaming({ fec_protection: { fec_percentage: 35, oversized_frames_total: 3 } }))
    expect(conditions(oversized)).toContain('with 10% FEC')
    expect(conditions(oversized)).not.toContain('35%')
  })

  it('keeps the conditions when the host sends no FEC figure', () => {
    const stream = describePyroWaveStream(t, streaming({ pyrowave_bitrate: { ...PYROWAVE_BITRATE, assumes: undefined } }))
    expect(stream.details).toContain("Each figure is a request, what a client sets, with FEC and the stream's audio included, for 31 dB of PSNR-HVS-M-H on a device's own screen and 35 dB on a television or monitor, in PyroWave's own bitrate model at this size, frame rate and chroma. The own screen target comes from one check by eye on a Retroid Pocket 6, and the model is an objective estimate from four game clips on SDR.")
  })

  it('never pairs the Retroid Pocket 6 calibration with 35 dB on a device\'s own screen', () => {
    // The host serving the console always sends far_target_db. Without it, the line falls back to the
    // host's own screen target, not to the television's, which would contradict its next sentence.
    const missing = { ...PYROWAVE_BITRATE }
    delete missing.far_target_db
    const stream = describePyroWaveStream(t, streaming({ pyrowave_bitrate: missing }))
    expect(stream.details).toContain("Each figure is a request, what a client sets, with 10% FEC and the stream's audio included, for 31 dB of PSNR-HVS-M-H on a device's own screen and 35 dB on a television or monitor, in PyroWave's own bitrate model at this size, frame rate and chroma. The own screen target comes from one check by eye on a Retroid Pocket 6, and the model is an objective estimate from four game clips on SDR.")
    expect(everyLine(stream).join(' ')).not.toContain("35 dB of PSNR-HVS-M-H on a device's own screen")
  })

  it('reads the Retroid Pocket 6 stream as a request, and keeps figures past what Polaris recommends in view', () => {
    // 1920x1080 at 120 fps in 4:4:4 at the 200 Mbps judged right: the encoder runs at 179 Mbps, which is
    // a request of 200 against the 215 advised, 93%, not the 83% an encoder rate against a request reads.
    const stream = describePyroWaveStream(t, streaming({
      pyrowave_bitrate: {
        ...PYROWAVE_BITRATE,
        fps: 120,
        chroma: '444',
        advice_far_kbps: 214898,
        advice_near_kbps: 593890,
        raise_goal_kbps: 214898,
        encoder_kbps: 178987,
        request_kbps: 199999,
        ceiling_frame_share: 1,
        starved: false,
        cap_set_aside: null,
      },
    }))
    expect(stream.lines).toContain("PyroWave's model for this stream: 215 Mbps on a device's own screen, 594 Mbps on a television or monitor.")
    // The caveat stays beside the figures it qualifies, not in the details.
    expect(stream.lines).toContain("Polaris recommends no more than 300 Mbps on its own, so a figure above that is the model's alone. Doctor's raise stops there, and a client can set more by hand.")
    expect(value(stream, 'requested')).toEqual(['Requested Bitrate: 200 Mbps'])
    expect(value(stream, 'encoded')).toEqual(['Bitrate at the Encoder: 179 Mbps'])
    expect(everyLine(stream).join(' ')).not.toContain('starved:')
    expectHouseStyle(everyLine(stream))

    // Every figure within what Polaris recommends gets no such line.
    expect(everyLine(describePyroWaveStream(t, streaming())).join(' ')).not.toContain('recommends no more than')
  })

  it('shows the last PyroWave stream when none runs, idle for another codec, and unknown before stats', () => {
    const last = describePyroWaveStream(t, {
      streaming: false,
      clients: [],
      last_session: { state: 'ended', client_name: 'Retroid Pocket 6', codec: 'pyrowave', pyrowave_route: 'cpu_convert' },
    })
    expect(last.running).toBe(false)
    expect(last.idle).toBe(false)
    expect(last.heading).toBe('Last PyroWave Stream, Retroid Pocket 6')
    expect(value(last, 'route')).toEqual(['Route to the Encoder: CPU Conversion'])
    // A last stream reports no live rate, so no rate rows are invented for it.
    expect(value(last, 'requested')).toEqual([])
    expect(last.details).toEqual([
      'Route: CPU conversion. Colour is converted on the CPU and the planes are copied to the GPU, which costs host CPU time.',
    ])

    // The host answered and has no PyroWave stream to show: idle, a neutral state.
    expect(describePyroWaveStream(t, { streaming: false, clients: [], last_session: { codec: 'hevc' } })).toEqual({ running: false, idle: true })
    expect(describePyroWaveStream(t, { streaming: true, codec: 'hevc', clients: [{ codec: 'hevc' }] })).toEqual({ running: false, idle: true })
    // No stats yet: unknown, never idle.
    expect(describePyroWaveStream(t, null)).toBeNull()
  })
})

describe('helpers', () => {
  it('rounds advice up to whole Mbps and live rates to the nearest', () => {
    expect(mbps(171759, { up: true })).toBe(172)
    // A figure a client sets is never rounded below what the model asks for.
    expect(mbps(171200, { up: true })).toBe(172)
    expect(mbps(171200)).toBe(171)
    expect(mbps(undefined)).toBe(0)
  })

  it('lists names the way a sentence does', () => {
    expect(listPhrase(t, [])).toBe('')
    expect(listPhrase(t, ['NVENC'])).toBe('NVENC')
    expect(listPhrase(t, ['NVENC', 'VA-API'])).toBe('NVENC and VA-API')
    expect(listPhrase(t, ['NVENC', 'Vulkan Video', 'VA-API'])).toBe('NVENC, Vulkan Video and VA-API')
  })
})
