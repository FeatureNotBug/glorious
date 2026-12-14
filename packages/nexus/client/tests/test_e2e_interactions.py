#!/usr/bin/env python3
"""
Nexus Exhaustive Per-Interaction Automated E2E Unit Test Suite
(Desktop GL + Desktop Always-On MCP + Web WebGL2).

Every single user interaction in Nexus is an isolated, individually runnable `unittest` test
executed identically across:
  1. TestDesktopGlInteractions — Native GPU Desktop (`nexus-desktop-gl`, RTX/GL3.3, hidden & muted)
  2. TestDesktopMcpServer      — Always-On Desktop MCP JSON-RPC Server (`127.0.0.1:<port>`)
  3. TestWebGl2Interactions    — Web (`docs/site/nexus/`, Headless Chromium WebGL2 1440x900, muted)

Usage:
  python3 -m unittest -v packages/nexus/client/tests/test_e2e_interactions.py
  python3 -m unittest -v packages/nexus/client/tests/test_e2e_interactions.py -k script_graph
"""

import json
import math
import os
import subprocess
import sys
import unittest
import urllib.request

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
if TESTS_DIR not in sys.path:
    sys.path.insert(0, TESTS_DIR)

from e2e_interactions import (  # noqa: E402
    DEFAULT_DESKTOP_BIN,
    KEY_A,
    KEY_CROUCH,
    KEY_D,
    KEY_JUMP,
    KEY_ROT_LEFT,
    KEY_S,
    KEY_SPRINT,
    KEY_W,
    REPO_ROOT,
    DesktopDriver,
    WebDriver,
    build_minimal_gbc1_answer42_hex,
    find_hit,
    vec_dist,
    vec_finite,
)

OUT_DIR = os.environ.get("NEXUS_E2E_OUT", "/tmp/nexus-e2e-unit")
DESKTOP_BIN = os.environ.get("NEXUS_DESKTOP_BIN", DEFAULT_DESKTOP_BIN)


def ensure_desktop_binary(bin_path: str) -> str:
    if os.path.isfile(bin_path) and os.access(bin_path, os.X_OK):
        return bin_path
    build_sh = os.path.join(REPO_ROOT, "packages", "nexus", "client", "desktop_gl", "build.sh")
    subprocess.run(["bash", build_sh], cwd=REPO_ROOT, check=True)
    return bin_path


def angle_diff(a: float, b: float) -> float:
    d = a - b
    while d > math.pi:
        d -= 2.0 * math.pi
    while d < -math.pi:
        d += 2.0 * math.pi
    return d


def horiz_dist(a, b) -> float:
    return math.hypot(a[0] - b[0], a[2] - b[2])


def reset_to_clean_world_state(drv):
    """Ensure every unit test starts with no stray UI panels, text focus, drag, or pointer lock."""
    for _ in range(5):
        st = drv.state()
        ui = st["ui"]
        if not (ui["dashOpen"] or ui["graphOpen"] or ui["radialOpen"] or ui["chatOpen"] or ui["textFocused"]):
            break
        drv.key("escape")
        drv.step(2)
    if drv.platform == "desktop" and drv.state().get("pointerLocked"):
        drv.key("escape")
        drv.step(1)
    if drv.state().get("debugMode", 0) != 0:
        for _ in range(6):
            if drv.state()["debugMode"] == 0:
                break
            drv.key("v")
            drv.step(1)
    # Stand up from sit emote if seated so locomotion tests are unaffected
    if drv.state().get("emote", 0) == 3:
        drv.key("0")
        drv.step(2)


