#!/usr/bin/env python3
"""
Nexus Real OpenXR 1.1 Headless Stereo E2E Unit Test Suite (`test_e2e_openxr.py`).

Exercises `nexus-desktop-gl` compiled with `NEXUS_ENABLE_OPENXR=1` through the
REAL system OpenXR loader (`/usr/lib/libopenxr_loader.so.1`) via `XR_RUNTIME_JSON`:
  - By default compiles `openxr_mock_icd.c` (real OpenXR 1.1 headless runtime ICD
    with `XR_KHR_opengl_enable`, real OpenGL 2D swapchain textures, 64mm IPD
    binocular stereo `XrView`s, and scripted 6DoF controller aim poses & triggers).
  - Auto-supports `monado-service` headless when `NEXUS_USE_MONADO=1` and
    `monado-service` is installed on the host.
  - 100% hidden & muted (`NEXUS_HIDDEN=1 SDL_AUDIODRIVER=dummy NEXUS_MUTE=1`).
  - Zero external pip dependencies (pure Python 3 stdlib `unittest`).

Usage:
  python3 -m unittest -v packages/nexus/client/tests/test_e2e_openxr.py
"""

import json
import math
import os
import shutil
import subprocess
import sys
import tempfile
import time
import unittest


TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.abspath(os.path.join(TESTS_DIR, "..", "..", "..", ".."))
ICD_SRC = os.path.join(TESTS_DIR, "openxr_mock_icd.c")
BUILD_SH = os.path.join(REPO_ROOT, "packages", "nexus", "client", "desktop_gl", "build.sh")
DEFAULT_OXR_OUT_DIR = "/tmp/nexus-desktop-gl-oxr-test"
DEFAULT_OXR_BIN = os.path.join(DEFAULT_OXR_OUT_DIR, "nexus-desktop-gl")


def find_monado_manifest() -> str:
    """Locate Monado's OpenXR runtime manifest if installed on the host."""
    xdg_data_home = os.environ.get("XDG_DATA_HOME", "")
    candidates = [
        os.environ.get("MONADO_RUNTIME_JSON", ""),
        os.path.join(xdg_data_home, "openxr", "1", "openxr_monado.json") if xdg_data_home else "",
        os.path.expanduser("~/.local/share/openxr/1/openxr_monado.json"),
        "/usr/local/share/openxr/1/openxr_monado.json",
        "/usr/share/openxr/1/openxr_monado.json",
        "/etc/xdg/openxr/1/active_runtime.json",
    ]
    for path in candidates:
        if path and os.path.isfile(path):
            return path
    return ""


