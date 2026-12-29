// MFG SUPER MOTION - Console Link, Xbox (2026-11-16). The stream's page, in its Edge window.
// The session is asked of Xbox's streaming service (xHome) through the app's little server - same paths as the service,
// the app adds the account's token (xbox-xcloud-player's own example server does the same). The WebRTC with the console:
// xbox-xcloud-player (MIT). Lines to the app: POST /mfgsm/say ("@connected", "@menu", "@error ...", "@ended");
// the app's to the page: GET /mfgsm/next ("quit", "quality <res> <kbps>").
'use strict'

const query = new URLSearchParams(location.search)
const serverId = query.get('server') || ''
const resolution = parseInt(query.get('res') || '1', 10)     // 0 = 720p, 1 = 1080p, 2 = 1440p
const kbps = parseInt(query.get('kbps') || '0', 10)          // 0 = the service's own
const consoleName = query.get('name') || 'Xbox'
const directLan = query.get('directLan') === '1'
const directPeer = (query.get('directPeer') || '').trim()
document.title = 'MFG SUPER MOTION · ' + consoleName + ' · ' + (query.get('mark') || '')

let client = null
let sessionId = ''
let ended = false
let keepAlive = 0

let videoWatchTimer = 0
let videoKeyframeTimers = []
let videoFrameCount = 0
let lastVideoFrameAt = 0
let videoFirstFrameShown = false
let hookedVideoEl = null
let retrySkipBitrate = false
let activeBitrateKbps = 0
let handshakeAckedAt = 0
let autoRecoverCount = 0
let recoveringVideo = false
let lowLatencyAudioCtx = null
let lowLatencyAudioTrackId = ''
let lowLatencyAudioCheckTimer = 0
let prevStatsSample = null

let nativePadWs = null
let nativePadTimer = 0
let nativePadState = null
let lastBrowserPadIdx = -1
let lastActivePadSource = 'nat'
let rumbleClearTimer = 0

function emptyInputFrame() {
  return {
    GamepadIndex: 0,
    A: 0, B: 0, X: 0, Y: 0,
    LeftShoulder: 0, RightShoulder: 0,
    LeftTrigger: 0, RightTrigger: 0,
    View: 0, Menu: 0,
    LeftThumb: 0, RightThumb: 0,
    DPadUp: 0, DPadDown: 0, DPadLeft: 0, DPadRight: 0,
    Nexus: 0,
    LeftThumbXAxis: 0, LeftThumbYAxis: 0,
    RightThumbXAxis: 0, RightThumbYAxis: 0,
  }
}

function clampUnit(v) {
  if (!Number.isFinite(v)) return 0
  return v > 1 ? 1 : (v < -1 ? -1 : v)
}

function clamp01(v) {
  if (!Number.isFinite(v)) return 0
  return v > 1 ? 1 : (v < 0 ? 0 : v)
}

function hasGamepadInput(s) {
  if (!s) return false
  if (s.A || s.B || s.X || s.Y || s.LeftShoulder || s.RightShoulder ||
      s.View || s.Menu || s.LeftThumb || s.RightThumb ||
      s.DPadUp || s.DPadDown || s.DPadLeft || s.DPadRight || s.Nexus) return true
  if ((s.LeftTrigger || 0) > 0.08 || (s.RightTrigger || 0) > 0.08) return true
  const dz = 0.16
  return Math.abs(s.LeftThumbXAxis || 0) > dz || Math.abs(s.LeftThumbYAxis || 0) > dz ||
         Math.abs(s.RightThumbXAxis || 0) > dz || Math.abs(s.RightThumbYAxis || 0) > dz
}

function gamepadStateChanged(a, b) {
  if (!a || !b) return !!(a || b)
  const keys = ['A', 'B', 'X', 'Y', 'LeftShoulder', 'RightShoulder', 'View', 'Menu',
                'LeftThumb', 'RightThumb', 'DPadUp', 'DPadDown', 'DPadLeft', 'DPadRight', 'Nexus']
  for (let i = 0; i < keys.length; i++) {
    if ((a[keys[i]] || 0) !== (b[keys[i]] || 0)) return true
  }
  if (Math.abs((a.LeftTrigger || 0) - (b.LeftTrigger || 0)) >= 0.10) return true
  if (Math.abs((a.RightTrigger || 0) - (b.RightTrigger || 0)) >= 0.10) return true
  const ad = 0.12
  return Math.abs((a.LeftThumbXAxis || 0) - (b.LeftThumbXAxis || 0)) >= ad ||
         Math.abs((a.LeftThumbYAxis || 0) - (b.LeftThumbYAxis || 0)) >= ad ||
         Math.abs((a.RightThumbXAxis || 0) - (b.RightThumbXAxis || 0)) >= ad ||
         Math.abs((a.RightThumbYAxis || 0) - (b.RightThumbYAxis || 0)) >= ad
}

function isVirtualGamepadId(id) {
  return /vjoy|1234.*bead|vendor:\s*1234/i.test(id || '')
}

function isSonyGamepadId(id) {
  return /054c|dualsense|dualshock|wireless controller/i.test(id || '')
}

function btnVal(b, idx) {
  const item = b && b[idx]
  return item ? (typeof item.value === 'number' ? item.value : (item.pressed ? 1 : 0)) : 0
}

function mapBrowserGamepad(gp) {
  if (!gp || !gp.connected) return null
  const b = gp.buttons || []
  const a = gp.axes || []
  const f = emptyInputFrame()
  if (gp.mapping === 'standard') {
    f.A = btnVal(b, 0)
    f.B = btnVal(b, 1)
    f.X = btnVal(b, 2)
    f.Y = btnVal(b, 3)
    f.LeftShoulder = btnVal(b, 4)
    f.RightShoulder = btnVal(b, 5)
    f.LeftTrigger = clamp01(btnVal(b, 6))
    f.RightTrigger = clamp01(btnVal(b, 7))
    f.View = btnVal(b, 8)
    f.Menu = btnVal(b, 9)
    f.LeftThumb = btnVal(b, 10)
    f.RightThumb = btnVal(b, 11)
    f.DPadUp = btnVal(b, 12)
    f.DPadDown = btnVal(b, 13)
    f.DPadLeft = btnVal(b, 14)
    f.DPadRight = btnVal(b, 15)
    f.Nexus = btnVal(b, 16)
    f.LeftThumbXAxis = clampUnit(a[0] || 0)
    f.LeftThumbYAxis = clampUnit(a[1] || 0)
    f.RightThumbXAxis = clampUnit(a[2] || 0)
    f.RightThumbYAxis = clampUnit(a[3] || 0)
    return f
  }
  if (isSonyGamepadId(gp.id)) {
    f.X = btnVal(b, 0)
    f.A = btnVal(b, 1)
    f.B = btnVal(b, 2)
    f.Y = btnVal(b, 3)
    f.LeftShoulder = btnVal(b, 4)
    f.RightShoulder = btnVal(b, 5)
    const has6 = a.length >= 6
    const axL2 = has6 && Number.isFinite(a[3]) ? clamp01((a[3] + 1) * 0.5) : 0
    const axR2 = has6 && Number.isFinite(a[4]) ? clamp01((a[4] + 1) * 0.5) : 0
    f.LeftTrigger = Math.max(clamp01(btnVal(b, 6)), axL2)
    f.RightTrigger = Math.max(clamp01(btnVal(b, 7)), axR2)
    f.View = btnVal(b, 8) || btnVal(b, 13)
    f.Menu = btnVal(b, 9)
    f.LeftThumb = btnVal(b, 10)
    f.RightThumb = btnVal(b, 11)
    f.Nexus = btnVal(b, 12)
    f.LeftThumbXAxis = clampUnit(a[0] || 0)
    f.LeftThumbYAxis = clampUnit(a[1] || 0)
    f.RightThumbXAxis = clampUnit(a[2] || 0)
    f.RightThumbYAxis = clampUnit(has6 ? (a[5] || 0) : (a[3] || 0))
    if (a.length > 9 && Number.isFinite(a[9]) && a[9] >= -1.05 && a[9] <= 1.05) {
      const dir = Math.round((a[9] + 1) * 3.5)
      if (dir === 7 || dir === 0 || dir === 1) f.DPadUp = 1
      if (dir === 1 || dir === 2 || dir === 3) f.DPadRight = 1
      if (dir === 3 || dir === 4 || dir === 5) f.DPadDown = 1
      if (dir === 5 || dir === 6 || dir === 7) f.DPadLeft = 1
    } else if (b.length >= 18) {
      f.DPadUp = btnVal(b, 14)
      f.DPadDown = btnVal(b, 15)
      f.DPadLeft = btnVal(b, 16)
      f.DPadRight = btnVal(b, 17)
    }
    return f
  }
  f.A = btnVal(b, 0)
  f.B = btnVal(b, 1)
  f.X = btnVal(b, 2)
  f.Y = btnVal(b, 3)
  f.LeftShoulder = btnVal(b, 4)
  f.RightShoulder = btnVal(b, 5)
  f.LeftTrigger = clamp01(btnVal(b, 6))
  f.RightTrigger = clamp01(btnVal(b, 7))
  f.View = btnVal(b, 8)
  f.Menu = btnVal(b, 9)
  f.LeftThumb = btnVal(b, 10)
  f.RightThumb = btnVal(b, 11)
  f.DPadUp = btnVal(b, 12)
  f.DPadDown = btnVal(b, 13)
  f.DPadLeft = btnVal(b, 14)
  f.DPadRight = btnVal(b, 15)
  f.Nexus = btnVal(b, 16)
  f.LeftThumbXAxis = clampUnit(a[0] || 0)
  f.LeftThumbYAxis = clampUnit(a[1] || 0)
  f.RightThumbXAxis = clampUnit(a[2] || 0)
  f.RightThumbYAxis = clampUnit(a[3] || 0)
  return f
}

