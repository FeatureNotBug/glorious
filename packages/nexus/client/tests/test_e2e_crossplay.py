#!/usr/bin/env python3
"""
Nexus Real Desktop <-> Web Cross-Play Multiplayer E2E Unit Test Suite (Pure Python Stdlib).

Launches:
  1. ONE real Native GPU Desktop client (`nexus-desktop-gl`, x86_64 OpenGL 3.3 Core,
     100% hidden & muted via `NEXUS_HIDDEN=1 SDL_AUDIODRIVER=dummy NEXUS_MUTE=1 --mute`,
     isolated temp `NEXUS_DATA_DIR`, driven over `NEXUS_DRIVE_STDIN=1` + local MCP)
  2. ONE real Headless Chromium WebGL2 client (wasm32, 100% muted via `--mute-audio`,
     driven via pure-stdlib CDP)

Both connect simultaneously to the SAME deterministic loopback n0 Iroh Relay v3
WebSocket server (`LocalIrohRelayServer`). Zero external internet traffic, zero pip
packages, 100% deterministic.

Tests:
  1. test_01_desktop_and_web_mutual_discovery_and_avatar_visibility
  2. test_02_bidirectional_pose_and_movement_replication
  3. test_03_crossplay_physics_prop_sync_and_ownership_handoff
  4. test_04_crossplay_nexusdb_crdt_and_merkle_convergence
  5. test_05_crossplay_chat_and_live_gpu_shader_sync
  6. test_06_crossplay_disconnect_endpoint_gone_cleanup

Usage:
  python3 -m unittest -v packages/nexus/client/tests/test_e2e_crossplay.py
"""

import json
import math
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import urllib.request

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
if TESTS_DIR not in sys.path:
    sys.path.insert(0, TESTS_DIR)

from e2e_interactions import (  # noqa: E402
    DEFAULT_DESKTOP_BIN,
    KEY_D,
    KEY_ROT_LEFT,
    KEY_S,
    KEY_W,
    REPO_ROOT,
    WEB_SITE_DIR,
    QuietHandler,
    find_hit,
    vec_dist,
    vec_finite,
)
from test_e2e_multiplayer import (  # noqa: E402
    NX_MSG_CHAT,
    NX_MSG_DB_DELTA,
    NX_MSG_DB_MERKLE,
    NX_MSG_POSE,
    NX_MSG_SIGNED_OP,
    NX_MSG_VOICE_PCM,
    NX_MSG_WORLD_OP,
    NX_OP_SHADER_APPLY,
    NX_OP_SPAWN_PROP,
    LocalIrohRelayServer,
    MultiplayerBrowserClient,
    _ThreadedHttpServer,
    collect_prop_records,
)

DESKTOP_BIN = os.environ.get("NEXUS_DESKTOP_BIN", DEFAULT_DESKTOP_BIN)


# =============================================================================
# Muted Native GPU Desktop Multiplayer Client (`nexus-desktop-gl` + MCP)
# =============================================================================