class UnifiedInteractionTestMixin:
    """One isolated unit test per interaction — executed on both Desktop GL and Web WebGL2."""

    drv = None

    def setUp(self):
        reset_to_clean_world_state(self.drv)

    # ---- Shared helpers ----

    def _ensure_third_person(self):
        st = self.drv.state()
        if st["firstPerson"] or st["camTargetDist"] < 1.2:
            for _ in range(14):
                self.drv.wheel(-1)
                self.drv.step(1)
            self.drv.step(10)

    def _primary_world_click(self):
        if self.drv.platform == "desktop":
            if not self.drv.state()["pointerLocked"]:
                self.drv.click(0.5, 0.5, btn=0)
                self.drv.step(1)
            self.drv.click(0.5, 0.5, btn=0)
            self.drv.step(2)
            self.drv.key("escape")
            self.drv.step(1)
        else:
            self.drv.click(0.5, 0.5, btn=0)
            self.drv.step(2)

    def _open_dash_tab(self, tab: str):
        self.drv.key("tab")
        self.drv.step(3)
        st = self.drv.state()
        self.assertTrue(st["ui"]["dashOpen"], "Dash failed to open")
        if st["ui"]["dashTab"] != tab:
            h_tab = find_hit(st, f"dash_tab:{tab}")
            self.assertIsNotNone(h_tab, f"Missing dash_tab:{tab} hit")
            self.drv.click(h_tab["nx"], h_tab["ny"])
            self.drv.step(2)
        st2 = self.drv.state()
        self.assertEqual(st2["ui"]["dashTab"], tab)
        return st2

    def _open_radial_root(self):
        self.drv.key("grave")
        self.drv.step(3)
        st = self.drv.state()
        self.assertTrue(st["ui"]["radialOpen"], "Radial menu failed to open")
        if st["ui"]["radialMenuId"] == "context":
            h_root = find_hit(st, "sub:root")
            self.assertIsNotNone(h_root, "Context radial missing sub:root petal")
            self.drv.click(h_root["nx"], h_root["ny"])
            self.drv.step(2)
            st = self.drv.state()
        self.assertEqual(st["ui"]["radialMenuId"], "root")
        return st

    def _open_script_graph(self):
        self.drv.key("k")
        self.drv.step(4)
        st = self.drv.state()
        self.assertTrue(st["ui"]["graphOpen"], "K must open Script-Graph")
        self.assertGreaterEqual(st["ui"]["graphTiles"], 3)
        return st

    def _focus_first_code_tile(self):
        st = self._open_script_graph()
        h_tile = find_hit(st, "focus_tile:", prefix=True)
        self.assertIsNotNone(h_tile, "No focus_tile hit on screen")
        self.drv.click(h_tile["nx"], h_tile["ny"])
        self.drv.step(2)
        st_f = self.drv.state()
        self.assertTrue(st_f["ui"]["textFocused"])
        self.assertEqual(st_f["ui"]["focusKind"], "tile")
        return st_f

    # =========================================================================
    # A. Locomotion, Camera & Cursor (23 unit tests)
    # =========================================================================

    def test_01_initial_spawn_state(self):
        st = self.drv.state()
        self.assertTrue(vec_finite(st["charPos"]), f"Non-finite charPos: {st['charPos']}")
        self.assertFalse(st["ui"]["dashOpen"])
        self.assertFalse(st["ui"]["graphOpen"])
        self.assertFalse(st["ui"]["radialOpen"])
        self.assertFalse(st["ui"]["chatOpen"])

    def test_02_desktop_cursor_capture_lmb(self):
        if self.drv.platform != "desktop":
            self.skipTest("Desktop-only SDL cursor capture")
        self.assertFalse(self.drv.state()["pointerLocked"])
        self.drv.click(0.5, 0.5, btn=0)
        self.drv.step(2)
        self.assertTrue(self.drv.state()["pointerLocked"], "Desktop LMB must capture cursor")

    def test_03_desktop_cursor_release_esc(self):
        if self.drv.platform != "desktop":
            self.skipTest("Desktop-only SDL cursor release")
        self.drv.click(0.5, 0.5, btn=0)
        self.drv.step(1)
        self.assertTrue(self.drv.state()["pointerLocked"])
        self.drv.key("escape")
        self.drv.step(1)
        self.assertFalse(self.drv.state()["pointerLocked"], "Esc must release cursor")

    def test_04_desktop_cursor_release_focus_lost(self):
        if self.drv.platform != "desktop":
            self.skipTest("Desktop-only SDL FOCUS_LOST release")
        self.drv.click(0.5, 0.5, btn=0)
        self.drv.step(1)
        self.assertTrue(self.drv.state()["pointerLocked"])
        self.drv.focus_lost()
        self.drv.step(1)
        self.assertFalse(self.drv.state()["pointerLocked"], "FOCUS_LOST must release cursor")

    def test_05_camera_mouse_look_orbit(self):
        st0 = self.drv.state()
        if self.drv.platform == "desktop":
            self.drv.click(0.5, 0.5, btn=0)
            self.drv.step(2)
            st = self.drv.state()
            self.assertTrue(st["pointerLocked"])
            yaw0, pitch0 = st["camYaw"], st["camPitch"]
            for _ in range(5):
                self.drv.mouse_move(0.5, 0.5, dx=24, dy=-4)
                self.drv.step(1)
            st1 = self.drv.state()
            self.assertGreater(abs(angle_diff(st1["camYaw"], yaw0)), 0.05)
            self.assertGreater(abs(st1["camPitch"] - pitch0), 0.01)
        else:
            yaw0, pitch0 = st0["camYaw"], st0["camPitch"]
            self.drv.drag(0.5, 0.5, 0.62, 0.44, steps=6, btn=2)
            st1 = self.drv.state()
            self.assertGreater(abs(angle_diff(st1["camYaw"], yaw0)), 0.05)
            self.assertGreater(abs(st1["camPitch"] - pitch0), 0.01)

    def test_06_camera_rmb_drag_orbit(self):
        st0 = self.drv.state()
        self.assertFalse(st0["pointerLocked"])
        yaw0 = st0["camYaw"]
        self.drv.drag(0.5, 0.5, 0.64, 0.46, steps=8, btn=2)
        st1 = self.drv.state()
        self.assertGreater(abs(angle_diff(st1["camYaw"], yaw0)), 0.05, f"RMB drag did not orbit: {yaw0}->{st1['camYaw']}")
        self.assertFalse(st1["ui"]["radialOpen"], "RMB drag > 7px must NOT trigger radial menu")

    def test_07_camera_wheel_zoom_into_first_person(self):
        for _ in range(18):
            self.drv.wheel(1)
            self.drv.step(1)
        self.drv.step(12)
        st = self.drv.state()
        self.assertTrue(
            st["firstPerson"] or st["camTargetDist"] < 0.5,
            f"Expected 1st-person zoom: 1p={st['firstPerson']} td={st['camTargetDist']}",
        )

    def test_08_camera_wheel_zoom_out_to_third_person(self):
        for _ in range(16):
            self.drv.wheel(1)
            self.drv.step(1)
        self.drv.step(6)
        for _ in range(16):
            self.drv.wheel(-1)
            self.drv.step(1)
        self.drv.step(12)
        st = self.drv.state()
        self.assertFalse(st["firstPerson"])
        self.assertGreater(st["camTargetDist"], 1.0)

    def test_09_move_forward_w(self):
        self._ensure_third_person()
        self.drv.step(6)
        pos0 = self.drv.state()["charPos"]
        self.drv.step(14, keys=KEY_W)
        pos1 = self.drv.state()["charPos"]
        self.assertTrue(vec_finite(pos1))
        self.assertGreater(horiz_dist(pos0, pos1), 0.15, f"W did not move forward: {pos0}->{pos1}")

    def test_10_move_backward_s(self):
        self._ensure_third_person()
        self.drv.step(6)
        pos0 = self.drv.state()["charPos"]
        self.drv.step(14, keys=KEY_S)
        pos1 = self.drv.state()["charPos"]
        self.assertTrue(vec_finite(pos1))
        self.assertGreater(horiz_dist(pos0, pos1), 0.15, f"S did not move backward: {pos0}->{pos1}")

    def test_11_strafe_left_a(self):
        self._ensure_third_person()
        self.drv.step(6)
        pos0 = self.drv.state()["charPos"]
        self.drv.step(14, keys=KEY_A)
        pos1 = self.drv.state()["charPos"]
        self.assertTrue(vec_finite(pos1))
        self.assertGreater(horiz_dist(pos0, pos1), 0.15, f"A did not strafe left: {pos0}->{pos1}")

    def test_12_strafe_right_d(self):
        self._ensure_third_person()
        self.drv.step(6)
        pos0 = self.drv.state()["charPos"]
        self.drv.step(14, keys=KEY_D)
        pos1 = self.drv.state()["charPos"]
        self.assertTrue(vec_finite(pos1))
        self.assertGreater(horiz_dist(pos0, pos1), 0.15, f"D did not strafe right: {pos0}->{pos1}")

    def test_13_sprint_shift_faster_than_walk(self):
        self._ensure_third_person()
        self.drv.step(12)
        p0 = self.drv.state()["charPos"]
        self.drv.step(14, keys=KEY_W)
        p1 = self.drv.state()["charPos"]
        walk_d = horiz_dist(p0, p1)

        self.drv.step(12)
        p2 = self.drv.state()["charPos"]
        # Sprint back along the exact open ground we just walked so we never clip a wall
        self.drv.step(14, keys=KEY_S | KEY_SPRINT)
        p3 = self.drv.state()["charPos"]
        sprint_d = horiz_dist(p2, p3)

        self.assertGreater(walk_d, 0.15)
        self.assertGreater(sprint_d, walk_d * 1.15, f"Sprint not faster than walk: walk={walk_d:.3f} sprint={sprint_d:.3f}")

    def test_14_jump_space_raises_y(self):
        self.drv.step(16)
        y0 = self.drv.state()["charPos"][1]
        self.drv.step(5, keys=KEY_JUMP)
        y_air = self.drv.state()["charPos"][1]
        self.drv.step(20)
        self.assertGreater(y_air, y0 + 0.08, f"Space jump did not raise Y: {y0}->{y_air}")

    def test_15_crouch_c(self):
        self.drv.step(8)
        self.assertFalse(self.drv.state()["crouching"])
        if self.drv.platform == "desktop":
            self.drv.step(6, keys=KEY_CROUCH)
            self.assertTrue(self.drv.state()["crouching"], "C key must activate crouch")
            self.drv.step(6)
            self.assertFalse(self.drv.state()["crouching"], "Releasing C must stand up")
        else:
            self.drv.cdp.call("Input.dispatchKeyEvent", {"type": "rawKeyDown", "code": "KeyC", "key": "c"})
            self.drv.step(6)
            crouched = self.drv.state()["crouching"]
            self.drv.cdp.call("Input.dispatchKeyEvent", {"type": "keyUp", "code": "KeyC", "key": "c"})
            self.drv.step(6)
            stood = not self.drv.state()["crouching"]
            self.assertTrue(crouched, "C key must activate crouch on Web")
            self.assertTrue(stood, "Releasing C must stand up on Web")

    def test_16_rotate_avatar_q(self):
        self._ensure_third_person()
        self.drv.step(4)
        yaw0 = self.drv.state()["avatarYaw"]
        self.drv.step(12, keys=KEY_ROT_LEFT)
        yaw1 = self.drv.state()["avatarYaw"]
        self.assertGreater(abs(angle_diff(yaw1, yaw0)), 0.08, f"Q did not rotate avatar: {yaw0}->{yaw1}")

    def test_17_sit_stand_toggle_f(self):
        self.drv.key("0")
        self.drv.step(1)
        self.drv.key("f")
        self.drv.step(2)
        self.assertEqual(self.drv.state()["emote"], 3)
        self.drv.key("f")
        self.drv.step(2)
        self.assertEqual(self.drv.state()["emote"], 0)

    def test_18_emote_wave_7(self):
        self.drv.key("7")
        self.drv.step(1)
        self.assertEqual(self.drv.state()["emote"], 1)

    def test_19_emote_dance_8(self):
        self.drv.key("8")
        self.drv.step(1)
        self.assertEqual(self.drv.state()["emote"], 2)

    def test_20_emote_sit_9(self):
        self.drv.key("9")
        self.drv.step(1)
        self.assertEqual(self.drv.state()["emote"], 3)

    def test_21_emote_idle_0(self):
        self.drv.key("7")
        self.drv.step(1)
        self.assertEqual(self.drv.state()["emote"], 1)
        self.drv.key("0")
        self.drv.step(1)
        self.assertEqual(self.drv.state()["emote"], 0)

    def test_22_avatar_cycle_next_rbracket(self):
        av0 = self.drv.state()["ui"]["activeAvatarKey"]
        self.drv.key("rbracket")
        self.drv.step(15)
        av1 = self.drv.state()["ui"]["activeAvatarKey"]
        self.assertNotEqual(av1, av0, f"] did not cycle avatar: {av0}")

    def test_23_avatar_cycle_prev_lbracket(self):
        av0 = self.drv.state()["ui"]["activeAvatarKey"]
        self.drv.key("rbracket")
        self.drv.step(15)
        av1 = self.drv.state()["ui"]["activeAvatarKey"]
        self.assertNotEqual(av1, av0)
        self.drv.key("lbracket")
        self.drv.step(15)
        av2 = self.drv.state()["ui"]["activeAvatarKey"]
        self.assertEqual(av2, av0, f"[ did not cycle back: {av0}->{av1}->{av2}")

    # =========================================================================
    # B. Tools, Sandbox & World Controls (22 unit tests)
    # =========================================================================

    def test_24_tool_select_grab_1(self):
        self.drv.key("2")
        self.drv.step(1)
        self.drv.key("1")
        self.drv.step(1)
        self.assertEqual(self.drv.state()["tool"], 0)

    def test_25_tool_select_inspect_2(self):
        self.drv.key("2")
        self.drv.step(1)
        self.assertEqual(self.drv.state()["tool"], 1)

    def test_26_tool_select_toolgun_3(self):
        self.drv.key("3")
        self.drv.step(1)
        self.assertEqual(self.drv.state()["tool"], 2)

    def test_27_tool_select_joint_4(self):
        self.drv.key("4")
        self.drv.step(1)
        self.assertEqual(self.drv.state()["tool"], 3)

    def test_28_tool_select_brush_5(self):
        self.drv.key("5")
        self.drv.step(1)
        self.assertEqual(self.drv.state()["tool"], 4)

    def test_29_tool_select_brush_b(self):
        self.drv.key("1")
        self.drv.step(1)
        self.drv.key("b")
        self.drv.step(1)
        self.assertEqual(self.drv.state()["tool"], 4)

    def test_30_tool_select_signal_wire_6(self):
        self.drv.key("6")
        self.drv.step(1)
        self.assertEqual(self.drv.state()["tool"], 5)

    def test_31_tool_action_grab_throw(self):
        self.drv.key("1")
        self.drv.step(1)
        self.drv.key("p")
        self.drv.step(4)
        self._primary_world_click()
        st = self.drv.state()
        acted = (
            st["grabbedBody"] >= 0
            or "prop" in st["statusMsg"].lower()
            or "seated" in st["statusMsg"].lower()
            or "equipping" in st["statusMsg"].lower()
            or "fling" in st["statusMsg"].lower()
            or "tossed" in st["statusMsg"].lower()
            or "grabbed" in st["statusMsg"].lower()
        )
        self.assertTrue(acted, f"Grab primary action produced no response: status={st['statusMsg']!r} grabbed={st['grabbedBody']}")
        if st["grabbedBody"] >= 0:
            self._primary_world_click()
            self.assertEqual(self.drv.state()["grabbedBody"], -1)

    def test_32_tool_action_toolgun_fire(self):
        self.drv.key("3")
        self.drv.step(1)
        pre_p = self.drv.state()["props"]
        pre_b = self.drv.state()["bodies"]
        self._primary_world_click()
        st = self.drv.state()
        self.assertGreater(st["props"], pre_p, f"Toolgun fire did not spawn prop: {pre_p}->{st['props']} status={st['statusMsg']!r}")
        self.assertGreater(st["bodies"], pre_b)
        self.drv.key("1")
        self.drv.step(1)

    def test_33_tool_action_joint_use(self):
        self.drv.key("4")
        self.drv.step(1)
        pre_j = self.drv.state()["joints"]
        self._primary_world_click()
        st = self.drv.state()
        self.assertTrue(
            st["gluePending"] or st["joints"] > pre_j or "Glue:" in st["statusMsg"],
            f"Glue joint tool had no effect: pending={st['gluePending']} joints={st['joints']} status={st['statusMsg']!r}",
        )
        self.drv.key("1")
        self.drv.step(1)

    def test_34_tool_action_inspect_raycast(self):
        self.drv.key("2")
        self.drv.step(1)
        self._primary_world_click()
        st = self.drv.state()
        self.assertTrue(
            "Inspector:" in st["statusMsg"] or "Selected:" in st["statusMsg"] or st["selectedSlotId"] > 0,
            f"Inspector raycast had no effect: status={st['statusMsg']!r} slot={st['selectedSlotId']}",
        )
        self.drv.key("1")
        self.drv.step(1)

    def test_35_tool_action_brush_3d_ribbon_stroke(self):
        self.drv.key("5")
        self.drv.step(2)
        pre_strokes = self.drv.state()["brushStrokes"]
        if self.drv.platform == "desktop":
            self.drv.click(0.5, 0.5, btn=0)
            self.drv.step(1)
            self.drv.mouse_down(0, 0.5, 0.5)
            self.drv.step(1)
            for _ in range(5):
                self.drv.mouse_move(0.5, 0.5, dx=25, dy=-8)
                self.drv.step(2)
            self.drv.mouse_up(0, 0.5, 0.5)
            self.drv.step(2)
            self.drv.key("escape")
            self.drv.step(1)
        else:
            self.drv.mouse_down(0, 0.5, 0.5)
            self.drv.step(2)
            for dx_n in (0.54, 0.58, 0.62, 0.66):
                self.drv.mouse_move(dx_n, 0.48)
                self.drv.step(2)
            self.drv.mouse_up(0, 0.66, 0.48)
            self.drv.step(2)
        self.assertGreater(self.drv.state()["brushStrokes"], pre_strokes)
        self.drv.key("1")
        self.drv.step(1)

    def test_36_tool_action_signal_wire_use(self):
        self.drv.key("6")
        self.drv.step(1)
        pre_w = self.drv.state()["signalWires"]
        self._primary_world_click()
        st = self.drv.state()
        self.assertTrue(
            st["wirePending"] or st["signalWires"] > pre_w or "Wire:" in st["statusMsg"] or "Wired" in st["statusMsg"],
            f"Signal wire tool had no effect: pending={st['wirePending']} wires={st['signalWires']} status={st['statusMsg']!r}",
        )
        self.drv.key("1")
        self.drv.step(1)

    def test_37_spawn_prop_p(self):
        pre_b = self.drv.state()["bodies"]
        pre_p = self.drv.state()["props"]
        self.drv.key("p")
        self.drv.step(3)
        st = self.drv.state()
        self.assertGreater(st["bodies"], pre_b)
        self.assertGreater(st["props"], pre_p)

    def test_38_gizmo_translate_g(self):
        self.drv.key("g")
        self.drv.step(1)
        self.assertEqual(self.drv.state()["gizmo"], 0)

    def test_39_gizmo_rotate_r(self):
        self.drv.key("r")
        self.drv.step(1)
        self.assertEqual(self.drv.state()["gizmo"], 1)

    def test_40_gizmo_scale_x(self):
        self.drv.key("x")
        self.drv.step(1)
        self.assertEqual(self.drv.state()["gizmo"], 2)

    def test_41_interact_e(self):
        self.drv.key("e")
        self.drv.step(2)
        self.assertTrue(vec_finite(self.drv.state()["charPos"]))

    def test_42_toggle_mirror_l(self):
        m0 = self.drv.state()["mirror"]
        self.drv.key("l")
        self.drv.step(2)
        self.assertNotEqual(self.drv.state()["mirror"], m0)
        self.drv.key("l")
        self.drv.step(2)
        self.assertEqual(self.drv.state()["mirror"], m0)

    def test_43_toggle_bot_t(self):
        b0 = self.drv.state()["bot"]
        self.drv.key("t")
        self.drv.step(2)
        self.assertNotEqual(self.drv.state()["bot"], b0)
        self.drv.key("t")
        self.drv.step(2)
        self.assertEqual(self.drv.state()["bot"], b0)

    def test_44_cycle_debug_v(self):
        d0 = self.drv.state()["debugMode"]
        self.drv.key("v")
        self.drv.step(2)
        self.assertNotEqual(self.drv.state()["debugMode"], d0)

    def test_45_undo_redo_ctrl_z_ctrl_y(self):
        # Record a real undoable edit by spawning a gadget via Dash Inventory
        st_inv = self._open_dash_tab("inventory")
        h_g = find_hit(st_inv, "gadget:0")
        self.assertIsNotNone(h_g)
        self.drv.click(h_g["nx"], h_g["ny"])
        self.drv.step(2)
        self.drv.key("escape")
        self.drv.step(2)

        st0 = self.drv.state()
        u0, r0 = st0["undoCount"], st0["redoCount"]
        self.assertGreater(u0, 0, "Expected at least 1 undoable edit after gadget spawn")

        self.drv.key("z", ctrl=True)
        self.drv.step(2)
        st1 = self.drv.state()
        self.assertEqual(st1["undoCount"], u0 - 1, f"Ctrl+Z did not pop undo stack: {u0}->{st1['undoCount']}")
        self.assertEqual(st1["redoCount"], r0 + 1, f"Ctrl+Z did not push redo stack: {r0}->{st1['redoCount']}")

        self.drv.key("y", ctrl=True)
        self.drv.step(2)
        st2 = self.drv.state()
        self.assertEqual(st2["undoCount"], u0, f"Ctrl+Y did not restore undo stack: {st2['undoCount']} vs {u0}")
        self.assertEqual(st2["redoCount"], r0, f"Ctrl+Y did not pop redo stack: {st2['redoCount']} vs {r0}")

    # =========================================================================
    # C. 3D Curved Dash — Every Hotkey, Tab, and Button (29 unit tests)
    # =========================================================================

    def test_46_dash_open_tab_and_auto_release_cursor(self):
        if self.drv.platform == "desktop":
            self.drv.click(0.5, 0.5, btn=0)
            self.drv.step(1)
            self.assertTrue(self.drv.state()["pointerLocked"])
        self.drv.key("tab")
        self.drv.step(3)
        st = self.drv.state()
        self.assertTrue(st["ui"]["dashOpen"])
        self.assertFalse(st["pointerLocked"])

    def test_47_dash_open_m(self):
        self.drv.key("m")
        self.drv.step(3)
        st = self.drv.state()
        self.assertTrue(st["ui"]["dashOpen"])
        self.assertEqual(st["ui"]["dashTab"], "worlds")

    def test_48_dash_open_inspector_i(self):
        self.drv.key("i")
        self.drv.step(3)
        st = self.drv.state()
        self.assertTrue(st["ui"]["dashOpen"])
        self.assertEqual(st["ui"]["dashTab"], "inspector")

    def test_49_dash_drag_header_smooth_no_nan(self):
        self.drv.key("tab")
        self.drv.step(3)
        st0 = self.drv.state()
        dh = find_hit(st0, "drag_dash")
        self.assertIsNotNone(dh, "Dash drag header hit missing")
        dp0 = st0["ui"]["dashPos"]
        self.drv.drag(dh["nx"], dh["ny"], min(0.85, dh["nx"] + 0.14), max(0.10, dh["ny"] - 0.05), steps=8)
        st1 = self.drv.state()
        dp1 = st1["ui"]["dashPos"]
        self.assertTrue(vec_finite(dp1))
        self.assertFalse(st1["ui"]["dragging"])
        dist = vec_dist(dp0, dp1)
        self.assertGreater(dist, 0.03)
        self.assertLess(dist, 2.5)
        self.drv.shot("unit_dash_dragged")

    def test_50_dash_close_x_button(self):
        self.drv.key("tab")
        self.drv.step(3)
        h_close = find_hit(self.drv.state(), "close_dash")
        self.assertIsNotNone(h_close)
        self.drv.click(h_close["nx"], h_close["ny"])
        self.drv.step(2)
        self.assertFalse(self.drv.state()["ui"]["dashOpen"])

    def test_51_dash_close_esc(self):
        self.drv.key("tab")
        self.drv.step(3)
        self.assertTrue(self.drv.state()["ui"]["dashOpen"])
        self.drv.key("escape")
        self.drv.step(2)
        self.assertFalse(self.drv.state()["ui"]["dashOpen"])

    def test_52_dash_worlds_rename_title(self):
        st = self._open_dash_tab("worlds")
        h_wt = find_hit(st, "focus:world_title")
        self.assertIsNotNone(h_wt)
        self.drv.click(h_wt["nx"], h_wt["ny"])
        self.drv.step(2)
        self.assertTrue(self.drv.state()["ui"]["textFocused"])
        self.assertEqual(self.drv.state()["ui"]["focusKind"], "world_title")
        self.drv.key("a", ctrl=True)
        self.drv.step(1)
        self.drv.type_text("Unit Sky Citadel")
        self.drv.step(2)
        self.assertEqual(self.drv.state()["ui"]["worldTitle"], "Unit Sky Citadel")
        self.drv.key("enter")
        self.drv.step(1)
        self.assertFalse(self.drv.state()["ui"]["textFocused"])

    def test_53_dash_worlds_cycle_template(self):
        st = self._open_dash_tab("worlds")
        t0 = st["ui"]["dashWorldTmpl"]
        h_tmpl = find_hit(st, "cycle_tmpl")
        self.assertIsNotNone(h_tmpl, "Missing cycle_tmpl button")
        self.drv.click(h_tmpl["nx"], h_tmpl["ny"])
        self.drv.step(2)
        self.assertEqual(self.drv.state()["ui"]["dashWorldTmpl"], (t0 + 1) % 5)

    def test_54_dash_worlds_cycle_visibility(self):
        st = self._open_dash_tab("worlds")
        v0 = st["ui"]["dashWorldVis"]
        h_vis = find_hit(st, "cycle_vis")
        self.assertIsNotNone(h_vis, "Missing cycle_vis button")
        self.drv.click(h_vis["nx"], h_vis["ny"])
        self.drv.step(2)
        self.assertEqual(self.drv.state()["ui"]["dashWorldVis"], (v0 + 1) % 3)

    def test_55_dash_worlds_create_world(self):
        st = self._open_dash_tab("worlds")
        pre_mw = st["mountedWorlds"]
        pre_seq = st["ui"]["hostActionSeq"]
        h_cw = find_hit(st, "create_world")
        self.assertIsNotNone(h_cw)
        self.drv.click(h_cw["nx"], h_cw["ny"])
        self.drv.step(3)
        st1 = self.drv.state()
        self.assertGreaterEqual(st1["mountedWorlds"], pre_mw)
        self.assertGreater(st1["ui"]["hostActionSeq"], pre_seq)
        self.assertIn("Created world:", st1["ui"]["lastHostAction"])

    def test_56_dash_worlds_copy_invite(self):
        st = self._open_dash_tab("worlds")
        pre_seq = st["ui"]["hostActionSeq"]
        h_inv = find_hit(st, "host:copy_invite")
        self.assertIsNotNone(h_inv)
        self.drv.click(h_inv["nx"], h_inv["ny"])
        self.drv.step(2)
        st1 = self.drv.state()
        self.assertGreater(st1["ui"]["hostActionSeq"], pre_seq)
        self.assertEqual(st1["ui"]["lastHostAction"], "copy_invite")
        if self.drv.platform == "desktop":
            self.assertIn("?room=", self.drv.get_clipboard())

    def test_57_dash_worlds_fly_to_island(self):
        st = self._open_dash_tab("worlds")
        h_fly = find_hit(st, "fly_island:0")
        self.assertIsNotNone(h_fly)
        self.drv.click(h_fly["nx"], h_fly["ny"])
        self.drv.step(4)
        st1 = self.drv.state()
        self.assertFalse(st1["ui"]["dashOpen"])
        self.assertTrue(vec_finite(st1["charPos"]))

    def test_58_dash_inventory_spawn_prop(self):
        st = self._open_dash_tab("inventory")
        pre_b = st["bodies"]
        pre_p = st["props"]
        h_sp = find_hit(st, "spawn_prop")
        self.assertIsNotNone(h_sp)
        self.drv.click(h_sp["nx"], h_sp["ny"])
        self.drv.step(3)
        st1 = self.drv.state()
        self.assertGreater(st1["bodies"], pre_b)
        self.assertGreater(st1["props"], pre_p)

    def test_59_dash_inventory_gadgets_and_brushes_and_shaders(self):
        # Exercise EVERY button on Inventory tab (tools 0..5, gadgets 0..5, brushes 0..5, upload hit)
        st = self._open_dash_tab("inventory")
        for tid in range(6):
            ht = find_hit(self.drv.state(), f"tool:{tid}")
            self.assertIsNotNone(ht, f"Missing Inventory tool:{tid}")
            self.drv.click(ht["nx"], ht["ny"])
            self.drv.step(1)
            self.assertEqual(self.drv.state()["tool"], tid)

        for gid in range(6):
            pre_p = self.drv.state()["props"]
            hg = find_hit(self.drv.state(), f"gadget:{gid}")
            self.assertIsNotNone(hg, f"Missing Inventory gadget:{gid}")
            self.drv.click(hg["nx"], hg["ny"])
            self.drv.step(2)
            self.assertGreater(self.drv.state()["props"], pre_p, f"gadget:{gid} did not spawn prop")

        seen_colors = set()
        for bid in range(6):
            hb = find_hit(self.drv.state(), f"brush:{bid}")
            self.assertIsNotNone(hb, f"Missing Inventory brush:{bid}")
            self.drv.click(hb["nx"], hb["ny"])
            self.drv.step(1)
            stb = self.drv.state()
            self.assertEqual(stb["tool"], 4)
            seen_colors.add(tuple(round(c, 2) for c in stb["brushColor"]))
        self.assertEqual(len(seen_colors), 6, f"Expected 6 distinct brush colors, got {seen_colors}")

        # Verify Import Asset button hit exists (do not click to avoid OS file dialog)
        self.assertIsNotNone(find_hit(self.drv.state(), "host:upload_asset"))

        # Exercise ALL 5 live #[gpu] shader presets on Inspector tab
        h_ins = find_hit(self.drv.state(), "dash_tab:inspector")
        self.assertIsNotNone(h_ins)
        self.drv.click(h_ins["nx"], h_ins["ny"])
        self.drv.step(2)
        for sp in ("PortalVortex", "HologramGrid", "LavaCrystal", "AuroraGlow", "IridescentGlass"):
            hs = find_hit(self.drv.state(), f"shader_preset:{sp}")
            self.assertIsNotNone(hs, f"Missing shader_preset:{sp}")
            pre_seq = self.drv.state()["ui"]["hostActionSeq"]
            self.drv.click(hs["nx"], hs["ny"])
            self.drv.step(2)
            st_s = self.drv.state()
            self.assertGreater(st_s["ui"]["hostActionSeq"], pre_seq)
            self.assertEqual(st_s["ui"]["lastHostAction"], f"shader:{sp}")

    def test_60_dash_inspector_slot_next_and_prev(self):
        st = self._open_dash_tab("inspector")
        s0 = st["selectedSlotId"]
        h_sn = find_hit(st, "slot_next")
        self.assertIsNotNone(h_sn)
        self.drv.click(h_sn["nx"], h_sn["ny"])
        self.drv.step(2)
        s1 = self.drv.state()["selectedSlotId"]
        self.assertNotEqual(s1, s0, "slot_next did not advance selectedSlotId")
        h_sp = find_hit(self.drv.state(), "slot_prev")
        self.assertIsNotNone(h_sp)
        self.drv.click(h_sp["nx"], h_sp["ny"])
        self.drv.step(2)
        self.assertEqual(self.drv.state()["selectedSlotId"], s0, "slot_prev did not return to original slot")

    def test_61_dash_inspector_open_script_graph(self):
        st = self._open_dash_tab("inspector")
        h_og = find_hit(st, "open_graph")
        self.assertIsNotNone(h_og)
        self.drv.click(h_og["nx"], h_og["ny"])
        self.drv.step(3)
        st1 = self.drv.state()
        self.assertTrue(st1["ui"]["graphOpen"])
        self.assertFalse(st1["ui"]["dashOpen"])

    def test_61b_dash_inspector_builder_gizmos_and_script_presets(self):
        st = self._open_dash_tab("inspector")
        # All 4 gizmo buttons on Inspector
        for gm in (0, 1, 2, -1):
            hg = find_hit(self.drv.state(), f"gizmo:{gm}")
            self.assertIsNotNone(hg, f"Missing gizmo:{gm}")
            self.drv.click(hg["nx"], hg["ny"])
            self.drv.step(1)
            self.assertEqual(self.drv.state()["gizmo"], gm)

        # Duplicate -> Undo -> Redo -> Delete -> Undo
        pre_slots = self.drv.state()["slots"]
        pre_u = self.drv.state()["undoCount"]
        h_dup = find_hit(self.drv.state(), "dup_slot")
        self.assertIsNotNone(h_dup)
        self.drv.click(h_dup["nx"], h_dup["ny"])
        self.drv.step(2)
        self.assertGreater(self.drv.state()["slots"], pre_slots)
        self.assertGreater(self.drv.state()["undoCount"], pre_u)

        h_un = find_hit(self.drv.state(), "undo")
        self.assertIsNotNone(h_un)
        u_before = self.drv.state()["undoCount"]
        self.drv.click(h_un["nx"], h_un["ny"])
        self.drv.step(2)
        self.assertEqual(self.drv.state()["undoCount"], u_before - 1)

        h_re = find_hit(self.drv.state(), "redo")
        self.assertIsNotNone(h_re)
        self.drv.click(h_re["nx"], h_re["ny"])
        self.drv.step(2)
        self.assertEqual(self.drv.state()["undoCount"], u_before)

        h_del = find_hit(self.drv.state(), "del_slot")
        self.assertIsNotNone(h_del)
        u_pre_del = self.drv.state()["undoCount"]
        self.drv.click(h_del["nx"], h_del["ny"])
        self.drv.step(2)
        self.assertGreater(self.drv.state()["undoCount"], u_pre_del)

        # Quick script preset button opens 3D Script Graph cleanly
        h_sp = find_hit(self.drv.state(), "script_preset:InteractiveLamp")
        self.assertIsNotNone(h_sp)
        self.drv.click(h_sp["nx"], h_sp["ny"])
        self.drv.step(3)
        st_g = self.drv.state()
        self.assertTrue(st_g["ui"]["graphOpen"])
        self.assertFalse(st_g["ui"]["dashOpen"])
        self.assertGreaterEqual(st_g["ui"]["graphTiles"], 3)

    def test_62_dash_avatar_preset_shino(self):
        st = self._open_dash_tab("avatar")
        hb = find_hit(st, "avatar:1")
        self.assertIsNotNone(hb)
        self.drv.click(hb["nx"], hb["ny"])
        self.drv.step(14)
        self.assertEqual(self.drv.state()["ui"]["activeAvatarKey"], "shino.vrm")

    def test_63_dash_avatar_preset_kai(self):
        st = self._open_dash_tab("avatar")
        hb = find_hit(st, "avatar:2")
        self.assertIsNotNone(hb)
        self.drv.click(hb["nx"], hb["ny"])
        self.drv.step(14)
        self.assertEqual(self.drv.state()["ui"]["activeAvatarKey"], "kai.vrm")

    def test_64_dash_avatar_preset_builtin(self):
        st = self._open_dash_tab("avatar")
        hb = find_hit(st, "avatar:3")
        self.assertIsNotNone(hb)
        self.drv.click(hb["nx"], hb["ny"])
        self.drv.step(14)
        self.assertEqual(self.drv.state()["ui"]["activeAvatarKey"], "builtin")

    def test_65_dash_avatar_preset_vita(self):
        st = self._open_dash_tab("avatar")
        hb = find_hit(st, "avatar:0")
        self.assertIsNotNone(hb)
        self.drv.click(hb["nx"], hb["ny"])
        self.drv.step(14)
        self.assertEqual(self.drv.state()["ui"]["activeAvatarKey"], "vita.vrm")

    def test_65b_dash_avatar_emotes_cam_and_mirror(self):
        self._open_dash_tab("avatar")
        for eid in (1, 2, 3, 0):
            he = find_hit(self.drv.state(), f"emote:{eid}")
            self.assertIsNotNone(he, f"Missing Avatar tab emote:{eid}")
            self.drv.click(he["nx"], he["ny"])
            self.drv.step(1)
            self.assertEqual(self.drv.state()["emote"], eid)
        m0 = self.drv.state()["mirror"]
        hm = find_hit(self.drv.state(), "toggle_mirror")
        self.assertIsNotNone(hm)
        self.drv.click(hm["nx"], hm["ny"])
        self.drv.step(2)
        self.assertNotEqual(self.drv.state()["mirror"], m0)
        hm2 = find_hit(self.drv.state(), "toggle_mirror")
        self.assertIsNotNone(hm2)
        self.drv.click(hm2["nx"], hm2["ny"])
        self.drv.step(2)

    def test_66_dash_people_send_chat(self):
        st = self._open_dash_tab("people")
        h_dc = find_hit(st, "focus:dash_chat")
        self.assertIsNotNone(h_dc)
        c0 = st["chatCount"]
        self.drv.click(h_dc["nx"], h_dc["ny"])
        self.drv.step(2)
        self.assertEqual(self.drv.state()["ui"]["focusKind"], "dash_chat")
        self.drv.type_text("Dash kim~ unit chat!")
        self.drv.step(2)
        h_send = find_hit(self.drv.state(), "send_dash_chat")
        self.assertIsNotNone(h_send)
        self.drv.click(h_send["nx"], h_send["ny"])
        self.drv.step(2)
        st1 = self.drv.state()
        self.assertGreater(st1["chatCount"], c0)
        self.assertIn("Dash kim~ unit chat!", st1["lastChat"])

    def test_67_dash_settings_tod_buttons(self):
        self._open_dash_tab("settings")
        for tod_i in (1, 2, 0):
            ht = find_hit(self.drv.state(), f"tod:{tod_i}")
            self.assertIsNotNone(ht, f"Missing Settings tod:{tod_i}")
            self.drv.click(ht["nx"], ht["ny"])
            self.drv.step(2)
            self.assertEqual(self.drv.state()["tod"], tod_i)

    def test_68_dash_settings_toggle_mirror(self):
        st = self._open_dash_tab("settings")
        m0 = st["mirror"]
        hm = find_hit(st, "toggle_mirror")
        self.assertIsNotNone(hm)
        self.drv.click(hm["nx"], hm["ny"])
        self.drv.step(2)
        self.assertNotEqual(self.drv.state()["mirror"], m0)
        hm2 = find_hit(self.drv.state(), "toggle_mirror")
        self.assertIsNotNone(hm2)
        self.drv.click(hm2["nx"], hm2["ny"])
        self.drv.step(2)
        self.assertEqual(self.drv.state()["mirror"], m0)

    def test_69_dash_settings_toggle_bot(self):
        st = self._open_dash_tab("settings")
        b0 = st["bot"]
        hb = find_hit(st, "toggle_bot")
        self.assertIsNotNone(hb)
        self.drv.click(hb["nx"], hb["ny"])
        self.drv.step(2)
        self.assertNotEqual(self.drv.state()["bot"], b0)
        hb2 = find_hit(self.drv.state(), "toggle_bot")
        self.assertIsNotNone(hb2)
        self.drv.click(hb2["nx"], hb2["ny"])
        self.drv.step(2)
        self.assertEqual(self.drv.state()["bot"], b0)

    def test_70_dash_settings_toggle_cam_1p_3p(self):
        self._ensure_third_person()
        st = self._open_dash_tab("settings")
        td0 = st["camTargetDist"]
        hc = find_hit(st, "toggle_cam")
        self.assertIsNotNone(hc)
        self.drv.click(hc["nx"], hc["ny"])
        self.drv.step(14)
        td1 = self.drv.state()["camTargetDist"]
        if td0 <= 0.2:
            self.assertGreater(td1, 1.0)
        else:
            self.assertLessEqual(td1, 0.2)
        # Re-open Dash (since 1P<->3P moved camera relative to panel) and toggle back cleanly
        self.drv.key("escape")
        self.drv.step(2)
        st2 = self._open_dash_tab("settings")
        hc2 = find_hit(st2, "toggle_cam")
        self.assertIsNotNone(hc2)
        self.drv.click(hc2["nx"], hc2["ny"])
        self.drv.step(14)
        td2 = self.drv.state()["camTargetDist"]
        self.assertEqual(td2 <= 0.2, td0 <= 0.2)

    def test_71_dash_settings_quality_presets(self):
        self._open_dash_tab("settings")
        for q in (0, 1, 2):
            hq = find_hit(self.drv.state(), f"quality:{q}")
            self.assertIsNotNone(hq, f"Missing Settings quality:{q}")
            self.drv.click(hq["nx"], hq["ny"])
            self.drv.step(2)
            self.assertEqual(self.drv.state()["quality"], q)

    def test_72_dash_settings_host_actions(self):
        self._open_dash_tab("settings")
        for act_name in ("reconnect_relay", "toggle_mic", "toggle_screen"):
            cur = self.drv.state()
            h = find_hit(cur, f"host:{act_name}")
            self.assertIsNotNone(h, f"Missing Settings host:{act_name}")
            pre_seq = cur["ui"]["hostActionSeq"]
            self.drv.click(h["nx"], h["ny"])
            self.drv.step(2)
            st1 = self.drv.state()
            self.assertGreater(st1["ui"]["hostActionSeq"], pre_seq)
            self.assertEqual(st1["ui"]["lastHostAction"], act_name)

    # =========================================================================
    # D. 3D Circular Radial Menu (12 unit tests)
    # =========================================================================

    def test_73_radial_open_tilde(self):
        self.drv.key("grave")
        self.drv.step(3)
        st = self.drv.state()
        self.assertTrue(st["ui"]["radialOpen"])
        self.assertIn(st["ui"]["radialMenuId"], ("root", "context"))

    def test_74_radial_open_rmb_tap(self):
        self.drv.click(0.5, 0.5, btn=2)
        self.drv.step(3)
        self.assertTrue(self.drv.state()["ui"]["radialOpen"])

    def test_75_radial_submenu_tools_and_leaf(self):
        st = self._open_radial_root()
        hp = find_hit(st, "sub:tools")
        self.assertIsNotNone(hp)
        self.drv.click(hp["nx"], hp["ny"])
        self.drv.step(2)
        st_sub = self.drv.state()
        self.assertEqual(st_sub["ui"]["radialMenuId"], "tools")
        h_leaf = find_hit(st_sub, "tool:2")
        self.assertIsNotNone(h_leaf)
        self.drv.click(h_leaf["nx"], h_leaf["ny"])
        self.drv.step(2)
        st_done = self.drv.state()
        self.assertFalse(st_done["ui"]["radialOpen"])
        self.assertEqual(st_done["tool"], 2)

    def test_76_radial_submenu_emotes_and_leaf(self):
        st = self._open_radial_root()
        hp = find_hit(st, "sub:emotes")
        self.assertIsNotNone(hp)
        self.drv.click(hp["nx"], hp["ny"])
        self.drv.step(2)
        st_sub = self.drv.state()
        self.assertEqual(st_sub["ui"]["radialMenuId"], "emotes")
        h_leaf = find_hit(st_sub, "emote:1")
        self.assertIsNotNone(h_leaf)
        self.drv.click(h_leaf["nx"], h_leaf["ny"])
        self.drv.step(2)
        st_done = self.drv.state()
        self.assertFalse(st_done["ui"]["radialOpen"])
        self.assertEqual(st_done["emote"], 1)

    def test_77_radial_submenu_create_and_leaf(self):
        st = self._open_radial_root()
        pre_p = st["props"]
        hp = find_hit(st, "sub:create")
        self.assertIsNotNone(hp)
        self.drv.click(hp["nx"], hp["ny"])
        self.drv.step(2)
        st_sub = self.drv.state()
        self.assertEqual(st_sub["ui"]["radialMenuId"], "create")
        h_leaf = find_hit(st_sub, "gadget:1")
        self.assertIsNotNone(h_leaf)
        self.drv.click(h_leaf["nx"], h_leaf["ny"])
        self.drv.step(2)
        st_done = self.drv.state()
        self.assertFalse(st_done["ui"]["radialOpen"])
        self.assertGreater(st_done["props"], pre_p)

    def test_78_radial_submenu_world_and_leaf(self):
        st = self._open_radial_root()
        hp = find_hit(st, "sub:world")
        self.assertIsNotNone(hp)
        self.drv.click(hp["nx"], hp["ny"])
        self.drv.step(2)
        st_sub = self.drv.state()
        self.assertEqual(st_sub["ui"]["radialMenuId"], "world")
        h_leaf = find_hit(st_sub, "tod:1")
        self.assertIsNotNone(h_leaf)
        self.drv.click(h_leaf["nx"], h_leaf["ny"])
        self.drv.step(2)
        st_done = self.drv.state()
        self.assertFalse(st_done["ui"]["radialOpen"])
        self.assertEqual(st_done["tod"], 1)

    def test_79_radial_submenu_gizmo_and_leaf(self):
        st = self._open_radial_root()
        hp = find_hit(st, "sub:gizmo")
        self.assertIsNotNone(hp)
        self.drv.click(hp["nx"], hp["ny"])
        self.drv.step(2)
        st_sub = self.drv.state()
        self.assertEqual(st_sub["ui"]["radialMenuId"], "gizmo")
        h_rot = find_hit(st_sub, "gizmo:1")
        self.assertIsNotNone(h_rot)
        self.drv.click(h_rot["nx"], h_rot["ny"])
        self.drv.step(2)
        self.assertFalse(self.drv.state()["ui"]["radialOpen"])
        self.assertEqual(self.drv.state()["gizmo"], 1)

        # Also test `gizmo:-1` (Off) leaf!
        st2 = self._open_radial_root()
        hp2 = find_hit(st2, "sub:gizmo")
        self.drv.click(hp2["nx"], hp2["ny"])
        self.drv.step(2)
        h_off = find_hit(self.drv.state(), "gizmo:-1")
        self.assertIsNotNone(h_off)
        self.drv.click(h_off["nx"], h_off["ny"])
        self.drv.step(2)
        self.assertFalse(self.drv.state()["ui"]["radialOpen"])
        self.assertEqual(self.drv.state()["gizmo"], -1)

    def test_80_radial_submenu_social_and_leaf(self):
        st = self._open_radial_root()
        b0 = st["bot"]
        hp = find_hit(st, "sub:social")
        self.assertIsNotNone(hp)
        self.drv.click(hp["nx"], hp["ny"])
        self.drv.step(2)
        st_sub = self.drv.state()
        self.assertEqual(st_sub["ui"]["radialMenuId"], "social")
        h_leaf = find_hit(st_sub, "toggle_bot")
        self.assertIsNotNone(h_leaf)
        self.drv.click(h_leaf["nx"], h_leaf["ny"])
        self.drv.step(2)
        st_done = self.drv.state()
        self.assertFalse(st_done["ui"]["radialOpen"])
        self.assertNotEqual(st_done["bot"], b0)

    def test_81_radial_root_open_dash_graph_chat(self):
        # 1) open_dash:worlds from root
        st = self._open_radial_root()
        h_dash = find_hit(st, "open_dash:worlds")
        self.assertIsNotNone(h_dash)
        self.drv.click(h_dash["nx"], h_dash["ny"])
        self.drv.step(3)
        st1 = self.drv.state()
        self.assertFalse(st1["ui"]["radialOpen"])
        self.assertTrue(st1["ui"]["dashOpen"])
        self.assertEqual(st1["ui"]["dashTab"], "worlds")
        self.drv.key("escape")
        self.drv.step(2)

        # 2) open_graph from root
        st2 = self._open_radial_root()
        h_gr = find_hit(st2, "open_graph")
        self.assertIsNotNone(h_gr)
        self.drv.click(h_gr["nx"], h_gr["ny"])
        self.drv.step(3)
        st3 = self.drv.state()
        self.assertFalse(st3["ui"]["radialOpen"])
        self.assertTrue(st3["ui"]["graphOpen"])
        self.drv.key("escape")
        self.drv.step(2)

        # 3) open_chat from sub:social
        st4 = self._open_radial_root()
        h_soc = find_hit(st4, "sub:social")
        self.drv.click(h_soc["nx"], h_soc["ny"])
        self.drv.step(2)
        h_ch = find_hit(self.drv.state(), "open_chat")
        self.assertIsNotNone(h_ch)
        self.drv.click(h_ch["nx"], h_ch["ny"])
        self.drv.step(2)
        st5 = self.drv.state()
        self.assertFalse(st5["ui"]["radialOpen"])
        self.assertTrue(st5["ui"]["chatOpen"])

    def test_82_radial_center_hub_back_and_close(self):
        st = self._open_radial_root()
        hp = find_hit(st, "sub:tools")
        self.assertIsNotNone(hp)
        self.drv.click(hp["nx"], hp["ny"])
        self.drv.step(2)
        self.assertEqual(self.drv.state()["ui"]["radialMenuId"], "tools")

        hub = find_hit(self.drv.state(), "radial_hub")
        self.assertIsNotNone(hub)
        self.drv.click(hub["nx"], hub["ny"])
        self.drv.step(2)
        self.assertTrue(self.drv.state()["ui"]["radialOpen"])
        self.assertEqual(self.drv.state()["ui"]["radialMenuId"], "root")

        hub2 = find_hit(self.drv.state(), "radial_hub")
        self.assertIsNotNone(hub2)
        self.drv.click(hub2["nx"], hub2["ny"])
        self.drv.step(2)
        self.assertFalse(self.drv.state()["ui"]["radialOpen"])

    def test_83_radial_click_outside_dismiss(self):
        self._open_radial_root()
        self.drv.click(0.04, 0.04, btn=0)
        self.drv.step(2)
        self.assertFalse(self.drv.state()["ui"]["radialOpen"])

    def test_84_radial_esc_dismiss(self):
        self._open_radial_root()
        self.drv.key("escape")
        self.drv.step(2)
        self.assertFalse(self.drv.state()["ui"]["radialOpen"])

    # =========================================================================
    # E. 3D Floating Quick-Chat Pill (6 unit tests)
    # =========================================================================

    def test_85_quick_chat_open_enter(self):
        self.drv.key("enter")
        self.drv.step(3)
        st = self.drv.state()
        self.assertTrue(st["ui"]["chatOpen"])
        self.assertTrue(st["ui"]["textFocused"])
        self.assertEqual(st["ui"]["focusKind"], "chat")

    def test_86_quick_chat_type_utf8_and_hotkey_chars(self):
        self.drv.key("enter")
        self.drv.step(2)
        self.drv.key("a", ctrl=True)
        self.drv.key("backspace")
        self.drv.type_text("kim~ tab! café")
        self.drv.step(2)
        st = self.drv.state()
        self.assertTrue(st["ui"]["chatOpen"])
        self.assertFalse(st["ui"]["graphOpen"])
        self.assertFalse(st["ui"]["dashOpen"])
        self.assertFalse(st["ui"]["radialOpen"])
        self.assertEqual(st["ui"]["chatDraft"], "kim~ tab! café")

    def test_87_quick_chat_backspace(self):
        self.drv.key("enter")
        self.drv.step(2)
        self.drv.key("a", ctrl=True)
        self.drv.key("backspace")
        self.drv.type_text("café?")
        self.drv.key("backspace")
        self.drv.step(1)
        self.assertEqual(self.drv.state()["ui"]["chatDraft"], "café")
        self.drv.key("backspace")
        self.drv.step(1)
        self.assertEqual(self.drv.state()["ui"]["chatDraft"], "caf")

    def test_88_quick_chat_send_enter(self):
        c0 = self.drv.state()["chatCount"]
        self.drv.key("enter")
        self.drv.step(2)
        self.drv.key("a", ctrl=True)
        self.drv.key("backspace")
        self.drv.type_text("Quick chat Enter send!")
        self.drv.key("enter")
        self.drv.step(2)
        st = self.drv.state()
        self.assertFalse(st["ui"]["chatOpen"])
        self.assertFalse(st["ui"]["textFocused"])
        self.assertGreater(st["chatCount"], c0)
        self.assertIn("Quick chat Enter send!", st["lastChat"])

    def test_89_quick_chat_send_button_click(self):
        c0 = self.drv.state()["chatCount"]
        self.drv.key("enter")
        self.drv.step(3)
        self.drv.key("a", ctrl=True)
        self.drv.key("backspace")
        self.drv.type_text("Quick chat Button send!")
        self.drv.step(2)
        h_send = find_hit(self.drv.state(), "send_chat")
        self.assertIsNotNone(h_send, "Missing send_chat button on 3D Quick-Chat pill")
        self.drv.click(h_send["nx"], h_send["ny"])
        self.drv.step(2)
        st = self.drv.state()
        self.assertFalse(st["ui"]["chatOpen"])
        self.assertFalse(st["ui"]["textFocused"])
        self.assertGreater(st["chatCount"], c0)
        self.assertIn("Quick chat Button send!", st["lastChat"])

    def test_90_quick_chat_cancel_esc(self):
        c0 = self.drv.state()["chatCount"]
        self.drv.key("enter")
        self.drv.step(2)
        self.drv.type_text("cancel me")
        self.drv.key("escape")
        self.drv.step(2)
        st = self.drv.state()
        self.assertFalse(st["ui"]["chatOpen"])
        self.assertEqual(st["chatCount"], c0)

    # =========================================================================
    # F. 3D Niri-Tiled Script-Graph (23 unit tests)
    # =========================================================================

    def test_91_script_graph_open_k(self):
        st = self._open_script_graph()
        self.assertTrue(st["ui"]["graphOpen"])
        self.assertGreaterEqual(st["ui"]["graphTiles"], 3)

    def test_92_script_graph_focus_tile_body(self):
        st_f = self._focus_first_code_tile()
        self.assertTrue(st_f["ui"]["textFocused"])
        self.assertEqual(st_f["ui"]["focusKind"], "tile")
        self.assertTrue(len(st_f["ui"]["focusTileId"]) > 0)

    def test_93_script_graph_type_hotkey_chars_no_close(self):
        st_f = self._focus_first_code_tile()
        orig = st_f["ui"]["focusedSource"]
        self.drv.key("end")
        self.drv.type_text(" // kim~")
        self.drv.step(2)
        st = self.drv.state()
        self.assertTrue(st["ui"]["graphOpen"])
        self.assertTrue(st["ui"]["textFocused"])
        self.assertFalse(st["ui"]["dashOpen"])
        self.assertFalse(st["ui"]["radialOpen"])
        self.assertIn("// kim~", st["ui"]["focusedSource"])
        self.drv.key("a", ctrl=True)
        self.drv.paste(orig)
        self.drv.step(1)

    def test_94_script_graph_arrow_home_end_navigation(self):
        self._focus_first_code_tile()
        self.drv.key("end")
        self.drv.step(1)
        c_end = self.drv.state()["ui"]["focusedCursor"]
        self.drv.key("home")
        self.drv.step(1)
        c_home = self.drv.state()["ui"]["focusedCursor"]
        self.assertLessEqual(c_home, c_end)
        self.drv.key("right")
        self.drv.step(1)
        c_r = self.drv.state()["ui"]["focusedCursor"]
        self.assertEqual(c_r, c_home + 1)
        self.drv.key("left")
        self.drv.step(1)
        self.assertEqual(self.drv.state()["ui"]["focusedCursor"], c_home)
        self.drv.key("down")
        self.drv.step(1)
        c_dn = self.drv.state()["ui"]["focusedCursor"]
        self.drv.key("up")
        self.drv.step(1)
        c_up = self.drv.state()["ui"]["focusedCursor"]
        self.assertLessEqual(c_up, c_dn)

    def test_95_script_graph_enter_newline_and_tab_indent(self):
        st_f = self._focus_first_code_tile()
        orig = st_f["ui"]["focusedSource"]
        self.drv.key("end")
        self.drv.key("enter")
        self.drv.key("tab")
        self.drv.type_text("//ind")
        self.drv.step(2)
        self.assertIn("\n    //ind", self.drv.state()["ui"]["focusedSource"])
        self.drv.key("a", ctrl=True)
        self.drv.paste(orig)
        self.drv.step(1)

    def test_96_script_graph_backspace_and_delete(self):
        st_f = self._focus_first_code_tile()
        orig = st_f["ui"]["focusedSource"]
        self.drv.key("end")
        self.drv.type_text(" /*XYZ*/")
        self.drv.step(1)
        # Move before Z, backspace removes Y, delete removes Z -> /*X*/
        self.drv.key("left")
        self.drv.key("left")
        self.drv.key("left")
        self.drv.key("backspace")
        self.drv.key("delete")
        self.drv.step(2)
        src_now = self.drv.state()["ui"]["focusedSource"]
        self.assertIn("/*X*/", src_now, f"Expected /*X*/ after backspace+delete, got {src_now!r}")
        self.drv.key("a", ctrl=True)
        self.drv.paste(orig)
        self.drv.step(1)

    def test_97_script_graph_ctrl_a_select_all_replace(self):
        st_f = self._focus_first_code_tile()
        orig = st_f["ui"]["focusedSource"]
        self.drv.key("a", ctrl=True)
        self.drv.step(1)
        self.assertTrue(self.drv.state()["ui"]["selectAll"])
        self.drv.type_text("// replaced_all")
        self.drv.step(2)
        st = self.drv.state()
        self.assertFalse(st["ui"]["selectAll"])
        self.assertEqual(st["ui"]["focusedSource"], "// replaced_all")
        self.drv.key("a", ctrl=True)
        self.drv.paste(orig)
        self.drv.step(1)

    def test_98_script_graph_ctrl_c_copy_and_ctrl_v_paste(self):
        st_f = self._focus_first_code_tile()
        orig = st_f["ui"]["focusedSource"]
        self.drv.key("a", ctrl=True)
        self.drv.step(1)
        self.drv.key("c", ctrl=True)
        self.drv.step(1)
        if self.drv.platform == "desktop":
            self.assertEqual(self.drv.get_clipboard(), orig)
        self.drv.key("right")
        self.drv.key("end")
        self.drv.paste(" /*unit_paste*/")
        self.drv.step(2)
        self.assertIn("/*unit_paste*/", self.drv.state()["ui"]["focusedSource"])
        self.drv.key("a", ctrl=True)
        self.drv.paste(orig)
        self.drv.step(1)

    def test_99_script_graph_wire_goto_link(self):
        st = self._open_script_graph()
        h_wire = find_hit(st, "wire_chip:", prefix=True)
        self.assertIsNotNone(h_wire, "Wire goto chip must be projected on screen")
        prev_tid = st["ui"]["focusTileId"]
        self.drv.click(h_wire["nx"], h_wire["ny"])
        self.drv.step(4)
        st_w = self.drv.state()
        self.assertTrue(st_w["ui"]["graphOpen"])
        self.assertTrue(
            st_w["ui"]["focusTileId"] != prev_tid or abs(st_w["ui"]["graphRailTarget"]) > 0.01,
            f"Wire jump had no effect: {prev_tid} -> {st_w['ui']['focusTileId']}",
        )

    def test_100_script_graph_drag_tile_header_float(self):
        st0 = self._open_script_graph()
        h_dt = find_hit(st0, "drag_tile:", prefix=True)
        self.assertIsNotNone(h_dt)
        ti = int(h_dt["a"].split(":")[1])
        pos_before = st0["tiles"][ti]["pos"]
        target_nx = 0.25 if h_dt["nx"] > 0.5 else 0.72
        self.drv.drag(h_dt["nx"], h_dt["ny"], target_nx, 0.28, steps=10)
        st1 = self.drv.state()
        tile_after = st1["tiles"][ti]
        self.assertTrue(tile_after["floating"])
        self.assertTrue(vec_finite(tile_after["pos"]))
        self.assertFalse(st1["ui"]["dragging"])
        moved = vec_dist(pos_before, tile_after["pos"])
        self.assertGreater(moved, 0.04)
        self.assertLess(moved, 3.5)
        self.drv.shot("unit_script_graph_dragged")

    def test_101_script_graph_toggle_float_snap_button(self):
        st0 = self._open_script_graph()
        h_flt = find_hit(st0, "toggle_float:", prefix=True)
        self.assertIsNotNone(h_flt, "Missing toggle_float:* hit on tile chrome")
        ti = int(h_flt["a"].split(":")[1])
        self.assertFalse(st0["tiles"][ti]["floating"])

        self.drv.click(h_flt["nx"], h_flt["ny"])
        self.drv.step(3)
        st1 = self.drv.state()
        self.assertTrue(st1["tiles"][ti]["floating"], "toggle_float did not float tile")
        self.assertGreaterEqual(st1["ui"]["floatingTiles"], 1)

        # Click again to snap back onto Niri rail!
        h_flt2 = find_hit(st1, f"toggle_float:{ti}")
        self.assertIsNotNone(h_flt2)
        self.drv.click(h_flt2["nx"], h_flt2["ny"])
        self.drv.step(3)
        st2 = self.drv.state()
        self.assertFalse(st2["tiles"][ti]["floating"], "toggle_float did not snap tile back")
        self.assertEqual(st2["ui"]["floatingTiles"], 0)

    def test_102_script_graph_retile_reset_layout(self):
        st0 = self._open_script_graph()
        h_flt = find_hit(st0, "toggle_float:", prefix=True)
        self.assertIsNotNone(h_flt)
        self.drv.click(h_flt["nx"], h_flt["ny"])
        self.drv.step(2)
        self.assertGreaterEqual(self.drv.state()["ui"]["floatingTiles"], 1)

        h_retile = find_hit(self.drv.state(), "sg_retile")
        self.assertIsNotNone(h_retile)
        self.drv.click(h_retile["nx"], h_retile["ny"])
        self.drv.step(16)
        self.assertEqual(self.drv.state()["ui"]["floatingTiles"], 0)

    def test_103_script_graph_add_new_fn_tile(self):
        st0 = self._open_script_graph()
        pre_tiles = st0["ui"]["graphTiles"]
        h_new = find_hit(st0, "sg_new_fn")
        self.assertIsNotNone(h_new)
        self.drv.click(h_new["nx"], h_new["ny"])
        self.drv.step(16)
        st1 = self.drv.state()
        self.assertEqual(st1["ui"]["graphTiles"], pre_tiles + 1)
        self.assertTrue(st1["ui"]["focusTileId"].startswith("tile_helper_"))

    def test_104_script_graph_prev_and_next_slot(self):
        st0 = self._open_script_graph()
        s0 = st0["selectedSlotId"]
        h_nxt = find_hit(st0, "sg_next_slot")
        self.assertIsNotNone(h_nxt, "Missing sg_next_slot button")
        self.drv.click(h_nxt["nx"], h_nxt["ny"])
        self.drv.step(3)
        st1 = self.drv.state()
        self.assertNotEqual(st1["selectedSlotId"], s0, "sg_next_slot did not switch slot")
        self.assertEqual(st1["ui"]["graphSlotId"], st1["selectedSlotId"])

        h_prv = find_hit(st1, "sg_prev_slot")
        self.assertIsNotNone(h_prv, "Missing sg_prev_slot button")
        self.drv.click(h_prv["nx"], h_prv["ny"])
        self.drv.step(3)
        st2 = self.drv.state()
        self.assertEqual(st2["selectedSlotId"], s0, "sg_prev_slot did not return to previous slot")
        self.assertEqual(st2["ui"]["graphSlotId"], s0)

    def test_105_script_graph_hot_reload_button(self):
        self._open_script_graph()
        h_pre = find_hit(self.drv.state(), "sg_preset")
        if h_pre:
            self.drv.click(h_pre["nx"], h_pre["ny"])
            self.drv.step(4)
        h_rel = find_hit(self.drv.state(), "sg_reload")
        self.assertIsNotNone(h_rel)
        self.drv.click(h_rel["nx"], h_rel["ny"])
        self.drv.step(3)
        st = self.drv.state()
        self.assertFalse(st["ui"]["graphStatusErr"], st["ui"]["graphStatus"])
        self.assertIn("Hot-reloaded", st["ui"]["graphStatus"])

    def test_106_script_graph_ctrl_enter_hot_reload(self):
        self._open_script_graph()
        h_pre = find_hit(self.drv.state(), "sg_preset")
        if h_pre:
            self.drv.click(h_pre["nx"], h_pre["ny"])
            self.drv.step(4)
        self.drv.key("enter", ctrl=True)
        self.drv.step(3)
        st = self.drv.state()
        self.assertFalse(st["ui"]["graphStatusErr"], st["ui"]["graphStatus"])
        self.assertIn("Hot-reloaded", st["ui"]["graphStatus"])

    def test_107_script_graph_syntax_error_diagnostic(self):
        self._focus_first_code_tile()
        self.drv.type_text(" @@@ BROKEN_SYNTAX {{{ ")
        self.drv.key("enter", ctrl=True)
        self.drv.step(3)
        st_err = self.drv.state()
        self.assertTrue(st_err["ui"]["graphOpen"])
        self.assertTrue(st_err["ui"]["graphStatusErr"], st_err["ui"]["graphStatus"])
        # Restore clean preset
        h_pre = find_hit(self.drv.state(), "sg_preset")
        if h_pre:
            self.drv.click(h_pre["nx"], h_pre["ny"])
            self.drv.step(3)

    def test_108_script_graph_preset_script_button(self):
        st = self._open_script_graph()
        h_pre = find_hit(st, "sg_preset")
        self.assertIsNotNone(h_pre)
        self.drv.click(h_pre["nx"], h_pre["ny"])
        self.drv.step(4)
        st1 = self.drv.state()
        self.assertTrue(st1["ui"]["graphOpen"])
        self.assertFalse(st1["ui"]["graphStatusErr"], st1["ui"]["graphStatus"])
        self.assertGreaterEqual(st1["ui"]["graphTiles"], 3)

    def test_109_script_graph_wheel_glides_niri_rail(self):
        st0 = self._open_script_graph()
        r0 = st0["ui"]["graphRailTarget"]
        for _ in range(3):
            self.drv.wheel(-2)
            self.drv.step(2)
        self.drv.step(12)
        st1 = self.drv.state()
        self.assertGreater(abs(st1["ui"]["graphRailTarget"] - r0), 0.3)
        self.assertGreater(abs(st1["ui"]["graphRailOffset"] - r0), 0.2)

    def test_110_script_graph_click_outside_blurs_focus(self):
        self._focus_first_code_tile()
        self.drv.click(0.02, 0.96, btn=0)
        self.drv.step(2)
        st = self.drv.state()
        self.assertTrue(st["ui"]["graphOpen"])
        self.assertFalse(st["ui"]["textFocused"])

    def test_111_script_graph_double_esc_blur_then_close(self):
        self._focus_first_code_tile()
        self.drv.key("escape")
        self.drv.step(2)
        st1 = self.drv.state()
        self.assertTrue(st1["ui"]["graphOpen"])
        self.assertFalse(st1["ui"]["textFocused"])
        self.drv.key("escape")
        self.drv.step(2)
        self.assertFalse(self.drv.state()["ui"]["graphOpen"])

    def test_112_script_graph_close_button(self):
        st = self._open_script_graph()
        h_cl = find_hit(st, "sg_close")
        self.assertIsNotNone(h_cl, "Missing sg_close X button on Script-Graph bar")
        self.drv.click(h_cl["nx"], h_cl["ny"])
        self.drv.step(2)
        self.assertFalse(self.drv.state()["ui"]["graphOpen"])

    def test_113_zero_platform_errors(self):
        if self.drv.platform == "desktop":
            self.assertEqual(self.drv.gl_errors, [], f"OpenGL errors: {self.drv.gl_errors}")
        else:
            self.drv._drain_events()
            self.assertEqual(self.drv.console_errors, [], f"Console errors: {self.drv.console_errors}")
            self.assertEqual(self.drv.page_errors, [], f"Page errors: {self.drv.page_errors}")
            self.assertEqual(self.drv.http_errors, [], f"HTTP errors: {self.drv.http_errors}")


