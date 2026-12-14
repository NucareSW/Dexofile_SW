#!/usr/bin/env python3
"""
Ultra-lightweight Framebuffer Dirty-Rect + Zlib WebSocket Streamer (PoC)
Target: Microchip SAM9X60 (ARM926EJ-S, 115MB RAM, /dev/fb0 240x320 RGB565)
Zero external dependencies (Python 3.10 standard library only).

Binary Frame Protocol (12-byte Little-Endian Header + Payload):
  struct "<BBHHHHH":
    byte 0    : type     (1 = Full Keyframe, 2 = Dirty-Rect Delta)
    byte 1    : encoding (0 = Raw RGB565, 1 = Zlib-compressed RGB565)
    byte 2..3 : x        (uint16, pixels)
    byte 4..5 : y        (uint16, pixels)
    byte 6..7 : width    (uint16, pixels)
    byte 8..9 : height   (uint16, pixels)
    byte 10..11: seq     (uint16, wrapping sequence number)
    byte 12.. : payload  (raw or zlib.compress(..., level) bytes)

Text Messages (JSON):
  Server -> Client on connect: {"hello": true, "w": 240, "h": 320, "bpp": 16, "fmt": "rgb565", "fps": 12}
  Client -> Server:            {"ping": <timestamp_ms>}  -> echoed as {"pong": <timestamp_ms>}
  Client -> Server:            {"cmd": "keyframe"}       -> triggers immediate full keyframe
  Client -> Server:            {"cmd": "start"|"stop"}   -> starts / stops the measurement
  Server -> Client:            {"state": "Idle"}         -> measurement state, null if NDT is not connected

With --exit-with-parent, NDT is at the other end of stdin / stdout: it writes the measurement state as a
line to stdin, and reads the lines "@start" and "@stop" from stdout.
"""

import argparse
import asyncio
import base64
import fcntl
import hashlib
import ipaddress
import json
import os
import signal
import socket
import struct
import sys
import time
import zlib
from urllib.parse import parse_qs, urlparse

WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
FBIOGET_VSCREENINFO = 0x4600
FBIOGET_FSCREENINFO = 0x4602

TYPE_KEYFRAME = 1
TYPE_DELTA = 2
ENC_RAW = 0
ENC_ZLIB = 1
VIEWER_TIMEOUT_S = 150

MDNS_GROUP = "224.0.0.251"
MDNS_PORT = 5353
MDNS_TTL_S = 30
MDNS_SHORT_NAME = "dexofile.local"
SIOCGIFADDR = 0x8915
SIOCGIFHWADDR = 0x8927