function readBestBrowserGamepad() {
  if (!navigator.getGamepads) return null
  const gps = navigator.getGamepads()
  let firstReal = null, firstRealIdx = -1
  let remembered = null
  let activeReal = null, activeRealIdx = -1
  let activeVirt = null

  for (let i = 0; i < gps.length; i++) {
    const gp = gps[i]
    if (!gp || !gp.connected) continue
    const st = mapBrowserGamepad(gp)
    if (!st) continue
    const virt = isVirtualGamepadId(gp.id)
    const active = hasGamepadInput(st)
    if (!virt) {
      if (!firstReal) { firstReal = st; firstRealIdx = i }
      if (i === lastBrowserPadIdx) remembered = st
      if (active && !activeReal) { activeReal = st; activeRealIdx = i }
    } else if (active && !activeVirt) {
      activeVirt = st
    }
  }
  if (activeReal) { lastBrowserPadIdx = activeRealIdx; return activeReal }
  if (remembered) return remembered
  if (firstReal) { lastBrowserPadIdx = firstRealIdx; return firstReal }
  return activeVirt
}

function decodeNativePad(msg) {
  if (!msg || !msg.connected) return null
  const m = (msg.mask || 0) >>> 0
  const f = emptyInputFrame()
  f.A = (m & 0x0001) ? 1 : 0
  f.B = (m & 0x0002) ? 1 : 0
  f.X = (m & 0x0004) ? 1 : 0
  f.Y = (m & 0x0008) ? 1 : 0
  f.LeftShoulder = (m & 0x0010) ? 1 : 0
  f.RightShoulder = (m & 0x0020) ? 1 : 0
  f.View = (m & 0x0040) ? 1 : 0
  f.Menu = (m & 0x0080) ? 1 : 0
  f.LeftThumb = (m & 0x0100) ? 1 : 0
  f.RightThumb = (m & 0x0200) ? 1 : 0
  f.DPadUp = (m & 0x0400) ? 1 : 0
  f.DPadDown = (m & 0x0800) ? 1 : 0
  f.DPadLeft = (m & 0x1000) ? 1 : 0
  f.DPadRight = (m & 0x2000) ? 1 : 0
  f.Nexus = (m & 0x4000) ? 1 : 0
  f.LeftTrigger = clamp01((msg.lt || 0) / 255)
  f.RightTrigger = clamp01((msg.rt || 0) / 255)
  f.LeftThumbXAxis = clampUnit((msg.lx || 0) / 32767)
  f.LeftThumbYAxis = clampUnit((msg.ly || 0) / 32767)
  f.RightThumbXAxis = clampUnit((msg.rx || 0) / 32767)
  f.RightThumbYAxis = clampUnit((msg.ry || 0) / 32767)
  return f
}

function playBrowserRumble(strong01, weak01, durationMs) {
  try {
    if (!navigator.getGamepads || lastBrowserPadIdx < 0) return
    const gps = navigator.getGamepads()
    const gp = gps && gps[lastBrowserPadIdx]
    const act = gp && gp.vibrationActuator
    if (act && typeof act.playEffect === 'function') {
      act.playEffect('dual-rumble', {
        startDelay: 0,
        duration: durationMs,
        strongMagnitude: clamp01(strong01),
        weakMagnitude: clamp01(weak01),
      }).catch(() => {})
    }
  } catch (e) {}
}

function sendNativeRumble(strong01, weak01, durationMs) {
  if (rumbleClearTimer) { clearTimeout(rumbleClearTimer); rumbleClearTimer = 0 }
  const s01 = clamp01(strong01)
  const w01 = clamp01(weak01)
  const l = Math.round(s01 * 255)
  const r = Math.round(w01 * 255)
  const ms = Math.max(50, Math.min(5000, Number.isFinite(durationMs) && durationMs > 0 ? durationMs : 250))
  const useWeb = (lastActivePadSource === 'web' || !nativePadState) && lastBrowserPadIdx >= 0

  if (nativePadWs && nativePadWs.readyState === 1) {
    try { nativePadWs.send('rumble ' + (useWeb ? '0 0' : (l + ' ' + r))) } catch (e) {}
  }
  if (useWeb) {
    playBrowserRumble(s01, w01, (l > 0 || r > 0) ? ms : 0)
  }
  if ((l > 0 || r > 0) && !useWeb) {
    rumbleClearTimer = setTimeout(() => {
      rumbleClearTimer = 0
      if (nativePadWs && nativePadWs.readyState === 1) {
        try { nativePadWs.send('rumble 0 0') } catch (e) {}
      }
    }, ms)
  }
}

function connectNativePad() {
  if (ended || !serverId || typeof WebSocket !== 'function') return
  if (nativePadWs && (nativePadWs.readyState === 0 || nativePadWs.readyState === 1)) return
  if (nativePadTimer) { clearTimeout(nativePadTimer); nativePadTimer = 0 }
  try {
    const proto = location.protocol === 'https:' ? 'wss:' : 'ws:'
    const ws = new WebSocket(proto + '//' + location.host + '/mfgsm/pad')
    nativePadWs = ws
    ws.onmessage = (ev) => {
      try {
        const msg = JSON.parse(ev.data)
        nativePadState = decodeNativePad(msg)
      } catch (e) {}
    }
    ws.onclose = () => {
      if (nativePadWs === ws) nativePadWs = null
      nativePadState = null
      if (!ended && !nativePadTimer) {
        nativePadTimer = setTimeout(() => { nativePadTimer = 0; connectNativePad() }, 1500)
      }
    }
    ws.onerror = () => {}
  } catch (e) {}
}

function disconnectNativePad() {
  if (nativePadTimer) { clearTimeout(nativePadTimer); nativePadTimer = 0 }
  sendNativeRumble(0, 0, 0)
  const ws = nativePadWs
  nativePadWs = null
  nativePadState = null
  if (ws) { try { ws.close() } catch (e) {} }
}

function createInputDriver() {
  const shadow = emptyInputFrame()
  let app = null
  let nexusKey = false
  let running = false
  let runTimer = 0
  let lastNatState = null
  let lastWebState = null
  let lastNatActMs = 0
  let lastWebActMs = 0
  const onKeyDown = (e) => { if (e && (e.key === 'n' || e.key === 'N')) nexusKey = true }
  const onKeyUp = (e) => { if (e && (e.key === 'n' || e.key === 'N')) nexusKey = false }

  return {
    setApplication(clientApp) { app = clientApp },
    start() {
      running = true
      window.addEventListener('keydown', onKeyDown)
      window.addEventListener('keyup', onKeyUp)
    },
    stop() {
      running = false
      nexusKey = false
      if (runTimer) { clearTimeout(runTimer); runTimer = 0 }
      window.removeEventListener('keydown', onKeyDown)
      window.removeEventListener('keyup', onKeyUp)
    },
    run() {
      if (!running || !app) return
      const states = this.requestStates()
      const inputCh = app.getChannelProcessor && app.getChannelProcessor('input')
      if (inputCh) {
        if (inputCh._inputFps && inputCh._inputFps.count) inputCh._inputFps.count()
        if (states.length > 0 && inputCh.queueGamepadStates) inputCh.queueGamepadStates(states)
      }
      runTimer = setTimeout(() => this.run(), 1000 / 60)
    },
    pressButton(_idx, btn) {
      if (!(btn in shadow)) return
      shadow[btn] = 1
      const inputCh = app && app.getChannelProcessor && app.getChannelProcessor('input')
      if (inputCh && inputCh.queueGamepadState) inputCh.queueGamepadState(Object.assign({}, shadow))
      setTimeout(() => {
        shadow[btn] = 0
        const ch = app && app.getChannelProcessor && app.getChannelProcessor('input')
        if (ch && ch.queueGamepadState) ch.queueGamepadState(Object.assign({}, shadow))
      }, 60)
    },
    requestStates() {
      const nat = nativePadState
      const web = readBestBrowserGamepad()
      const now = Date.now()

      if (!nat) { lastNatState = null; lastNatActMs = 0 }
      else if (!lastNatState) {
        lastNatState = Object.assign({}, nat)
        if (hasGamepadInput(nat)) lastNatActMs = now
      } else if (gamepadStateChanged(nat, lastNatState)) {
        lastNatState = Object.assign({}, nat)
        lastNatActMs = now
      }

      if (!web) { lastWebState = null; lastWebActMs = 0 }
      else if (!lastWebState) {
        lastWebState = Object.assign({}, web)
        if (hasGamepadInput(web)) lastWebActMs = now
      } else if (gamepadStateChanged(web, lastWebState)) {
        lastWebState = Object.assign({}, web)
        lastWebActMs = now
      }

      let chosen = null
      if (nat && web) {
        if (lastWebActMs > lastNatActMs || (lastNatActMs === 0 && !hasGamepadInput(nat) && hasGamepadInput(web))) {
          chosen = web
          lastActivePadSource = 'web'
        } else {
          chosen = nat
          lastActivePadSource = 'nat'
        }
      } else if (nat) {
        chosen = nat
        lastActivePadSource = 'nat'
      } else if (web) {
        chosen = web
        lastActivePadSource = 'web'
      }

      const hasShadow = Object.keys(shadow).some(k => k !== 'GamepadIndex' && shadow[k] > 0)
      if (!chosen && !nexusKey && !hasShadow) return []

      const out = Object.assign(emptyInputFrame(), chosen || {})
      out.GamepadIndex = 0
      if (out.Nexus > 0 && out.Menu > 0) {
        out.Nexus = 0
        out.Menu = 0
      }
      if (nexusKey || shadow.Nexus) out.Nexus = 1
      for (const k in shadow) {
        if (k !== 'GamepadIndex' && shadow[k] > 0) out[k] = shadow[k]
      }
      return [out]
    },
  }
}