class MultiplayerDesktopClient:
    """One isolated, 100% muted native OpenGL 3.3 Core Desktop Nexus client."""

    platform = "desktop"
    name = "DesktopGL"

    def __init__(
        self,
        binary: str,
        relay_ws_url: str,
        room_slug: str,
        host_hex: str = "",
        width: int = 1440,
        height: int = 900,
    ):
        self.binary = binary
        self.width = width
        self.height = height
        self.closed = False
        self.mcp_port = 0
        self.gl_errors: list[int] = []
        self.stderr_lines: list[str] = []
        self._rpc_id = 100

        self.data_dir = tempfile.mkdtemp(prefix="nexus-crossplay-data-")
        self.shot_dir = tempfile.mkdtemp(prefix="nexus-crossplay-shot-")

        env = os.environ.copy()
        env["NEXUS_HIDDEN"] = "1"
        env["SDL_AUDIODRIVER"] = "dummy"
        env["NEXUS_MUTE"] = "1"
        env["NEXUS_DATA_DIR"] = self.data_dir
        env["NEXUS_DRIVE_STDIN"] = "1"
        env["NEXUS_DRIVE_DIR"] = self.shot_dir
        env["NEXUS_WIDTH"] = str(width)
        env["NEXUS_HEIGHT"] = str(height)
        env.pop("NEXUS_OFFLINE", None)
        env.pop("NEXUS_PKARR_ENABLE", None)

        argv = [
            binary,
            f"--relay={relay_ws_url}",
            f"--room={room_slug}",
            "--mute",
        ]
        if host_hex:
            argv.append(f"--host={host_hex}")

        self.proc = subprocess.Popen(
            argv,
            cwd=REPO_ROOT,
            env=env,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            bufsize=1,
        )
        self._stderr_thread = threading.Thread(target=self._drain_stderr, daemon=True)
        self._stderr_thread.start()

        deadline = time.time() + 25.0
        while time.time() < deadline:
            line = self.proc.stdout.readline()
            if not line:
                rc = self.proc.poll()
                self.close()
                raise RuntimeError(
                    f"[DesktopGL] exited early (rc={rc}): {''.join(self.stderr_lines)}"
                )
            line = line.strip()
            if line.startswith("READY"):
                for tok in line.split():
                    if tok.startswith("mcp_port="):
                        self.mcp_port = int(tok.split("=", 1)[1])
                break
        else:
            self.close()
            raise RuntimeError("[DesktopGL] Timed out waiting for READY")

    def _drain_stderr(self):
        if self.proc.stderr is None:
            return
        for ln in self.proc.stderr:
            self.stderr_lines.append(ln)

    def _cmd(self, cmd: str, expect_prefix: str = "OK") -> str:
        if self.closed:
            raise RuntimeError(f"[DesktopGL] Attempted `{cmd}` after close")
        self.proc.stdin.write(cmd + "\n")
        self.proc.stdin.flush()
        while True:
            ln = self.proc.stdout.readline()
            if not ln:
                raise RuntimeError(
                    f"[DesktopGL] process died on `{cmd}`: {''.join(self.stderr_lines)}"
                )
            s = ln.strip()
            if s.startswith(expect_prefix) or s.startswith("ERR"):
                if s.startswith("ERR"):
                    raise RuntimeError(f"[DesktopGL] command `{cmd}` returned {s}")
                return s

    def step(self, frames: int = 3, keys: int = 0, dx: float = 0.0, dy: float = 0.0):
        self._cmd(f"STEP {frames} {keys} {dx:.3f} {dy:.3f}")

    def state(self) -> dict:
        s = self._cmd("STATE", "STATE ")
        obj = json.loads(s[6:])
        gerr = int(obj.get("gl_error", 0))
        if gerr != 0:
            self.gl_errors.append(gerr)
        app = obj["app"]
        app["pointerLocked"] = bool(obj.get("pointer_locked", 0))
        app["mcpPort"] = int(obj.get("mcp_port", 0))
        app["glError"] = gerr
        app["customShaders"] = int(obj.get("custom_shaders", 0))
        app["audioMuted"] = bool(obj.get("audio_muted", 0))
        app["instancedDraws"] = int(obj.get("instanced_draws", 0))
        app["instancedInstances"] = int(obj.get("instanced_instances", 0))
        app["voiceRxFrames"] = int(obj.get("voice_rx_frames", 0))
        app["voiceRxLastRms"] = float(obj.get("voice_rx_last_rms", 0.0))
        return app

    def send_voice(self) -> dict:
        s = self._cmd("SEND_VOICE", "VOICE_TX ")
        return json.loads(s[9:])

    def teleport(self, x: float, y: float, z: float, cam_yaw: float, cam_pitch: float, av_yaw: float):
        self._cmd(f"TELEPORT {x:.3f} {y:.3f} {z:.3f} {cam_yaw:.4f} {cam_pitch:.4f} {av_yaw:.4f}")

    def mounted_worlds(self) -> list[dict]:
        s = self._cmd("MOUNTED_WORLDS", "MOUNTED_WORLDS ")
        return json.loads(s[15:])

    def relay_status(self) -> dict:
        s = self._cmd("RELAY_STATUS", "RELAY ")
        return json.loads(s[6:])

    def relay_app(self) -> dict:
        return self.relay_status().get("app", {})

    def relay_dial(self, hex_id: str) -> bool:
        try:
            self._cmd(f"RELAY_DIAL {hex_id}")
            return True
        except RuntimeError:
            return False

    def db_stats(self) -> dict:
        s = self._cmd("DB_STATS", "DB ")
        return json.loads(s[3:])

    def audio_status(self) -> dict:
        s = self._cmd("AUDIO_STATUS", "AUDIO ")
        return json.loads(s[6:])

    def shader_preset(self, name: str) -> dict:
        s = self._cmd(f"SHADER_PRESET {name}", "OK")
        out = {"raw": s, "mat": -1, "progs": 0, "gl_error": 0}
        for tok in s.split()[1:]:
            if "=" in tok:
                k, v = tok.split("=", 1)
                try:
                    out[k] = int(v)
                except ValueError:
                    out[k] = v
        if out["gl_error"] != 0:
            self.gl_errors.append(int(out["gl_error"]))
        return out

    def key(self, name: str, ctrl: bool = False):
        self._cmd(f"KEY {name} {1 if ctrl else 0}")

    def type_text(self, txt: str):
        for ch in txt:
            self._cmd(f"TEXT {ch}")

    def mouse_move(self, nx: float, ny: float, dx: int = 0, dy: int = 0):
        self._cmd(f"MOUSE_MOVE {nx:.5f} {ny:.5f} {dx} {dy}")

    def click(self, nx: float, ny: float, btn: int = 0):
        self._cmd(f"CLICK {btn} {nx:.5f} {ny:.5f}")

    def close_ui(self):
        for _ in range(6):
            st = self.state()
            ui = st["ui"]
            if not (
                st["pointerLocked"]
                or ui["dashOpen"]
                or ui["graphOpen"]
                or ui["radialOpen"]
                or ui["chatOpen"]
                or ui["textFocused"]
            ):
                break
            self.key("escape")
            self.step(2)

    def mcp_call(self, tool_name: str, args: dict | None = None):
        assert self.mcp_port > 0, "Desktop MCP port unavailable"
        self._rpc_id += 1
        body = {
            "jsonrpc": "2.0",
            "id": self._rpc_id,
            "method": "tools/call",
            "params": {"name": tool_name, "arguments": args or {}},
        }
        req = urllib.request.Request(
            f"http://127.0.0.1:{self.mcp_port}/mcp",
            data=json.dumps(body).encode("utf-8"),
            headers={"Content-Type": "application/json"},
            method="POST",
        )
        with urllib.request.urlopen(req, timeout=5) as r:
            resp = json.loads(r.read().decode("utf-8"))
        res = resp.get("result", {})
        txt = res.get("content", [{}])[0].get("text", "")
        is_err = bool(res.get("isError", False))
        return is_err, json.loads(txt) if txt.strip().startswith(("{", "[")) else txt

    def scene_summary(self) -> dict:
        is_err, data = self.mcp_call("nexus_get_scene_summary", {})
        if is_err or not isinstance(data, dict):
            raise RuntimeError(f"[DesktopGL] nexus_get_scene_summary failed: {data!r}")
        return data

    def remote_peers(self) -> list[dict]:
        summary = self.scene_summary()
        return [a for a in summary.get("nearby_avatars", []) if a.get("kind") == "peer"]

    def close(self):
        if self.closed:
            return
        self.closed = True
        try:
            if self.proc.poll() is None:
                self.proc.stdin.write("QUIT\n")
                self.proc.stdin.flush()
        except Exception:
            pass
        try:
            self.proc.wait(timeout=5)
        except Exception:
            try:
                self.proc.kill()
                self.proc.wait(timeout=3)
            except Exception:
                pass
        for pipe in (self.proc.stdin, self.proc.stdout, self.proc.stderr):
            try:
                if pipe is not None:
                    pipe.close()
            except Exception:
                pass
        shutil.rmtree(self.data_dir, ignore_errors=True)
        shutil.rmtree(self.shot_dir, ignore_errors=True)


# =============================================================================
# Cross-Play Stepping & Synchronization Helpers
# =============================================================================

def step_peers(peers: list, frames: int = 3):
    for p in peers:
        if p is not None and not p.closed:
            p.step(frames)


def wait_until(cond_fn, peers: list, timeout: float = 12.0, step_frames: int = 2) -> bool:
    deadline = time.time() + timeout
    while time.time() < deadline:
        if cond_fn():
            return True
        step_peers(peers, step_frames)
        time.sleep(0.03)
    return bool(cond_fn())


# =============================================================================
# Real Native GPU Desktop <-> Headless Chromium WebGL2 Cross-Play Suite
# =============================================================================

