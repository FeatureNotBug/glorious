#!/usr/bin/env python3
"""
Nexus Real 2-Client Networked Multiplayer E2E Unit Test Suite (Pure Python Stdlib).

Launches TWO real Headless Chromium WebGL2 browser instances (100% muted via `--mute-audio`)
connected simultaneously to the same room through a deterministic local loopback n0 Iroh Relay
WebSocket server (`iroh-relay-v3` binary wire protocol) + Pkarr HTTP stub.

Zero external internet traffic, zero pip packages, 100% deterministic.

Tests:
  1. test_01_relay_connect_and_mutual_avatar_visibility
  2. test_02_realtime_pose_and_movement_replication
  3. test_03_physics_prop_grab_carry_throw_and_handoff
  4. test_04_nexusdb_crdt_edit_and_merkle_convergence
  5. test_05_late_join_merkle_anti_entropy_catchup
  6. test_06_movetree_reparent_sync
  7. test_07_world_chat_broadcast
  8. test_08_multiplayer_3d_laser_and_script_tile_sync
  9. test_09_live_gpu_shader_replication
 10. test_10_peer_disconnect_endpoint_gone_cleanup

Usage:
  python3 -m unittest -v packages/nexus/client/tests/test_e2e_multiplayer.py
"""

import base64
import hashlib
import http.server
import json
import math
import os
import shutil
import socket
import socketserver
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import urllib.parse
import urllib.request

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
if TESTS_DIR not in sys.path:
    sys.path.insert(0, TESTS_DIR)

from e2e_interactions import (  # noqa: E402
    KEY_ROT_LEFT,
    KEY_W,
    WEB_SITE_DIR,
    CdpWebSocket,
    QuietHandler,
    find_hit,
    vec_dist,
    vec_finite,
)

# =============================================================================
# Exact n0 Iroh Relay v3 & Nexus Wire Protocol Constants
# =============================================================================

WS_MAGIC_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
IROH_SUBPROTOCOLS = ("iroh-relay-v3", "iroh-relay-v2", "iroh-relay-v1")

WS_FRAME_SERVER_CHALLENGE = 0x00
WS_FRAME_CLIENT_AUTH = 0x01
WS_FRAME_SERVER_CONFIRMS_AUTH = 0x02
WS_FRAME_SERVER_DENIES_AUTH = 0x03
WS_FRAME_CLIENT_TO_RELAY_DATAGRAM = 0x04
WS_FRAME_CLIENT_TO_RELAY_DATAGRAM_BATCH = 0x05
WS_FRAME_RELAY_TO_CLIENT_DATAGRAM = 0x06
WS_FRAME_RELAY_TO_CLIENT_DATAGRAM_BATCH = 0x07
WS_FRAME_ENDPOINT_GONE = 0x08
WS_FRAME_PING = 0x09
WS_FRAME_PONG = 0x0A

# Nexus application wire message tags (`['N', 'X', msg_type, ...]`)
NX_MSG_POSE = 1
NX_MSG_PROP_STATE = 2
NX_MSG_PROP_BATCH = 3
NX_MSG_WORLD_OP = 4
NX_MSG_STATE_SYNC = 5
NX_MSG_CHAT = 6
NX_MSG_IDENTITY = 7
NX_MSG_DM_OP = 8
NX_MSG_MOD_EVENT = 9
NX_MSG_DB_DELTA = 10
NX_MSG_SIGNED_OP = 16
NX_MSG_VOICE_PCM = 15
NX_MSG_DB_MOVE = 11
NX_MSG_DB_MERKLE = 12
NX_MSG_LASER_BEAM = 13
NX_MSG_SCRIPT_SYNC = 14

# Sub-ops inside `NX_MSG_WORLD_OP`
NX_OP_SPAWN_PROP = 1
NX_OP_SET_TRANSFORM = 2
NX_OP_ADD_JOINT = 3
NX_OP_SCRIPT_RELOAD = 4
NX_OP_SHADER_APPLY = 5

PLACEHOLDER_ZERO_HOST = b"\x00" * 32
PLACEHOLDER_ZERO_HOST_HEX = "0" * 64


# =============================================================================
# Local Loopback n0 Iroh Relay WebSocket + Pkarr Stub (Pure Python Stdlib)
# =============================================================================

class _RelayClientConn:
    """One authenticated or handshaking RFC6455 WebSocket peer on the loopback relay."""

    def __init__(self, sock: socket.socket, proto: str):
        self.sock = sock
        self.proto = proto
        self.send_lock = threading.Lock()
        self.node_id: bytes = b""
        self.node_hex: str = ""
        self.authed: bool = False
        self.closed: bool = False

    def send_ws_frame(self, payload: bytes, opcode: int = 0x2):
        """Send an unmasked RFC6455 server->client frame (thread-safe)."""
        if self.closed:
            return
        n = len(payload)
        hdr = bytearray([0x80 | (opcode & 0x0F)])
        if n < 126:
            hdr.append(n)
        elif n < 65536:
            hdr.append(126)
            hdr.extend(struct.pack("!H", n))
        else:
            hdr.append(127)
            hdr.extend(struct.pack("!Q", n))
        with self.send_lock:
            if self.closed:
                return
            try:
                self.sock.sendall(bytes(hdr) + payload)
            except OSError:
                self.closed = True

    def close(self):
        self.closed = True
        try:
            self.sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        try:
            self.sock.close()
        except OSError:
            pass