function say(line) {
  try { return fetch('/mfgsm/say', { method: 'POST', body: line, keepalive: true }) } catch (e) { return Promise.resolve() }
}
function status(line, failed, detail) {
  const box = document.getElementById('status')
  box.classList.remove('hidden')
  box.classList.toggle('failed', !!failed)
  document.getElementById('statusName').textContent = consoleName
  document.getElementById('statusLine').textContent = line
  const detailEl = document.getElementById('statusDetail')
  if (detailEl) detailEl.textContent = detail || ''
  const retryBtn = document.getElementById('retryBtn')
  if (retryBtn) retryBtn.classList.toggle('show', !!(failed && serverId))
}
function hideStatus() {
  const box = document.getElementById('status')
  box.classList.add('hidden')
  box.classList.remove('failed')
  const retryBtn = document.getElementById('retryBtn')
  if (retryBtn) retryBtn.classList.remove('show')
}
function friendlyError(why) {
  const text = String(why || '')
  if (text.includes('xboxstreaminghelper') || text.includes('StartStreamingSessionV2Command') || text.includes('-2147418110') || text.includes('AgentCommandError')) {
    return {
      message:
        "The Xbox console's streaming service stopped responding (Xbox OS error — Xbox Remote Play does not show an approval prompt on the TV).\n\n" +
        '1. Hold the Xbox power button for 10 seconds until fully off, unplug the power cable for 30 seconds, then turn it back on.\n' +
        '2. Sign in to your Microsoft account on the Xbox and make sure Settings → Devices & connections → Remote features is enabled.\n' +
        '3. Click Retry below.',
      detail: text,
      appNote: 'Xbox streaming service stopped responding — hard-restart Xbox (hold power 10s, unplug 30s) and retry',
    }
  }
  if (text.includes('WaitingForServerToRegister') || text.includes('WNSError')) {
    return {
      message:
        'Could not reach your Xbox console through Xbox servers.\n\n' +
        'Make sure the Xbox is powered on (or in Sleep mode), connected to the internet, signed into your account, and Remote features is enabled. If it still fails, hold the Xbox power button for 10 seconds and unplug it for 30 seconds.',
      detail: text,
      appNote: 'Xbox console unreachable — check Remote features / Sleep mode or restart Xbox',
    }
  }
  if (/\bplay (400|403)\b/i.test(text) || text.includes('Disabled')) {
    return {
      message:
        'Remote Play was refused by Xbox.\n\n' +
        'On the Xbox, open Settings → Devices & connections → Remote features and check Enable remote features. If it still fails, sign out and sign in again in MFG SUPER MOTION.',
      detail: text,
      appNote: 'Xbox refused Remote Play — check Remote features on console or sign in again',
    }
  }
  return { message: 'Could not start the stream: ' + text, detail: '', appNote: text }
}
function hint() {
  const h = document.getElementById('hint')
  h.classList.add('show')
  setTimeout(() => h.classList.remove('show'), 5000)
}
const wait = ms => new Promise(r => setTimeout(r, ms))

// The service: JSON, or null for 204 ("not yet").
async function api(path, options) {
  const response = await fetch(path, options)
  if (response.status === 204) return null
  const text = await response.text()
  if (!response.ok) throw new Error(path.split('/').slice(-1)[0] + ' ' + response.status + (text ? ': ' + text.slice(0, 160) : ''))
  return text ? JSON.parse(text) : null
}
const post = (path, body, headers) => api(path, { method: 'POST', headers: Object.assign({ 'Accept': 'application/json', 'Content-Type': 'application/json' }, headers || {}), body: JSON.stringify(body) })
const home = (part) => '/v5/sessions/home/' + sessionId + part

function deviceInfo() {
  // (xHome sends 1080p/1440p to a Windows client, 720p to a phone's.)
  const big = resolution >= 1
  const qhd = resolution >= 2
  const w = qhd ? 2560 : (big ? 1920 : 1280)
  const h = qhd ? 1440 : (big ? 1080 : 720)
  return JSON.stringify({
    appInfo: { env: { clientAppId: 'Microsoft.GamingApp', clientAppType: 'native', clientAppVersion: '2203.1001.4.0', clientSdkVersion: '8.5.2', httpEnvironment: 'prod', sdkInstallId: '' } },
    dev: {
      hw: { make: 'Microsoft', model: big ? 'Surface Pro' : 'Phone', sdktype: 'native' },
      os: { name: big ? 'Windows 11' : 'Android', ver: big ? '22631.2715' : '13', platform: big ? 'desktop' : 'android' },
      displayInfo: { dimensions: { widthInPixels: w, heightInPixels: h }, pixelDensity: { dpiX: 1, dpiY: 1 } },
    },
  })
}

async function waitFor(part, what, seconds) {
  for (let i = 0; i < seconds * 2; i++) {
    const answer = await api(home(part))
    if (answer !== null) return answer
    await wait(500)
  }
  throw new Error(what + ': no answer')
}

async function deleteRemoteSession(id) {
  if (!id) return
  try { await fetch('/v5/sessions/home/' + encodeURIComponent(id), { method: 'DELETE', keepalive: true }) } catch (e) {}
}

function dlog(msg) {
  try { fetch('/mfgsm/log', { method: 'POST', body: String(msg || ''), keepalive: true }).catch(() => {}) } catch (e) {}
}

function resolveEffectiveBitrateKbps(requestedKbps, res, skipBitrate, isDirectLan) {
  if (skipBitrate) return 0
  if (Number.isFinite(requestedKbps) && requestedKbps > 0) return Math.round(requestedKbps)
  // Auto (0): 25-35 Mbit/s hits Xbox Series S/X's clean hardware encoder sweet spot on Direct LAN
  // without triggering startup UDP drops; Wi-Fi keeps conservative caps.
  if (isDirectLan) return res >= 2 ? 35000 : (res >= 1 ? 25000 : 15000)
  return res >= 2 ? 24000 : (res >= 1 ? 18000 : 10000)
}

function boostDirectLanCandidates(list, isDirectLan) {
  if (!isDirectLan || !Array.isArray(list)) return list
  const preferred = []
  const others = []
  const endMarkers = []
  for (let i = 0; i < list.length; i++) {
    const item = list[i]
    const raw = item && item.candidate ? String(item.candidate) : ''
    const trimmed = raw.trim()
    if (!trimmed) { others.push(item); continue }
    if (trimmed === 'a=end-of-candidates') { endMarkers.push(item); continue }
    const parts = trimmed.split(/\s+/)
    const isDirectHost = parts.length >= 8 && parts[4] && parts[4].startsWith('192.168.137.') && parts[7] === 'host'
    if (isDirectHost) {
      parts[3] = '2130706431'
      const tail = raw.endsWith(' ') ? ' ' : ''
      preferred.push(Object.assign({}, item, { candidate: parts.join(' ') + tail }))
    } else {
      others.push(item)
    }
  }
  return preferred.concat(others, endMarkers)
}

function isTransientStartError(msg) {
  return /\b(sdp|ice|configuration|connect)\s+(500|502|503|504)\b|InternalError|InternalServerError/i.test(String(msg || ''))
}