class TestDesktopWebCrossplayE2E(unittest.TestCase):
    """
    6 deterministic cross-play multiplayer E2E tests proving live x86_64 Native GPU Desktop
    (`nexus-desktop-gl`) <-> wasm32 Web Browser (`Headless Chromium WebGL2`) interop
    over the SAME loopback n0 Iroh Relay v3 server.
    """

    relay: LocalIrohRelayServer
    httpd: _ThreadedHttpServer
    http_port: int
    room_slug: str
    desktop: MultiplayerDesktopClient
    web: MultiplayerBrowserClient
    desktop_node_id: str
    web_node_id: str

    @classmethod
    def setUpClass(cls):
        if not (os.path.isfile(DESKTOP_BIN) and os.access(DESKTOP_BIN, os.X_OK)):
            raise RuntimeError(f"Desktop binary not found or not executable: {DESKTOP_BIN}")

        cls.room_slug = "e2e-crossplay-loopback"
        cls.relay = LocalIrohRelayServer()

        handler = lambda *a, **kw: QuietHandler(*a, directory=WEB_SITE_DIR, **kw)
        cls.httpd = _ThreadedHttpServer(("127.0.0.1", 0), handler)
        cls.http_port = cls.httpd.server_address[1]
        cls._http_thread = threading.Thread(target=cls.httpd.serve_forever, daemon=True)
        cls._http_thread.start()

        cls.desktop = None
        cls.web = None
        try:
            # 1. Launch Native GPU Desktop (hidden, 100% muted, isolated temp NEXUS_DATA_DIR)
            cls.desktop = MultiplayerDesktopClient(
                binary=DESKTOP_BIN,
                relay_ws_url=cls.relay.ws_url,
                room_slug=cls.room_slug,
            )
            ok_d = wait_until(
                lambda: bool(
                    cls.desktop.relay_app().get("relayConnected")
                    and len(cls.desktop.relay_app().get("myNodeId", "")) == 64
                ),
                [cls.desktop],
                timeout=15.0,
            )
            if not ok_d:
                raise RuntimeError(
                    f"DesktopGL failed to auth with loopback relay: {cls.desktop.relay_status()}"
                )
            cls.desktop_node_id = cls.desktop.relay_app()["myNodeId"]

            # 2. Launch Headless Chromium WebGL2 (100% muted) joining Desktop's live NodeId!
            cls.web = MultiplayerBrowserClient(
                name="WebGL2",
                http_port=cls.http_port,
                relay_ws_url=cls.relay.ws_url,
                room_slug=cls.room_slug,
                join_host_hex=cls.desktop_node_id,
            )
            ok_w = wait_until(
                lambda: bool(
                    cls.web.hud().get("relayConnected")
                    and len(cls.web.hud().get("myNodeId", "")) == 64
                ),
                [cls.desktop, cls.web],
                timeout=15.0,
            )
            if not ok_w:
                raise RuntimeError(
                    f"WebGL2 failed to auth with loopback relay: hud={cls.web.hud()}"
                )
            cls.web_node_id = cls.web.hud()["myNodeId"]

            # Complete mutual dial so both sides immediately exchange Hello, Pose & Merkle digest
            cls.desktop.relay_dial(cls.web_node_id)
            cls.web.dial_host(cls.desktop_node_id)
        except Exception:
            if cls.web is not None:
                cls.web.close()
            if cls.desktop is not None:
                cls.desktop.close()
            cls.httpd.shutdown()
            cls.httpd.server_close()
            cls.relay.close()
            raise

    @classmethod
    def tearDownClass(cls):
        if cls.web is not None:
            cls.web.close()
        if cls.desktop is not None:
            cls.desktop.close()
        cls.httpd.shutdown()
        cls.httpd.server_close()
        cls.relay.close()

    def setUp(self):
        if self.desktop is not None and not self.desktop.closed:
            self.desktop.close_ui()
        if self.web is not None and not self.web.closed:
            self.web.close_ui()

    def _reconnect_clean_room(self, room_slug: str):
        """Reconnect Desktop and Web into a clean room with fresh NexusDb state."""
        cls = type(self)
        cls.room_slug = room_slug
        if cls.desktop is not None and not cls.desktop.closed:
            cls.desktop.close()

        cls.desktop = MultiplayerDesktopClient(
            binary=DESKTOP_BIN,
            relay_ws_url=cls.relay.ws_url,
            room_slug=room_slug,
        )
        ok_d = wait_until(
            lambda: bool(
                cls.desktop.relay_app().get("relayConnected")
                and len(cls.desktop.relay_app().get("myNodeId", "")) == 64
            ),
            [cls.desktop],
            timeout=15.0,
        )
        self.assertTrue(ok_d, f"DesktopGL failed to reconnect in {room_slug}: {cls.desktop.relay_status()}")
        cls.desktop_node_id = cls.desktop.relay_app()["myNodeId"]

        cls.web.navigate_room(room_slug, cls.desktop_node_id)
        ok_w = wait_until(
            lambda: bool(
                cls.web.hud().get("relayConnected")
                and len(cls.web.hud().get("myNodeId", "")) == 64
            ),
            [cls.desktop, cls.web],
            timeout=15.0,
        )
        self.assertTrue(ok_w, f"WebGL2 failed to reconnect in {room_slug}: {cls.web.hud()}")
        cls.web_node_id = cls.web.hud()["myNodeId"]

        cls.desktop.relay_dial(cls.web_node_id)
        cls.web.dial_host(cls.desktop_node_id)
        mutual = wait_until(
            lambda: (
                cls.desktop.relay_app().get("livePeers", 0) >= 1
                and cls.web.hud().get("livePeers", 0) >= 1
            ),
            [cls.desktop, cls.web],
            timeout=15.0,
        )
        self.assertTrue(
            mutual,
            f"Peers did not rediscover in {room_slug}: D={cls.desktop.relay_app()} W={cls.web.hud()}",
        )
        step_peers([cls.desktop, cls.web], 6)

    def _assert_zero_errors(self, check_desktop: bool = True, check_web: bool = True):
        if check_desktop and self.desktop is not None and not self.desktop.closed:
            st = self.desktop.state()
            self.assertEqual(st["glError"], 0, f"[DesktopGL] GL error: {st['glError']}")
            self.assertEqual(self.desktop.gl_errors, [], f"[DesktopGL] Accumulated GL errors: {self.desktop.gl_errors}")
        if check_web and self.web is not None and not self.web.closed:
            self.web._drain_events()
            self.assertEqual(self.web.console_errors, [], f"[WebGL2] JS console errors: {self.web.console_errors}")
            self.assertEqual(self.web.page_errors, [], f"[WebGL2] Uncaught page errors: {self.web.page_errors}")
            self.assertEqual(self.web.http_errors, [], f"[WebGL2] Local HTTP errors: {self.web.http_errors}")

    # -------------------------------------------------------------------------
    # 1. Mutual Discovery & Avatar Visibility (x86_64 Desktop <-> wasm32 Web)
    # -------------------------------------------------------------------------
    def test_01_desktop_and_web_mutual_discovery_and_avatar_visibility(self):
        peers = [self.desktop, self.web]
        connected = wait_until(
            lambda: (
                self.desktop.relay_app().get("relayConnected")
                and self.web.hud().get("relayConnected")
                and self.desktop.relay_app().get("gossipPeers", 0) >= 1
                and self.web.hud().get("gossipPeers", 0) >= 1
                and self.desktop.relay_app().get("livePeers", 0) >= 1
                and self.web.hud().get("livePeers", 0) >= 1
                and len(self.desktop.remote_peers()) >= 1
                and len(self.web.hud().get("livePeerPos", [])) >= 1
            ),
            peers,
            timeout=15.0,
        )
        self.assertTrue(
            connected,
            f"Desktop and Web did not mutually discover each other: "
            f"desktop={self.desktop.relay_status()} web={self.web.hud()}",
        )

        # Verify 100% muted native desktop audio (zero host audio device opened)
        aud = self.desktop.audio_status()
        self.assertEqual(aud.get("muted"), 1, f"Desktop audio must be muted: {aud}")
        self.assertEqual(aud.get("enabled"), 0, f"Desktop audio device must remain unopened: {aud}")

        # Verify distinct 32B Ed25519 NodeIds authenticated on the loopback relay
        self.assertEqual(len(self.desktop_node_id), 64)
        self.assertEqual(len(self.web_node_id), 64)
        self.assertNotEqual(self.desktop_node_id, self.web_node_id)
        self.assertEqual(set(self.relay.connected_node_ids()), {self.desktop_node_id, self.web_node_id})

        # Verify both sides report livePeers >= 1 with finite remote avatar coordinates
        d_rel = self.desktop.relay_app()
        w_hud = self.web.hud()
        w_st = self.web.nexus_state()
        self.assertTrue(d_rel["relayConnected"])
        self.assertTrue(w_hud["relayConnected"] and w_st["relayConnected"])
        self.assertGreaterEqual(d_rel["livePeers"], 1)
        self.assertGreaterEqual(w_hud["livePeers"], 1)
        self.assertGreaterEqual(w_st["livePeers"], 1)

        d_peers = self.desktop.remote_peers()
        self.assertEqual(d_peers[0]["node_id"], self.web_node_id)
        self.assertTrue(vec_finite(d_peers[0]["pos"]), f"Desktop remote peer pos invalid: {d_peers[0]}")
        self.assertTrue(vec_finite(w_hud["livePeerPos"][0][:3]), f"Web remote peer pos invalid: {w_hud['livePeerPos']}")
        self._assert_zero_errors()

    # -------------------------------------------------------------------------
    # 2. Bidirectional Pose & Movement Replication (Desktop <-> Web)
    # -------------------------------------------------------------------------
    def test_02_bidirectional_pose_and_movement_replication(self):
        peers = [self.desktop, self.web]

        # Place Web at a clean open spot so walking forward has zero obstacles
        self.web.teleport(3.0, 0.2, 3.0, 0.0, 0.0, 0.0)
        step_peers(peers, 10)

        # Wait until initial remote positions settle on both sides
        settled = wait_until(
            lambda: (
                len(self.web.hud().get("livePeerPos", [])) >= 1
                and vec_dist(self.web.hud()["livePeerPos"][0][:3], self.desktop.state()["charPos"]) < 1.2
                and len(self.desktop.remote_peers()) >= 1
                and vec_dist(self.desktop.remote_peers()[0]["pos"], self.web.state()["charPos"]) < 1.0
            ),
            peers,
            timeout=10.0,
        )
        self.assertTrue(
            settled,
            f"Initial cross-play remote poses did not settle: "
            f"D_local={self.desktop.state()['charPos']} W_sees_D={self.web.hud().get('livePeerPos')} "
            f"W_local={self.web.state()['charPos']} D_sees_W={self.desktop.remote_peers()}",
        )

        # --- Direction A: Desktop walks + turns -> Web sees Desktop's remote avatar move ---
        pos_d0 = self.desktop.state()["charPos"]
        yaw_d0 = self.desktop.state()["avatarYaw"]
        w_sees_d0 = self.web.hud()["livePeerPos"][0]
        pose_mark_d = self.relay.packet_count()

        for _ in range(10):
            self.desktop.step(3, keys=KEY_W)
            self.web.step(3)
        for _ in range(5):
            self.desktop.step(3, keys=KEY_ROT_LEFT)
            self.web.step(3)

        pos_d1 = self.desktop.state()["charPos"]
        yaw_d1 = self.desktop.state()["avatarYaw"]
        self.assertGreater(vec_dist(pos_d0, pos_d1), 0.7, f"Desktop did not walk: {pos_d0} -> {pos_d1}")
        self.assertGreater(abs(yaw_d1 - yaw_d0), 0.1, f"Desktop did not turn: {yaw_d0} -> {yaw_d1}")

        web_tracked_desktop = wait_until(
            lambda: (
                len(self.web.hud().get("livePeerPos", [])) >= 1
                and vec_dist(self.web.hud()["livePeerPos"][0][:3], w_sees_d0[:3]) > 0.45
                and vec_dist(self.web.hud()["livePeerPos"][0][:3], pos_d1) < 1.3
            ),
            peers,
            timeout=8.0,
        )
        w_sees_d1 = self.web.hud()["livePeerPos"][0]
        self.assertTrue(
            web_tracked_desktop,
            f"Web failed to track Desktop movement: D {pos_d0}->{pos_d1}, W_sees_D {w_sees_d0[:3]}->{w_sees_d1[:3]}",
        )
        self.assertTrue(vec_finite(w_sees_d1[:3]))
        d_pose_pkts = self.relay.get_nx_packets(NX_MSG_POSE, since_idx=pose_mark_d, src_hex=self.desktop_node_id)
        self.assertGreaterEqual(len(d_pose_pkts), 3, "Expected live NX_MSG_POSE stream from Desktop -> Web")

        # --- Direction B: Web walks + turns -> Desktop sees Web's remote avatar move ---
        pos_w0 = self.web.state()["charPos"]
        yaw_w0 = self.web.state()["avatarYaw"]
        d_sees_w0 = self.desktop.remote_peers()[0]["pos"]
        pose_mark_w = self.relay.packet_count()

        for _ in range(10):
            self.web.step(3, keys=KEY_W)
            self.desktop.step(3)
        for _ in range(5):
            self.web.step(3, keys=KEY_ROT_LEFT)
            self.desktop.step(3)

        pos_w1 = self.web.state()["charPos"]
        yaw_w1 = self.web.state()["avatarYaw"]
        self.assertGreater(vec_dist(pos_w0, pos_w1), 0.7, f"Web did not walk: {pos_w0} -> {pos_w1}")
        self.assertGreater(abs(yaw_w1 - yaw_w0), 0.1, f"Web did not turn: {yaw_w0} -> {yaw_w1}")

        desktop_tracked_web = wait_until(
            lambda: (
                len(self.desktop.remote_peers()) >= 1
                and vec_dist(self.desktop.remote_peers()[0]["pos"], d_sees_w0) > 0.45
                and vec_dist(self.desktop.remote_peers()[0]["pos"], pos_w1) < 1.2
            ),
            peers,
            timeout=8.0,
        )
        d_sees_w1 = self.desktop.remote_peers()[0]
        self.assertTrue(
            desktop_tracked_web,
            f"Desktop failed to track Web movement: W {pos_w0}->{pos_w1}, D_sees_W {d_sees_w0}->{d_sees_w1['pos']}",
        )
        self.assertTrue(vec_finite(d_sees_w1["pos"]))
        w_pose_pkts = self.relay.get_nx_packets(NX_MSG_POSE, since_idx=pose_mark_w, src_hex=self.web_node_id)
        self.assertGreaterEqual(len(w_pose_pkts), 3, "Expected live NX_MSG_POSE stream from Web -> Desktop")
        self._assert_zero_errors()

    # -------------------------------------------------------------------------
    # 3. Cross-Play Physics Prop Sync & Ownership Handoff (x86_64 <-> wasm32)
    # -------------------------------------------------------------------------
    def test_03_crossplay_physics_prop_sync_and_ownership_handoff(self):
        peers = [self.desktop, self.web]

        # Select Grab tool (`1`) on both Desktop and Web
        self.desktop.key("1")
        self.web.key("1")
        step_peers(peers, 4)

        pre_props_d = self.desktop.state()["props"]
        pre_props_w = self.web.state()["props"]
        pre_rec_w = (
            self.web.db_stats().get("smooth_reconcile", 0)
            + self.web.db_stats().get("fast_path", 0)
        )
        pre_rec_d = (
            self.desktop.db_stats().get("smooth_reconcile", 0)
            + self.desktop.db_stats().get("fast_path", 0)
        )
        pkt_mark = self.relay.packet_count()

        # 1) Lock Desktop cursor, pitch slightly up into open courtyard air (well clear of lounge cushions),
        #    and spawn a physics prop 2.0m dead-center on Desktop's live camera ray!
        if not self.desktop.state()["pointerLocked"]:
            self.desktop.click(0.5, 0.5, btn=0)
            self.desktop.step(2)
        self.assertTrue(self.desktop.state()["pointerLocked"], "Desktop must lock cursor before grab")
        self.desktop.mouse_move(0.5, 0.5, dx=0.0, dy=-45.0)
        self.desktop.step(2)

        cam = self.desktop.scene_summary()["camera"]
        eye = cam["eye"]
        fwd = cam["forward"]
        spawn_x = eye[0] + fwd[0] * 2.0
        spawn_y = eye[1] + fwd[1] * 2.0
        spawn_z = eye[2] + fwd[2] * 2.0

        is_err, sp_res = self.desktop.mcp_call(
            "nexus_spawn_prop", {"shape": 0, "x": spawn_x, "y": spawn_y, "z": spawn_z}
        )
        self.assertFalse(is_err, f"Desktop MCP nexus_spawn_prop failed: {sp_res}")
        self.desktop.step(1)

        # 2) Immediately grab the freshly spawned prop on Desktop before it falls!
        self.desktop.click(0.5, 0.5, btn=0)
        self.desktop.step(2)
        self.assertGreaterEqual(
            self.desktop.state()["grabbedBody"],
            0,
            f"Desktop failed to grab its spawned prop dead-center on ray: "
            f"status={self.desktop.state()['statusMsg']!r}",
        )

        # Wait for NX_OP_SPAWN_PROP to replicate the new prop to Web!
        spawn_synced = wait_until(
            lambda: self.desktop.state()["props"] > pre_props_d and self.web.state()["props"] > pre_props_w,
            peers,
            timeout=8.0,
        )
        self.assertTrue(
            spawn_synced,
            f"Desktop-spawned prop did not replicate to Web: "
            f"D {pre_props_d}->{self.desktop.state()['props']} W {pre_props_w}->{self.web.state()['props']}",
        )
        spawn_pkts = self.relay.get_nx_packets(
            NX_MSG_WORLD_OP, since_idx=pkt_mark, src_hex=self.desktop_node_id, sub_op=NX_OP_SPAWN_PROP
        )
        self.assertGreaterEqual(len(spawn_pkts), 1, "Expected NX_OP_SPAWN_PROP from Desktop -> Web")
        self.assertTrue(all(p.get("signed") for p in spawn_pkts), "All NX_OP_SPAWN_PROP packets must be Ed25519 SignedWireOp")

        # 3) Desktop carries the prop by strafing/backing toward open +X/+Z courtyard (away from Cinema Screen)
        carry_mark_d = self.relay.packet_count()
        for _ in range(10):
            self.desktop.step(3, keys=KEY_D | KEY_S)
            self.web.step(3)

        held_d = collect_prop_records(self.relay, carry_mark_d, src_hex=self.desktop_node_id, held_only=True)
        self.assertGreaterEqual(len(held_d), 2, "Expected held prop stream from Desktop while carrying")
        self.assertGreater(
            vec_dist(held_d[0]["pos"], held_d[-1]["pos"]),
            0.25,
            f"Desktop-carried prop did not move on wire: {held_d[0]['pos']} -> {held_d[-1]['pos']}",
        )
        self.assertTrue(vec_finite(held_d[-1]["pos"]), f"Non-finite prop pos from Desktop: {held_d[-1]}")

        post_rec_w = (
            self.web.db_stats().get("smooth_reconcile", 0)
            + self.web.db_stats().get("fast_path", 0)
        )
        self.assertGreater(
            post_rec_w,
            pre_rec_w,
            f"Web did not run Predicted reconciliation on Desktop prop packets: {pre_rec_w} -> {post_rec_w}",
        )

        # 4) Web aims directly at the Desktop-carried prop and steals ownership (cross-arch handoff)!
        pre_steals_d = self.desktop.db_stats().get("owner_steals", 0)
        px, py, pz = held_d[-1]["pos"]
        eye_y = max(0.2, py - 1.35)
        grabbed_w = False
        for dy_pitch in (0.0, -0.15, 0.15, -0.30, 0.30):
            latest = collect_prop_records(self.relay, carry_mark_d, src_hex=self.desktop_node_id, held_only=True)
            if latest:
                px, py, pz = latest[-1]["pos"]
                eye_y = max(0.2, py - 1.35)
            self.web.teleport(px, eye_y, pz + 2.0, 0.0, dy_pitch, 0.0)
            step_peers(peers, 3)
            self.web.click(0.5, 0.5, btn=0)
            step_peers(peers, 4)
            if self.web.state()["grabbedBody"] >= 0:
                grabbed_w = True
                break

        self.assertTrue(
            grabbed_w,
            f"Web failed to steal ownership of Desktop-carried prop at {(px, py, pz)}: "
            f"status={self.web.state()['statusMsg']!r}",
        )

        # Verify Desktop cleanly releases local grab & records cross-arch ownership handoff
        handoff_ok = wait_until(
            lambda: self.desktop.state()["grabbedBody"] == -1,
            peers,
            timeout=8.0,
        )
        self.assertTrue(
            handoff_ok,
            f"Desktop did not release grabbed prop after Web steal: grabbed={self.desktop.state()['grabbedBody']}",
        )
        self.assertTrue(
            self.desktop.db_stats().get("owner_steals", 0) > pre_steals_d
            or "Peer took" in self.desktop.state()["statusMsg"],
            f"Expected ownership steal telemetry on Desktop: db={self.desktop.db_stats()} "
            f"status={self.desktop.state()['statusMsg']!r}",
        )

        # 5) Web carries the stolen prop -> Desktop reconciles live wasm32 prop stream!
        carry_mark_w = self.relay.packet_count()
        for _ in range(8):
            self.web.step(3, keys=KEY_W | KEY_ROT_LEFT)
            self.desktop.step(3)

        held_w = collect_prop_records(self.relay, carry_mark_w, src_hex=self.web_node_id, held_only=True)
        self.assertGreaterEqual(len(held_w), 2, "Expected held prop stream from Web after ownership handoff")
        self.assertTrue(vec_finite(held_w[-1]["pos"]), f"Non-finite prop pos from Web: {held_w[-1]}")

        post_rec_d = (
            self.desktop.db_stats().get("smooth_reconcile", 0)
            + self.desktop.db_stats().get("fast_path", 0)
        )
        self.assertGreater(
            post_rec_d,
            pre_rec_d,
            f"Desktop did not run Predicted reconciliation on Web prop packets: {pre_rec_d} -> {post_rec_d}",
        )

        # Release cleanly on Web (aim +Z and skyward so ray never hits Sunken Lounge cinema screen)
        cp_w = self.web.state()["charPos"]
        self.web.teleport(cp_w[0], cp_w[1], cp_w[2], math.pi, 0.35, math.pi)
        step_peers(peers, 2)
        self.web.click(0.5, 0.5, btn=0)
        step_peers(peers, 6)
        self.assertEqual(self.web.state()["grabbedBody"], -1)
        self.assertTrue(vec_finite(self.desktop.state()["charPos"]))
        self.assertTrue(vec_finite(self.web.state()["charPos"]))
        self._assert_zero_errors()

    # -------------------------------------------------------------------------
    # 4. Cross-Play NexusDb CRDT Mutation & 64-Bucket BLAKE3 Merkle Convergence
    # -------------------------------------------------------------------------
    def test_04_crossplay_nexusdb_crdt_and_merkle_convergence(self):
        # Enter a clean room so prior physics throw tests do not affect CRDT baseline
        self._reconnect_clean_room("e2e-crossplay-crdt")
        peers = [self.desktop, self.web]

        # Verify initial clean-room 64-bucket BLAKE3 Merkle roots match byte-for-byte across x86_64 & wasm32!
        baseline_ok = wait_until(
            lambda: (
                len(self.desktop.db_stats().get("merkle", "")) == 16
                and self.desktop.db_stats().get("merkle") == self.web.db_stats().get("merkle")
            ),
            peers,
            timeout=10.0,
            step_frames=4,
        )
        db_d0 = self.desktop.db_stats()
        db_w0 = self.web.db_stats()
        self.assertTrue(
            baseline_ok,
            f"Initial clean-room Desktop <-> Web Merkle roots must match: D={db_d0} W={db_w0}",
        )

        pre_merkle = db_d0["merkle"]
        pre_rows = db_d0["rows"]
        pre_deltas_w = db_w0["deltas_rx"]
        pkt_mark = self.relay.packet_count()

        # Desktop mutates NexusDb CRDT rows via 3D Script-Graph preset + hot-reload!
        self.desktop.key("k")
        self.desktop.step(4)
        h_pre = find_hit(self.desktop.state(), "sg_preset")
        self.assertIsNotNone(h_pre, "Missing sg_preset hit in Desktop 3D Script-Graph")
        self.desktop.click(h_pre["nx"], h_pre["ny"])
        step_peers(peers, 6)

        h_rel = find_hit(self.desktop.state(), "sg_reload")
        self.assertIsNotNone(h_rel, "Missing sg_reload hit in Desktop 3D Script-Graph")
        self.desktop.click(h_rel["nx"], h_rel["ny"])
        step_peers(peers, 6)
        self.assertFalse(
            self.desktop.state()["ui"]["graphStatusErr"],
            f"Script reload error on Desktop: {self.desktop.state()['ui']['graphStatus']}",
        )

        # Wait for NX_MSG_DB_DELTA replication and exact 64-bucket BLAKE3 Merkle convergence!
        converged = wait_until(
            lambda: (
                self.desktop.db_stats().get("rows", 0) > pre_rows
                and self.web.db_stats().get("deltas_rx", 0) > pre_deltas_w
                and self.desktop.db_stats().get("merkle", "") != pre_merkle
                and self.desktop.db_stats().get("merkle", "") == self.web.db_stats().get("merkle", "")
            ),
            peers,
            timeout=12.0,
            step_frames=4,
        )
        db_d = self.desktop.db_stats()
        db_w = self.web.db_stats()
        self.assertTrue(
            converged,
            f"Desktop -> Web NexusDb CRDT did not converge to identical Merkle root: "
            f"pre={pre_merkle} D={db_d} W={db_w}",
        )
        self.assertEqual(db_d["merkle"], db_w["merkle"])
        self.assertEqual(db_d["rows"], db_w["rows"])
        self.assertNotEqual(db_d["merkle"], pre_merkle)
        self.assertGreater(db_w["deltas_rx"], pre_deltas_w)

        # Confirm 1-RTT BLAKE3 Merkle digest exchange records a zero-diff match across Desktop <-> Web!
        pre_matches_d = db_d["merkle_matches"]
        pre_matches_w = db_w["merkle_matches"]
        self.desktop.relay_dial(self.web_node_id)
        self.web.dial_host(self.desktop_node_id)
        merkle_matched = wait_until(
            lambda: (
                self.desktop.db_stats().get("merkle_matches", 0) > pre_matches_d
                and self.web.db_stats().get("merkle_matches", 0) > pre_matches_w
            ),
            peers,
            timeout=8.0,
        )
        self.assertTrue(
            merkle_matched,
            f"Expected merkle_matches increment on both Desktop & Web: "
            f"D={self.desktop.db_stats()} W={self.web.db_stats()}",
        )
        delta_pkts = self.relay.get_nx_packets(NX_MSG_DB_DELTA, since_idx=pkt_mark, src_hex=self.desktop_node_id)
        self.assertGreaterEqual(len(delta_pkts), 1, "Expected NX_MSG_DB_DELTA from Desktop -> Web")
        self.assertTrue(all(p.get("signed") for p in delta_pkts), "All NX_MSG_DB_DELTA packets must be Ed25519 SignedWireOp")
        merkle_pkts = self.relay.get_nx_packets(NX_MSG_DB_MERKLE, since_idx=pkt_mark)
        self.assertGreaterEqual(len(merkle_pkts), 1, "Expected NX_MSG_DB_MERKLE anti-entropy packets")

        self.desktop.close_ui()
        self._assert_zero_errors()

    # -------------------------------------------------------------------------
    # 5. Cross-Play 3D Quick-Chat (Bidirectional) & Live #[gpu] Shader Sync
    # -------------------------------------------------------------------------
    def test_05_crossplay_chat_and_live_gpu_shader_sync(self):
        peers = [self.desktop, self.web]

        # --- Part A1: Desktop -> Web 3D Quick-Chat ---
        pre_chat_w = self.web.state()["chatCount"]
        pkt_mark_chat = self.relay.packet_count()
        msg_from_desktop = "Hello WebGL2 from Native Desktop GL!"

        self.desktop.key("enter")
        self.desktop.step(3)
        self.assertTrue(self.desktop.state()["ui"]["chatOpen"], "Enter must open 3D Quick-Chat on Desktop")
        self.desktop.key("a", ctrl=True)
        self.desktop.key("backspace")
        self.desktop.type_text(msg_from_desktop)
        self.desktop.step(2)
        self.desktop.key("enter")
        step_peers(peers, 4)

        web_got_chat = wait_until(
            lambda: (
                self.web.state()["chatCount"] > pre_chat_w
                and any(msg_from_desktop in str(e.get("text", "")) for e in self.web.chat_history())
            ),
            peers,
            timeout=10.0,
        )
        self.assertTrue(
            web_got_chat,
            f"Web did not receive Desktop Quick-Chat: count={self.web.state()['chatCount']} "
            f"history={self.web.chat_history()}",
        )
        self.assertIn(msg_from_desktop, self.web.state()["lastChat"])
        self.assertGreaterEqual(
            len(self.relay.get_nx_packets(NX_MSG_CHAT, since_idx=pkt_mark_chat, src_hex=self.desktop_node_id)),
            1,
            "Expected NX_MSG_CHAT from Desktop -> Web",
        )

        # --- Part A2: Web -> Desktop 3D Quick-Chat ---
        pre_chat_d = self.desktop.state()["chatCount"]
        msg_from_web = "Hello Native GL from WebGL2!"

        self.web.key("enter")
        self.web.step(3)
        self.assertTrue(self.web.state()["ui"]["chatOpen"], "Enter must open 3D Quick-Chat on Web")
        self.web.key("a", ctrl=True)
        self.web.key("backspace")
        self.web.type_text(msg_from_web)
        self.web.step(2)
        self.web.key("enter")
        step_peers(peers, 4)

        desktop_got_chat = wait_until(
            lambda: (
                self.desktop.state()["chatCount"] > pre_chat_d
                and msg_from_web in self.desktop.state().get("lastChat", "")
            ),
            peers,
            timeout=10.0,
        )
        self.assertTrue(
            desktop_got_chat,
            f"Desktop did not receive Web Quick-Chat: count={self.desktop.state()['chatCount']} "
            f"last={self.desktop.state().get('lastChat')!r}",
        )
        self.assertGreaterEqual(
            len(self.relay.get_nx_packets(NX_MSG_CHAT, since_idx=pkt_mark_chat, src_hex=self.web_node_id)),
            1,
            "Expected NX_MSG_CHAT from Web -> Desktop",
        )

        # --- Part B: Live #[gpu] Shader Preset (`PortalVortex`) Desktop -> Web ---
        pkt_mark_sh = self.relay.packet_count()
        pre_remote_shaders_w = len(self.web.remote_shaders())
        pre_custom_progs_d = self.desktop.state()["customShaders"]

        sh_res = self.desktop.shader_preset("PortalVortex")
        self.assertEqual(sh_res["gl_error"], 0, f"Desktop GL error compiling PortalVortex: {sh_res}")
        self.assertGreaterEqual(sh_res["mat"], 0, f"Desktop PortalVortex returned invalid mat: {sh_res}")
        self.assertGreaterEqual(sh_res["progs"], pre_custom_progs_d + 1, f"Desktop custom shader prog not bound: {sh_res}")
        step_peers(peers, 6)

        shader_synced_to_web = wait_until(
            lambda: (
                len(
                    self.relay.get_nx_packets(
                        NX_MSG_WORLD_OP,
                        since_idx=pkt_mark_sh,
                        src_hex=self.desktop_node_id,
                        sub_op=NX_OP_SHADER_APPLY,
                    )
                )
                >= 1
                and len(self.web.remote_shaders()) > pre_remote_shaders_w
            ),
            peers,
            timeout=10.0,
        )
        self.assertTrue(
            shader_synced_to_web,
            f"PortalVortex #[gpu] shader did not replicate from Desktop -> Web: "
            f"pkts={len(self.relay.get_nx_packets(NX_MSG_WORLD_OP, since_idx=pkt_mark_sh, sub_op=NX_OP_SHADER_APPLY))} "
            f"web_shaders={self.web.remote_shaders()} web_status={self.web.state()['statusMsg']!r}",
        )
        applied_w = self.web.remote_shaders()[-1]
        self.assertTrue(applied_w.get("ok"), f"Web remote #[gpu] shader compile failed: {applied_w}")
        self.assertGreater(len(applied_w.get("glsl", "")), 20, "Web compiled GLSL body must be non-empty")
        self.assertEqual(self.web.state()["statusMsg"], "Compiled live #[gpu] shader!")

        # Render several frames on BOTH OpenGL 3.3 Core Desktop and WebGL2 Web with PortalVortex live!
        step_peers(peers, 8)
        self._assert_zero_errors()

    # -------------------------------------------------------------------------
    # 5b. Live Bidirectional Desktop <-> Web Spatial Voice (`NX_MSG_VOICE_PCM`)
    # -------------------------------------------------------------------------
    def test_05b_crossplay_live_spatial_voice_pcm(self):
        peers = [self.desktop, self.web]

        # Part A: Desktop -> Web 16kHz IMA-ADPCM over live Iroh Relay
        pkt_mark = self.relay.packet_count()
        pre_web_rx = int(self.web.eval_js("window.__nexusState?.voiceRxFrames || 0"))
        tx_d = self.desktop.send_voice()
        self.assertGreater(tx_d.get("encoded_bytes", 0), 100, f"Desktop voice encode failed: {tx_d}")
        step_peers(peers, 4)

        web_got_voice = wait_until(
            lambda: (
                len(self.relay.get_nx_packets(NX_MSG_VOICE_PCM, since_idx=pkt_mark, src_hex=self.desktop_node_id)) >= 1
                and int(self.web.eval_js("window.__nexusState?.voiceRxFrames || 0")) > pre_web_rx
            ),
            peers,
            timeout=10.0,
        )
        self.assertTrue(
            web_got_voice,
            f"Web did not receive live Desktop NX_MSG_VOICE_PCM: "
            f"pkts={len(self.relay.get_nx_packets(NX_MSG_VOICE_PCM, since_idx=pkt_mark, src_hex=self.desktop_node_id))} "
            f"web_rx={self.web.eval_js('window.__nexusState?.voiceRxFrames')}",
        )
        web_rms = float(self.web.eval_js("window.__nexusState?.voiceRxLastRms || 0"))
        self.assertGreater(web_rms, 0.05, f"Expected non-zero decoded voice RMS on Web, got {web_rms}")

        # Part B: Web -> Desktop 16kHz IMA-ADPCM over live Iroh Relay
        pkt_mark_w = self.relay.packet_count()
        pre_desk_rx = self.desktop.state()["voiceRxFrames"]
        enc_w = int(self.web.eval_js("window.__nexusState.sendTestVoice()"))
        self.assertGreater(enc_w, 100, f"Web voice encode failed: {enc_w}")
        step_peers(peers, 4)

        desk_got_voice = wait_until(
            lambda: (
                len(self.relay.get_nx_packets(NX_MSG_VOICE_PCM, since_idx=pkt_mark_w, src_hex=self.web_node_id)) >= 1
                and self.desktop.state()["voiceRxFrames"] > pre_desk_rx
            ),
            peers,
            timeout=10.0,
        )
        self.assertTrue(
            desk_got_voice,
            f"Desktop did not receive live Web NX_MSG_VOICE_PCM: "
            f"pkts={len(self.relay.get_nx_packets(NX_MSG_VOICE_PCM, since_idx=pkt_mark_w, src_hex=self.web_node_id))} "
            f"desk_rx={self.desktop.state()['voiceRxFrames']}",
        )
        self.assertGreater(self.desktop.state()["voiceRxLastRms"], 0.05, "Expected non-zero decoded voice RMS on Desktop")
        self._assert_zero_errors()

    # -------------------------------------------------------------------------
    # 6. Clean Disconnect -> `EndpointGone` Delivery & Avatar Cleanup
    # -------------------------------------------------------------------------
    def test_06_crossplay_disconnect_endpoint_gone_cleanup(self):
        # Verify Desktop currently sees Web before disconnect
        self.assertGreaterEqual(self.desktop.relay_app().get("livePeers", 0), 1)
        self.assertGreaterEqual(self.desktop.relay_app().get("gossipPeers", 0), 1)
        self.assertGreaterEqual(len(self.desktop.remote_peers()), 1)

        # Assert zero errors on both clients before disconnecting Web
        self._assert_zero_errors(check_desktop=True, check_web=True)

        # Cleanly disconnect Web! Loopback relay immediately sends `EndpointGone(web)` to Desktop.
        self.web.close()

        cleaned_up = wait_until(
            lambda: (
                self.desktop.relay_app().get("livePeers", -1) == 0
                and self.desktop.relay_app().get("gossipPeers", -1) == 0
                and len(self.desktop.remote_peers()) == 0
            ),
            [self.desktop],
            timeout=10.0,
        )
        self.assertTrue(
            cleaned_up,
            f"Desktop did not clean up departed Web avatar after EndpointGone: "
            f"relay={self.desktop.relay_status()} peers={self.desktop.remote_peers()}",
        )

        gone_events = self.relay.get_endpoint_gone_events()
        self.assertIn(
            (self.desktop_node_id, self.web_node_id),
            gone_events,
            f"Relay did not record EndpointGone(Web) -> Desktop: {gone_events}",
        )

        # Render 10 more frames on Desktop to confirm zero post-disconnect GL errors or dangling avatars
        self.desktop.step(10)
        self.assertEqual(self.desktop.relay_app().get("livePeers", -1), 0)
        self.assertEqual(len(self.desktop.remote_peers()), 0)
        self._assert_zero_errors(check_desktop=True, check_web=False)


if __name__ == "__main__":
    unittest.main(verbosity=2)