def compile_mock_icd(work_dir: str) -> tuple:
    """Compile openxr_mock_icd.c with -Wall -Wextra -Werror and write XR_RUNTIME_JSON."""
    icd_so = os.path.join(work_dir, "openxr_mock_icd.so")
    runtime_json = os.path.join(work_dir, "openxr_mock_runtime.json")
    cmd = [
        "cc",
        "-std=c11",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-shared",
        "-fPIC",
        ICD_SRC,
        "-lGL",
        "-lm",
        "-o",
        icd_so,
    ]
    res = subprocess.run(cmd, cwd=REPO_ROOT, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(
            f"Failed to compile openxr_mock_icd.c:\nSTDOUT:\n{res.stdout}\nSTDERR:\n{res.stderr}"
        )
    manifest = {
        "file_format_version": "1.0.0",
        "runtime": {
            "library_path": icd_so,
        },
    }
    with open(runtime_json, "w", encoding="utf-8") as f:
        json.dump(manifest, f, indent=2)
    return icd_so, runtime_json


def binary_links_openxr(bin_path: str) -> bool:
    """Verify the desktop binary is actually linked against libopenxr_loader."""
    if not (os.path.isfile(bin_path) and os.access(bin_path, os.X_OK)):
        return False
    res = subprocess.run(["ldd", bin_path], capture_output=True, text=True)
    return res.returncode == 0 and "libopenxr_loader" in res.stdout


def ensure_openxr_binary() -> str:
    """Return path to NEXUS_ENABLE_OPENXR=1 binary, building it if needed."""
    prebuilt = os.environ.get("NEXUS_OPENXR_BIN", "")
    if prebuilt:
        if not binary_links_openxr(prebuilt):
            raise RuntimeError(
                f"NEXUS_OPENXR_BIN={prebuilt!r} is missing or not linked with libopenxr_loader"
            )
        return prebuilt

    if binary_links_openxr(DEFAULT_OXR_BIN):
        return DEFAULT_OXR_BIN

    env = os.environ.copy()
    env["OUT_DIR"] = DEFAULT_OXR_OUT_DIR
    env["NEXUS_ENABLE_OPENXR"] = "1"
    res = subprocess.run(["bash", BUILD_SH], cwd=REPO_ROOT, env=env, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(
            f"NEXUS_ENABLE_OPENXR=1 build failed:\nSTDOUT:\n{res.stdout}\nSTDERR:\n{res.stderr}"
        )
    if not binary_links_openxr(DEFAULT_OXR_BIN):
        raise RuntimeError(f"Built {DEFAULT_OXR_BIN} does not link libopenxr_loader")
    return DEFAULT_OXR_BIN


def find_ui_hit(app_state: dict, target_action: str):
    """Locate a projected 3D UI hit button by its action string (`a`)."""
    for h in app_state.get("hits", []):
        if h.get("a") == target_action:
            nx, ny = h.get("nx", -1.0), h.get("ny", -1.0)
            if 0.02 <= nx <= 0.98 and 0.02 <= ny <= 0.98:
                return h
    return None


class OpenXrDesktopDriver:
    """Hidden & muted stdin-driven controller for nexus-desktop-gl with OpenXR."""

    def __init__(
        self,
        bin_path: str,
        runtime_json: str,
        oxr_log_path: str,
        work_dir: str,
        extra_env: dict = None,
    ):
        self.bin_path = bin_path
        self.runtime_json = runtime_json
        self.oxr_log_path = oxr_log_path
        self.work_dir = work_dir
        self.extra_env = dict(extra_env or {})
        self.stderr_log_path = os.path.join(work_dir, "client_stderr.log")
        self._stderr_file = None
        self.proc = None
        self.mcp_port = 0
        self.vr_started = False
        self.stderr_tail = ""

    def start(self):
        env = os.environ.copy()
        env["NEXUS_HIDDEN"] = "1"
        env["SDL_AUDIODRIVER"] = "dummy"
        env["NEXUS_MUTE"] = "1"
        env["NEXUS_OFFLINE"] = "1"
        env["NEXUS_DRIVE_STDIN"] = "1"
        env["NEXUS_DRIVE_DIR"] = self.work_dir
        env["NEXUS_DATA_DIR"] = os.path.join(self.work_dir, "data")
        env["XR_RUNTIME_JSON"] = self.runtime_json
        env["NEXUS_OXR_LOG"] = self.oxr_log_path
        env["NEXUS_OXR_EYE_W"] = "512"
        env["NEXUS_OXR_EYE_H"] = "512"
        # XR_KHR_opengl_enable Xlib binding requires SDL2 X11 windowing on XWayland/X11 hosts
        if env.get("DISPLAY") and "SDL_VIDEODRIVER" not in env:
            env["SDL_VIDEODRIVER"] = "x11"
        env.update(self.extra_env)

        self._stderr_file = open(self.stderr_log_path, "w+", encoding="utf-8")
        self.proc = subprocess.Popen(
            [self.bin_path, "--offline", "--mute", "--room", "openxr-e2e"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=self._stderr_file,
            text=True,
            bufsize=1,
            env=env,
            cwd=os.path.dirname(self.bin_path),
        )
        deadline = time.monotonic() + 30.0
        while time.monotonic() < deadline:
            line = self.proc.stdout.readline()
            if not line:
                err = self.read_stderr()
                raise RuntimeError(
                    f"nexus-desktop-gl exited prematurely (rc={self.proc.poll()}):\n{err}"
                )
            s = line.strip()
            if s.startswith("READY"):
                for tok in s.split():
                    if tok.startswith("mcp_port="):
                        self.mcp_port = int(tok.split("=", 1)[1])
                return
        raise TimeoutError("Timed out waiting for READY from nexus-desktop-gl")

    def read_stderr(self) -> str:
        if not os.path.isfile(self.stderr_log_path):
            return ""
        if self._stderr_file is not None:
            try:
                self._stderr_file.flush()
            except Exception:
                pass
        with open(self.stderr_log_path, "r", encoding="utf-8", errors="replace") as f:
            return f.read()

    def count_oxr_entrypoints(self) -> dict:
        """Count Monado OXR_DEBUG_ENTRYPOINTS=1 calls recorded in client stderr."""
        counts = {}
        for raw in self.read_stderr().splitlines():
            s = raw.strip()
            if s.startswith("xr") and " " not in s and "\t" not in s:
                counts[s] = counts.get(s, 0) + 1
        return counts

    def send(self, cmd: str) -> str:
        if not self.proc or self.proc.poll() is not None:
            raise RuntimeError(f"Process is not running (rc={self.proc.poll() if self.proc else None})")
        self.proc.stdin.write(cmd + "\n")
        self.proc.stdin.flush()
        while True:
            line = self.proc.stdout.readline()
            if not line:
                err = self.read_stderr()
                raise RuntimeError(f"EOF on command {cmd!r} (rc={self.proc.poll()}):\n{err}")
            s = line.strip()
            if s.startswith(("OK", "ERR", "STATE ", "CLIP ", "DB ", "RELAY ", "AUDIO ", "VOICE ")):
                return s

    def step(self, n: int = 1):
        resp = self.send(f"STEP {int(n)} 0 0 0")
        if not resp.startswith("OK"):
            raise RuntimeError(f"STEP {n} failed: {resp}")

    def key(self, name: str, ctrl: int = 0):
        resp = self.send(f"KEY {name} {ctrl}")
        if not resp.startswith("OK"):
            raise RuntimeError(f"KEY {name} failed: {resp}")

    def click(self, nx: float, ny: float, btn: int = 0):
        resp = self.send(f"CLICK {btn} {nx:.5f} {ny:.5f}")
        if not resp.startswith("OK"):
            raise RuntimeError(f"CLICK failed: {resp}")

    def state(self) -> dict:
        resp = self.send("STATE")
        if not resp.startswith("STATE "):
            raise RuntimeError(f"Unexpected STATE reply: {resp}")
        return json.loads(resp[6:])

    def enter_vr(self) -> str:
        """Enter OpenXR VR via ENTER_VR stdin command (fallback to Dash Settings button)."""
        resp = self.send("ENTER_VR")
        if resp.startswith("OK"):
            self.vr_started = True
            return resp
        if resp != "ERR unknown_cmd":
            raise RuntimeError(f"ENTER_VR command failed: {resp}")
        # Fallback for binaries that only expose VR entry via Dash Settings "host:enter_vr"
        self.key("tab")
        self.step(3)
        st = self.state()
        app = st.get("app", {})
        if app.get("ui", {}).get("dashTab") != "settings":
            h_tab = find_ui_hit(app, "dash_tab:settings")
            if h_tab is None:
                raise RuntimeError("Missing dash_tab:settings hit while entering VR")
            self.click(h_tab["nx"], h_tab["ny"])
            self.step(2)
            app = self.state().get("app", {})
        h_vr = find_ui_hit(app, "host:enter_vr")
        if h_vr is None:
            raise RuntimeError("Missing host:enter_vr button on Dash Settings tab")
        self.click(h_vr["nx"], h_vr["ny"])
        self.step(2)
        self.key("escape")
        self.step(2)
        self.vr_started = True
        return "OK (via host:enter_vr)"

    def read_oxr_log(self) -> dict:
        if not os.path.isfile(self.oxr_log_path):
            return {}
        with open(self.oxr_log_path, "r", encoding="utf-8") as f:
            return json.load(f)

    def _close_pipes(self):
        if self.proc:
            for stream in (self.proc.stdin, self.proc.stdout, self.proc.stderr):
                if stream is not None:
                    try:
                        stream.close()
                    except Exception:
                        pass
        if self._stderr_file is not None:
            try:
                self._stderr_file.close()
            except Exception:
                pass
            self._stderr_file = None

    def quit(self) -> int:
        if not self.proc:
            return 0
        if self.proc.poll() is None:
            try:
                resp = self.send("QUIT")
                if not resp.startswith("OK"):
                    raise RuntimeError(f"QUIT returned {resp}")
            except Exception:
                pass
            try:
                rc = self.proc.wait(timeout=15.0)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                rc = self.proc.wait(timeout=5.0)
        else:
            rc = self.proc.returncode
        self.stderr_tail = self.read_stderr()
        self._close_pipes()
        self.proc = None
        self.vr_started = False
        return rc

    def force_close(self):
        if self.proc and self.proc.poll() is None:
            try:
                self.proc.terminate()
                self.proc.wait(timeout=5.0)
            except Exception:
                self.proc.kill()
                self.proc.wait(timeout=5.0)
        self._close_pipes()
        self.proc = None


class TestOpenXrStereoE2E(unittest.TestCase):
    """Real OpenXR 1.1 headless stereo + 6DoF controller E2E tests via libopenxr_loader.so.1."""

    work_dir = ""
    runtime_json = ""
    oxr_log_path = ""
    bin_path = ""
    using_monado = False
    monado_proc = None
    monado_log_path = ""
    monado_log_file = None
    monado_runtime_dir = ""
    drv = None

    @classmethod
    def setUpClass(cls):
        cls.work_dir = tempfile.mkdtemp(prefix="nexus-openxr-e2e-")
        cls.oxr_log_path = os.path.join(cls.work_dir, "oxr_telemetry.json")
        extra_env = {}

        use_monado_env = os.environ.get("NEXUS_USE_MONADO", "0") == "1"
        if use_monado_env:
            monado_bin = shutil.which("monado-service")
            monado_manifest = find_monado_manifest()
            if not monado_bin or not monado_manifest:
                raise RuntimeError(
                    f"NEXUS_USE_MONADO=1 requested, but Monado is not installed "
                    f"(monado-service={monado_bin!r}, manifest={monado_manifest!r})"
                )
            cls.using_monado = True
            cls.runtime_json = monado_manifest
            cls.monado_runtime_dir = os.path.join(cls.work_dir, "xdg_rt")
            os.makedirs(cls.monado_runtime_dir, mode=0o700, exist_ok=True)
            cls.monado_log_path = os.path.join(cls.work_dir, "monado_service.log")
            cls.monado_log_file = open(cls.monado_log_path, "w+", encoding="utf-8")

            menv = os.environ.copy()
            menv["XDG_RUNTIME_DIR"] = cls.monado_runtime_dir
            menv["XRT_COMPOSITOR_NULL"] = "1"
            menv["XRT_COMPOSITOR_NULL_FPS"] = "90"
            menv["SIMULATED_ENABLE"] = "1"
            menv["SIMULATED_LEFT"] = "simple"
            menv["SIMULATED_RIGHT"] = "simple"
            menv["XRT_DEBUG_GUI"] = "0"
            menv["XRT_NO_STDIN"] = "1"
            menv["XRT_LOG"] = "info"
            cls.monado_proc = subprocess.Popen(
                [monado_bin],
                stdout=cls.monado_log_file,
                stderr=subprocess.STDOUT,
                env=menv,
            )
            sock_path = os.path.join(cls.monado_runtime_dir, "monado_comp_ipc")
            deadline = time.monotonic() + 10.0
            while time.monotonic() < deadline:
                if cls.monado_proc.poll() is not None:
                    cls.monado_log_file.flush()
                    with open(cls.monado_log_path, "r", encoding="utf-8", errors="replace") as f:
                        mlog = f.read()
                    raise RuntimeError(
                        f"monado-service exited prematurely (rc={cls.monado_proc.returncode}):\n{mlog}"
                    )
                if os.path.exists(sock_path):
                    break
                time.sleep(0.05)
            else:
                raise TimeoutError(f"Timed out waiting for Monado IPC socket at {sock_path}")

            extra_env["XDG_RUNTIME_DIR"] = cls.monado_runtime_dir
            extra_env["OXR_DEBUG_ENTRYPOINTS"] = "1"
            extra_env["XRT_LOG"] = "warn"
        else:
            _, cls.runtime_json = compile_mock_icd(cls.work_dir)

        cls.bin_path = ensure_openxr_binary()
        cls.drv = OpenXrDesktopDriver(
            cls.bin_path,
            cls.runtime_json,
            cls.oxr_log_path,
            cls.work_dir,
            extra_env=extra_env,
        )
        cls.drv.start()

    @classmethod
    def tearDownClass(cls):
        if cls.drv is not None:
            cls.drv.force_close()
            cls.drv = None
        if cls.monado_proc is not None:
            try:
                cls.monado_proc.terminate()
                cls.monado_proc.wait(timeout=5.0)
            except Exception:
                cls.monado_proc.kill()
            cls.monado_proc = None
        if cls.monado_log_file is not None:
            try:
                cls.monado_log_file.close()
            except Exception:
                pass
            cls.monado_log_file = None
        if cls.work_dir and os.path.isdir(cls.work_dir):
            shutil.rmtree(cls.work_dir, ignore_errors=True)

    def _read_monado_log(self) -> str:
        if not self.monado_log_path or not os.path.isfile(self.monado_log_path):
            return ""
        if self.monado_log_file is not None:
            try:
                self.monado_log_file.flush()
            except Exception:
                pass
        with open(self.monado_log_path, "r", encoding="utf-8", errors="replace") as f:
            return f.read()

    def _assert_no_monado_errors(self):
        stderr = self.drv.read_stderr()
        bad = [
            ln for ln in stderr.splitlines()
            if "XR_ERROR_" in ln or "ERROR [" in ln or "ERROR in xr" in ln
        ]
        self.assertEqual(bad, [], f"Monado OpenXR errors observed in client stderr: {bad}")

    def _ensure_vr_active(self):
        if self.drv.proc is None:
            self.drv.start()
        if not self.drv.vr_started:
            self.drv.enter_vr()
            self.drv.step(3)

    def test_01_openxr_loader_negotiation_and_session_boot(self):
        """Real libopenxr_loader.so.1 negotiates ICD, creates XR_KHR_opengl_enable session & stereo swapchains, reaches FOCUSED."""
        self._ensure_vr_active()
        st = self.drv.state()
        self.assertEqual(st["gl_error"], 0, f"Unexpected OpenGL error during OpenXR boot: {st}")
        self.assertEqual(st["audio_muted"], 1, "Automated OpenXR E2E must remain 100% muted")

        status_msg = st.get("app", {}).get("statusMsg", "")
        self.assertNotIn("no VR headset", status_msg, f"OpenXR init failed: {status_msg}")
        self.assertNotIn("OpenXR disabled", status_msg, f"Binary built without OpenXR: {status_msg}")

        if not self.using_monado:
            log = self.drv.read_oxr_log()
            self.assertTrue(log.get("negotiated"), f"Loader negotiation not recorded: {log}")
            self.assertEqual(log.get("loader_runtime_version"), 1)
            self.assertTrue(log.get("opengl_ext_enabled"), "XR_KHR_opengl_enable must be enabled")
            self.assertGreaterEqual(log.get("instance_created", 0), 1)
            self.assertGreaterEqual(log.get("system_queried", 0), 1)
            self.assertGreaterEqual(log.get("gl_reqs_queried", 0), 1)
            self.assertGreaterEqual(log.get("session_created", 0), 1)
            self.assertTrue(log.get("glx_display_valid"), "GLX Display binding must be non-null")
            self.assertTrue(log.get("glx_context_valid"), "GLX Context binding must be non-null")
            self.assertEqual(log.get("swapchains_created"), 2, "Must create left + right stereo swapchains")
            self.assertGreaterEqual(log.get("swapchain_textures_allocated", 0), 6)
            self.assertGreater(log.get("swapchain_widths", [0, 0])[0], 0)
            self.assertGreater(log.get("swapchain_widths", [0, 0])[1], 0)
            self.assertGreaterEqual(log.get("interaction_profiles_suggested", 0), 1)
            self.assertGreaterEqual(log.get("action_sets_attached", 0), 1)
            self.assertEqual(log.get("action_spaces_created"), 2)

            transitions = log.get("state_transitions", [])
            self.assertIn("READY", transitions, f"Session never hit READY: {transitions}")
            self.assertIn("SYNCHRONIZED", transitions, f"Session never hit SYNCHRONIZED: {transitions}")
            self.assertIn("VISIBLE", transitions, f"Session never hit VISIBLE: {transitions}")
            self.assertIn("FOCUSED", transitions, f"Session never hit FOCUSED: {transitions}")
            self.assertEqual(log.get("session_state"), "FOCUSED")
            self.assertEqual(log.get("gl_errors"), 0, f"ICD observed GL errors: {log}")
            self.assertEqual(log.get("xr_errors"), 0, f"ICD observed XR errors: {log}")
        else:
            mlog = self._read_monado_log()
            self.assertIn("Null compositor starting", mlog, f"Monado not running null compositor:\n{mlog}")
            self.assertIn("Simulated HMD", mlog, f"Monado missing Simulated HMD:\n{mlog}")
            self.assertIn("Simple Controller (Simulated)", mlog, f"Monado missing simulated controllers:\n{mlog}")
            self.assertIn("Client 1 connected", mlog, f"Client did not connect to Monado:\n{mlog}")

            ep = self.drv.count_oxr_entrypoints()
            self.assertEqual(ep.get("xrCreateInstance", 0), 1, f"xrCreateInstance count wrong: {ep}")
            self.assertEqual(ep.get("xrGetSystem", 0), 1, f"xrGetSystem count wrong: {ep}")
            self.assertEqual(ep.get("xrGetOpenGLGraphicsRequirementsKHR", 0), 1, f"GL reqs missing: {ep}")
            self.assertEqual(ep.get("xrCreateSession", 0), 1, f"xrCreateSession count wrong: {ep}")
            self.assertEqual(ep.get("xrCreateSwapchain", 0), 2, f"Must create 2 stereo swapchains: {ep}")
            self.assertGreaterEqual(ep.get("xrSuggestInteractionProfileBindings", 0), 1, f"Bindings missing: {ep}")
            self.assertEqual(ep.get("xrAttachSessionActionSets", 0), 1, f"Action sets not attached: {ep}")
            self.assertEqual(ep.get("xrCreateActionSpace", 0), 2, f"Hand action spaces missing: {ep}")
            self.assertEqual(ep.get("xrBeginSession", 0), 1, f"Session did not begin: {ep}")
            self.assertGreaterEqual(ep.get("xrSyncActions", 0), 1, f"Session never reached FOCUSED: {ep}")
            self._assert_no_monado_errors()

    def test_02_stereo_dual_eye_frame_submission_and_parallax(self):
        """Runs >= 8 stereo frames verifying left+right swapchain acquire/render/release/submit with 64mm binocular IPD."""
        self._ensure_vr_active()
        self.drv.step(10)
        st = self.drv.state()
        self.assertEqual(st["gl_error"], 0, f"GL error during stereo frame submission: {st}")

        if not self.using_monado:
            log = self.drv.read_oxr_log()
            self.assertGreaterEqual(log.get("frames_waited", 0), 8, f"Too few xrWaitFrame calls: {log}")
            self.assertGreaterEqual(log.get("frames_begun", 0), 8, f"Too few xrBeginFrame calls: {log}")
            self.assertGreaterEqual(log.get("frames_ended", 0), 8, f"Too few xrEndFrame calls: {log}")
            self.assertGreaterEqual(
                log.get("stereo_frames_submitted", 0),
                8,
                f"Expected >= 8 dual-eye stereo frames submitted: {log}",
            )
            acquires = log.get("swapchain_acquires", [0, 0])
            waits = log.get("swapchain_waits", [0, 0])
            releases = log.get("swapchain_releases", [0, 0])
            self.assertGreaterEqual(acquires[0], 8, f"Left eye acquires too low: {acquires}")
            self.assertGreaterEqual(acquires[1], 8, f"Right eye acquires too low: {acquires}")
            self.assertEqual(waits, acquires, f"Wait/acquire mismatch: {waits} vs {acquires}")
            self.assertEqual(releases, acquires, f"Release/acquire mismatch: {releases} vs {acquires}")

            self.assertEqual(log.get("last_layer_count"), 1)
            self.assertEqual(log.get("last_view_count"), 2)

            ipd = log.get("last_ipd_m", 0.0)
            self.assertAlmostEqual(ipd, 0.064, places=3, msg=f"Expected 64mm IPD, got {ipd}")
            lpos = log.get("last_left_eye_pos", [0.0, 0.0, 0.0])
            rpos = log.get("last_right_eye_pos", [0.0, 0.0, 0.0])
            self.assertLess(lpos[0], 0.0, f"Left eye X should be negative: {lpos}")
            self.assertGreater(rpos[0], 0.0, f"Right eye X should be positive: {rpos}")

            lfov = log.get("last_left_fov", [0.0, 0.0, 0.0, 0.0])
            rfov = log.get("last_right_fov", [0.0, 0.0, 0.0, 0.0])
            self.assertFalse(
                math.isclose(abs(lfov[0]), abs(lfov[1]), abs_tol=1e-3),
                f"Expected asymmetric left FoV: {lfov}",
            )
            self.assertAlmostEqual(lfov[0], -rfov[1], places=3, msg="Stereo FoVs must mirror horizontally")
            self.assertEqual(log.get("gl_errors"), 0)
            self.assertEqual(log.get("xr_errors"), 0)
        else:
            ep = self.drv.count_oxr_entrypoints()
            self.assertGreaterEqual(ep.get("xrWaitFrame", 0), 8, f"Too few xrWaitFrame calls: {ep}")
            self.assertGreaterEqual(ep.get("xrBeginFrame", 0), 8, f"Too few xrBeginFrame calls: {ep}")
            self.assertGreaterEqual(ep.get("xrEndFrame", 0), 8, f"Too few xrEndFrame calls: {ep}")
            self.assertGreaterEqual(ep.get("xrLocateViews", 0), 8, f"Too few stereo xrLocateViews calls: {ep}")
            acq = ep.get("xrAcquireSwapchainImage", 0)
            wait = ep.get("xrWaitSwapchainImage", 0)
            rel = ep.get("xrReleaseSwapchainImage", 0)
            self.assertGreaterEqual(acq, 16, f"Expected >= 16 stereo swapchain acquires (2 eyes x 8 frames): {ep}")
            self.assertEqual(wait, acq, f"Swapchain wait/acquire mismatch: {wait} vs {acq}")
            self.assertEqual(rel, acq, f"Swapchain release/acquire mismatch: {rel} vs {acq}")
            self._assert_no_monado_errors()

    def test_03_6dof_controller_pose_and_3d_ui_laser_interaction(self):
        """Opens 3D Dash (Tab) and verifies 6DoF controller aim poses & trigger clicks flow into NexusApp WorldspaceUi."""
        self._ensure_vr_active()
        pre_log = self.drv.read_oxr_log() if not self.using_monado else {}
        pre_ep = self.drv.count_oxr_entrypoints() if self.using_monado else {}
        pre_syncs = pre_log.get("action_syncs", 0)
        pre_loc = pre_log.get("hand_space_locates", [0, 0])
        pre_trig_reads = pre_log.get("trigger_reads", 0)

        # Open 3D Worldspace Curved Dash via Tab (idempotent if already open)
        if not self.drv.state().get("app", {}).get("ui", {}).get("dashOpen"):
            self.drv.key("tab")
            self.drv.step(2)
        st_open = self.drv.state()
        self.assertEqual(st_open["gl_error"], 0, f"GL error opening 3D Dash in VR: {st_open}")
        self.assertTrue(
            st_open.get("app", {}).get("ui", {}).get("dashOpen"),
            f"3D Dash failed to open under OpenXR: {st_open}",
        )

        # Step 8 stereo frames so scripted 6DoF right controller sweeps & clicks trigger (0 -> 1 -> 0)
        self.drv.step(8)
        st_after = self.drv.state()
        self.assertEqual(st_after["gl_error"], 0, f"GL error during 6DoF laser interaction: {st_after}")
        cpos = st_after.get("app", {}).get("charPos", [0.0, 0.0, 0.0])
        self.assertTrue(all(math.isfinite(v) for v in cpos), f"Non-finite character pos: {cpos}")

        if not self.using_monado:
            log = self.drv.read_oxr_log()
            self.assertGreaterEqual(
                log.get("action_syncs", 0),
                pre_syncs + 8,
                f"Expected >= 8 xrSyncActions frames during Dash interaction: {log}",
            )
            loc = log.get("hand_space_locates", [0, 0])
            self.assertGreaterEqual(loc[0], pre_loc[0] + 8, f"Left hand space not located: {loc}")
            self.assertGreaterEqual(loc[1], pre_loc[1] + 8, f"Right hand space not located: {loc}")
            self.assertGreaterEqual(
                log.get("trigger_reads", 0),
                pre_trig_reads + 16,
                f"Trigger float action not polled for both hands: {log}",
            )
            self.assertGreaterEqual(
                log.get("max_trigger_seen", 0.0),
                0.95,
                f"Scripted trigger pull was not observed: {log}",
            )
            self.assertGreaterEqual(
                log.get("trigger_press_events", 0),
                1,
                f"Expected >= 1 trigger click press edge: {log}",
            )
            self.assertEqual(log.get("gl_errors"), 0)
            self.assertEqual(log.get("xr_errors"), 0)
        else:
            ep = self.drv.count_oxr_entrypoints()
            self.assertGreaterEqual(
                ep.get("xrSyncActions", 0),
                pre_ep.get("xrSyncActions", 0) + 8,
                f"Expected >= 8 xrSyncActions frames during Dash interaction: {ep}",
            )
            self.assertGreaterEqual(
                ep.get("xrLocateSpace", 0),
                pre_ep.get("xrLocateSpace", 0) + 24,
                f"Expected head + left/right hand space locates over 8 frames: {ep}",
            )
            self.assertGreaterEqual(
                ep.get("xrGetActionStateFloat", 0),
                pre_ep.get("xrGetActionStateFloat", 0) + 16,
                f"Trigger/grip/thumbstick float actions not polled: {ep}",
            )
            self.assertGreaterEqual(
                ep.get("xrGetActionStateBoolean", 0),
                pre_ep.get("xrGetActionStateBoolean", 0) + 16,
                f"Primary button boolean actions not polled: {ep}",
            )
            self._assert_no_monado_errors()

        # Close Dash cleanly
        self.drv.key("escape")
        self.drv.step(2)
        self.assertEqual(self.drv.state()["gl_error"], 0)

    def test_04_clean_openxr_session_teardown(self):
        """Cleanly exits (QUIT) and verifies xrEndSession/xrDestroySwapchain/xrDestroySession/xrDestroyInstance."""
        self._ensure_vr_active()
        rc = self.drv.quit()
        self.assertEqual(
            rc,
            0,
            f"Expected clean exit code 0 on QUIT, got {rc}\nSTDERR:\n{self.drv.stderr_tail}",
        )

        if not self.using_monado:
            log = self.drv.read_oxr_log()
            self.assertGreaterEqual(log.get("session_ended", 0), 1, f"xrEndSession not called: {log}")
            self.assertEqual(
                log.get("swapchains_destroyed"),
                log.get("swapchains_created"),
                f"Leaked OpenXR swapchains on teardown: {log}",
            )
            self.assertEqual(
                log.get("swapchain_textures_deleted"),
                log.get("swapchain_textures_allocated"),
                f"Leaked OpenGL swapchain textures on teardown: {log}",
            )
            self.assertEqual(
                log.get("action_sets_destroyed"),
                log.get("action_sets_created"),
                f"Leaked XrActionSet on teardown: {log}",
            )
            self.assertEqual(
                log.get("actions_destroyed"),
                log.get("actions_created"),
                f"Leaked XrAction handles on teardown: {log}",
            )
            self.assertEqual(
                log.get("session_destroyed"),
                log.get("session_created"),
                f"xrDestroySession not called cleanly: {log}",
            )
            self.assertEqual(
                log.get("instance_destroyed"),
                log.get("instance_created"),
                f"xrDestroyInstance not called cleanly: {log}",
            )
            self.assertEqual(log.get("gl_errors"), 0, f"GL errors during teardown: {log}")
            self.assertEqual(log.get("xr_errors"), 0, f"XR errors during teardown: {log}")
        else:
            ep = self.drv.count_oxr_entrypoints()
            self.assertGreaterEqual(ep.get("xrRequestExitSession", 0), 1, f"xrRequestExitSession not called: {ep}")
            self.assertEqual(ep.get("xrEndSession", 0), 1, f"xrEndSession not called cleanly: {ep}")
            self.assertEqual(
                ep.get("xrDestroySwapchain", 0),
                ep.get("xrCreateSwapchain", 0),
                f"Leaked swapchains on Monado teardown: {ep}",
            )
            self.assertEqual(
                ep.get("xrDestroyAction", 0),
                ep.get("xrCreateAction", 0),
                f"Leaked XrAction handles on Monado teardown: {ep}",
            )
            self.assertEqual(
                ep.get("xrDestroyActionSet", 0),
                ep.get("xrCreateActionSet", 0),
                f"Leaked XrActionSet on Monado teardown: {ep}",
            )
            self.assertEqual(
                ep.get("xrDestroySpace", 0),
                ep.get("xrCreateReferenceSpace", 0) + ep.get("xrCreateActionSpace", 0),
                f"Leaked XrSpace handles on Monado teardown: {ep}",
            )
            self.assertEqual(
                ep.get("xrDestroySession", 0),
                ep.get("xrCreateSession", 0),
                f"xrDestroySession not called cleanly: {ep}",
            )
            self.assertEqual(
                ep.get("xrDestroyInstance", 0),
                ep.get("xrCreateInstance", 0),
                f"xrDestroyInstance not called cleanly: {ep}",
            )
            self._assert_no_monado_errors()


if __name__ == "__main__":
    unittest.main(verbosity=2)