function tuneLowLatencyReceiver(receiver) {
  if (!receiver) return
  try { if ('jitterBufferTarget' in receiver) receiver.jitterBufferTarget = 0 } catch (e) {}
  try { if ('playoutDelayHint' in receiver) receiver.playoutDelayHint = 0.0 } catch (e) {}
}

function tuneAllReceivers(pc) {
  if (!pc || typeof pc.getReceivers !== 'function') return
  try {
    const list = pc.getReceivers()
    for (let i = 0; i < list.length; i++) tuneLowLatencyReceiver(list[i])
  } catch (e) {}
}

function getAudioEl() {
  return (client && client._audioComponent && client._audioComponent._audioRender) || document.querySelector('#videoHolder audio')
}

function cleanupLowLatencyAudio() {
  if (lowLatencyAudioCheckTimer) { clearTimeout(lowLatencyAudioCheckTimer); lowLatencyAudioCheckTimer = 0 }
  lowLatencyAudioTrackId = ''
  const ctx = lowLatencyAudioCtx
  lowLatencyAudioCtx = null
  if (ctx) {
    try { ctx.onstatechange = null; ctx.close().catch(() => {}) } catch (e) {}
  }
  const a = getAudioEl()
  if (a) { try { a.muted = false } catch (e) {} }
}

function resumeLowLatencyAudio() {
  if (lowLatencyAudioCtx && lowLatencyAudioCtx.state === 'suspended') {
    try { lowLatencyAudioCtx.resume().catch(() => {}) } catch (e) {}
  }
}

function attachLowLatencyAudio(streamOrTrack) {
  try {
    const AudioCtx = window.AudioContext || window.webkitAudioContext
    if (!AudioCtx || ended) return
    let track = null
    if (streamOrTrack && streamOrTrack.kind === 'audio') track = streamOrTrack
    else if (streamOrTrack && typeof streamOrTrack.getAudioTracks === 'function') {
      const list = streamOrTrack.getAudioTracks()
      if (list && list.length > 0) track = list[0]
    }
    if (!track || track.kind !== 'audio' || track.readyState === 'ended') return
    if (lowLatencyAudioCtx && lowLatencyAudioTrackId === track.id) {
      resumeLowLatencyAudio()
      return
    }
    cleanupLowLatencyAudio()
    const ctx = new AudioCtx({ latencyHint: 'interactive' })
    lowLatencyAudioCtx = ctx
    lowLatencyAudioTrackId = track.id
    const ms = new MediaStream([track])
    const src = ctx.createMediaStreamSource(ms)
    src.connect(ctx.destination)
    let activated = false
    const markRunning = () => {
      if (ended || ctx !== lowLatencyAudioCtx || ctx.state !== 'running') return
      const a = getAudioEl()
      // Mute only after AudioContext is actively running so <audio> stays decoded (crbug.com/933677) without doubling.
      if (a && !a.muted) { try { a.muted = true } catch (e) {} }
      if (lowLatencyAudioCheckTimer) { clearTimeout(lowLatencyAudioCheckTimer); lowLatencyAudioCheckTimer = 0 }
      if (!activated) {
        activated = true
        dlog('audio: WebAudio interactive sink active (baseLatency=' + Math.round((ctx.baseLatency || 0) * 1000) + 'ms)')
      }
    }
    ctx.onstatechange = markRunning
    try { ctx.resume().then(markRunning).catch(() => {}) } catch (e) {}
    markRunning()
    lowLatencyAudioCheckTimer = setTimeout(() => {
      lowLatencyAudioCheckTimer = 0
      if (ctx !== lowLatencyAudioCtx) return
      if (ctx.state !== 'running') {
        dlog('audio: WebAudio fallback to <audio> (state=' + ctx.state + ')')
        cleanupLowLatencyAudio()
      } else {
        markRunning()
      }
    }, 1800)
  } catch (e) {
    cleanupLowLatencyAudio()
  }
}

window.addEventListener('error', (e) => dlog('window.error: ' + (e && e.message) + ' @' + (e && e.lineno)))
window.addEventListener('unhandledrejection', (e) => dlog('unhandledrejection: ' + (e && e.reason && (e.reason.message || e.reason))))

function sdpSummary(label, sdp) {
  if (!sdp || typeof sdp !== 'string') return label + ': <empty>'
  const lines = sdp.split(/\r?\n/)
  const out = []
  let inVideo = false
  let videoRtpmapCount = 0
  const videoCodecIds = new Set()
  for (let i = 0; i < lines.length; i++) {
    const l = lines[i]
    if (!l) continue
    if (l.startsWith('m=')) {
      inVideo = l.startsWith('m=video')
      videoRtpmapCount = 0
      out.push(l)
      continue
    }
    if (/^(a=group:|c=|b=|a=mid:|a=(sendrecv|recvonly|sendonly|inactive)$)/.test(l)) {
      out.push(l)
      continue
    }
    if (inVideo) {
      if (l.startsWith('a=rtpmap:')) {
        const m = /^a=rtpmap:(\d+)\s+([^\s/]+)/i.exec(l)
        if (videoRtpmapCount < 8) {
          videoRtpmapCount++
          out.push(l)
          if (m && /^(H264|H265|HEVC|AV1|VP9)$/i.test(m[2])) videoCodecIds.add(m[1])
        }
      } else if (l.startsWith('a=fmtp:')) {
        const m = /^a=fmtp:(\d+)\s+/.exec(l)
        if (m && (videoCodecIds.has(m[1]) || /H264|HEVC|AV1|VP9|profile-level-id/i.test(l))) {
          out.push(l)
        }
      }
    }
  }
  const text = label + ' (' + (sdp.indexOf('\r\n') >= 0 ? 'CRLF' : 'LF') + '): ' + out.join(' | ')
  return text.length > 1200 ? (text.slice(0, 1197) + '...') : text
}

function candidateSummary(label, list) {
  if (!Array.isArray(list)) return label + ': count=0'
  const items = []
  for (let i = 0; i < list.length && items.length < 8; i++) {
    const c = list[i] && list[i].candidate ? String(list[i].candidate).trim() : ''
    if (!c) { items.push('<end>'); continue }
    const p = c.split(/\s+/)
    if (p.length >= 8) items.push(p[7] + ':' + p[2] + ':' + p[4] + ':' + p[5])
    else items.push(c.slice(0, 60))
  }
  return label + ': count=' + list.length + (items.length ? ' [' + items.join(', ') + ']' : '')
}

function wrapSdpMethod(pc, methodName, onTrack) {
  if (!pc || typeof pc[methodName] !== 'function') return
  const orig = pc[methodName].bind(pc)
  pc[methodName] = (desc) => {
    try {
      const p = orig(desc)
      onTrack(Promise.resolve(p).then(
        () => { dlog(methodName + ' OK') },
        (e) => { dlog(methodName + ' ERR: ' + ((e && e.message) || e)) }
      ))
      return p
    } catch (e) {
      dlog(methodName + ' THROW: ' + ((e && e.message) || e))
      throw e
    }
  }
}

function clearVideoWatch() {
  if (videoWatchTimer) { clearInterval(videoWatchTimer); videoWatchTimer = 0 }
  for (let i = 0; i < videoKeyframeTimers.length; i++) {
    clearTimeout(videoKeyframeTimers[i])
  }
  videoKeyframeTimers = []
  videoFrameCount = 0
  lastVideoFrameAt = 0
  videoFirstFrameShown = false
  handshakeAckedAt = 0
  hookedVideoEl = null
  prevStatsSample = null
  cleanupLowLatencyAudio()
}

function getVideoEl() {
  return (client && client._videoComponent && client._videoComponent._videoRender) || document.querySelector('#videoHolder video')
}

function requestVideoKeyframe() {
  try {
    const ctrl = client && client.getChannelProcessor && client.getChannelProcessor('control')
    if (ctrl && typeof ctrl.requestKeyframeRequest === 'function') ctrl.requestKeyframeRequest()
  } catch (e) {}
}

function ensureMediaPlaying() {
  const v = getVideoEl()
  if (v) {
    if (v.paused) {
      try { v.play().catch(() => {}) } catch (e) {}
    }
    try {
      const a = getAudioEl()
      if (a && a.paused) a.play().catch(() => {})
    } catch (e) {}
  }
  resumeLowLatencyAudio()
  return !!(v && v.videoWidth > 0 && v.readyState >= 2)
}

function onVideoFrameReady() {
  videoFrameCount++
  lastVideoFrameAt = Date.now()
  if (videoFirstFrameShown) return
  videoFirstFrameShown = true
  retrySkipBitrate = false
  autoRecoverCount = 0
  recoveringVideo = false
  const v = getVideoEl()
  const pc = client && client._webrtcClient
  tuneAllReceivers(pc)
  if (!lowLatencyAudioCtx && pc && typeof pc.getReceivers === 'function') {
    try {
      const recvs = pc.getReceivers()
      for (let i = 0; i < recvs.length; i++) {
        if (recvs[i] && recvs[i].track && recvs[i].track.kind === 'audio') attachLowLatencyAudio(recvs[i].track)
      }
    } catch (e) {}
  }
  setTimeout(() => {
    if (!ended && client && videoFirstFrameShown) tuneAllReceivers(client._webrtcClient)
  }, 2000)
  dlog('FIRST VIDEO FRAME READY: ' + (v ? (v.videoWidth + 'x' + v.videoHeight + ' rs=' + v.readyState) : 'no-el'))
  for (let i = 0; i < videoKeyframeTimers.length; i++) {
    clearTimeout(videoKeyframeTimers[i])
  }
  videoKeyframeTimers = []
  hideStatus()
  hint()
  try { window.focus() } catch (e) {}
  say('@connected')
}

