#!/usr/bin/env python3
"""
Permanent Desktop Native Feature E2E Regression Suite (`nexus-desktop-gl`):
  1. Live per-frame x86_64 W^X JIT `on_update` host-trampoline execution + compute benchmark.
  2. Hardware GPU Instancing (`glDrawElementsInstanced`) + crisp 3D UI panel rendering.
  3. Atomic `$XDG_DATA_HOME/nexus/worlds/<room>.nxdb` disk persistence across process restarts.
  4. Native `SDL_DROPFILE` `.vrm` live avatar hot-swap.
  5. Desktop Cinema Screen Share (`TOGGLE_SCREEN` / `SCREEN_STATUS` / `gl_error == 0`).

100% hidden & hard-muted (`NEXUS_HIDDEN=1`, `NEXUS_MUTE=1`, `SDL_AUDIODRIVER=dummy`).
"""

import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
import urllib.request

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
if TESTS_DIR not in sys.path:
    sys.path.insert(0, TESTS_DIR)

from e2e_interactions import DEFAULT_DESKTOP_BIN, REPO_ROOT  # noqa: E402

DESKTOP_BIN = os.environ.get("NEXUS_DESKTOP_BIN", DEFAULT_DESKTOP_BIN)


class _IsolatedDesktopSession:
    """Hidden, hard-muted `nexus-desktop-gl` subprocess with caller-controlled XDG data dir."""

    def __init__(self, data_dir: str, room: str = "feat-e2e"):
        self.data_dir = data_dir
        self.shot_dir = tempfile.mkdtemp(prefix="nexus_feat_shots_")
        env = os.environ.copy()
        env["NEXUS_HIDDEN"] = "1"
        env["NEXUS_MUTE"] = "1"
        env["SDL_AUDIODRIVER"] = "dummy"
        env["NEXUS_OFFLINE"] = "1"
        env["NEXUS_DRIVE_STDIN"] = "1"
        env["NEXUS_DRIVE_DIR"] = self.shot_dir
        env["XDG_DATA_HOME"] = self.data_dir
        self.proc = subprocess.Popen(
            [DESKTOP_BIN, "--room", room, "--offline", "--mute"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            bufsize=1,
            env=env,
        )
        self.mcp_port = 0
        self.closed = False
        deadline = time.time() + 20.0
        while time.time() < deadline:
            ln = self.proc.stdout.readline()
            if not ln:
                err = self.proc.stderr.read() if self.proc.stderr else ""
                raise RuntimeError(f"nexus-desktop-gl exited early: {err}")
            s = ln.strip()
            if s.startswith("READY"):
                for tok in s.split():
                    if tok.startswith("mcp_port="):
                        self.mcp_port = int(tok.split("=", 1)[1])
                return
        self.close()
        raise RuntimeError("Timed out waiting for READY")

    def cmd(self, line: str, prefix: str = "OK") -> str:
        assert self.proc.stdin is not None and self.proc.stdout is not None
        self.proc.stdin.write(line + "\n")
        self.proc.stdin.flush()
        while True:
            ln = self.proc.stdout.readline()
            if not ln:
                raise RuntimeError(f"nexus-desktop-gl died on `{line}`")
            s = ln.strip()
            if s.startswith(prefix) or s.startswith("ERR"):
                if s.startswith("ERR"):
                    raise RuntimeError(f"Command `{line}` failed: {s}")
                return s

    def state_raw(self) -> dict:
        s = self.cmd("STATE", "STATE ")
        return json.loads(s[6:])

    def mcp_call(self, tool_name: str, args: dict | None = None):
        body = {
            "jsonrpc": "2.0",
            "id": 1,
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
        return bool(res.get("isError", False)), txt

    def close(self):
        if self.closed:
            return
        self.closed = True
        try:
            if self.proc.poll() is None and self.proc.stdin:
                self.proc.stdin.write("QUIT\n")
                self.proc.stdin.flush()
                self.proc.wait(timeout=5)
        except Exception:
            try:
                self.proc.kill()
                self.proc.wait(timeout=3)
            except Exception:
                pass
        for p in (self.proc.stdin, self.proc.stdout, self.proc.stderr):
            try:
                if p:
                    p.close()
            except Exception:
                pass
        shutil.rmtree(self.shot_dir, ignore_errors=True)


class TestDesktopFeaturesE2E(unittest.TestCase):
    """Permanent E2E regression tests for Native Desktop GL features."""

    @classmethod
    def setUpClass(cls):
        if not os.path.isfile(DESKTOP_BIN):
            raise unittest.SkipTest(f"Desktop binary not built at {DESKTOP_BIN}")
        cls.data_dir = tempfile.mkdtemp(prefix="nexus_feat_xdg_")
        cls.sess = _IsolatedDesktopSession(cls.data_dir, room="feat-main")

    @classmethod
    def tearDownClass(cls):
        if getattr(cls, "sess", None):
            cls.sess.close()
        if getattr(cls, "data_dir", None):
            shutil.rmtree(cls.data_dir, ignore_errors=True)

    def test_01_live_x86_64_jit_on_update_and_compute(self):
        self.sess.cmd("STEP 12")
        s = self.sess.cmd("JIT_TEST", "JIT_TEST ")
        self.assertTrue(s.startswith("JIT_TEST OK "), f"JIT_TEST failed: {s}")
        stats = json.loads(s[len("JIT_TEST OK ") :])
        self.assertEqual(stats.get("last_val"), 50005000)
        self.assertEqual(stats.get("last_status"), 0)
        self.assertGreaterEqual(stats.get("compiled_fns", 0), 4)
        self.assertGreaterEqual(
            stats.get("on_update_ticks", 0),
            20,
            f"Expected live per-frame x86_64 JIT on_update ticks: {stats}",
        )
        self.assertGreaterEqual(
            stats.get("host_calls", 0),
            150,
            f"Expected live SysV AMD64 host-trampoline calls: {stats}",
        )
        st = self.sess.state_raw()
        self.assertEqual(st.get("gl_error"), 0)

    def test_02_hardware_gpu_instancing_and_crisp_ui(self):
        # Spawn 3 identical cube props via MCP + open 3D Worldspace Dash to exercise crisp UI shader
        for k in range(3):
            is_err, _ = self.sess.mcp_call(
                "nexus_spawn_prop", {"shape": 0, "x": -2.0 + k * 1.1, "y": 1.8, "z": 1.5}
            )
            self.assertFalse(is_err)
        self.sess.cmd("KEY tab 0")
        self.sess.cmd("STEP 6")
        st = self.sess.state_raw()
        self.assertEqual(st.get("gl_error"), 0, f"GL error with crisp UI + instancing: {st}")
        self.assertTrue(st["app"]["ui"]["dashOpen"], "3D Worldspace Dash should be open")
        self.assertGreaterEqual(
            st.get("instanced_draws", 0),
            1,
            f"Expected hardware glDrawElementsInstanced draws: {st}",
        )
        self.assertGreaterEqual(
            st.get("instanced_instances", 0),
            2,
            f"Expected >=2 coalesced GPU instances: {st}",
        )
        self.sess.cmd("KEY escape 0")
        self.sess.cmd("STEP 2")

    def test_03_nxdb_disk_persistence_save_and_restore(self):
        persist_dir = tempfile.mkdtemp(prefix="nexus_persist_xdg_")
        try:
            s1 = _IsolatedDesktopSession(persist_dir, room="persist-room")
            try:
                is_err, _ = s1.mcp_call("nexus_spawn_prop", {"shape": 1, "x": 1.2, "y": 2.2, "z": -1.5})
                self.assertFalse(is_err)
                s1.cmd("STEP 4")
                s1.cmd("SAVE_SNAPSHOT", "OK")
                st1 = s1.state_raw()
                self.assertGreaterEqual(st1.get("snapshot_saves", 0), 1)
                self.assertEqual(st1.get("gl_error"), 0)
            finally:
                s1.close()

            nxdb_path = os.path.join(persist_dir, "nexus", "worlds", "persist-room.nxdb")
            self.assertTrue(os.path.isfile(nxdb_path), f"Expected persisted file at {nxdb_path}")
            self.assertGreater(os.path.getsize(nxdb_path), 64)

            # Relaunch against the SAME temp XDG dir and verify restoration!
            s2 = _IsolatedDesktopSession(persist_dir, room="persist-room")
            try:
                s2.cmd("STEP 4")
                st2 = s2.state_raw()
                self.assertGreater(
                    st2.get("restored_cells", 0),
                    0,
                    f"Expected restored NexusDb cells on relaunch: {st2}",
                )
                self.assertEqual(st2.get("gl_error"), 0)
            finally:
                s2.close()
        finally:
            shutil.rmtree(persist_dir, ignore_errors=True)

    def test_04_dropfile_vrm_hot_swap(self):
        kai_vrm = os.path.join(REPO_ROOT, "packages", "nexus", "client", "assets", "kai.vrm")
        self.assertTrue(os.path.isfile(kai_vrm), f"Missing test VRM: {kai_vrm}")
        pre_drops = self.sess.state_raw().get("dropped_files", 0)
        self.sess.cmd(f"DROP_FILE {kai_vrm}", "OK")
        self.sess.cmd("STEP 6")
        st = self.sess.state_raw()
        self.assertGreaterEqual(st.get("dropped_files", 0), pre_drops + 1)
        self.assertEqual(st.get("gl_error"), 0)

    def test_05_desktop_screen_share_cinema(self):
        t_on = self.sess.cmd("TOGGLE_SCREEN", "SCREEN_TOGGLE ")
        j_on = json.loads(t_on[len("SCREEN_TOGGLE ") :])
        self.assertEqual(j_on.get("active"), 1, f"TOGGLE_SCREEN failed to activate: {j_on}")
        self.sess.cmd("STEP 6")
        s_mid = self.sess.cmd("SCREEN_STATUS", "SCREEN ")
        j_mid = json.loads(s_mid[len("SCREEN ") :])
        self.assertEqual(j_mid.get("active"), 1)
        self.assertEqual(j_mid.get("gl_error"), 0)
        self.assertGreaterEqual(j_mid.get("cinema_frames", 0), 1, f"Expected cinema frames uploaded: {j_mid}")
        t_off = self.sess.cmd("TOGGLE_SCREEN", "SCREEN_TOGGLE ")
        j_off = json.loads(t_off[len("SCREEN_TOGGLE ") :])
        self.assertEqual(j_off.get("active"), 0)
        self.sess.cmd("STEP 2")
        self.assertEqual(self.sess.state_raw().get("gl_error"), 0)


if __name__ == "__main__":
    unittest.main(verbosity=2)