class LocalIrohRelayServer:
    """
    Deterministic pure-stdlib loopback n0 Iroh Relay WebSocket server + Pkarr HTTP stub.

    Speaks the exact `iroh-relay-v3` / `v2` / `v1` binary WebSocket wire framing:
      - `ServerChallenge` (0x00, 16B challenge)
      - `ClientAuth` (0x01, 32B Ed25519 pubkey + 0x40 + 64B signature)
      - `ServerConfirmsAuth` (0x02) / `ServerDeniesAuth` (0x03)
      - `ClientToRelayDatagram` (0x04) -> `RelayToClientDatagram` (0x06)
      - `ClientToRelayDatagramBatch` (0x05) -> `RelayToClientDatagramBatch` (0x07)
      - `EndpointGone` (0x08, 32B node_id) delivered on peer disconnect or missing target
      - `Ping` (0x09, 8B) -> `Pong` (0x0a, 8B)
    Also serves `/ping` (200 OK) and `/pkarr/<z32>` (in-memory GET/PUT BEP-44 stub).
    """

    def __init__(self, host: str = "127.0.0.1", port: int = 0):
        self.host = host
        self._srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self._srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self._srv.bind((host, port))
        self.port = self._srv.getsockname()[1]
        self._srv.listen(32)
        self._srv.settimeout(0.5)

        self._running = True
        self._lock = threading.Lock()
        self._clients: dict[bytes, _RelayClientConn] = {}
        self._pkarr_store: dict[str, bytes] = {}
        self._challenge_seq = 1

        # Telemetry for deterministic assertions
        self.forwarded_packets: list[dict] = []
        self.auth_events: list[str] = []
        self.endpoint_gone_events: list[tuple[str, str]] = []  # (recipient_hex, gone_hex)
        self.pings_answered: int = 0

        self._accept_thread = threading.Thread(target=self._accept_loop, daemon=True)
        self._accept_thread.start()

    @property
    def ws_url(self) -> str:
        return f"ws://{self.host}:{self.port}/relay"

    @property
    def pkarr_base_url(self) -> str:
        return f"http://{self.host}:{self.port}/pkarr"

    def connected_node_ids(self) -> list[str]:
        with self._lock:
            return [c.node_hex for c in self._clients.values() if c.authed and not c.closed]

    def packet_count(self) -> int:
        with self._lock:
            return len(self.forwarded_packets)

    def get_nx_packets(
        self,
        msg_type: int,
        since_idx: int = 0,
        src_hex: str | None = None,
        dst_hex: str | None = None,
        sub_op: int | None = None,
    ) -> list[dict]:
        with self._lock:
            snap = self.forwarded_packets[since_idx:]
        out = []
        for pkt in snap:
            matched_type = (pkt["nx_type"] == msg_type) or (pkt.get("outer_nx_type") == msg_type)
            if not matched_type:
                continue
            if src_hex is not None and pkt["src"] != src_hex:
                continue
            if dst_hex is not None and pkt["dst"] != dst_hex:
                continue
            if sub_op is not None and pkt["nx_sub_op"] != sub_op:
                continue
            out.append(pkt)
        return out

    def get_endpoint_gone_events(self) -> list[tuple[str, str]]:
        with self._lock:
            return list(self.endpoint_gone_events)

    def _accept_loop(self):
        while self._running:
            try:
                conn, _addr = self._srv.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            t = threading.Thread(target=self._handle_conn, args=(conn,), daemon=True)
            t.start()

    def _recv_http_request(self, sock: socket.socket):
        sock.settimeout(10.0)
        buf = bytearray()
        while b"\r\n\r\n" not in buf:
            chunk = sock.recv(4096)
            if not chunk:
                return None, None, None, b""
            buf.extend(chunk)
            if len(buf) > 65536:
                return None, None, None, b""
        sep = buf.index(b"\r\n\r\n")
        head = bytes(buf[:sep]).decode("latin-1", errors="replace")
        extra = bytes(buf[sep + 4 :])
        lines = head.split("\r\n")
        if not lines:
            return None, None, None, b""
        parts = lines[0].split(" ", 2)
        if len(parts) < 2:
            return None, None, None, b""
        method, path = parts[0].upper(), parts[1]
        headers = {}
        for ln in lines[1:]:
            if ":" in ln:
                k, v = ln.split(":", 1)
                headers[k.strip().lower()] = v.strip()
        return method, path, headers, extra

    def _handle_http_stub(self, sock: socket.socket, method: str, path: str, headers: dict, extra: bytes):
        """Serve `/ping` and `/pkarr/<key>` HTTP endpoints for complete loopback support."""
        clen = int(headers.get("content-length", "0") or "0")
        body = bytearray(extra)
        while len(body) < clen:
            chunk = sock.recv(min(65536, clen - len(body)))
            if not chunk:
                break
            body.extend(chunk)

        cors = (
            "Access-Control-Allow-Origin: *\r\n"
            "Access-Control-Allow-Methods: GET, PUT, OPTIONS\r\n"
            "Access-Control-Allow-Headers: *\r\n"
        )
        if method == "OPTIONS":
            resp = f"HTTP/1.1 204 No Content\r\n{cors}Content-Length: 0\r\nConnection: close\r\n\r\n"
            sock.sendall(resp.encode("ascii"))
            return
        if path.startswith("/ping"):
            resp = f"HTTP/1.1 200 OK\r\n{cors}Content-Length: 2\r\nConnection: close\r\n\r\nok"
            sock.sendall(resp.encode("ascii"))
            return
        if path.startswith("/pkarr/"):
            key = path[len("/pkarr/") :].split("?", 1)[0]
            if method == "PUT":
                with self._lock:
                    self._pkarr_store[key] = bytes(body[:clen])
                resp = f"HTTP/1.1 200 OK\r\n{cors}Content-Length: 0\r\nConnection: close\r\n\r\n"
                sock.sendall(resp.encode("ascii"))
                return
            if method == "GET":
                with self._lock:
                    val = self._pkarr_store.get(key)
                if val is None:
                    resp = f"HTTP/1.1 404 Not Found\r\n{cors}Content-Length: 0\r\nConnection: close\r\n\r\n"
                    sock.sendall(resp.encode("ascii"))
                else:
                    hdr = (
                        f"HTTP/1.1 200 OK\r\n{cors}"
                        f"Content-Type: application/octet-stream\r\n"
                        f"Content-Length: {len(val)}\r\nConnection: close\r\n\r\n"
                    )
                    sock.sendall(hdr.encode("ascii") + val)
                return
        resp = f"HTTP/1.1 404 Not Found\r\n{cors}Content-Length: 0\r\nConnection: close\r\n\r\n"
        sock.sendall(resp.encode("ascii"))

    def _read_exact(self, sock: socket.socket, buf: bytearray, n: int) -> bytes | None:
        while len(buf) < n:
            try:
                chunk = sock.recv(65536)
            except socket.timeout:
                if not self._running:
                    return None
                continue
            except OSError:
                return None
            if not chunk:
                return None
            buf.extend(chunk)
        out = bytes(buf[:n])
        del buf[:n]
        return out

    def _recv_ws_message(self, sock: socket.socket, buf: bytearray) -> tuple[int, bytes] | None:
        """Read one complete RFC6455 message (handling fragmentation & control frames)."""
        chunks = []
        msg_opcode = None
        while self._running:
            hdr2 = self._read_exact(sock, buf, 2)
            if hdr2 is None:
                return None
            b0, b1 = hdr2[0], hdr2[1]
            fin = (b0 & 0x80) != 0
            opcode = b0 & 0x0F
            masked = (b1 & 0x80) != 0
            length = b1 & 0x7F
            if length == 126:
                ext = self._read_exact(sock, buf, 2)
                if ext is None:
                    return None
                length = struct.unpack("!H", ext)[0]
            elif length == 127:
                ext = self._read_exact(sock, buf, 8)
                if ext is None:
                    return None
                length = struct.unpack("!Q", ext)[0]
            mask = self._read_exact(sock, buf, 4) if masked else None
            if masked and mask is None:
                return None
            data = self._read_exact(sock, buf, length) if length > 0 else b""
            if data is None:
                return None
            if mask is not None and length > 0:
                m0, m1, m2, m3 = mask
                ba = bytearray(data)
                for i in range(length):
                    ba[i] ^= mask[i & 3]
                data = bytes(ba)

            if opcode == 0x8:  # Close
                return (0x8, data)
            if opcode == 0x9:  # WS Ping -> immediate WS Pong
                return (0x9, data)
            if opcode == 0xA:  # WS Pong
                continue
            if opcode != 0x0:
                msg_opcode = opcode
            chunks.append(data)
            if fin:
                return (msg_opcode if msg_opcode is not None else 0x2, b"".join(chunks))
        return None

    def _handle_conn(self, sock: socket.socket):
        client: _RelayClientConn | None = None
        try:
            method, path, headers, extra = self._recv_http_request(sock)
            if method is None:
                sock.close()
                return
            upgrade = headers.get("upgrade", "").lower()
            ws_key = headers.get("sec-websocket-key", "")
            if upgrade != "websocket" or not ws_key:
                self._handle_http_stub(sock, method, path, headers, extra)
                sock.close()
                return

            # Negotiate exact iroh-relay subprotocol
            req_protos = [
                p.strip() for p in headers.get("sec-websocket-protocol", "").split(",") if p.strip()
            ]
            chosen_proto = "iroh-relay-v3"
            for candidate in IROH_SUBPROTOCOLS:
                if candidate in req_protos:
                    chosen_proto = candidate
                    break

            accept_val = base64.b64encode(
                hashlib.sha1((ws_key + WS_MAGIC_GUID).encode("ascii")).digest()
            ).decode("ascii")
            handshake = (
                "HTTP/1.1 101 Switching Protocols\r\n"
                "Upgrade: websocket\r\n"
                "Connection: Upgrade\r\n"
                f"Sec-WebSocket-Accept: {accept_val}\r\n"
                f"Sec-WebSocket-Protocol: {chosen_proto}\r\n"
                "\r\n"
            )
            sock.sendall(handshake.encode("ascii"))
            sock.settimeout(1.0)

            client = _RelayClientConn(sock, chosen_proto)

            # Immediately send `ServerChallenge` (0x00 + 16B challenge)
            with self._lock:
                seq = self._challenge_seq
                self._challenge_seq += 1
            challenge16 = struct.pack("!QQ", 0x69726F6872656C61, seq)
            client.send_ws_frame(bytes([WS_FRAME_SERVER_CHALLENGE]) + challenge16)

            buf = bytearray(extra)
            while self._running and not client.closed:
                msg = self._recv_ws_message(sock, buf)
                if msg is None:
                    break
                opcode, payload = msg
                if opcode == 0x8:
                    break
                if opcode == 0x9:
                    client.send_ws_frame(payload, opcode=0xA)
                    continue
                if opcode != 0x2 or not payload:
                    continue
                self._dispatch_iroh_frame(client, payload)
        except OSError:
            pass
        finally:
            if client is not None:
                self._on_client_disconnect(client)
            else:
                try:
                    sock.close()
                except OSError:
                    pass

    def _dispatch_iroh_frame(self, client: _RelayClientConn, frame: bytes):
        tag = frame[0]
        if not client.authed:
            if tag == WS_FRAME_CLIENT_AUTH and len(frame) == 98 and frame[33] == 64:
                node_id = bytes(frame[1:33])
                client.node_id = node_id
                client.node_hex = node_id.hex()
                client.authed = True
                with self._lock:
                    prev = self._clients.get(node_id)
                    self._clients[node_id] = client
                    self.auth_events.append(client.node_hex)
                if prev is not None and prev is not client:
                    prev.close()
                client.send_ws_frame(bytes([WS_FRAME_SERVER_CONFIRMS_AUTH]))
            else:
                reason = b"invalid client auth frame"
                client.send_ws_frame(bytes([WS_FRAME_SERVER_DENIES_AUTH, len(reason)]) + reason)
                client.close()
            return

        if tag == WS_FRAME_CLIENT_TO_RELAY_DATAGRAM and len(frame) >= 34:
            dst = bytes(frame[1:33])
            ecn = frame[33]
            dgram = bytes(frame[34:])
            self._forward_datagram(client, dst, ecn, dgram, batch_seg=None)
        elif tag == WS_FRAME_CLIENT_TO_RELAY_DATAGRAM_BATCH and len(frame) >= 36:
            dst = bytes(frame[1:33])
            ecn = frame[33]
            seg_bytes = bytes(frame[34:36])
            dgram = bytes(frame[36:])
            self._forward_datagram(client, dst, ecn, dgram, batch_seg=seg_bytes)
        elif tag == WS_FRAME_PING and len(frame) == 9:
            client.send_ws_frame(bytes([WS_FRAME_PONG]) + frame[1:9])
            with self._lock:
                self.pings_answered += 1

    def _forward_datagram(
        self,
        src_client: _RelayClientConn,
        dst_id: bytes,
        ecn: int,
        payload: bytes,
        batch_seg: bytes | None,
    ):
        # Ignore placeholder zero host (used by Peer A to stay offline from public pkarr while awaiting Peer B)
        if dst_id == PLACEHOLDER_ZERO_HOST:
            return
        with self._lock:
            target = self._clients.get(dst_id)
            outer_nx_type = payload[2] if len(payload) >= 3 and payload[0] == 78 and payload[1] == 88 else None
            signed = outer_nx_type == NX_MSG_SIGNED_OP
            nx_type = outer_nx_type
            nx_sub = payload[3] if nx_type == NX_MSG_WORLD_OP and len(payload) >= 4 else None
            if signed and len(payload) >= 147 and payload[144] == 78 and payload[145] == 88:
                nx_type = payload[146]
                nx_sub = payload[147] if nx_type == NX_MSG_WORLD_OP and len(payload) >= 148 else None
            if target is not None and target.authed and not target.closed:
                self.forwarded_packets.append(
                    {
                        "t": time.monotonic(),
                        "src": src_client.node_hex,
                        "dst": target.node_hex,
                        "nx_type": nx_type,
                        "outer_nx_type": outer_nx_type,
                        "signed": signed,
                        "nx_sub_op": nx_sub,
                        "payload": payload,
                    }
                )
        if target is not None and target.authed and not target.closed:
            if batch_seg is None:
                out = bytes([WS_FRAME_RELAY_TO_CLIENT_DATAGRAM]) + src_client.node_id + bytes([ecn]) + payload
            else:
                out = (
                    bytes([WS_FRAME_RELAY_TO_CLIENT_DATAGRAM_BATCH])
                    + src_client.node_id
                    + bytes([ecn])
                    + batch_seg
                    + payload
                )
            target.send_ws_frame(out)
        else:
            # Target endpoint is offline -> notify sender with `EndpointGone`
            src_client.send_ws_frame(bytes([WS_FRAME_ENDPOINT_GONE]) + dst_id)
            with self._lock:
                self.endpoint_gone_events.append((src_client.node_hex, dst_id.hex()))

    def _on_client_disconnect(self, client: _RelayClientConn):
        departed_id = client.node_id
        departed_hex = client.node_hex
        client.close()
        others: list[_RelayClientConn] = []
        with self._lock:
            if departed_id and self._clients.get(departed_id) is client:
                del self._clients[departed_id]
                others = [c for c in self._clients.values() if c.authed and not c.closed]
        if departed_id and others:
            gone_frame = bytes([WS_FRAME_ENDPOINT_GONE]) + departed_id
            for peer in others:
                peer.send_ws_frame(gone_frame)
                with self._lock:
                    self.endpoint_gone_events.append((peer.node_hex, departed_hex))

    def close(self):
        self._running = False
        try:
            self._srv.close()
        except OSError:
            pass
        with self._lock:
            conns = list(self._clients.values())
            self._clients.clear()
        for c in conns:
            c.close()