function attachVideoHook() {
  const v = getVideoEl()
  if (!v || v === hookedVideoEl) return
  hookedVideoEl = v
  const onReady = () => {
    if (!ended && v === hookedVideoEl && v.videoWidth > 0) onVideoFrameReady()
  }
  v.addEventListener('loadeddata', onReady)
  v.addEventListener('playing', onReady)
  if (typeof v.requestVideoFrameCallback === 'function') {
    const onFrame = () => {
      if (ended || v !== hookedVideoEl) return
      onVideoFrameReady()
      try { v.requestVideoFrameCallback(onFrame) } catch (e) {}
    }
    try { v.requestVideoFrameCallback(onFrame) } catch (e) {}
  }
  if (v.videoWidth > 0 && v.readyState >= 2) onVideoFrameReady()
}

async function readVideoStats() {
  try {
    const pc = client && client._webrtcClient
    const v = getVideoEl()
    const elSummary = v
      ? { vw: v.videoWidth || 0, vh: v.videoHeight || 0, readyState: v.readyState || 0, paused: !!v.paused, err: v.error ? String(v.error.code || v.error.message || 'err') : '' }
      : { vw: 0, vh: 0, readyState: -1, paused: false, err: 'no-el' }
    if (!pc || typeof pc.getStats !== 'function') {
      return {
        bytes: 0, packets: 0, lost: 0, framesRx: 0, frames: 0, dropped: 0, kf: 0,
        fps: 0, freezes: 0, freezeSec: 0, jbDelay: 0, jbEmitted: 0,
        decoder: '', codec: '', audioBytes: 0, audioPackets: 0, audioLost: 0, audioJbDelay: 0, audioJbEmitted: 0,
        iceState: 'none', connState: 'none', pair: '', el: elSummary, hasVideo: false,
      }
    }
    const stats = await pc.getStats()
    const byId = new Map()
    stats.forEach((rep, id) => { if (rep) byId.set(rep.id || id, rep) })

    const found = {
      bytes: 0, packets: 0, lost: 0, framesRx: 0, frames: 0, dropped: 0, kf: 0,
      fps: 0, freezes: 0, freezeSec: 0, jbDelay: 0, jbEmitted: 0,
      decoder: '', codec: '', audioBytes: 0, audioPackets: 0, audioLost: 0, audioJbDelay: 0, audioJbEmitted: 0,
      iceState: pc.iceConnectionState || 'unknown',
      connState: pc.connectionState || 'unknown',
      pair: '', el: elSummary, hasVideo: false,
    }
    let chosenPair = null
    stats.forEach((rep) => {
      if (!rep) return
      if (rep.type === 'inbound-rtp') {
        const kind = rep.kind || rep.mediaType
        if (kind === 'video') {
          found.hasVideo = true
          found.bytes = rep.bytesReceived || 0
          found.packets = rep.packetsReceived || 0
          found.lost = rep.packetsLost || 0
          found.framesRx = rep.framesReceived || 0
          found.frames = rep.framesDecoded || 0
          found.dropped = rep.framesDropped || 0
          found.kf = rep.keyFramesDecoded || 0
          found.fps = rep.framesPerSecond || 0
          found.freezes = rep.freezeCount || 0
          found.freezeSec = rep.totalFreezesDuration || 0
          found.jbDelay = rep.jitterBufferDelay || 0
          found.jbEmitted = rep.jitterBufferEmittedCount || 0
          if (rep.decoderImplementation) found.decoder = String(rep.decoderImplementation)
          if (rep.codecId && byId.has(rep.codecId)) {
            const c = byId.get(rep.codecId)
            found.codec = (c.mimeType || '') + (c.sdpFmtpLine ? ' (' + c.sdpFmtpLine + ')' : '')
          }
        } else if (kind === 'audio') {
          found.audioBytes = rep.bytesReceived || 0
          found.audioPackets = rep.packetsReceived || 0
          found.audioLost = rep.packetsLost || 0
          found.audioJbDelay = rep.jitterBufferDelay || 0
          found.audioJbEmitted = rep.jitterBufferEmittedCount || 0
        }
      } else if (rep.type === 'candidate-pair') {
        if (rep.nominated || rep.selected || (rep.state === 'succeeded' && !chosenPair)) {
          if (!chosenPair || rep.nominated || rep.selected) chosenPair = rep
        }
      }
    })
    if (chosenPair) {
      const lc = chosenPair.localCandidateId ? byId.get(chosenPair.localCandidateId) : null
      const rc = chosenPair.remoteCandidateId ? byId.get(chosenPair.remoteCandidateId) : null
      const lStr = lc ? ((lc.address || lc.ip || '?') + ':' + (lc.port || '?') + '/' + (lc.candidateType || '?')) : '?'
      const rStr = rc ? ((rc.address || rc.ip || '?') + ':' + (rc.port || '?') + '/' + (rc.candidateType || '?')) : '?'
      found.pair = lStr + '->' + rStr + ' state=' + (chosenPair.state || '?') + ' nom=' + (!!chosenPair.nominated) +
                   ' rxB=' + (chosenPair.bytesReceived || 0) + ' txB=' + (chosenPair.bytesSent || 0)
    }
    return found
  } catch (e) {
    return null
  }
}

function uiStatsDetail(st) {
  return st ? ('ICE: ' + st.iceState + ' · video: ' + st.bytes + ' B (' + st.frames + ' f) · audio: ' + st.audioBytes + ' B') : ''
}

function computeIntervalJbMs(st, prev) {
  if (!st) return { jbMs: 0, aJbMs: 0 }
  let vDelay = st.jbDelay || 0
  let vEmit = st.jbEmitted || 0
  if (prev && st.jbEmitted > prev.jbEmitted && st.jbDelay >= prev.jbDelay) {
    vDelay = st.jbDelay - prev.jbDelay
    vEmit = st.jbEmitted - prev.jbEmitted
  }
  let aDelay = st.audioJbDelay || 0
  let aEmit = st.audioJbEmitted || 0
  if (prev && st.audioJbEmitted > prev.audioJbEmitted && st.audioJbDelay >= prev.audioJbDelay) {
    aDelay = st.audioJbDelay - prev.audioJbDelay
    aEmit = st.audioJbEmitted - prev.audioJbEmitted
  }
  return {
    jbMs: vEmit > 0 ? Math.round((vDelay * 1000) / vEmit) : 0,
    aJbMs: aEmit > 0 ? Math.round((aDelay * 1000) / aEmit) : 0,
  }
}

function formatStatsLog(st, prev) {
  if (!st) return 'no stats'
  const e = st.el || {}
  const fps = st.fps ? Number(st.fps).toFixed(1) : '0'
  const fSec = st.freezeSec ? Number(st.freezeSec).toFixed(2) : '0'
  const jbMs = st.jbEmitted > 0 ? Math.round((st.jbDelay * 1000) / st.jbEmitted) : 0
  const aJbMs = st.audioJbEmitted > 0 ? Math.round((st.audioJbDelay * 1000) / st.audioJbEmitted) : 0
  const iv = computeIntervalJbMs(st, prev)
  return 'ice=' + st.iceState + ' conn=' + st.connState +
         ' vBytes=' + st.bytes + ' vPkts=' + st.packets + ' vLost=' + st.lost +
         ' vRxF=' + st.framesRx + ' vDec=' + st.frames + ' vDrop=' + st.dropped + ' vKF=' + st.kf +
         ' fps=' + fps + ' freezes=' + (st.freezes || 0) + '/' + fSec + 's jbMs=' + jbMs + ' dJbMs=' + iv.jbMs +
         ' dec=' + (st.decoder || 'none') + ' codec=' + (st.codec || 'none') +
         ' aBytes=' + st.audioBytes + ' aPkts=' + st.audioPackets + ' aLost=' + (st.audioLost || 0) + ' aJbMs=' + aJbMs + ' dAJbMs=' + iv.aJbMs +
         ' pair={' + (st.pair || 'none') + '}' +
         ' videoEl=' + (e.vw || 0) + 'x' + (e.vh || 0) + ' rs=' + e.readyState + ' paused=' + e.paused + (e.err ? (' err=' + e.err) : '')
}