# =============================================================================
# Platform Test Suites
# =============================================================================

class TestDesktopGlInteractions(UnifiedInteractionTestMixin, unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        bin_path = ensure_desktop_binary(DESKTOP_BIN)
        cls.drv = DesktopDriver(bin_path, os.path.join(OUT_DIR, "desktop"))

    @classmethod
    def tearDownClass(cls):
        if cls.drv is not None:
            cls.drv.close()
            cls.drv = None


class TestDesktopMcpServer(unittest.TestCase):
    """One isolated unit test per Desktop MCP endpoint & JSON-RPC tool (all 7 tools)."""

    drv = None
    base = ""

    @classmethod
    def setUpClass(cls):
        bin_path = ensure_desktop_binary(DESKTOP_BIN)
        cls.drv = DesktopDriver(bin_path, os.path.join(OUT_DIR, "desktop_mcp"))
        assert cls.drv.mcp_port > 0, "Desktop MCP server failed to bind"
        cls.base = f"http://127.0.0.1:{cls.drv.mcp_port}"

    @classmethod
    def tearDownClass(cls):
        if cls.drv is not None:
            cls.drv.close()
            cls.drv = None

    def _mcp_rpc(self, mid: int, method: str, params=None):
        body = {"jsonrpc": "2.0", "id": mid, "method": method}
        if params is not None:
            body["params"] = params
        req = urllib.request.Request(
            self.base + "/mcp",
            data=json.dumps(body).encode("utf-8"),
            headers={"Content-Type": "application/json"},
            method="POST",
        )
        with urllib.request.urlopen(req, timeout=5) as r:
            return r.status, json.loads(r.read().decode("utf-8"))

    def _call_tool(self, cid: int, name: str, args: dict):
        c, resp = self._mcp_rpc(cid, "tools/call", {"name": name, "arguments": args})
        res = resp.get("result", {})
        txt = res.get("content", [{}])[0].get("text", "")
        return c, bool(res.get("isError", False)), txt

    def test_mcp_01_health(self):
        with urllib.request.urlopen(self.base + "/health", timeout=5) as r:
            self.assertEqual(r.status, 200)
            data = json.loads(r.read().decode("utf-8"))
        self.assertTrue(data.get("ok"))

    def test_mcp_02_initialize(self):
        c, r = self._mcp_rpc(1, "initialize", {"protocolVersion": "2024-11-05"})
        self.assertEqual(c, 200)
        self.assertIn("serverInfo", r.get("result", {}))

    def test_mcp_03_tools_list(self):
        c, r = self._mcp_rpc(2, "tools/list", {})
        self.assertEqual(c, 200)
        names = {x["name"] for x in r.get("result", {}).get("tools", [])}
        required = {
            "nexus_db_stats",
            "nexus_list_slots",
            "nexus_spawn_prop",
            "nexus_reparent_slot",
            "nexus_set_time_of_day",
            "nexus_set_script",
            "nexus_run_gbc",
        }
        self.assertTrue(required.issubset(names), f"Missing MCP tools: {required - names}")

    def test_mcp_04_db_stats(self):
        c, err, txt = self._call_tool(3, "nexus_db_stats", {})
        self.assertEqual(c, 200)
        self.assertFalse(err, txt)
        self.assertIn("merkle", txt)

    def test_mcp_05_list_slots(self):
        c, err, txt = self._call_tool(4, "nexus_list_slots", {})
        self.assertEqual(c, 200)
        self.assertFalse(err, txt)
        slots = json.loads(txt)
        self.assertGreaterEqual(len(slots), 2)

    def test_mcp_06_spawn_prop(self):
        b0 = self.drv.state()["bodies"]
        c, err, txt = self._call_tool(5, "nexus_spawn_prop", {"shape": 1, "x": 1.0, "y": 2.5, "z": 1.0})
        self.drv.step(2)
        self.assertEqual(c, 200)
        self.assertFalse(err, txt)
        self.assertGreater(self.drv.state()["bodies"], b0)

    def test_mcp_07_reparent_slot(self):
        # Spawn two fresh props so we have two independent leaf slots to reparent
        _, err_a, _ = self._call_tool(60, "nexus_spawn_prop", {"shape": 0, "x": 2.0, "y": 2.0, "z": 2.0})
        _, err_b, _ = self._call_tool(61, "nexus_spawn_prop", {"shape": 1, "x": 3.0, "y": 2.0, "z": 2.0})
        self.assertFalse(err_a)
        self.assertFalse(err_b)
        self.drv.step(2)

        _, err_ls, txt_ls = self._call_tool(62, "nexus_list_slots", {})
        self.assertFalse(err_ls)
        slots = json.loads(txt_ls)
        self.assertGreaterEqual(len(slots), 2)
        parent_id = slots[-2]["id"]
        child_id = slots[-1]["id"]
        self.assertNotEqual(parent_id, child_id)

        c, err, txt = self._call_tool(63, "nexus_reparent_slot", {"child_id": child_id, "parent_id": parent_id})
        self.assertEqual(c, 200)
        self.assertFalse(err, txt)
        self.assertIn('"ok":true', txt)

        # Verify reparent persisted in datamodel via nexus_list_slots
        _, err_ls2, txt_ls2 = self._call_tool(64, "nexus_list_slots", {})
        self.assertFalse(err_ls2)
        by_id = {s["id"]: s for s in json.loads(txt_ls2)}
        self.assertEqual(by_id[child_id]["parent"], parent_id)

        # Cycle protection: reparenting parent under its own child must be rejected!
        c_cyc, err_cyc, _ = self._call_tool(65, "nexus_reparent_slot", {"child_id": parent_id, "parent_id": child_id})
        self.assertEqual(c_cyc, 200)
        self.assertTrue(err_cyc, "Expected cycle reparent to return isError=true")

    def test_mcp_08_set_time_of_day(self):
        c, err, txt = self._call_tool(7, "nexus_set_time_of_day", {"time": "night"})
        self.assertEqual(c, 200)
        self.assertFalse(err, txt)
        self.assertEqual(self.drv.state()["tod"], 2)
        c, err, txt = self._call_tool(8, "nexus_set_time_of_day", {"time": "noon"})
        self.assertEqual(c, 200)
        self.assertFalse(err, txt)
        self.assertEqual(self.drv.state()["tod"], 1)

    def test_mcp_09_set_script(self):
        src = "let mut x: i64 = 1;\nfn on_start() { set_ui_text(\"MCP Unit\"); }\n"
        c, err, txt = self._call_tool(9, "nexus_set_script", {"source": src})
        self.assertEqual(c, 200)
        self.assertFalse(err, txt)
        self.assertIn('"ok":true', txt)

    def test_mcp_10_run_gbc_answer42(self):
        c, err, txt = self._call_tool(
            10,
            "nexus_run_gbc",
            {"gbc_hex": build_minimal_gbc1_answer42_hex(), "export_sym": "answer", "fuel": 5000},
        )
        self.assertEqual(c, 200)
        self.assertFalse(err, txt)
        res = json.loads(txt)
        self.assertEqual(res.get("status"), "OK")
        self.assertEqual(res.get("value"), 42)


class TestWebGl2Interactions(UnifiedInteractionTestMixin, unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.drv = WebDriver(os.path.join(OUT_DIR, "web"))

    @classmethod
    def tearDownClass(cls):
        if cls.drv is not None:
            cls.drv.close()
            cls.drv = None


if __name__ == "__main__":
    unittest.main(verbosity=2)