HTML_VIEWER = r"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0, maximum-scale=1.0, user-scalable=no, viewport-fit=cover">
<meta name="apple-mobile-web-app-capable" content="yes">
<meta name="apple-mobile-web-app-status-bar-style" content="black-translucent">
<title>Dexofile — Live Screen</title>
<style>
  :root {
    --bg: #0b0f17;
    --panel: #151c28;
    --border: #263246;
    --text: #e6edf7;
    --muted: #8fa1bc;
    --accent: #3b82f6;
    --ok: #22c55e;
    --warn: #f59e0b;
    --err: #ef4444;
  }
  * { box-sizing: border-box; -webkit-tap-highlight-color: transparent; }
  html, body {
    margin: 0; padding: 0; width: 100%; height: 100%;
    background: var(--bg); color: var(--text);
    font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, sans-serif;
    overflow: hidden;
    display: flex; flex-direction: column;
  }
  header {
    display: flex; align-items: center; justify-content: space-between;
    padding: 8px 12px;
    padding-top: max(8px, env(safe-area-inset-top));
    background: var(--panel); border-bottom: 1px solid var(--border);
    gap: 8px; flex-shrink: 0;
  }
  .brand { display: flex; align-items: center; gap: 8px; font-weight: 600; font-size: 14px; }
  .dot {
    width: 9px; height: 9px; border-radius: 50%; background: var(--warn);
    box-shadow: 0 0 8px var(--warn); flex-shrink: 0;
  }
  .dot.ok { background: var(--ok); box-shadow: 0 0 8px var(--ok); }
  .dot.err { background: var(--err); box-shadow: 0 0 8px var(--err); }
  .stats {
    display: flex; gap: 6px; flex-wrap: wrap; justify-content: flex-end;
    font-size: 11px; color: var(--muted); font-variant-numeric: tabular-nums;
  }
  .pill {
    background: #0e1420; border: 1px solid var(--border);
    border-radius: 999px; padding: 3px 8px; white-space: nowrap;
  }
  .pill b { color: var(--text); font-weight: 600; }

  main {
    flex: 1; min-height: 0;
    display: flex; align-items: center; justify-content: center;
    padding: 10px; position: relative; overflow: hidden;
  }
  #stage {
    position: relative;
    display: flex; align-items: center; justify-content: center;
    width: 100%; height: 100%;
  }
  canvas {
    background: #000;
    border-radius: 10px;
    box-shadow: 0 12px 36px rgba(0, 0, 0, 0.65), 0 0 0 1px var(--border);
    image-rendering: pixelated;
    image-rendering: crisp-edges;
    transition: transform 0.15s ease;
  }
  canvas.smooth {
    image-rendering: auto;
  }
  #overlay {
    position: absolute; inset: 0;
    display: flex; align-items: center; justify-content: center;
    pointer-events: none;
  }
  .badge-msg {
    background: rgba(15, 23, 42, 0.88); border: 1px solid var(--border);
    padding: 10px 16px; border-radius: 10px; font-size: 13px; color: var(--text);
    backdrop-filter: blur(6px);
  }
  .hidden { display: none !important; }

  footer {
    display: flex; align-items: center; justify-content: center; flex-wrap: wrap;
    gap: 8px; padding: 8px 12px;
    padding-bottom: max(10px, env(safe-area-inset-bottom));
    background: var(--panel); border-top: 1px solid var(--border);
    flex-shrink: 0;
  }
  button {
    appearance: none; border: 1px solid var(--border);
    background: #1d2636; color: var(--text);
    border-radius: 8px; padding: 8px 12px; font-size: 13px; font-weight: 500;
    cursor: pointer; touch-action: manipulation;
  }
  button:active { transform: scale(0.96); background: #26334a; }
  button.primary { background: var(--accent); border-color: var(--accent); color: #fff; }
  button.start { background: #15803d; border-color: #15803d; color: #fff; }
  button.stop { background: #b91c1c; border-color: #b91c1c; color: #fff; }
  button:disabled { opacity: 0.35; cursor: default; }
  button.active { border-color: var(--accent); color: #93c5fd; }
</style>
</head>
<body>
  <header>
    <div class="brand">
      <span id="statusDot" class="dot"></span>
      <span id="titleText">Dexofile</span>
    </div>
    <div class="stats">
      <span class="pill"><b id="sState">--</b></span>
      <span class="pill"><b id="sFps">0</b> FPS</span>
      <span class="pill"><b id="sBw">0</b> KB/s</span>
      <span class="pill">RTT <b id="sRtt">--</b> ms</span>
      <span class="pill">Last <b id="sFrame">--</b></span>
    </div>
  </header>

  <main>
    <div id="stage">
      <canvas id="screen" width="240" height="320"></canvas>
      <div id="overlay"><div id="overlayMsg" class="badge-msg">Connecting to device...</div></div>
    </div>
  </main>

  <footer>
    <button id="btnRotate">Rotate 90°</button>
    <button id="btnScale">Smooth</button>
    <button id="btnRefresh">Refresh</button>
    <button id="btnPause">Pause</button>
    <button id="btnFull">Fullscreen</button>
    <button id="btnStart" class="start" disabled>Start</button>
    <button id="btnStop" class="stop" disabled>Stop</button>
  </footer>

<script>
(() => {
  const canvas = document.getElementById('screen');
  const ctx = canvas.getContext('2d', { alpha: false });
  const stage = document.getElementById('stage');
  const statusDot = document.getElementById('statusDot');
  const overlay = document.getElementById('overlay');
  const overlayMsg = document.getElementById('overlayMsg');

  const elFps = document.getElementById('sFps');
  const elBw = document.getElementById('sBw');
  const elRtt = document.getElementById('sRtt');
  const elFrame = document.getElementById('sFrame');

  const btnRotate = document.getElementById('btnRotate');
  const btnScale = document.getElementById('btnScale');
  const btnRefresh = document.getElementById('btnRefresh');
  const btnPause = document.getElementById('btnPause');
  const btnFull = document.getElementById('btnFull');

  const btnStart = document.getElementById('btnStart');
  const btnStop = document.getElementById('btnStop');

  // Measurement state of the device. null: unknown, both buttons are off
  function setMeasurement(state) {
    document.getElementById('sState').textContent = state || '--';
    btnStart.disabled = state !== 'Idle';
    btnStop.disabled = !state || state === 'Idle';
  }
  function sendMeasurementCmd(cmd) {
    if (ws && ws.readyState === WebSocket.OPEN) ws.send(JSON.stringify({ cmd }));
  }
  btnStart.onclick = () => sendMeasurementCmd('start');
  btnStop.onclick = () => {
    if (confirm('Stop the measurement? The current result will be lost.')) sendMeasurementCmd('stop');
  };

  // Precompute RGB565 -> 32-bit little-endian ABGR lookup table (instant pixel conversion!)
  const rgb565Lut = new Uint32Array(65536);
  for (let c = 0; c < 65536; c++) {
    const r = ((c >> 11) & 0x1F) * 255 / 31 | 0;
    const g = ((c >> 5) & 0x3F) * 255 / 63 | 0;
    const b = (c & 0x1F) * 255 / 31 | 0;
    rgb565Lut[c] = ((0xFF << 24) | (b << 16) | (g << 8) | r) >>> 0;
  }

  const supportsDecompress = (typeof DecompressionStream !== 'undefined');
  let fbW = 240, fbH = 320;
  let imgData = ctx.createImageData(fbW, fbH);
  let imgU32 = new Uint32Array(imgData.data.buffer);

  let rotation = parseInt(localStorage.getItem('fb_rot') || '0', 10) % 360;
  let smooth = localStorage.getItem('fb_smooth') !== '0';  // Smooth unless the user chose crisp
  let paused = false;
  let ws = null;
  let reconnectTimer = null;
  let pingTimer = null;
  let lastMsgTime = 0;
  let failures = 0;
  let deviceName = localStorage.getItem('fb_name');  // "dexofile-xxxx.local", doesn't change with the IP

  // Metrics
  let framesInSec = 0;
  let bytesInSec = 0;
  let decodeQueue = Promise.resolve();

  function applyLayout() {
    const rect = stage.getBoundingClientRect();
    const swapped = (rotation === 90 || rotation === 270);
    const targetW = swapped ? fbH : fbW;
    const targetH = swapped ? fbW : fbH;
    const scale = Math.min(rect.width / targetW, rect.height / targetH);
    const drawW = Math.max(1, Math.floor(fbW * scale));
    const drawH = Math.max(1, Math.floor(fbH * scale));
    canvas.style.width = drawW + 'px';
    canvas.style.height = drawH + 'px';
    canvas.style.transform = `rotate(${rotation}deg)`;
    canvas.classList.toggle('smooth', smooth);
    btnScale.textContent = smooth ? 'Smooth' : 'Crisp Pixel';
    btnScale.classList.toggle('active', !smooth);
  }

  window.addEventListener('resize', applyLayout);
  applyLayout();

  btnRotate.onclick = () => {
    rotation = (rotation + 90) % 360;
    localStorage.setItem('fb_rot', String(rotation));
    applyLayout();
  };
  btnScale.onclick = () => {
    smooth = !smooth;
    localStorage.setItem('fb_smooth', smooth ? '1' : '0');
    applyLayout();
  };
  btnRefresh.onclick = () => {
    if (ws && ws.readyState === WebSocket.OPEN) {
      ws.send(JSON.stringify({ cmd: 'keyframe' }));
    }
  };
  btnPause.onclick = () => {
    paused = !paused;
    btnPause.textContent = paused ? 'Resume' : 'Pause';
    btnPause.classList.toggle('primary', paused);
    if (!paused && ws && ws.readyState === WebSocket.OPEN) {
      ws.send(JSON.stringify({ cmd: 'keyframe' }));
    }
  };
  btnFull.onclick = () => {
    const el = document.documentElement;
    if (!document.fullscreenElement) {
      (el.requestFullscreen || el.webkitRequestFullscreen || (() => {})).call(el);
    } else {
      (document.exitFullscreen || document.webkitExitFullscreen || (() => {})).call(document);
    }
  };

  setInterval(() => {
    elFps.textContent = framesInSec;
    elBw.textContent = (bytesInSec / 1024).toFixed(1);
    framesInSec = 0;
    bytesInSec = 0;
  }, 1000);

  async function inflateZlib(u8) {
    const ds = new DecompressionStream('deflate');
    const stream = new Blob([u8]).stream().pipeThrough(ds);
    const buf = await new Response(stream).arrayBuffer();
    return new Uint8Array(buf);
  }

  async function processBinaryFrame(arrayBuf) {
    if (paused || arrayBuf.byteLength < 12) return;
    bytesInSec += arrayBuf.byteLength;

    const dv = new DataView(arrayBuf);
    const fType = dv.getUint8(0);
    const enc = dv.getUint8(1);
    const x = dv.getUint16(2, true);
    const y = dv.getUint16(4, true);
    const w = dv.getUint16(6, true);
    const h = dv.getUint16(8, true);

    const payloadU8 = new Uint8Array(arrayBuf, 12);
    let rawU8;
    if (enc === 1) {
      rawU8 = await inflateZlib(payloadU8);
    } else {
      rawU8 = payloadU8;
    }

    const expectedBytes = w * h * 2;
    if (rawU8.byteLength < expectedBytes) return;

    const src16 = new Uint16Array(rawU8.buffer, rawU8.byteOffset, w * h);
    let srcIdx = 0;
    if (x === 0 && w === fbW) {
      let dstIdx = y * fbW;
      const count = w * h;
      for (let i = 0; i < count; i++) {
        imgU32[dstIdx + i] = rgb565Lut[src16[i]];
      }
    } else {
      for (let row = 0; row < h; row++) {
        let dstIdx = (y + row) * fbW + x;
        for (let col = 0; col < w; col++) {
          imgU32[dstIdx + col] = rgb565Lut[src16[srcIdx++]];
        }
      }
    }

    ctx.putImageData(imgData, 0, 0, x, y, w, h);
    framesInSec++;
    const tag = (fType === 1) ? 'KEY' : 'DLT';
    elFrame.textContent = `${tag} ${(arrayBuf.byteLength / 1024).toFixed(1)}KB`;
  }

  function setStatus(state, msg) {
    statusDot.className = 'dot' + (state === 'ok' ? ' ok' : state === 'err' ? ' err' : '');
    if (msg) {
      overlayMsg.textContent = msg;
      overlay.classList.remove('hidden');
    } else {
      overlay.classList.add('hidden');
    }
  }

  function connect() {
    clearTimeout(reconnectTimer);
    clearInterval(pingTimer);
    const proto = (location.protocol === 'https:') ? 'wss:' : 'ws:';
    const encParam = supportsDecompress ? 'zlib' : 'raw';
    // If the page's own address stops working (the device got another IP), try its name too
    const useName = deviceName && failures % 2 === 1;
    const host = useName ? deviceName + (location.port ? ':' + location.port : '') : location.host;
    const url = `${proto}//${host}/ws?enc=${encParam}`;
    setStatus('warn', 'Connecting to device...');

    ws = new WebSocket(url);
    ws.binaryType = 'arraybuffer';

    const sock = ws;
    const connectTimeout = setTimeout(() => sock.close(), 6000);

    ws.onopen = () => {
      clearTimeout(connectTimeout);
      lastMsgTime = Date.now();
      setStatus('ok', null);
      pingTimer = setInterval(() => {
        if (Date.now() - lastMsgTime > 8000 && !document.hidden) {
          lost();  // No reply: the IP changed or WiFi is down. Don't wait for the TCP timeout
        } else if (ws && ws.readyState === WebSocket.OPEN) {
          ws.send(JSON.stringify({ ping: Date.now() }));
        }
      }, 2000);
      ws.send(JSON.stringify({ ping: Date.now() }));
    };

    ws.onmessage = (ev) => {
      lastMsgTime = Date.now();
      if (typeof ev.data === 'string') {
        try {
          const msg = JSON.parse(ev.data);
          if (msg.pong) {
            elRtt.textContent = Math.max(1, Date.now() - msg.pong);
          } else if ('state' in msg) {
            setMeasurement(msg.state);
          } else if (msg.hello) {
            if (msg.name) {
              deviceName = msg.name;
              localStorage.setItem('fb_name', deviceName);
              // Shows which device this is, e.g. "DEXOFILE-37B4"
              document.getElementById('titleText').textContent = deviceName.replace('.local', '').toUpperCase();
            }
            if (msg.w !== fbW || msg.h !== fbH) {
              fbW = msg.w; fbH = msg.h;
              canvas.width = fbW; canvas.height = fbH;
              imgData = ctx.createImageData(fbW, fbH);
              imgU32 = new Uint32Array(imgData.data.buffer);
              applyLayout();
            }
          }
        } catch (_) {}
      } else if (ev.data instanceof ArrayBuffer) {
        const buf = ev.data;
        decodeQueue = decodeQueue.then(() => processBinaryFrame(buf)).catch(console.error);
      }
    };

    const lost = () => {
      sock.onclose = sock.onmessage = sock.onerror = null;
      clearTimeout(connectTimeout);
      clearInterval(pingTimer);
      sock.close();
      failures++;
      setMeasurement(null);
      setStatus('err', 'Disconnected — reconnecting...');
      reconnectTimer = setTimeout(connect, 1500);
    };
    ws.onclose = lost;

    ws.onerror = () => {
      try { ws.close(); } catch (_) {}
    };
  }

  document.addEventListener('visibilitychange', () => {
    if (!document.hidden && ws && ws.readyState === WebSocket.OPEN) {
      ws.send(JSON.stringify({ cmd: 'keyframe' }));
    }
  });

  connect();
})();
</script>
</body>
</html>
"""


def probe_fb(fb_path: str):
    fd = os.open(fb_path, os.O_RDONLY)
    try:
        vinfo = bytearray(160)
        fcntl.ioctl(fd, FBIOGET_VSCREENINFO, vinfo)
        xres, yres, vx, vy, xoff, yoff, bpp, _ = struct.unpack("8I", vinfo[:32])
        # struct fb_fix_screeninfo up to line_length. Native sizes/alignment ("@"),
        # because smem_start is an unsigned long (4 bytes on ARM32, 8 on 64-bit).
        finfo = bytearray(128)
        fcntl.ioctl(fd, FBIOGET_FSCREENINFO, finfo)
        line_length = struct.unpack_from("@16sL4I3HI", finfo)[-1]
        if line_length == 0:
            line_length = xres * (bpp // 8)
        if bpp != 16 or line_length != xres * 2:
            raise SystemExit(f"Unsupported framebuffer: {bpp} bpp, {line_length} bytes per line")
        return {
            "w": xres,
            "h": yres,
            "bpp": bpp,
            "stride": line_length,
            "frame_bytes": line_length * yres,
        }
    finally:
        os.close(fd)


def build_ws_frame(opcode: int, payload: bytes) -> bytes:
    n = len(payload)
    header = bytearray([0x80 | (opcode & 0x0F)])
    if n < 126:
        header.append(n)
    elif n < 65536:
        header.append(126)
        header.extend(struct.pack("!H", n))
    else:
        header.append(127)
        header.extend(struct.pack("!Q", n))
    return bytes(header) + payload


def is_trusted_origin(origin: str, names) -> bool:
    """
    A page of another web site must not control the device from the user's browser. Only this viewer may:
    opened by the device's name or by an IP (perhaps an old one). No origin: not a browser.
    """
    if not origin:
        return True
    host = urlparse(origin).hostname or ""
    if host in names:
        return True
    try:
        ipaddress.ip_address(host)
        return True
    except ValueError:
        return False


def pack_video_packet(ftype: int, enc: int, x: int, y: int, w: int, h: int, seq: int, payload: bytes) -> bytes:
    hdr = struct.pack("<BBHHHHH", ftype, enc, x, y, w, h, seq & 0xFFFF)
    return build_ws_frame(0x2, hdr + payload)


def local_interfaces():
    """{interface name: (index, IPv4)} of every interface that has an address, without lo."""
    result = {}
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        for index, name in socket.if_nameindex():
            if name == "lo":
                continue
            try:
                req = fcntl.ioctl(s, SIOCGIFADDR, struct.pack("16s24x", name.encode()))
                result[name] = (index, socket.inet_ntoa(req[20:24]))
            except OSError:
                pass  # No address (yet)
    return result


class MdnsResponder:
    """
    Announces the device as "dexofile.local" and "dexofile-<last 4 digits of the MAC>.local", so the
    viewer's address stays the same when DHCP gives the device another IP. Follows IP changes
    by itself. With several devices on one network, only the second name is unique.
    """

    def __init__(self, port: int):
        self.http_port = port
        self.name = None
        self.interfaces = {}
        self.sock = None

    async def run(self):
        loop = asyncio.get_running_loop()
        while True:
            try:
                current = local_interfaces()
                if current != self.interfaces:
                    self._close(loop)
                    if current:
                        self._open(loop, current)
                        for _ in range(2):  # Announce twice: UDP can get lost
                            self._send_all()
                            await asyncio.sleep(1)
                    self.interfaces = current
            except OSError as e:
                print(f"[MDNS] {e}, retry", flush=True)
                self._close(loop)
                self.interfaces = {}
            await asyncio.sleep(3)

    def _open(self, loop, interfaces):
        iface = "wlan0" if "wlan0" in interfaces else next(iter(interfaces))
        self.interfaces = interfaces
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        mac = fcntl.ioctl(self.sock, SIOCGIFHWADDR, struct.pack("16s24x", iface.encode()))[18:24]
        self.name = f"dexofile-{mac[-2:].hex()}.local"
        self.sock.setblocking(False)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEPORT, 1)
        self.sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 255)
        self.sock.bind(("", MDNS_PORT))
        for index, _ in interfaces.values():
            mreqn = struct.pack("4s4si", socket.inet_aton(MDNS_GROUP), bytes(4), index)
            self.sock.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP, mreqn)
        loop.add_reader(self.sock, self._on_query)
        for _, ip in interfaces.values():
            port = "" if self.http_port == 80 else f":{self.http_port}"
            print(f"[MDNS] http://{MDNS_SHORT_NAME}{port} or http://{self.name}{port} -> {ip}", flush=True)

    def _close(self, loop):
        if self.sock is not None:
            loop.remove_reader(self.sock)
            self.sock.close()
            self.sock = None

    def _encoded_names(self):
        return [b"".join(bytes([len(p)]) + p.encode() for p in name.split(".")) + b"\0"
                for name in (MDNS_SHORT_NAME, self.name)]

    def _answer(self, ip: str) -> bytes:
        # A records, class IN + cache-flush bit: replaces the old IP in the viewer's cache
        record = struct.pack("!HHIH", 1, 0x8001, MDNS_TTL_S, 4) + socket.inet_aton(ip)
        return b"".join(name + record for name in self._encoded_names())

    def _send_all(self):
        for index, ip in self.interfaces.values():
            mreqn = struct.pack("4s4si", bytes(4), bytes(4), index)
            self.sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF, mreqn)
            self.sock.sendto(struct.pack("!6H", 0, 0x8400, 0, 2, 0, 0) + self._answer(ip), (MDNS_GROUP, MDNS_PORT))

    def _on_query(self):
        try:
            data, (_, port) = self.sock.recvfrom(9000)
            if len(data) < 12:
                return
            _, flags, questions = struct.unpack("!3H", data[:6])
            if flags & 0x8000 or not questions:
                return
            # One of our names, type A or ANY. The name is never compressed in a query for a single host.
            for question in self._encoded_names():
                pos = data.lower().find(question)
                if pos >= 12 and struct.unpack_from("!H", data, pos + len(question))[0] in (1, 255):
                    self._send_all()
                    return
        except (OSError, struct.error):
            pass  # Bad packet, or the network is changing: run() handles that


class WSClient:
    def __init__(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter, peer: str, use_zlib: bool,
                 can_control: bool):
        self.reader = reader
        self.writer = writer
        self.peer = peer
        self.use_zlib = use_zlib
        self.can_control = can_control
        self.needs_keyframe = True
        self.closed = False
        self._drain_lock = asyncio.Lock()

    async def drain(self):
        # Python 3.10 asserts if two tasks drain the same writer at once
        async with self._drain_lock:
            await self.writer.drain()

    def abort(self):
        """Drop the connection now. The browser sees it and reconnects."""
        self.closed = True
        self.writer.transport.abort()

    def is_congested(self) -> bool:
        transport = self.writer.transport
        if transport is None or transport.is_closing():
            return True
        return transport.get_write_buffer_size() > 65536

    def send_raw_ws_frame(self, ws_bytes: bytes):
        if self.closed:
            return
        try:
            self.writer.write(ws_bytes)
        except Exception:
            self.abort()

    def send_text(self, text: str):
        self.send_raw_ws_frame(build_ws_frame(0x1, text.encode("utf-8")))

    async def close(self):
        self.closed = True
        try:
            if not self.writer.transport.is_closing():
                self.writer.write(build_ws_frame(0x8, b""))
            self.writer.close()
            await asyncio.wait_for(self.writer.wait_closed(), timeout=1.0)
        except Exception:
            self.writer.transport.abort()


class FramebufferStreamer:
    def __init__(self, fb_path: str, fps: float, zlib_level: int):
        self.fb_path = fb_path
        self.fps = fps
        self.zlib_level = zlib_level
        self.info = probe_fb(fb_path)
        self.clients: set[WSClient] = set()
        self.start_time = time.monotonic()
        self.seq = 0
        self.stop_event = asyncio.Event()
        self._last_frame: bytes | None = None
        self.mdns: MdnsResponder | None = None
        self.measurement_state: str | None = None  # None: not started by NDT, no control

    async def read_measurement_state(self):
        """NDT writes one line to stdin every time the measurement state changes."""
        reader = asyncio.StreamReader()
        await asyncio.get_running_loop().connect_read_pipe(
            lambda: asyncio.StreamReaderProtocol(reader), sys.stdin)
        while line := await reader.readline():
            self.measurement_state = line.decode("utf-8", "replace").strip() or None
            for client in list(self.clients):
                self.send_measurement_state(client)

    def send_measurement_state(self, client):
        client.send_text(json.dumps({"state": self.measurement_state if client.can_control else None}))

    def _compute_dirty_strips(self, curr: bytes, prev: bytes):
        """Find changed horizontal strips (bytes slices compare with memcmp, memoryview doesn't)."""
        h = self.info["h"]
        stride = self.info["stride"]

        strips = []
        in_run = False
        run_start = 0
        last_dirty = 0
        merge_gap = 12  # Merge nearby changed bands to reduce overhead

        for y in range(h):
            off = y * stride
            if curr[off:off + stride] != prev[off:off + stride]:
                if not in_run:
                    run_start = y
                    in_run = True
                last_dirty = y
            elif in_run and (y - last_dirty) > merge_gap:
                strips.append((run_start, last_dirty + 1))
                in_run = False

        if in_run:
            strips.append((run_start, last_dirty + 1))

        return strips

    def _encode_region(self, buf: bytes, y0: int, y1: int, ftype: int, use_zlib: bool) -> bytes:
        w = self.info["w"]
        stride = self.info["stride"]
        h = y1 - y0
        mv = memoryview(buf)[y0 * stride:y1 * stride]

        if use_zlib and len(mv) >= 256:
            comp = zlib.compress(mv, self.zlib_level)
            if len(comp) < len(mv):
                return pack_video_packet(ftype, ENC_ZLIB, 0, y0, w, h, self.seq, comp)
        return pack_video_packet(ftype, ENC_RAW, 0, y0, w, h, self.seq, bytes(mv))

    async def capture_loop(self):
        interval = 1.0 / max(1.0, self.fps)
        fb_fd = None
        prev_buf = None
        frame_bytes = self.info["frame_bytes"]
        h = self.info["h"]

        while not self.stop_event.is_set():
            if not self.clients:
                # Idle mode: 0% CPU, release fd until a viewer connects
                if fb_fd is not None:
                    os.close(fb_fd)
                    fb_fd = None
                prev_buf = None
                await asyncio.sleep(0.15)
                continue

            t0 = time.monotonic()
            if fb_fd is None:
                fb_fd = os.open(self.fb_path, os.O_RDONLY)

            os.lseek(fb_fd, 0, os.SEEK_SET)
            curr_buf = os.read(fb_fd, frame_bytes)
            if len(curr_buf) != frame_bytes:
                await asyncio.sleep(interval)
                continue

            self._last_frame = curr_buf
            active_clients = [c for c in list(self.clients) if not c.closed]

            need_kf_clients = [c for c in active_clients if c.needs_keyframe]
            delta_clients = [c for c in active_clients if not c.needs_keyframe]

            # 1. Send full keyframe to newly connected / refresh-requested clients
            if need_kf_clients:
                self.seq = (self.seq + 1) & 0xFFFF
                kf_zlib = None
                kf_raw = None
                for c in need_kf_clients:
                    if c.is_congested():
                        continue
                    if c.use_zlib:
                        if kf_zlib is None:
                            kf_zlib = self._encode_region(curr_buf, 0, h, TYPE_KEYFRAME, True)
                        c.send_raw_ws_frame(kf_zlib)
                    else:
                        if kf_raw is None:
                            kf_raw = self._encode_region(curr_buf, 0, h, TYPE_KEYFRAME, False)
                        c.send_raw_ws_frame(kf_raw)
                    c.needs_keyframe = False

            # 2. Send dirty-rect delta to existing clients (skip completely if unchanged!)
            if delta_clients and prev_buf is not None and curr_buf != prev_buf:
                strips = self._compute_dirty_strips(curr_buf, prev_buf)
                dirty_rows = sum(y1 - y0 for y0, y1 in strips)
                if dirty_rows > 0:
                    self.seq = (self.seq + 1) & 0xFFFF
                    full_fallback = dirty_rows > int(h * 0.72)
                    packets_zlib = None
                    packets_raw = None

                    for c in delta_clients:
                        if c.is_congested():
                            # This change is skipped, so resend the full screen later
                            c.needs_keyframe = True
                            continue
                        if c.use_zlib:
                            if packets_zlib is None:
                                if full_fallback:
                                    packets_zlib = [self._encode_region(curr_buf, 0, h, TYPE_KEYFRAME, True)]
                                else:
                                    packets_zlib = [
                                        self._encode_region(curr_buf, y0, y1, TYPE_DELTA, True)
                                        for y0, y1 in strips
                                    ]
                            for pkt in packets_zlib:
                                c.send_raw_ws_frame(pkt)
                        else:
                            if packets_raw is None:
                                if full_fallback:
                                    packets_raw = [self._encode_region(curr_buf, 0, h, TYPE_KEYFRAME, False)]
                                else:
                                    packets_raw = [
                                        self._encode_region(curr_buf, y0, y1, TYPE_DELTA, False)
                                        for y0, y1 in strips
                                    ]
                            for pkt in packets_raw:
                                c.send_raw_ws_frame(pkt)

            prev_buf = curr_buf

            # Flush non-blocking & prune closed clients
            for c in active_clients:
                if c.closed:
                    self.clients.discard(c)
                    continue
                try:
                    await asyncio.wait_for(c.drain(), timeout=0.05)
                except asyncio.TimeoutError:
                    pass
                except Exception:
                    c.abort()
                    self.clients.discard(c)

            elapsed = time.monotonic() - t0
            sleep_for = interval - elapsed
            if sleep_for > 0.002:
                await asyncio.sleep(sleep_for)
            else:
                await asyncio.sleep(0.002)

        if fb_fd is not None:
            os.close(fb_fd)

    async def handle_ws_client(self, client: WSClient):
        self.clients.add(client)
        print(f"[WS+] {client.peer} connected (zlib={client.use_zlib}, total={len(self.clients)})", flush=True)
        try:
            client.send_text(json.dumps({
                "hello": True,
                "w": self.info["w"],
                "h": self.info["h"],
                "bpp": self.info["bpp"],
                "fmt": "rgb565",
                "fps": self.fps,
                "name": self.mdns.name if self.mdns else None,
            }))
            self.send_measurement_state(client)
            await client.drain()

            while not client.closed and not self.stop_event.is_set():
                # The page pings every 2 s (about 60 s in a background tab): silence = viewer is gone
                hdr = await asyncio.wait_for(client.reader.readexactly(2), timeout=VIEWER_TIMEOUT_S)
                b1, b2 = hdr[0], hdr[1]
                opcode = b1 & 0x0F
                masked = bool(b2 & 0x80)
                length = b2 & 0x7F

                if length == 126:
                    length = struct.unpack("!H", await client.reader.readexactly(2))[0]
                elif length == 127:
                    length = struct.unpack("!Q", await client.reader.readexactly(8))[0]

                if length > 65536:
                    break

                mask_key = await client.reader.readexactly(4) if masked else b""
                payload = await client.reader.readexactly(length) if length > 0 else b""
                if masked and length > 0:
                    payload = bytes(payload[i] ^ mask_key[i & 3] for i in range(length))

                if opcode == 0x8:  # Close
                    break
                elif opcode == 0x9:  # Ping
                    client.send_raw_ws_frame(build_ws_frame(0xA, payload))
                    await client.drain()
                elif opcode == 0x1:  # Text JSON command
                    try:
                        msg = json.loads(payload.decode("utf-8"))
                        if "ping" in msg:
                            client.send_text(json.dumps({"pong": msg["ping"]}))
                            await client.drain()
                        elif msg.get("cmd") == "keyframe":
                            client.needs_keyframe = True
                        elif msg.get("cmd") in ("start", "stop"):
                            if client.can_control and self.measurement_state:
                                print(f"[CTRL] {msg['cmd']} from {client.peer}", flush=True)
                                print(f"@{msg['cmd']}", flush=True)  # Read by NDT
                    except Exception:
                        pass
        except (asyncio.IncompleteReadError, asyncio.TimeoutError, OSError):
            pass
        finally:
            self.clients.discard(client)
            await client.close()
            print(f"[WS-] {client.peer} disconnected (total={len(self.clients)})", flush=True)

    async def handle_connection(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter):
        peer_info = writer.get_extra_info("peername")
        peer = f"{peer_info[0]}:{peer_info[1]}" if peer_info else "unknown"
        try:
            raw_req = await asyncio.wait_for(reader.readuntil(b"\r\n\r\n"), timeout=5.0)
        except Exception:
            writer.close()
            return

        lines = raw_req.decode("latin-1", errors="ignore").split("\r\n")
        if not lines:
            writer.close()
            return

        parts = lines[0].split(" ")
        if len(parts) < 2:
            writer.close()
            return
        method, target = parts[0], parts[1]
        headers = {}
        for line in lines[1:]:
            if ":" in line:
                k, v = line.split(":", 1)
                headers[k.strip().lower()] = v.strip()

        parsed = urlparse(target)
        path = parsed.path
        qs = parse_qs(parsed.query)

        # WebSocket Upgrade on /ws
        if path == "/ws" and headers.get("upgrade", "").lower() == "websocket":
            ws_key = headers.get("sec-websocket-key", "")
            if not ws_key:
                writer.close()
                return
            accept = base64.b64encode(
                hashlib.sha1((ws_key + WS_GUID).encode("ascii")).digest()
            ).decode("ascii")
            resp = (
                "HTTP/1.1 101 Switching Protocols\r\n"
                "Upgrade: websocket\r\n"
                "Connection: Upgrade\r\n"
                f"Sec-WebSocket-Accept: {accept}\r\n\r\n"
            )
            writer.write(resp.encode("ascii"))
            await writer.drain()

            use_zlib = (qs.get("enc", ["zlib"])[0].lower() != "raw")
            names = (MDNS_SHORT_NAME, self.mdns.name if self.mdns else None)
            client = WSClient(reader, writer, peer, use_zlib=use_zlib,
                              can_control=is_trusted_origin(headers.get("origin", ""), names))
            await self.handle_ws_client(client)
            return

        # HTTP GET /health
        if method == "GET" and path == "/health":
            body = json.dumps({
                "status": "ok",
                "fb": self.info,
                "fps": self.fps,
                "clients": len(self.clients),
                "uptime_s": round(time.monotonic() - self.start_time, 1),
            }).encode("utf-8")
            resp = (
                "HTTP/1.1 200 OK\r\n"
                "Content-Type: application/json\r\n"
                f"Content-Length: {len(body)}\r\n"
                "Connection: close\r\n\r\n"
            ).encode("ascii") + body
            writer.write(resp)
            await writer.drain()
            writer.close()
            return

        # HTTP GET / (Mobile Web Viewer)
        if method == "GET" and path in ("/", "/index.html"):
            body = HTML_VIEWER.encode("utf-8")
            resp = (
                "HTTP/1.1 200 OK\r\n"
                "Content-Type: text/html; charset=utf-8\r\n"
                "Cache-Control: no-store\r\n"
                f"Content-Length: {len(body)}\r\n"
                "Connection: close\r\n\r\n"
            ).encode("ascii") + body
            writer.write(resp)
            await writer.drain()
            writer.close()
            return

        resp = b"HTTP/1.1 404 Not Found\r\nContent-Length: 9\r\nConnection: close\r\n\r\nNot Found"
        writer.write(resp)
        await writer.drain()
        writer.close()


async def main():
    parser = argparse.ArgumentParser(description="SAM9X60 Framebuffer Delta-Zlib WebSocket PoC")
    parser.add_argument("--fb", default="/dev/fb0", help="Framebuffer path (default: /dev/fb0)")
    parser.add_argument("--host", default="0.0.0.0", help="Bind address (default: 0.0.0.0)")
    parser.add_argument("--port", type=int, default=80, help="HTTP+WS port (default: 80)")
    parser.add_argument("--fps", type=float, default=12.0, help="Target max FPS (default: 12)")
    parser.add_argument("--zlib-level", type=int, default=1, help="Zlib compression level 1..9 (default: 1)")
    parser.add_argument("--exit-with-parent", action="store_true", help="Stop when the process that started this one ends")
    args = parser.parse_args()
    parent_pid = os.getppid()

    try:
        os.nice(10)  # Keep priority lower than NDT
    except OSError:
        pass

    streamer = FramebufferStreamer(args.fb, args.fps, args.zlib_level)
    loop = asyncio.get_running_loop()

    for sig in (signal.SIGINT, signal.SIGTERM):
        try:
            loop.add_signal_handler(sig, streamer.stop_event.set)
        except NotImplementedError:
            pass

    server = await asyncio.start_server(streamer.handle_connection, args.host, args.port)
    cap_task = asyncio.create_task(streamer.capture_loop())
    streamer.mdns = MdnsResponder(args.port)
    mdns_task = asyncio.create_task(streamer.mdns.run())
    state_task = asyncio.create_task(streamer.read_measurement_state()) if args.exit_with_parent else None

    print(
        f"[READY] FB={args.fb} ({streamer.info['w']}x{streamer.info['h']} {streamer.info['bpp']}bpp) "
        f"listening on http://{args.host}:{args.port} (max {args.fps} FPS, zlib L{args.zlib_level})",
        flush=True,
    )

    while not streamer.stop_event.is_set() and not cap_task.done():
        if args.exit_with_parent and os.getppid() != parent_pid:
            break
        await asyncio.sleep(0.5)

    streamer.stop_event.set()
    server.close()
    mdns_task.cancel()
    if state_task:
        state_task.cancel()
    await cap_task  # Raises if the capture failed, so the process exits with an error


if __name__ == "__main__":
    asyncio.run(main())