function startVideoWatch() {
  clearVideoWatch()
  const connectedAt = Date.now()
  let warnedBlack = false
  let lastStallKfAt = 0
  let lastStatsUiAt = 0
  const loggedMarks = {}
  let playLogCount = 0
  let nextPlayLogAt = 0
  const playIntervals = [15000, 30000, 30000, 30000, 30000, 30000, 30000]

  videoWatchTimer = setInterval(() => {
    if (ended || !client) {
      clearVideoWatch()
      return
    }
    attachVideoHook()
    const hasReady = ensureMediaPlaying()
    if (!videoFirstFrameShown) {
      if (hasReady) {
        onVideoFrameReady()
        return
      }
      const now = Date.now()
      const elapsed = now - connectedAt
      if (!recoveringVideo &&
          ((handshakeAckedAt > 0 && now - handshakeAckedAt >= 4500 && elapsed >= 5500) || elapsed >= 7500) &&
          autoRecoverCount < 2) {
        recoveringVideo = true
        autoRecoverCount++
        const attemptNum = autoRecoverCount + 1
        clearVideoWatch()
        status('Reconnecting to Xbox video… (' + attemptNum + '/3)', false)
        readVideoStats().then((st) => {
          dlog('autoRecover #' + autoRecoverCount + ': ' + formatStatsLog(st))
          if (st && st.bytes === 0 && activeBitrateKbps > 0) retrySkipBitrate = true
        }).finally(async () => {
          try {
            const c = client
            client = null
            if (c) { try { c.close() } catch (e) {} }
            const staleId = sessionId
            sessionId = ''
            if (staleId) await deleteRemoteSession(staleId)
            await wait(2000)
          } catch (e) {}
          recoveringVideo = false
          if (!ended) runStart()
        })
        return
      }
      if ((handshakeAckedAt > 0 || elapsed >= 4500) && now - lastStallKfAt >= 1500) {
        lastStallKfAt = now
        requestVideoKeyframe()
      }
      if (!warnedBlack && elapsed >= 10000) {
        warnedBlack = true
        lastStallKfAt = now
        requestVideoKeyframe()
        readVideoStats().then((st) => {
          if (ended || videoFirstFrameShown) return
          dlog('stats@10s: ' + formatStatsLog(st))
          if (st && st.bytes === 0 && activeBitrateKbps > 0) retrySkipBitrate = true
          status(
            'Connected to Xbox, but the console is not sending video yet.\n\n' +
            'Press a button on your controller to wake the Xbox, make sure no protected app (Netflix/YouTube/Store) is open, or hard-restart the Xbox (hold power button 10s, unplug 30s) and click Retry.',
            true,
            uiStatsDetail(st)
          )
        })
      } else if (!warnedBlack && elapsed >= 2000 && now - lastStatsUiAt >= 1000) {
        lastStatsUiAt = now
        readVideoStats().then((st) => {
          if (ended || videoFirstFrameShown || warnedBlack) return
          const curElapsed = Date.now() - connectedAt
          if (curElapsed >= 2000 && !loggedMarks['2s']) {
            loggedMarks['2s'] = true
            dlog('stats@2s: ' + formatStatsLog(st))
          }
          if (curElapsed >= 5000 && !loggedMarks['5s']) {
            loggedMarks['5s'] = true
            dlog('stats@5s: ' + formatStatsLog(st))
          }
          if (st) {
            const detailEl = document.getElementById('statusDetail')
            if (detailEl) detailEl.textContent = uiStatsDetail(st)
          }
        })
      }
    } else {
      const now = Date.now()
      if (nextPlayLogAt === 0) nextPlayLogAt = now + 5000
      if (playLogCount < 8 && now >= nextPlayLogAt) {
        const idx = playLogCount++
        nextPlayLogAt = now + (idx < playIntervals.length ? playIntervals[idx] : 30000)
        readVideoStats().then((st) => {
          if (!ended && st) {
            const iv = computeIntervalJbMs(st, prevStatsSample)
            dlog('play#' + idx + ': ' + formatStatsLog(st, prevStatsSample))
            prevStatsSample = st
            if (iv.aJbMs > 60) tuneAllReceivers(client && client._webrtcClient)
          }
        })
      }
      if (lastVideoFrameAt > 0 && now - lastVideoFrameAt >= 3500 && now - lastStallKfAt >= 3500) {
        lastStallKfAt = now
        ensureMediaPlaying()
        requestVideoKeyframe()
      }
    }
  }, 300)
}