# =============================================================================
# Threaded Static HTTP Server for `docs/site/nexus/` (Concurrent Multi-Client)
# =============================================================================

class _ThreadedHttpServer(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


# =============================================================================
# Read-Only CDP Preload Observer (Zero edits to `docs/site/nexus/nexus.js`!)
# =============================================================================

CDP_OBSERVER_JS = r"""
(() => {
  window.__testRemoteShaders = [];
  window.__testWasmEx = null;
  window.__testWasmMem = null;

  const td = new TextDecoder();
  const te = new TextEncoder();

  function readMemStr(ptr, len) {
    if (!window.__testWasmMem || !ptr || len <= 0) return "";
    return td.decode(new Uint8Array(window.__testWasmMem.buffer, ptr >>> 0, len >>> 0));
  }

  function readOutStr() {
    const ex = window.__testWasmEx;
    if (!ex || typeof ex.nexus_out_buf_ptr !== "function") return "";
    return readMemStr(ex.nexus_out_buf_ptr(), ex.nexus_out_buf_len());
  }

  function withUtf8(str, fn) {
    const ex = window.__testWasmEx;
    const bs = te.encode(str || "");
    const p = ex.nexus_alloc(Math.max(1, bs.byteLength));
    try {
      if (bs.byteLength > 0) {
        new Uint8Array(window.__testWasmMem.buffer, p >>> 0, bs.byteLength).set(bs);
      }
      return fn(p, bs.byteLength);
    } finally {
      ex.nexus_free(p, Math.max(1, bs.byteLength));
    }
  }

  const origInstantiate = WebAssembly.instantiate.bind(WebAssembly);
  WebAssembly.instantiate = async function(bytesOrMod, imports) {
    const res = await origInstantiate(bytesOrMod, imports);
    const inst = res && res.instance ? res.instance : res;
    if (inst && inst.exports && typeof inst.exports.nexus_init === "function") {
      const rawEx = inst.exports;
      window.__testWasmEx = rawEx;
      window.__testWasmMem = rawEx.memory;
      const wrappedEx = Object.assign({}, rawEx);
      if (typeof rawEx.nexus_poll_remote_shader === "function") {
        wrappedEx.nexus_poll_remote_shader = function() {
          const r = rawEx.nexus_poll_remote_shader();
          if (r !== 0) {
            try {
              const s = readOutStr();
              if (s) window.__testRemoteShaders.push(JSON.parse(s));
            } catch (_e) {}
          }
          return r;
        };
      }
      const wrappedInst = { exports: wrappedEx };
      return res && res.instance ? { module: res.module, instance: wrappedInst } : wrappedInst;
    }
    return res;
  };

  window.__testNet = {
    hud() {
      const ex = window.__testWasmEx;
      if (!ex) return null;
      const s = readMemStr(ex.nexus_hud_json_ptr(), ex.nexus_hud_json_len());
      return s ? JSON.parse(s) : null;
    },
    dbStats() {
      return window.__nexusState && typeof window.__nexusState.dbStats === "function"
        ? window.__nexusState.dbStats()
        : null;
    },
    e2eState() {
      return window.__nexusState && typeof window.__nexusState.e2eState === "function"
        ? window.__nexusState.e2eState()
        : null;
    },
    chatHistory() {
      const ex = window.__testWasmEx;
      if (!ex || typeof ex.nexus_chat_json !== "function") return [];
      const n = ex.nexus_chat_json();
      if (n <= 0) return [];
      const s = readOutStr();
      return s ? JSON.parse(s) : [];
    },
    inspector() {
      const ex = window.__testWasmEx;
      if (!ex) return null;
      if (typeof ex.nexus_refresh_inspector === "function") ex.nexus_refresh_inspector();
      const s = readMemStr(ex.nexus_inspector_json_ptr(), ex.nexus_inspector_json_len());
      return s ? JSON.parse(s) : null;
    },
    slotComponents(slotId) {
      const ex = window.__testWasmEx;
      if (!ex) return null;
      ex.nexus_select_slot(slotId | 0);
      const n = ex.nexus_builder_components_json();
      if (n <= 0) return null;
      const s = readOutStr();
      return s ? JSON.parse(s) : null;
    },
    reparent(childId, parentId) {
      const ex = window.__testWasmEx;
      if (!ex) return false;
      ex.nexus_select_slot(childId | 0);
      return ex.nexus_builder_reparent(childId | 0, parentId | 0) !== 0;
    },
    teleport(x, y, z, camYaw, camPitch, avYaw) {
      const ex = window.__testWasmEx;
      if (!ex || typeof ex.nexus_teleport !== "function") return false;
      ex.nexus_teleport(x, y, z, camYaw, camPitch, avYaw);
      return true;
    },
    dialHost(hex) {
      const ex = window.__testWasmEx;
      if (!ex || typeof ex.nexus_relay_dial_host !== "function" || !hex) return false;
      return withUtf8(hex, (p, n) => ex.nexus_relay_dial_host(p, n)) !== 0;
    },
    selectSlot(slotId) {
      const ex = window.__testWasmEx;
      if (!ex || typeof ex.nexus_select_slot !== "function") return false;
      return ex.nexus_select_slot(slotId | 0) !== 0;
    },
    remoteShaders() {
      return window.__testRemoteShaders.slice();
    }
  };
})();
"""


# =============================================================================
# Muted Headless Chromium WebGL2 Multiplayer Client Driver (Pure Stdlib CDP)
# =============================================================================

class MultiplayerBrowserClient:
    """One isolated, 100% muted Headless Chromium WebGL2 Nexus browser client."""

    def __init__(
        self,
        name: str,
        http_port: int,
        relay_ws_url: str,
        room_slug: str,
        join_host_hex: str = PLACEHOLDER_ZERO_HOST_HEX,
        width: int = 1280,
        height: int = 720,
    ):
        self.name = name
        self.width = width
        self.height = height
        self.console_errors: list[str] = []
        self.page_errors: list[str] = []
        self.http_errors: list[str] = []
        self.closed = False

        # Allocate free local port for CDP
        s = socket.socket()
        s.bind(("127.0.0.1", 0))
        self.cdp_port = s.getsockname()[1]
        s.close()

        self.user_data_dir = tempfile.mkdtemp(prefix=f"nexus-mp-{name}-")
        chromium_bin = shutil.which("chromium") or shutil.which("google-chrome")
        if not chromium_bin:
            raise RuntimeError("No chromium binary found in PATH")

        self.proc = subprocess.Popen(
            [
                chromium_bin,
                "--headless=new",
                f"--remote-debugging-port={self.cdp_port}",
                f"--user-data-dir={self.user_data_dir}",
                f"--window-size={self.width},{self.height}",
                "--no-sandbox",
                "--disable-gpu-sandbox",
                "--use-gl=angle",
                "--use-angle=gl",
                "--enable-webgl",
                "--ignore-gpu-blocklist",
                "--mute-audio",
                "--disable-background-timer-throttling",
                "--disable-renderer-backgrounding",
                "--disable-backgrounding-occluded-windows",
                "about:blank",
            ],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )

        # Wait for CDP target
        ws_url = None
        deadline = time.time() + 25.0
        while time.time() < deadline:
            try:
                with urllib.request.urlopen(f"http://127.0.0.1:{self.cdp_port}/json/list", timeout=2) as resp:
                    targets = json.loads(resp.read().decode("utf-8"))
                    for t in targets:
                        if t.get("type") == "page" and "webSocketDebuggerUrl" in t:
                            ws_url = t["webSocketDebuggerUrl"]
                            break
                if ws_url:
                    break
            except Exception:
                time.sleep(0.12)
        if not ws_url:
            self.close()
            raise RuntimeError(f"[{name}] Timed out waiting for Chromium CDP")

        self.cdp = CdpWebSocket(ws_url, timeout=30.0)
        self.cdp.call("Page.enable")
        self.cdp.call("Runtime.enable")
        self.cdp.call("Network.enable")
        # Guarantee ZERO external internet requests can ever occur
        self.cdp.call("Network.setBlockedURLs", {"urls": ["https://*", "http://dns.iroh.link/*"]})
        self.cdp.call("Emulation.setDeviceMetricsOverride", {
            "width": self.width,
            "height": self.height,
            "deviceScaleFactor": 1,
            "mobile": False,
        })
        self.cdp.call("Page.addScriptToEvaluateOnNewDocument", {"source": CDP_OBSERVER_JS})

        self.http_port = http_port
        self.relay_ws_url = relay_ws_url
        self.navigate_room(room_slug, join_host_hex)

    def navigate_room(self, room_slug: str, join_host_hex: str = PLACEHOLDER_ZERO_HOST_HEX):
        """Navigate this already-running muted Chromium instance into a clean room."""
        q = urllib.parse.urlencode(
            {
                "relay": self.relay_ws_url,
                "room": room_slug,
                "join": join_host_hex,
            }
        )
        url = f"http://127.0.0.1:{self.http_port}/?{q}"
        self.cdp.call("Page.navigate", {"url": url})

        # Wait for WASM engine + `window.__nexusState` + live relay auth
        deadline = time.time() + 45.0
        while time.time() < deadline:
            ready = self.eval_js(
                "Boolean(window.__nexusState && typeof window.__nexusState.e2eState === 'function' "
                "&& window.__nexusState.frame >= 4 && window.__testNet && window.__testNet.hud())"
            )
            if ready:
                break
            time.sleep(0.15)
        else:
            self._drain_events()
            self.close()
            raise RuntimeError(
                f"[{self.name}] Timed out waiting for Nexus init. "
                f"console={self.console_errors} page={self.page_errors}"
            )

        self.step(8)

    def _drain_events(self):
        if self.closed:
            return
        for ev in self.cdp.events:
            m = ev.get("method", "")
            p = ev.get("params", {})
            if m == "Runtime.exceptionThrown":
                self.page_errors.append(json.dumps(p.get("exceptionDetails", {})))
            elif m == "Runtime.consoleAPICalled" and p.get("type") == "error":
                txt = " ".join(str(a.get("value", a.get("description", ""))) for a in p.get("args", []))
                self.console_errors.append(txt)
            elif m == "Network.responseReceived":
                resp = p.get("response", {})
                status = resp.get("status", 200)
                rurl = resp.get("url", "")
                if status >= 400 and "127.0.0.1" in rurl and not (status == 404 and "/pkarr/" in rurl):
                    self.http_errors.append(f"{status} {rurl}")
        self.cdp.events.clear()

    def eval_js(self, expr: str):
        res = self.cdp.call(
            "Runtime.evaluate",
            {
                "expression": expr,
                "returnByValue": True,
                "awaitPromise": True,
            },
        )
        self._drain_events()
        if "exceptionDetails" in res:
            raise RuntimeError(f"[{self.name}] JS eval error: {res['exceptionDetails']}")
        return res.get("result", {}).get("value")

    def step(self, frames: int = 3, keys: int = 0):
        down_codes = []
        bit_to_code = [
            (KEY_W, "KeyW", "w"),
            (KEY_ROT_LEFT, "KeyQ", "q"),
        ]
        for bit, code, key in bit_to_code:
            if keys & bit:
                down_codes.append((code, key))
                self.cdp.call("Input.dispatchKeyEvent", {"type": "rawKeyDown", "code": code, "key": key})
        self.eval_js(
            f"new Promise(r => {{ let k = {max(1, frames)}; "
            f"function f() {{ if (--k <= 0) r(true); else requestAnimationFrame(f); }} "
            f"requestAnimationFrame(f); }})"
        )
        for code, key in down_codes:
            self.cdp.call("Input.dispatchKeyEvent", {"type": "keyUp", "code": code, "key": key})
        self._drain_events()

    def hud(self) -> dict:
        return self.eval_js("window.__testNet.hud()") or {}

    def nexus_state(self) -> dict:
        return self.eval_js(
            "(() => { const s = window.__nexusState || {}; return {"
            "relayConnected: !!s.relayConnected, gossipPeers: s.gossipPeers || 0, "
            "livePeers: s.livePeers || 0, peers: s.peers || 0, frame: s.frame || 0, "
            "room: s.room || '', backend: s.backend || '' }; })()"
        )

    def state(self) -> dict:
        st = self.eval_js("window.__testNet.e2eState()")
        if not isinstance(st, dict):
            raise RuntimeError(f"[{self.name}] e2eState returned {st!r}")
        return st

    def db_stats(self) -> dict:
        return self.eval_js("window.__testNet.dbStats()") or {}

    def script_graph(self) -> dict:
        return self.eval_js("window.__nexusState.scriptGraph()") or {}

    def chat_history(self) -> list:
        return self.eval_js("window.__testNet.chatHistory()") or []

    def inspector(self) -> dict:
        return self.eval_js("window.__testNet.inspector()") or {}

    def slot_components(self, slot_id: int) -> dict:
        return self.eval_js(f"window.__testNet.slotComponents({int(slot_id)})") or {}

    def reparent(self, child_id: int, parent_id: int) -> bool:
        return bool(self.eval_js(f"window.__testNet.reparent({int(child_id)}, {int(parent_id)})"))

    def teleport(self, x: float, y: float, z: float, cam_yaw: float, cam_pitch: float, av_yaw: float | None = None):
        ay = cam_yaw if av_yaw is None else av_yaw
        self.eval_js(
            f"window.__testNet.teleport({x:.4f}, {y:.4f}, {z:.4f}, {cam_yaw:.4f}, {cam_pitch:.4f}, {ay:.4f})"
        )

    def dial_host(self, hex_id: str) -> bool:
        return bool(self.eval_js(f"window.__testNet.dialHost({json.dumps(hex_id)})"))

    def select_slot(self, slot_id: int) -> bool:
        return bool(self.eval_js(f"window.__testNet.selectSlot({int(slot_id)})"))

    def remote_shaders(self) -> list:
        return self.eval_js("window.__testNet.remoteShaders()") or []

    def _key_spec(self, name: str):
        special = {
            "escape": ("Escape", "Escape", 27),
            "tab": ("Tab", "Tab", 9),
            "grave": ("Backquote", "~", 192),
            "enter": ("Enter", "Enter", 13),
            "backspace": ("Backspace", "Backspace", 8),
            "end": ("End", "End", 35),
        }
        if name in special:
            return special[name]
        if len(name) == 1:
            c = name
            if "a" <= c.lower() <= "z":
                return (f"Key{c.upper()}", c, ord(c.upper()))
            if "0" <= c <= "9":
                return (f"Digit{c}", c, ord(c))
        raise ValueError(f"Unknown key name: {name}")

    def key(self, name: str, ctrl: bool = False):
        code, k, vk = self._key_spec(name)
        mods = 2 if ctrl else 0
        self.cdp.call(
            "Input.dispatchKeyEvent",
            {"type": "rawKeyDown", "code": code, "key": k, "windowsVirtualKeyCode": vk, "modifiers": mods},
        )
        self.cdp.call(
            "Input.dispatchKeyEvent",
            {"type": "keyUp", "code": code, "key": k, "windowsVirtualKeyCode": vk, "modifiers": mods},
        )
        self._drain_events()

    def type_text(self, txt: str):
        for ch in txt:
            if "a" <= ch.lower() <= "z":
                code, vk = f"Key{ch.upper()}", ord(ch.upper())
            elif "0" <= ch <= "9":
                code, vk = f"Digit{ch}", ord(ch)
            elif ch == " ":
                code, vk = "Space", 32
            else:
                code, vk = "", ord(ch) if ord(ch) < 128 else 0
            self.cdp.call(
                "Input.dispatchKeyEvent",
                {"type": "keyDown", "code": code, "key": ch, "text": ch, "windowsVirtualKeyCode": vk},
            )
            self.cdp.call(
                "Input.dispatchKeyEvent",
                {"type": "keyUp", "code": code, "key": ch, "windowsVirtualKeyCode": vk},
            )
        self._drain_events()

    def mouse_move(self, nx: float, ny: float):
        self.cdp.call(
            "Input.dispatchMouseEvent",
            {"type": "mouseMoved", "x": nx * self.width, "y": ny * self.height},
        )

    def click(self, nx: float, ny: float, btn: int = 0):
        x, y = nx * self.width, ny * self.height
        bname = "right" if btn == 2 else "left"
        self.cdp.call("Input.dispatchMouseEvent", {"type": "mouseMoved", "x": x, "y": y})
        self.cdp.call(
            "Input.dispatchMouseEvent",
            {"type": "mousePressed", "x": x, "y": y, "button": bname, "clickCount": 1},
        )
        self.cdp.call(
            "Input.dispatchMouseEvent",
            {"type": "mouseReleased", "x": x, "y": y, "button": bname, "clickCount": 1},
        )
        self._drain_events()

    def close_ui(self):
        for _ in range(5):
            st = self.state()
            ui = st["ui"]
            if not (ui["dashOpen"] or ui["graphOpen"] or ui["radialOpen"] or ui["chatOpen"] or ui["textFocused"]):
                break
            self.key("escape")
            self.step(2)

    def close(self):
        if self.closed:
            return
        self.closed = True
        try:
            self.cdp.close()
        except Exception:
            pass
        try:
            self.proc.terminate()
            self.proc.wait(timeout=5)
        except Exception:
            try:
                self.proc.kill()
                self.proc.wait(timeout=3)
            except Exception:
                pass
        shutil.rmtree(self.user_data_dir, ignore_errors=True)


# =============================================================================
# Wire Payload Decoders (for verifying live relay datagrams)
# =============================================================================

def _decode_prop_record_at(payload: bytes, off: int) -> dict | None:
    if off + 72 > len(payload):
        return None
    prop_id, seq, held = struct.unpack_from("<QIQ", payload, off)
    pos = list(struct.unpack_from("<3f", payload, off + 20))
    rot = list(struct.unpack_from("<4f", payload, off + 32))
    vel = list(struct.unpack_from("<3f", payload, off + 48))
    ang = list(struct.unpack_from("<3f", payload, off + 60))
    return {
        "prop_id": prop_id,
        "owner_seq": seq,
        "held_by_peer": held,
        "pos": pos,
        "rot": rot,
        "vel": vel,
        "ang": ang,
    }


def decode_prop_records(payload: bytes) -> list[dict]:
    """Decode both `NX_MSG_PROP_STATE` (2) and `NX_MSG_PROP_BATCH` (3) wire packets."""
    if len(payload) < 4 or payload[:2] != b"NX":
        return []
    mtype = payload[2]
    if mtype == NX_MSG_PROP_STATE:
        rec = _decode_prop_record_at(payload, 3)
        return [rec] if rec is not None else []
    if mtype == NX_MSG_PROP_BATCH:
        cnt = payload[3]
        out = []
        for k in range(cnt):
            rec = _decode_prop_record_at(payload, 4 + k * 72)
            if rec is None:
                break
            out.append(rec)
        return out
    return []


def collect_prop_records(
    relay: LocalIrohRelayServer,
    since_idx: int,
    src_hex: str | None = None,
    held_only: bool = False,
) -> list[dict]:
    pkts = relay.get_nx_packets(NX_MSG_PROP_STATE, since_idx=since_idx, src_hex=src_hex) + relay.get_nx_packets(
        NX_MSG_PROP_BATCH, since_idx=since_idx, src_hex=src_hex
    )
    pkts.sort(key=lambda p: p["t"])
    recs = []
    for p in pkts:
        for r in decode_prop_records(p["payload"]):
            if held_only and r["held_by_peer"] == 0:
                continue
            recs.append(r)
    return recs


def step_both(peers: list[MultiplayerBrowserClient], frames: int = 3):
    for p in peers:
        if not p.closed:
            p.step(frames)


def wait_until(cond_fn, peers: list[MultiplayerBrowserClient], timeout: float = 12.0, step_frames: int = 2) -> bool:
    deadline = time.time() + timeout
    while time.time() < deadline:
        if cond_fn():
            return True
        step_both(peers, step_frames)
        time.sleep(0.03)
    return bool(cond_fn())


# =============================================================================
# Real 2-Client Networked Multiplayer E2E Test Suite
# =============================================================================

class TestTwoClientMultiplayerE2E(unittest.TestCase):
    """
    10 isolated networked multiplayer tests running across TWO real headless Chromium WebGL2
    browsers (`PeerA` & `PeerB`, 100% muted) over a local loopback n0 Iroh Relay WebSocket.
    """

    relay: LocalIrohRelayServer
    httpd: _ThreadedHttpServer
    http_port: int
    room_slug: str
    peer_a: MultiplayerBrowserClient
    peer_b: MultiplayerBrowserClient
    peer_a_node_id: str
    peer_b_node_id: str

    @classmethod
    def setUpClass(cls):
        cls.room_slug = "e2e-multiplayer-loopback"
        cls.relay = LocalIrohRelayServer()

        handler = lambda *a, **kw: QuietHandler(*a, directory=WEB_SITE_DIR, **kw)
        cls.httpd = _ThreadedHttpServer(("127.0.0.1", 0), handler)
        cls.http_port = cls.httpd.server_address[1]
        cls._http_thread = threading.Thread(target=cls.httpd.serve_forever, daemon=True)
        cls._http_thread.start()

        cls.peer_a = None
        cls.peer_b = None
        try:
            # Launch Peer A first on the local loopback relay (placeholder zero host -> zero external pkarr)
            cls.peer_a = MultiplayerBrowserClient(
                name="PeerA",
                http_port=cls.http_port,
                relay_ws_url=cls.relay.ws_url,
                room_slug=cls.room_slug,
                join_host_hex=PLACEHOLDER_ZERO_HOST_HEX,
            )
            ok_a = wait_until(
                lambda: bool(cls.peer_a.hud().get("relayConnected") and len(cls.peer_a.hud().get("myNodeId", "")) == 64),
                [cls.peer_a],
                timeout=15.0,
            )
            if not ok_a:
                raise RuntimeError(f"PeerA failed to authenticate with loopback relay: hud={cls.peer_a.hud()}")
            cls.peer_a_node_id = cls.peer_a.hud()["myNodeId"]

            # Launch Peer B joining Peer A's live NodeId over the SAME local loopback relay!
            cls.peer_b = MultiplayerBrowserClient(
                name="PeerB",
                http_port=cls.http_port,
                relay_ws_url=cls.relay.ws_url,
                room_slug=cls.room_slug,
                join_host_hex=cls.peer_a_node_id,
            )
            ok_b = wait_until(
                lambda: bool(cls.peer_b.hud().get("relayConnected") and len(cls.peer_b.hud().get("myNodeId", "")) == 64),
                [cls.peer_a, cls.peer_b],
                timeout=15.0,
            )
            if not ok_b:
                raise RuntimeError(f"PeerB failed to authenticate with loopback relay: hud={cls.peer_b.hud()}")
            cls.peer_b_node_id = cls.peer_b.hud()["myNodeId"]
        except Exception:
            if cls.peer_b is not None:
                cls.peer_b.close()
            if cls.peer_a is not None:
                cls.peer_a.close()
            cls.httpd.shutdown()
            cls.httpd.server_close()
            cls.relay.close()
            raise

    @classmethod
    def tearDownClass(cls):
        if cls.peer_b is not None:
            cls.peer_b.close()
        if cls.peer_a is not None:
            cls.peer_a.close()
        cls.httpd.shutdown()
        cls.httpd.server_close()
        cls.relay.close()

    def setUp(self):
        if not self.peer_a.closed:
            self.peer_a.close_ui()
        if not self.peer_b.closed:
            self.peer_b.close_ui()

    def _reconnect_clean_room(self, room_slug: str):
        """Navigate warm PeerA and PeerB into a clean room with fresh NexusDb state."""
        cls = type(self)
        cls.room_slug = room_slug
        self.peer_a.navigate_room(room_slug, PLACEHOLDER_ZERO_HOST_HEX)
        ok_a = wait_until(
            lambda: bool(self.peer_a.hud().get("relayConnected") and len(self.peer_a.hud().get("myNodeId", "")) == 64),
            [self.peer_a],
            timeout=15.0,
        )
        self.assertTrue(ok_a, f"PeerA failed to reconnect in {room_slug}")
        cls.peer_a_node_id = self.peer_a.hud()["myNodeId"]

        self.peer_b.navigate_room(room_slug, cls.peer_a_node_id)
        ok_b = wait_until(
            lambda: (
                self.peer_a.hud().get("livePeers", 0) >= 1
                and self.peer_b.hud().get("livePeers", 0) >= 1
                and len(self.peer_b.hud().get("myNodeId", "")) == 64
            ),
            [self.peer_a, self.peer_b],
            timeout=15.0,
        )
        self.assertTrue(ok_b, f"PeerB failed to reconnect in {room_slug}")
        cls.peer_b_node_id = self.peer_b.hud()["myNodeId"]
        step_both([self.peer_a, self.peer_b], 6)

    def _assert_zero_errors(self, clients: list[MultiplayerBrowserClient] | None = None):
        targets = clients if clients is not None else [c for c in (self.peer_a, self.peer_b) if not c.closed]
        for c in targets:
            c._drain_events()
            self.assertEqual(c.console_errors, [], f"[{c.name}] JS console errors: {c.console_errors}")
            self.assertEqual(c.page_errors, [], f"[{c.name}] Uncaught page errors: {c.page_errors}")
            self.assertEqual(c.http_errors, [], f"[{c.name}] Local HTTP errors: {c.http_errors}")

    # -------------------------------------------------------------------------
    # 1. Relay Connect & Mutual Avatar Visibility
    # -------------------------------------------------------------------------
    def test_01_relay_connect_and_mutual_avatar_visibility(self):
        peers = [self.peer_a, self.peer_b]
        connected = wait_until(
            lambda: (
                self.peer_a.hud().get("relayConnected")
                and self.peer_b.hud().get("relayConnected")
                and self.peer_a.hud().get("gossipPeers", 0) >= 1
                and self.peer_b.hud().get("gossipPeers", 0) >= 1
                and self.peer_a.hud().get("livePeers", 0) >= 1
                and self.peer_b.hud().get("livePeers", 0) >= 1
            ),
            peers,
            timeout=15.0,
        )
        self.assertTrue(
            connected,
            f"Peers did not mutually see each other: A={self.peer_a.hud()} B={self.peer_b.hud()}",
        )

        hud_a = self.peer_a.hud()
        hud_b = self.peer_b.hud()
        st_a = self.peer_a.nexus_state()
        st_b = self.peer_b.nexus_state()

        self.assertNotEqual(self.peer_a_node_id, self.peer_b_node_id, "Peer A and Peer B must have distinct NodeIds")
        self.assertEqual(set(self.relay.connected_node_ids()), {self.peer_a_node_id, self.peer_b_node_id})

        self.assertTrue(st_a["relayConnected"] and st_b["relayConnected"])
        self.assertGreaterEqual(st_a["livePeers"], 1, "PeerA remoteCount must be >= 1")
        self.assertGreaterEqual(st_b["livePeers"], 1, "PeerB remoteCount must be >= 1")
        self.assertGreaterEqual(len(hud_a.get("livePeerPos", [])), 1)
        self.assertGreaterEqual(len(hud_b.get("livePeerPos", [])), 1)
        self.assertTrue(vec_finite(hud_a["livePeerPos"][0][:3]))
        self.assertTrue(vec_finite(hud_b["livePeerPos"][0][:3]))
        self._assert_zero_errors()

    # -------------------------------------------------------------------------
    # 2. Real-Time Pose & Movement Replication (InterpRing)
    # -------------------------------------------------------------------------
    def test_02_realtime_pose_and_movement_replication(self):
        peers = [self.peer_a, self.peer_b]
        # Start Peer A at a clean open spot so walking forward has zero obstacles
        self.peer_a.teleport(0.0, 0.2, 2.0, 0.0, 0.0, 0.0)
        self.peer_b.teleport(2.5, 0.2, 2.0, 1.57, 0.0, 1.57)
        step_both(peers, 10)

        # Wait until Peer B's InterpRing converges near Peer A's initial position
        settled_init = wait_until(
            lambda: (
                len(self.peer_b.hud().get("livePeerPos", [])) >= 1
                and vec_dist(self.peer_b.hud()["livePeerPos"][0][:3], self.peer_a.state()["charPos"]) < 1.0
            ),
            peers,
            timeout=8.0,
        )
        self.assertTrue(
            settled_init,
            f"PeerB initial remote avatar did not settle near PeerA: "
            f"A={self.peer_a.state()['charPos']} B_remote={self.peer_b.hud().get('livePeerPos')}",
        )

        pos_a0 = self.peer_a.state()["charPos"]
        yaw_a0 = self.peer_a.state()["avatarYaw"]
        remote_b0 = self.peer_b.hud()["livePeerPos"][0]
        pose_seq0 = self.relay.packet_count()

        # Walk Peer A forward (`W`) and turn (`Q`) while Peer B renders frames concurrently
        for _ in range(10):
            self.peer_a.step(3, keys=KEY_W)
            self.peer_b.step(3)
        for _ in range(5):
            self.peer_a.step(3, keys=KEY_ROT_LEFT)
            self.peer_b.step(3)

        pos_a1 = self.peer_a.state()["charPos"]
        yaw_a1 = self.peer_a.state()["avatarYaw"]
        self.assertGreater(vec_dist(pos_a0, pos_a1), 0.8, f"PeerA did not walk forward: {pos_a0} -> {pos_a1}")
        self.assertGreater(abs(yaw_a1 - yaw_a0), 0.1, f"PeerA did not rotate: {yaw_a0} -> {yaw_a1}")

        # Wait for Peer B's InterpRing to smoothly track Peer A's new position
        replicated = wait_until(
            lambda: (
                len(self.peer_b.hud().get("livePeerPos", [])) >= 1
                and vec_dist(self.peer_b.hud()["livePeerPos"][0][:3], remote_b0[:3]) > 0.5
                and vec_dist(self.peer_b.hud()["livePeerPos"][0][:3], pos_a1) < 1.2
            ),
            peers,
            timeout=8.0,
        )
        remote_b1 = self.peer_b.hud()["livePeerPos"][0]
        self.assertTrue(
            replicated,
            f"PeerB remote avatar failed to replicate PeerA movement: "
            f"A {pos_a0}->{pos_a1}, B_remote {remote_b0[:3]}->{remote_b1[:3]}",
        )
        self.assertTrue(vec_finite(remote_b1[:3]))
        pose_pkts = self.relay.get_nx_packets(NX_MSG_POSE, since_idx=pose_seq0, src_hex=self.peer_a_node_id)
        self.assertGreaterEqual(len(pose_pkts), 3, "Expected live NX_MSG_POSE stream over relay")
        self._assert_zero_errors()

    # -------------------------------------------------------------------------
    # 3. Physics Prop Grab, Carry, Throw & Ownership Handoff
    # -------------------------------------------------------------------------
    def test_03_physics_prop_grab_carry_throw_and_handoff(self):
        peers = [self.peer_a, self.peer_b]
        # Place Peer A in first-person looking straight down -Z on flat plaza, Peer B nearby facing same spot
        self.peer_a.teleport(0.0, 0.2, 4.0, 0.0, -0.10, 0.0)
        self.peer_b.teleport(0.0, 0.2, -0.4, math.pi, -0.10, math.pi)
        self.peer_a.key("1")  # Grab tool
        self.peer_b.key("1")  # Grab tool
        step_both(peers, 6)

        pre_props_a = self.peer_a.state()["props"]
        pre_props_b = self.peer_b.state()["props"]
        pre_reconcile_b = (
            self.peer_b.db_stats().get("smooth_reconcile", 0)
            + self.peer_b.db_stats().get("fast_path", 0)
        )
        pkt_mark = self.relay.packet_count()

        # Peer A spawns a SignedCrate directly in front of itself (`P`)
        self.peer_a.key("p")
        spawn_synced = wait_until(
            lambda: self.peer_a.state()["props"] > pre_props_a and self.peer_b.state()["props"] > pre_props_b,
            peers,
            timeout=8.0,
        )
        self.assertTrue(
            spawn_synced,
            f"Spawned prop did not replicate: A {pre_props_a}->{self.peer_a.state()['props']}, "
            f"B {pre_props_b}->{self.peer_b.state()['props']}",
        )

        # Wait briefly for prop to appear in front of Peer A, then aim Peer A directly at it and grab
        step_both(peers, 6)
        prop_recs = collect_prop_records(self.relay, pkt_mark, src_hex=self.peer_a_node_id)
        if prop_recs:
            px, py, pz = prop_recs[-1]["pos"]
            self.peer_a.teleport(px, max(0.2, py - 1.3), pz + 2.2, 0.0, -0.05, 0.0)
            step_both(peers, 4)

        # Peer A grabs the prop via LMB click (try slight pitch sweep if crate settled slightly lower)
        grabbed_a = False
        for pitch in (-0.05, -0.18, -0.32, 0.05):
            if self.peer_a.state()["grabbedBody"] >= 0:
                grabbed_a = True
                break
            cp = self.peer_a.state()["charPos"]
            self.peer_a.teleport(cp[0], cp[1], cp[2], 0.0, pitch, 0.0)
            self.peer_a.step(2)
            self.peer_a.click(0.5, 0.5, btn=0)
            self.peer_a.step(3)
            if self.peer_a.state()["grabbedBody"] >= 0:
                grabbed_a = True
                break
        self.assertTrue(
            grabbed_a,
            f"PeerA failed to grab spawned prop: status={self.peer_a.state()['statusMsg']!r}",
        )

        # Peer A carries the prop by walking + turning -> prop moves live over relay to Peer B
        carry_mark = self.relay.packet_count()
        for _ in range(8):
            self.peer_a.step(3, keys=KEY_W | KEY_ROT_LEFT)
            self.peer_b.step(3)

        held_pkts = collect_prop_records(self.relay, carry_mark, src_hex=self.peer_a_node_id, held_only=True)
        self.assertGreaterEqual(len(held_pkts), 2, "Expected live held prop state/batch stream while carrying prop")
        moved_dist = vec_dist(held_pkts[0]["pos"], held_pkts[-1]["pos"])
        self.assertGreater(moved_dist, 0.25, f"Carried prop position did not move on wire: {moved_dist}")
        self.assertTrue(vec_finite(held_pkts[-1]["pos"]))

        post_reconcile_b = (
            self.peer_b.db_stats().get("smooth_reconcile", 0)
            + self.peer_b.db_stats().get("fast_path", 0)
        )
        self.assertGreater(
            post_reconcile_b,
            pre_reconcile_b,
            f"PeerB did not reconcile carried prop packets: {pre_reconcile_b} -> {post_reconcile_b}",
        )

        # Now Peer B aims straight at the carried prop's exact live world position and steals ownership!
        live_prop_pos = held_pkts[-1]["pos"]
        pre_steals_a = self.peer_a.db_stats().get("owner_steals", 0)
        px, py, pz = live_prop_pos
        eye_y = max(0.2, py - 1.35)
        grabbed_b = False
        for dy_pitch in (0.0, -0.15, 0.15, -0.30, 0.30):
            latest = collect_prop_records(self.relay, carry_mark, src_hex=self.peer_a_node_id, held_only=True)
            if latest:
                px, py, pz = latest[-1]["pos"]
                eye_y = max(0.2, py - 1.35)
            self.peer_b.teleport(px, eye_y, pz + 2.0, 0.0, dy_pitch, 0.0)
            step_both(peers, 3)
            self.peer_b.click(0.5, 0.5, btn=0)
            step_both(peers, 4)
            if self.peer_b.state()["grabbedBody"] >= 0:
                grabbed_b = True
                break

        self.assertTrue(
            grabbed_b,
            f"PeerB failed to grab/steal prop at {live_prop_pos}: status={self.peer_b.state()['statusMsg']!r}",
        )

        # Verify clean ownership handoff: Peer A releases local grab without NaN or teleport errors!
        handoff_ok = wait_until(
            lambda: self.peer_a.state()["grabbedBody"] == -1,
            peers,
            timeout=8.0,
        )
        self.assertTrue(
            handoff_ok,
            f"PeerA did not release grabbed prop after PeerB steal: grabbed={self.peer_a.state()['grabbedBody']}",
        )
        self.assertTrue(
            self.peer_a.db_stats().get("owner_steals", 0) > pre_steals_a
            or "Peer took" in self.peer_a.state()["statusMsg"],
            f"Expected ownership steal telemetry on PeerA: db={self.peer_a.db_stats()} status={self.peer_a.state()['statusMsg']!r}",
        )

        # Peer B throws/releases the prop cleanly
        self.peer_b.click(0.5, 0.5, btn=0)
        step_both(peers, 6)
        self.assertEqual(self.peer_b.state()["grabbedBody"], -1)
        self.assertTrue(vec_finite(self.peer_a.state()["charPos"]))
        self.assertTrue(vec_finite(self.peer_b.state()["charPos"]))
        self._assert_zero_errors()

    # -------------------------------------------------------------------------
    # 4. NexusDb CRDT Edit & BLAKE3 Merkle Root Convergence
    # -------------------------------------------------------------------------
    def test_04_nexusdb_crdt_edit_and_merkle_convergence(self):
        # Enter a clean room so prior physics throw tests do not affect CRDT baseline
        self._reconnect_clean_room("e2e-multiplayer-crdt")
        peers = [self.peer_a, self.peer_b]

        db_a0 = self.peer_a.db_stats()
        db_b0 = self.peer_b.db_stats()
        self.assertEqual(
            db_a0["merkle"],
            db_b0["merkle"],
            f"Initial clean-room Merkle roots must match: A={db_a0} B={db_b0}",
        )
        pre_merkle = db_a0["merkle"]
        pre_rows = db_a0["rows"]
        pre_deltas_b = db_b0["deltas_rx"]
        pkt_mark = self.relay.packet_count()

        # Peer A mutates CRDT rows in NexusDb (ScriptTiles via 3D Script-Graph preset + hot-reload)
        self.peer_a.key("k")
        self.peer_a.step(4)
        h_pre = find_hit(self.peer_a.state(), "sg_preset")
        self.assertIsNotNone(h_pre, "Missing sg_preset button in 3D Script-Graph")
        self.peer_a.click(h_pre["nx"], h_pre["ny"])
        step_both(peers, 6)
        h_rel = find_hit(self.peer_a.state(), "sg_reload")
        self.assertIsNotNone(h_rel, "Missing sg_reload button in 3D Script-Graph")
        self.peer_a.click(h_rel["nx"], h_rel["ny"])
        step_both(peers, 6)
        self.assertFalse(
            self.peer_a.state()["ui"]["graphStatusErr"],
            f"Script reload error on PeerA: {self.peer_a.state()['ui']['graphStatus']}",
        )

        # Wait for NX_MSG_DB_DELTA replication and exact BLAKE3 Merkle root convergence!
        converged = wait_until(
            lambda: (
                self.peer_a.db_stats().get("rows", 0) > pre_rows
                and self.peer_b.db_stats().get("deltas_rx", 0) > pre_deltas_b
                and self.peer_a.db_stats().get("merkle", "") != pre_merkle
                and self.peer_a.db_stats().get("merkle", "") == self.peer_b.db_stats().get("merkle", "")
            ),
            peers,
            timeout=12.0,
            step_frames=4,
        )
        db_a = self.peer_a.db_stats()
        db_b = self.peer_b.db_stats()
        self.assertTrue(
            converged,
            f"NexusDb CRDT did not converge to identical Merkle root: "
            f"pre={pre_merkle} A={db_a} B={db_b}",
        )
        self.assertEqual(db_a["merkle"], db_b["merkle"])
        self.assertEqual(db_a["rows"], db_b["rows"])
        self.assertNotEqual(db_a["merkle"], pre_merkle)
        self.assertGreater(db_b["deltas_rx"], pre_deltas_b)

        # Confirm 1-RTT BLAKE3 Merkle anti-entropy reports a zero-diff match on both peers!
        pre_matches_a = db_a["merkle_matches"]
        self.peer_a.dial_host(self.peer_b_node_id)
        self.peer_b.dial_host(self.peer_a_node_id)
        merkle_matched = wait_until(
            lambda: self.peer_a.db_stats().get("merkle_matches", 0) > pre_matches_a,
            peers,
            timeout=8.0,
        )
        self.assertTrue(merkle_matched, f"Expected merkle_matches increment on PeerA: {self.peer_a.db_stats()}")
        delta_pkts = self.relay.get_nx_packets(NX_MSG_DB_DELTA, since_idx=pkt_mark)
        self.assertGreaterEqual(len(delta_pkts), 1, "Expected NX_MSG_DB_DELTA over relay")
        self.peer_a.close_ui()
        self._assert_zero_errors()

    # -------------------------------------------------------------------------
    # 5. Late-Join 1-RTT BLAKE3 Merkle Anti-Entropy Catch-Up
    # -------------------------------------------------------------------------
    def test_05_late_join_merkle_anti_entropy_catchup(self):
        cls = type(self)
        # Park Peer B offline on `about:blank` while Peer A starts fresh alone in a new room
        self.peer_b.cdp.call("Page.navigate", {"url": "about:blank"})
        time.sleep(0.3)

        late_room = "e2e-multiplayer-latejoin"
        cls.room_slug = late_room
        self.peer_a.navigate_room(late_room, PLACEHOLDER_ZERO_HOST_HEX)
        ok_a = wait_until(
            lambda: bool(self.peer_a.hud().get("relayConnected") and len(self.peer_a.hud().get("myNodeId", "")) == 64),
            [self.peer_a],
            timeout=15.0,
        )
        self.assertTrue(ok_a, f"PeerA failed to connect in {late_room}")
        cls.peer_a_node_id = self.peer_a.hud()["myNodeId"]
        self.assertEqual(self.peer_a.hud().get("livePeers", 0), 0, "PeerA must be alone before PeerB late-joins")

        # Peer A mutates world state BEFORE Peer B joins:
        #   1) Mutates NexusDb `ScriptTiles` CRDT (9 new rows / 54 CRDT cells — caught up ONLY via 1-RTT Merkle diff!)
        #   2) Toggles Home World Mirror (`L` — caught up via NX_MSG_STATE_SYNC!)
        pre_merkle_a = self.peer_a.db_stats().get("merkle", "")
        pre_rows_a = self.peer_a.db_stats().get("rows", 0)
        pre_mirror_a = self.peer_a.state()["mirror"]

        self.peer_a.key("k")
        self.peer_a.step(4)
        h_pre = find_hit(self.peer_a.state(), "sg_preset")
        self.assertIsNotNone(h_pre, "Missing sg_preset button")
        self.peer_a.click(h_pre["nx"], h_pre["ny"])
        self.peer_a.step(4)
        h_rel = find_hit(self.peer_a.state(), "sg_reload")
        self.assertIsNotNone(h_rel, "Missing sg_reload button")
        self.peer_a.click(h_rel["nx"], h_rel["ny"])
        self.peer_a.step(4)
        self.peer_a.close_ui()

        self.peer_a.key("l")
        self.peer_a.step(3)
        self.assertNotEqual(self.peer_a.state()["mirror"], pre_mirror_a, "Mirror toggle did not flip on PeerA")

        target_merkle = self.peer_a.db_stats()["merkle"]
        target_rows = self.peer_a.db_stats()["rows"]
        target_mirror = self.peer_a.state()["mirror"]
        self.assertGreater(target_rows, pre_rows_a, "PeerA pre-join CRDT mutation must add rows")
        self.assertNotEqual(target_merkle, pre_merkle_a, "PeerA pre-join CRDT mutation must change Merkle root")
        pkt_mark = self.relay.packet_count()

        # Now late-joining Peer B enters the room and catches up via 1-RTT BLAKE3 Merkle diff!
        self.peer_b.navigate_room(late_room, cls.peer_a_node_id)
        peers = [self.peer_a, self.peer_b]
        ok_b = wait_until(
            lambda: bool(self.peer_b.hud().get("relayConnected") and len(self.peer_b.hud().get("myNodeId", "")) == 64),
            peers,
            timeout=15.0,
        )
        self.assertTrue(ok_b, f"Late-joining PeerB failed to connect: hud={self.peer_b.hud()}")
        cls.peer_b_node_id = self.peer_b.hud()["myNodeId"]

        # Complete mutual Hello so Peer B sends its Merkle digest and Peer A replies with 1-RTT CRDT diff!
        self.peer_a.dial_host(cls.peer_b_node_id)
        self.peer_b.dial_host(cls.peer_a_node_id)
        step_both(peers, 6)

        caught_up = wait_until(
            lambda: (
                self.peer_b.state()["mirror"] == target_mirror
                and self.peer_b.db_stats().get("rows", 0) >= target_rows
                and self.peer_b.db_stats().get("rows", 0) == self.peer_a.db_stats().get("rows", 0)
                and self.peer_b.db_stats().get("deltas_rx", 0) > 0
                and self.peer_b.db_stats().get("merkle", "") == target_merkle
            ),
            peers,
            timeout=15.0,
            step_frames=4,
        )
        db_a = self.peer_a.db_stats()
        db_b = self.peer_b.db_stats()
        self.assertTrue(
            caught_up,
            f"Late-joining PeerB did not converge via 1-RTT Merkle anti-entropy: "
            f"mirror A={target_mirror} B={self.peer_b.state()['mirror']} "
            f"dbA={db_a} dbB={db_b} target_merkle={target_merkle}",
        )
        self.assertEqual(db_b["merkle"], db_a["merkle"])
        self.assertEqual(db_b["rows"], db_a["rows"])
        self.assertGreater(db_b["deltas_rx"], 0)
        self.assertGreater(db_a["merkle_mismatches"] + db_b["merkle_mismatches"], 0)
        merkle_pkts = self.relay.get_nx_packets(NX_MSG_DB_MERKLE, since_idx=pkt_mark)
        self.assertGreaterEqual(len(merkle_pkts), 1, "Expected NX_MSG_DB_MERKLE 1-RTT digest over relay")
        self._assert_zero_errors()

    # -------------------------------------------------------------------------
    # 6. Kleppmann MoveTree Reparent Sync + Cycle Protection
    # -------------------------------------------------------------------------
    def test_06_movetree_reparent_sync(self):
        peers = [self.peer_a, self.peer_b]
        # Pick two independent built-in slots present on both Peer A and Peer B
        insp_a = self.peer_a.inspector()
        insp_b = self.peer_b.inspector()
        slots_a = {s["id"]: s["name"] for s in insp_a.get("slots", [])}
        slots_b = {s["id"]: s["name"] for s in insp_b.get("slots", [])}
        common_ids = sorted(set(slots_a.keys()) & set(slots_b.keys()))
        self.assertGreaterEqual(len(common_ids), 2, f"Need >=2 shared slots: A={slots_a} B={slots_b}")

        parent_id = common_ids[0]
        child_id = common_ids[1]
        pre_moves_b = self.peer_b.db_stats().get("moves_rx", 0)
        pkt_mark = self.relay.packet_count()

        # Peer A reparents `child_id` under `parent_id`
        ok_rep = self.peer_a.reparent(child_id, parent_id)
        self.assertTrue(ok_rep, f"PeerA reparent({child_id} -> {parent_id}) failed")
        self.assertEqual(self.peer_a.slot_components(child_id).get("parent"), parent_id)

        # Wait for Peer B to receive NX_MSG_DB_MOVE + NX_MSG_DM_OP and reflect the new hierarchy
        synced = wait_until(
            lambda: (
                self.peer_b.db_stats().get("moves_rx", 0) > pre_moves_b
                and self.peer_b.slot_components(child_id).get("parent") == parent_id
            ),
            peers,
            timeout=10.0,
        )
        self.assertTrue(
            synced,
            f"MoveTree reparent did not sync to PeerB: "
            f"moves_rx={self.peer_b.db_stats().get('moves_rx')} "
            f"B_comp={self.peer_b.slot_components(child_id)}",
        )
        move_pkts = self.relay.get_nx_packets(NX_MSG_DB_MOVE, since_idx=pkt_mark, src_hex=self.peer_a_node_id)
        self.assertGreaterEqual(len(move_pkts), 1, "Expected NX_MSG_DB_MOVE packet over relay")

        # Cycle protection: reparenting parent under its own child MUST be rejected on BOTH peers!
        self.assertFalse(self.peer_a.reparent(parent_id, child_id), "PeerA must reject cyclic reparent")
        self.assertFalse(self.peer_b.reparent(parent_id, child_id), "PeerB must reject cyclic reparent")
        self.assertEqual(self.peer_b.slot_components(child_id).get("parent"), parent_id)
        self._assert_zero_errors()

    # -------------------------------------------------------------------------
    # 7. World 3D Quick-Chat Broadcast
    # -------------------------------------------------------------------------
    def test_07_world_chat_broadcast(self):
        peers = [self.peer_a, self.peer_b]
        pre_chat_b = self.peer_b.state()["chatCount"]
        pkt_mark = self.relay.packet_count()
        msg_text = "Hello PeerB from 3D QuickChat!"

        # Peer A opens 3D Quick-Chat with real `Enter` key, types message, sends with `Enter`
        self.peer_a.key("enter")
        self.peer_a.step(3)
        self.assertTrue(self.peer_a.state()["ui"]["chatOpen"], "Enter must open 3D Quick-Chat on PeerA")
        self.peer_a.key("a", ctrl=True)
        self.peer_a.key("backspace")
        self.peer_a.type_text(msg_text)
        self.peer_a.step(2)
        self.peer_a.key("enter")
        step_both(peers, 4)

        received = wait_until(
            lambda: (
                self.peer_b.state()["chatCount"] > pre_chat_b
                and any(msg_text in str(entry.get("text", "")) for entry in self.peer_b.chat_history())
            ),
            peers,
            timeout=10.0,
        )
        self.assertTrue(
            received,
            f"PeerB did not receive Quick-Chat message: count={self.peer_b.state()['chatCount']} "
            f"history={self.peer_b.chat_history()}",
        )
        self.assertIn(msg_text, self.peer_b.state()["lastChat"])
        chat_pkts = self.relay.get_nx_packets(NX_MSG_CHAT, since_idx=pkt_mark, src_hex=self.peer_a_node_id)
        self.assertGreaterEqual(len(chat_pkts), 1, "Expected NX_MSG_CHAT packet over relay")
        self._assert_zero_errors()

    # -------------------------------------------------------------------------
    # 8. Multiplayer 3D Laser Pointer & 3D Script-Graph Tile Sync
    # -------------------------------------------------------------------------
    def test_08_multiplayer_3d_laser_and_script_tile_sync(self):
        peers = [self.peer_a, self.peer_b]
        pkt_mark = self.relay.packet_count()
        pre_deltas_b = self.peer_b.db_stats().get("deltas_rx", 0)

        # 1) Select a built-in script slot on Peer A & open 3D Script-Graph (`K`)
        insp_a = self.peer_a.inspector()
        script_slots = [s["id"] for s in insp_a.get("slots", []) if s.get("script")]
        self.assertGreaterEqual(len(script_slots), 1, f"Expected >=1 built-in script slot: {insp_a}")
        target_slot = script_slots[0]
        self.peer_a.select_slot(target_slot)
        self.peer_b.select_slot(target_slot)
        step_both(peers, 2)

        self.peer_a.key("k")
        self.peer_a.step(4)
        st_a = self.peer_a.state()
        self.assertTrue(st_a["ui"]["graphOpen"], "K must open 3D Script-Graph on PeerA")
        h_tile = find_hit(st_a, "focus_tile:", prefix=True)
        self.assertIsNotNone(h_tile, "Expected a focus_tile hit on PeerA 3D Script-Graph")

        # Hover mouse over the 3D tile to activate the 3D hand->panel laser beam and pump >= 150ms
        for _ in range(8):
            self.peer_a.mouse_move(h_tile["nx"], h_tile["ny"])
            step_both(peers, 3)

        laser_received = wait_until(
            lambda: len(self.relay.get_nx_packets(NX_MSG_LASER_BEAM, since_idx=pkt_mark, src_hex=self.peer_a_node_id)) >= 1,
            peers,
            timeout=8.0,
        )
        self.assertTrue(laser_received, "Expected NX_MSG_LASER_BEAM packets from PeerA to PeerB")
        laser_pkts = self.relay.get_nx_packets(NX_MSG_LASER_BEAM, since_idx=pkt_mark, src_hex=self.peer_a_node_id)
        self.assertEqual(laser_pkts[-1]["dst"], self.peer_b_node_id)
        self.assertEqual(laser_pkts[-1]["payload"][3], 1, "Laser packet must report active=1")

        # 2) Peer A applies compact `InteractiveLamp` preset & hot-reloads in 3D Script-Graph -> syncs to Peer B!
        self.peer_a.close_ui()
        self.peer_a.key("tab")
        self.peer_a.step(3)
        if self.peer_a.state()["ui"]["dashTab"] != "inspector":
            h_ins = find_hit(self.peer_a.state(), "dash_tab:inspector")
            self.assertIsNotNone(h_ins, "Missing dash_tab:inspector hit")
            self.peer_a.click(h_ins["nx"], h_ins["ny"])
            self.peer_a.step(2)
        h_lamp = find_hit(self.peer_a.state(), "script_preset:InteractiveLamp")
        self.assertIsNotNone(h_lamp, "Missing script_preset:InteractiveLamp button on Inspector")
        self.peer_a.click(h_lamp["nx"], h_lamp["ny"])
        step_both(peers, 6)

        h_reload = find_hit(self.peer_a.state(), "sg_reload")
        self.assertIsNotNone(h_reload, "Missing sg_reload button in 3D Script-Graph")
        self.peer_a.click(h_reload["nx"], h_reload["ny"])
        step_both(peers, 6)
        self.assertFalse(
            self.peer_a.state()["ui"]["graphStatusErr"],
            f"Script reload error on PeerA: {self.peer_a.state()['ui']['graphStatus']}",
        )

        sg_a = self.peer_a.script_graph()
        synced_slot_id = sg_a["slotId"]
        expected_tile0 = sg_a["graph"]["tiles"][0]["source"]
        self.peer_b.select_slot(synced_slot_id)
        step_both(peers, 4)

        script_synced = wait_until(
            lambda: (
                len(self.relay.get_nx_packets(NX_MSG_SCRIPT_SYNC, since_idx=pkt_mark, src_hex=self.peer_a_node_id)) >= 1
                and len(self.relay.get_nx_packets(NX_MSG_DB_DELTA, since_idx=pkt_mark, src_hex=self.peer_a_node_id)) >= 1
                and any(
                    t.get("source") == expected_tile0
                    for t in self.peer_b.script_graph().get("graph", {}).get("tiles", [])
                )
            ),
            peers,
            timeout=10.0,
        )
        self.assertTrue(
            script_synced,
            f"Script tile edit did not sync to PeerB: "
            f"pkts={len(self.relay.get_nx_packets(NX_MSG_SCRIPT_SYNC, since_idx=pkt_mark))} "
            f"deltas_b={self.peer_b.db_stats().get('deltas_rx')} "
            f"slot={synced_slot_id} expected={expected_tile0!r} graph_b={self.peer_b.script_graph()}",
        )
        self.peer_a.close_ui()
        self._assert_zero_errors()

    # -------------------------------------------------------------------------
    # 9. Live `#[gpu]` Shader Replication (`PortalVortex`)
    # -------------------------------------------------------------------------
    def test_09_live_gpu_shader_replication(self):
        peers = [self.peer_a, self.peer_b]
        pkt_mark = self.relay.packet_count()
        pre_remote_shaders_b = len(self.peer_b.remote_shaders())

        # Peer A opens 3D Dash -> Inspector and clicks the `PortalVortex` live #[gpu] shader preset!
        self.peer_a.key("tab")
        self.peer_a.step(3)
        st_a = self.peer_a.state()
        self.assertTrue(st_a["ui"]["dashOpen"], "Tab must open 3D Dash on PeerA")
        if st_a["ui"]["dashTab"] != "inspector":
            h_ins = find_hit(st_a, "dash_tab:inspector")
            self.assertIsNotNone(h_ins, "Missing dash_tab:inspector hit")
            self.peer_a.click(h_ins["nx"], h_ins["ny"])
            self.peer_a.step(2)

        h_vortex = find_hit(self.peer_a.state(), "shader_preset:PortalVortex")
        self.assertIsNotNone(h_vortex, "Missing shader_preset:PortalVortex button on Inspector")
        self.peer_a.click(h_vortex["nx"], h_vortex["ny"])
        step_both(peers, 6)

        # Wait for Peer B to receive NX_OP_SHADER_APPLY, compile WGSL/GLSL, and apply on WebGL2 GPU!
        shader_replicated = wait_until(
            lambda: (
                len(
                    self.relay.get_nx_packets(
                        NX_MSG_WORLD_OP,
                        since_idx=pkt_mark,
                        src_hex=self.peer_a_node_id,
                        sub_op=NX_OP_SHADER_APPLY,
                    )
                )
                >= 1
                and len(self.peer_b.remote_shaders()) > pre_remote_shaders_b
            ),
            peers,
            timeout=10.0,
        )
        self.assertTrue(
            shader_replicated,
            f"PortalVortex #[gpu] shader did not replicate to PeerB: "
            f"pkts={len(self.relay.get_nx_packets(NX_MSG_WORLD_OP, since_idx=pkt_mark, sub_op=NX_OP_SHADER_APPLY))} "
            f"remote_shaders_b={self.peer_b.remote_shaders()} "
            f"status_b={self.peer_b.state()['statusMsg']!r}",
        )
        applied = self.peer_b.remote_shaders()[-1]
        self.assertTrue(applied.get("ok"), f"PeerB remote shader compile failed: {applied}")
        self.assertGreater(len(applied.get("glsl", "")), 20, "PeerB compiled GLSL body must be non-empty")
        self.assertEqual(self.peer_b.state()["statusMsg"], "Compiled live #[gpu] shader!")
        # Render several frames on Peer B with the live replicated WebGL2 shader bound (0 GL/console errors!)
        self.peer_b.step(8)
        self.peer_a.close_ui()
        self._assert_zero_errors()

    # -------------------------------------------------------------------------
    # 10. Peer Disconnect -> `EndpointGone` Delivery & Remote Avatar Cleanup
    # -------------------------------------------------------------------------
    def test_10_peer_disconnect_endpoint_gone_cleanup(self):
        # Verify Peer A currently sees Peer B before disconnect
        self.assertGreaterEqual(self.peer_a.hud().get("livePeers", 0), 1)
        self.assertGreaterEqual(self.peer_a.hud().get("gossipPeers", 0), 1)

        # Capture Peer B error lists before closing it cleanly
        self._assert_zero_errors([self.peer_a, self.peer_b])

        # Disconnect Peer B! Loopback relay immediately delivers `EndpointGone(peerB)` to Peer A.
        self.peer_b.close()

        cleaned_up = wait_until(
            lambda: (
                self.peer_a.hud().get("livePeers", -1) == 0
                and self.peer_a.hud().get("gossipPeers", -1) == 0
                and self.peer_a.nexus_state().get("livePeers", -1) == 0
            ),
            [self.peer_a],
            timeout=10.0,
        )
        self.assertTrue(
            cleaned_up,
            f"PeerA did not clean up departed PeerB after EndpointGone: "
            f"hud={self.peer_a.hud()} state={self.peer_a.nexus_state()}",
        )

        gone_events = self.relay.get_endpoint_gone_events()
        self.assertIn(
            (self.peer_a_node_id, self.peer_b_node_id),
            gone_events,
            f"Relay did not record EndpointGone(PeerB) -> PeerA: {gone_events}",
        )
        # Step several more frames on Peer A to verify zero post-disconnect errors or dangling remote avatars
        self.peer_a.step(10)
        self.assertEqual(self.peer_a.hud().get("livePeers", -1), 0)
        self.assertEqual(self.peer_a.nexus_state().get("livePeers", -1), 0)
        self._assert_zero_errors([self.peer_a])


if __name__ == "__main__":
    unittest.main(verbosity=2)