async function start() {
  ended = false
  clearVideoWatch()
  clearInterval(keepAlive)
  keepAlive = 0
  if (client) {
    try { client.close() } catch (e) {}
    client = null
  }
  const holder = document.getElementById('videoHolder')
  if (holder) holder.innerHTML = ''
  if (sessionId) {
    const staleId = sessionId
    sessionId = ''
    await deleteRemoteSession(staleId)
    await wait(1800)
  }
  connectNativePad()

  try {
    // Provisioning -> (optional ReadyToConnect /connect) -> Provisioned; up to two minutes (2 transient agent retries).
    for (let attempt = 0; ; attempt++) {
      status(attempt === 0 ? 'Asking the Xbox for a session…' : 'Retrying connection to Xbox…')
      const play = await post('/v5/sessions/home/play', {
        clientSessionId: '', titleId: '', systemUpdateGroup: '',
        settings: { nanoVersion: 'V3;WebrtcTransport.dll', enableTextToSpeech: false, highContrast: 0, locale: navigator.language || 'en-US',
                    useIceConnection: false, timezoneOffsetMinutes: -new Date().getTimezoneOffset(), sdkType: 'web', osName: resolution >= 1 ? 'windows' : 'android' },
        serverId: serverId, fallbackRegionNames: [],
      }, { 'X-MS-Device-Info': deviceInfo() })
      sessionId = play.sessionId || (play.sessionPath || '').split('/').pop()
      if (!sessionId) throw new Error('no session')
      dlog('/play sessionId=' + sessionId)
      say('@session ' + sessionId)

      status('Waking the Xbox and getting it ready…')
      let connectSent = false
      let transientRetry = false
      let lastLoggedState = ''
      for (let i = 0; ; i++) {
        const state = await api(home('/state'))
        const s = state && state.state
        if (s && s !== lastLoggedState) {
          lastLoggedState = s
          dlog('/state -> ' + s)
        }
        if (s === 'Provisioned') break
        if (s === 'Failed') {
          const msg = (state.errorDetails && (state.errorDetails.message || state.errorDetails.code)) || 'Failed'
          dlog('/state Failed: ' + msg)
          if (attempt < 2 && (msg.includes('StartStreamingSessionV2Command') || msg.includes('WaitingForServerToRegister'))) {
            const failedId = sessionId
            sessionId = ''
            await deleteRemoteSession(failedId)
            status('Retrying connection to Xbox…')
            await wait(3000)
            transientRetry = true
            break
          }
          throw new Error(msg)
        }
        if (s === 'ReadyToConnect') {
          if (!connectSent) {
            connectSent = true
            status('Authorizing with Xbox…')
            await post(home('/connect'), {})
          }
        }
        if (i > 120) throw new Error('state: ' + s)
        await wait(1000)
      }
      if (!transientRetry) break
    }
    const config = await api(home('/configuration'))
    const pulse = Number(config && config.keepAlivePulseInSeconds)
    const keepAliveSec = Number.isFinite(pulse) && pulse > 0 ? Math.min(120, Math.max(10, pulse)) : 30
    keepAlive = setInterval(() => { post(home('/keepalive'), {}).catch(() => {}) }, keepAliveSec * 1000)
    const sdCfg = config && config.serverDetails
    dlog('/configuration keepAlive=' + keepAliveSec + ' serverDetails=' + (sdCfg ? JSON.stringify({
      ipAddress: sdCfg.ipAddress || '', port: sdCfg.port || 0,
      ipV4Address: sdCfg.ipV4Address || '', ipV4Port: sdCfg.ipV4Port || 0,
      ipV6Address: sdCfg.ipV6Address || '', ipV6Port: sdCfg.ipV6Port || 0,
    }) : 'none'))

    client = new xCloudPlayer.default('videoHolder', { ui_systemui: [], ui_touchenabled: false, input_legacykeyboard: true, input_driver: createInputDriver() })
    // Fix xCloudPlayer._setBitrate: preserve CRLF (\r\n) line endings so neither Edge's
    // setLocalDescription nor Xbox's WebrtcTransport.dll rejects the m=video section.
    client._setBitrate = function (sdp, media, rate) {
      if (!sdp || !rate || rate <= 0) return sdp
      const nl = sdp.indexOf('\r\n') >= 0 ? '\r\n' : '\n'
      const lines = sdp.split(/\r?\n/)
      let idx = -1
      for (let i = 0; i < lines.length; i++) {
        if (lines[i].indexOf('m=' + media) === 0) { idx = i; break }
      }
      if (idx < 0) return sdp
      idx++
      while (idx < lines.length && (lines[idx].indexOf('i=') === 0 || lines[idx].indexOf('c=') === 0)) idx++
      const bLine = 'b=AS:' + Math.round(rate)
      if (idx < lines.length && lines[idx].indexOf('b=') === 0) {
        lines[idx] = bLine
      } else {
        lines.splice(idx, 0, bLine)
      }
      return lines.join(nl)
    }
    client.bind()

    let pendingLocalDesc = Promise.resolve()
    let pendingRemoteDesc = Promise.resolve()
    const pc = client._webrtcClient
    if (pc) {
      wrapSdpMethod(pc, 'setLocalDescription', (p) => { pendingLocalDesc = p })
      wrapSdpMethod(pc, 'setRemoteDescription', (p) => { pendingRemoteDesc = p })
      if (typeof pc.addIceCandidate === 'function') {
        const origAddIce = pc.addIceCandidate.bind(pc)
        pc.addIceCandidate = (cand) => {
          try {
            return Promise.resolve(origAddIce(cand)).catch((e) => {
              dlog('addIceCandidate ERR: ' + ((e && e.message) || e) + ' cand=' + (cand && cand.candidate ? String(cand.candidate).slice(0, 80) : ''))
            })
          } catch (e) {
            dlog('addIceCandidate THROW: ' + ((e && e.message) || e))
            return Promise.resolve()
          }
        }
      }
      pc.addEventListener('iceconnectionstatechange', () => dlog('pc.iceConnectionState=' + pc.iceConnectionState))
      pc.addEventListener('connectionstatechange', () => dlog('pc.connectionState=' + pc.connectionState))
      pc.addEventListener('signalingstatechange', () => dlog('pc.signalingState=' + pc.signalingState))
      pc.addEventListener('track', (ev) => {
        tuneLowLatencyReceiver(ev && ev.receiver)
        const tr = ev && ev.track
        if (tr && tr.kind === 'audio') attachLowLatencyAudio(tr)
        dlog('pc.ontrack kind=' + (tr && tr.kind) + ' ready=' + (tr && tr.readyState) + ' muted=' + (tr && tr.muted) + ' streams=' + (ev && ev.streams ? ev.streams.length : 0))
      })
    }
    for (const chName of ['input', 'control', 'message', 'chat']) {
      try {
        const dc = client.getDataChannel && client.getDataChannel(chName)
        if (dc) {
          dc.addEventListener('open', () => dlog('dc[' + chName + '] open (state=' + dc.readyState + ')'))
          dc.addEventListener('close', () => dlog('dc[' + chName + '] close'))
          dc.addEventListener('error', (ev) => dlog('dc[' + chName + '] error: ' + (ev && ev.message ? ev.message : 'err')))
        }
      } catch (e) {}
    }

    try {
      const inputCh = client.getChannelProcessor && client.getChannelProcessor('input')
      if (inputCh && typeof inputCh.onMessage === 'function') {
        const origOnMessage = inputCh.onMessage.bind(inputCh)
        inputCh.onMessage = (ev) => {
          try {
            if (ev && ev.data && ev.data.byteLength >= 13) {
              const view = new DataView(ev.data)
              const reportType = view.getUint16(0, true)
              let off = 2
              if (reportType & 16) off += 8
              if ((reportType & 128) && view.byteLength >= off + 11) {
                const strong = view.getUint8(off + 2) / 100
                const weak = view.getUint8(off + 3) / 100
                const leftTrig = view.getUint8(off + 4) / 100
                const rightTrig = view.getUint8(off + 5) / 100
                const durationMs = view.getUint16(off + 6, true)
                const weakMerged = Math.min(1, weak + (leftTrig + rightTrig) * 0.25)
                sendNativeRumble(strong, weakMerged, durationMs)
              }
            }
          } catch (e) {}
          return origOnMessage(ev)
        }
      }
      const ctrlCh = client.getChannelProcessor && client.getChannelProcessor('control')
      if (ctrlCh && typeof ctrlCh.onMessage === 'function') {
        const origCtrlOnMsg = ctrlCh.onMessage.bind(ctrlCh)
        ctrlCh.onMessage = (ev) => {
          try { dlog('control rx: ' + String((ev && ev.data) || '').slice(0, 200)) } catch (e) {}
          return origCtrlOnMsg(ev)
        }
      }
    } catch (e) {}
    try { client.setControllerRumble(true) } catch (e) {}
    activeBitrateKbps = resolveEffectiveBitrateKbps(kbps, resolution, retrySkipBitrate, directLan)
    if (activeBitrateKbps > 0) client.setVideoBitrate(activeBitrateKbps)
    dlog('start: res=' + resolution + ' kbps=' + kbps + ' effectiveKbps=' + activeBitrateKbps + ' retrySkipBitrate=' + retrySkipBitrate + ' directLan=' + directLan + (directPeer ? (' directPeer=' + directPeer) : ''))

    status('Connecting…')
    let gamepadResynced = false
    client.getEventBus().on('connectionstate', (event) => {
      dlog('xCloud.connectionstate=' + (event && event.state))
      if (event.state === 'connected') {
        status('Connected — waiting for Xbox video…')
        if (!gamepadResynced) {
          gamepadResynced = true
          setTimeout(() => {
            try {
              const ctrl = client && client.getChannelProcessor && client.getChannelProcessor('control')
              if (ctrl && typeof ctrl.sendGamepadRemoved === 'function' && typeof ctrl.sendGamepadAdded === 'function') {
                ctrl.sendGamepadRemoved(0)
                setTimeout(() => {
                  try {
                    const c2 = client && client.getChannelProcessor && client.getChannelProcessor('control')
                    if (c2 && typeof c2.sendGamepadAdded === 'function') c2.sendGamepadAdded(0)
                  } catch (e) {}
                }, 250)
              }
            } catch (e) {}
          }, 150)
        }
        startVideoWatch()
      }
      else if (event.state === 'closed' || event.state === 'failed') {
        clearVideoWatch()
        if (!ended) { status('The stream ended.', true); say('@ended') }
      }
    })
    client.getEventBus().on('message', onMessage)
    client.setSdpHandler((c, offer) => {
      dlog('sdp renegotiation offer')
      post(home('/sdp'), { messageType: 'offer', requestId: 2, sdp: offer.sdp, configuration: { isMediaStreamsChatRenegotiation: true } })
        .then(() => waitFor('/sdp', 'sdp', 20)).then(a => c.setRemoteOffer(JSON.parse(a.exchangeResponse).sdp)).catch(() => {})
    })

    const offer = await client.createOffer()
    await pendingLocalDesc.catch(() => {})
    dlog(sdpSummary('offer', offer && offer.sdp))
    await post(home('/sdp'), {
      messageType: 'offer', sdp: offer.sdp,
      configuration: {
        chatConfiguration: { bytesPerSample: 2, expectedClipDurationMs: 20, format: { codec: 'opus', container: 'webm' }, numChannels: 1, sampleFrequencyHz: 24000 },
        chat: { minVersion: 1, maxVersion: 1 }, control: { minVersion: 1, maxVersion: 3 }, input: { minVersion: 1, maxVersion: 8 }, message: { minVersion: 1, maxVersion: 1 },
      },
    })
    const sdp = await waitFor('/sdp', 'sdp', 30)
    const answer = JSON.parse(sdp.exchangeResponse)
    if (answer.status && answer.status !== 'success') throw new Error('sdp: ' + answer.status)
    dlog(sdpSummary('answer', answer && answer.sdp))
    client.setRemoteOffer(answer.sdp)
    await pendingRemoteDesc.catch(() => {})
    tuneAllReceivers(pc)

    // Wait for ICE gathering (up to 4s, or >= 1.5s once candidates are ready).
    for (let i = 0; i < 40; i++) {
      const iceDone = client._webrtcClient && client._webrtcClient.iceGatheringState === 'complete'
      if (iceDone || (i >= 15 && client.getIceCandidates().length > 0)) break
      await wait(100)
    }
    const candidates = boostDirectLanCandidates(
      client.getIceCandidates().map(c => ({ candidate: c.candidate, sdpMLineIndex: c.sdpMLineIndex, sdpMid: c.sdpMid })),
      directLan
    )
    dlog(candidateSummary('localIce', candidates))
    await post(home('/ice'), { messageType: 'iceCandidate', candidate: candidates })
    const ice = await waitFor('/ice', 'ice', 30)
    const remoteIce = typeof ice.exchangeResponse === 'string' ? JSON.parse(ice.exchangeResponse) : (ice.exchangeResponse || [])
    const expandedIce = expandTeredoCandidates(remoteIce, config, directLan, directPeer)
    dlog(candidateSummary('remoteIce', Array.isArray(remoteIce) ? remoteIce : []))
    dlog(candidateSummary('expandedIce', expandedIce))
    await pendingRemoteDesc.catch(() => {})
    client.setIceCandidates(expandedIce)
  } catch (err) {
    clearVideoWatch()
    clearInterval(keepAlive)
    keepAlive = 0
    const id = sessionId
    sessionId = ''
    if (id) await deleteRemoteSession(id)
    const c = client
    client = null
    try { if (c) c.close() } catch (e) {}
    throw err
  }
}

function parseIpv6Groups(addr) {
  const clean = (addr || '').split('%')[0]
  const sides = clean.split('::')
  if (sides.length > 2) return null
  const left = sides[0] ? sides[0].split(':') : []
  const right = sides.length === 2 && sides[1] ? sides[1].split(':') : []
  const missing = 8 - (left.length + right.length)
  if (missing < 0) return null
  const parts = sides.length === 1 ? left : left.concat(new Array(missing).fill('0'), right)
  if (parts.length !== 8) return null
  return parts.map(p => parseInt(p || '0', 16))
}

function isPrivateIpv4(ip) {
  return /^(10\.|192\.168\.|172\.(1[6-9]|2\d|3[01])\.)/.test(String(ip || '').trim())
}

function expandTeredoCandidates(remoteCandidates, config, isDirectLan, peerIp) {
  const out = []
  const endMarkers = []
  const injected = []
  const seenHost = new Set()
  let nextFoundation = 10
  let hasPrivateLan = false

  function addHost(ip, port) {
    const cleanIp = String(ip || '').trim()
    const cleanPort = parseInt(port, 10)
    if (!cleanIp || cleanIp === '0.0.0.0' || cleanIp === '::' || !Number.isFinite(cleanPort) || cleanPort <= 0) return
    const key = cleanIp.toLowerCase() + '|' + cleanPort
    if (seenHost.has(key)) return
    seenHost.add(key)
    injected.push({
      candidate: 'a=candidate:' + (nextFoundation++) + ' 1 UDP 1 ' + cleanIp + ' ' + cleanPort + ' typ host ',
      messageType: 'iceCandidate',
      sdpMLineIndex: '0',
      sdpMid: '0',
    })
  }

  if (isDirectLan && peerIp && /^192\.168\.137\.\d+$/.test(peerIp)) {
    addHost(peerIp, 9002)
  }

  if (Array.isArray(remoteCandidates)) {
    for (const item of remoteCandidates) {
      if (!item || !item.candidate) continue
      if (item.candidate.trim() === 'a=end-of-candidates') {
        endMarkers.push(item)
        continue
      }
      const parts = item.candidate.trim().split(/\s+/)
      if (parts.length > 5 && parts[4] && parts[5]) {
        seenHost.add(parts[4].toLowerCase() + '|' + parts[5])
        if ((parts.length < 8 || parts[7] === 'host') && isPrivateIpv4(parts[4])) {
          hasPrivateLan = true
        }
      }
      if (parts.length > 4 && parts[4].toLowerCase().startsWith('2001:')) {
        const g = parseIpv6Groups(parts[4])
        if (g && g[0] === 0x2001 && g[1] === 0x0000) {
          const udpPort = g[5] ^ 0xffff
          const ip4 = [(g[6] >> 8) ^ 0xff, (g[6] & 0xff) ^ 0xff, (g[7] >> 8) ^ 0xff, (g[7] & 0xff) ^ 0xff].join('.')
          addHost(ip4, 9002)
          addHost(ip4, udpPort)
        }
      }
      out.push(item)
    }
  }

  const sd = config && config.serverDetails
  if (sd) {
    for (const [addrKey, portKey] of [['ipAddress', 'port'], ['ipV4Address', 'ipV4Port'], ['ipV6Address', 'ipV6Port']]) {
      const addr = String(sd[addrKey] || '').trim()
      if (!addr) continue
      if (hasPrivateLan && addr === '10.0.0.1') continue
      addHost(addr, 9002)
      if (sd[portKey]) addHost(addr, sd[portKey])
    }
  }

  return boostDirectLanCandidates(out.concat(injected, endMarkers), isDirectLan)
}

// The console's own dialogs (e.g. "someone is playing on the console") - answered here.
function onMessage(event) {
  dlog('msg rx: type=' + ((event && event.type) || '') + ' target=' + ((event && event.target) || ''))
  if (event && (event.type === 'HandshakeAck' || event.target === '/streaming/properties/titleinfo')) {
    if (!handshakeAckedAt) handshakeAckedAt = Date.now()
    if (!ended && !videoFirstFrameShown) {
      ;[120, 750, 1700].forEach((ms) => {
        const t = setTimeout(() => {
          if (ended || videoFirstFrameShown || !client) return
          attachVideoHook()
          ensureMediaPlaying()
          requestVideoKeyframe()
        }, ms)
        videoKeyframeTimers.push(t)
      })
    }
  }
  if (event.target === '/streaming/systemUi/messages/ShowMessageDialog') {
    const content = JSON.parse(event.content)
    document.getElementById('dialogTitle').textContent = content.TitleText || ''
    document.getElementById('dialogText').textContent = content.ContentText || ''
    const buttons = document.getElementById('dialogButtons')
    buttons.innerHTML = ''
    ;[content.CommandLabel1, content.CommandLabel2, content.CommandLabel3].forEach((label, i) => {
      if (!label) return
      const b = document.createElement('button')
      b.textContent = label
      b.onclick = () => { client.getChannelProcessor('message').sendTransaction(event.id, JSON.stringify({ Result: i })); closeDialog() }
      buttons.appendChild(b)
    })
    document.getElementById('dialog').style.display = 'block'
  } else if (event.type === 'SenderCancel') {
    closeDialog()
  } else if (event.target === '/streaming/sessionLifetimeManagement/serverInitiatedDisconnect') {
    if (ended) return
    let reason = ''
    try { reason = JSON.parse(event.content).reason } catch (e) {}
    status('The Xbox ended the stream' + (reason ? ' (' + reason + ')' : '') + '.', true)
    say('@error ' + (reason || 'disconnected'))
  }
}
function closeDialog() { document.getElementById('dialog').style.display = 'none' }

// Ended: close the service session first (so the Xbox cleans up cleanly before WebRTC drops), then close WebRTC.
async function stop(isPageHide) {
  if (ended) return
  ended = true
  clearVideoWatch()
  cleanupLowLatencyAudio()
  clearInterval(keepAlive)
  keepAlive = 0
  disconnectNativePad()
  const id = sessionId
  sessionId = ''
  if (id) await deleteRemoteSession(id)
  if (!isPageHide && id && client) await wait(150)
  const c = client
  client = null
  try { if (c) c.close() } catch (e) {}
}

// The app's lines.
async function listen() {
  while (true) {
    let line = ''
    try {
      const r = await fetch('/mfgsm/next')
      if (r.status === 200) line = (await r.text()).trim()
    } catch (e) { await wait(1000); continue }
    if (line === 'quit') { await stop(); say('@quit'); return }
    if (line.startsWith('quality ')) {
      const [, res, rate] = line.split(' ')
      await stop()
      await wait(1200)
      query.set('res', res); query.set('kbps', rate)
      location.replace(location.pathname + '?' + query.toString())
      return
    }
  }
}

window.addEventListener('keydown', (e) => {
  resumeLowLatencyAudio()
  if (e.key === 'F1') { e.preventDefault(); e.stopPropagation(); say('@menu') }
  else if (e.altKey && e.key === 'Enter') {
    e.preventDefault()
    if (document.fullscreenElement) document.exitFullscreen().catch(() => {})
    else document.documentElement.requestFullscreen().catch(() => {})
  }
}, true)
window.addEventListener('mousedown', () => { resumeLowLatencyAudio() }, true)

let menuComboHeld = false
setInterval(() => {
  const st = readBestBrowserGamepad()
  const both = !!(st && st.Nexus > 0 && st.Menu > 0)
  if (both && !menuComboHeld) say('@menu')
  menuComboHeld = both
}, 33)
window.addEventListener('pagehide', () => { if (!ended) { stop(true); navigator.sendBeacon('/mfgsm/say', '@ended') } })

let starting = false
async function runStart() {
  if (starting) return
  if (!serverId) { status('No console chosen.', true); return }
  starting = true
  const retryBtn = document.getElementById('retryBtn')
  if (retryBtn) retryBtn.disabled = true
  try {
    for (let attempt = 0; ; attempt++) {
      try {
        await start()
        break
      } catch (error) {
        const why = (error && error.message) || String(error)
        if (!ended && attempt < 2 && isTransientStartError(why)) {
          dlog('start transient ERR (retrying ' + (attempt + 2) + '/3): ' + why)
          status('Xbox service busy — retrying… (' + (attempt + 2) + '/3)', false)
          await wait(2500)
          if (ended) break
          continue
        }
        dlog('start ERR: ' + why)
        const info = friendlyError(why)
        status(info.message, true, info.detail)
        say('@error ' + info.appNote)
        break
      }
    }
  } finally {
    starting = false
    if (retryBtn) retryBtn.disabled = false
  }
}

window.addEventListener('load', () => {
  const retryBtn = document.getElementById('retryBtn')
  if (retryBtn) retryBtn.addEventListener('click', () => { autoRecoverCount = 0; recoveringVideo = false; runStart() })
  listen()
  runStart()
})
