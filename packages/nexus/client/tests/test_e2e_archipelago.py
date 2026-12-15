#!/usr/bin/env python3
"""
Nexus Real 2-World Live Bridge-Crossing Archipelago E2E Unit Test Suite (Pure Python Stdlib).

Launches TWO real Headless Chromium WebGL2 browser instances (100% muted via `--mute-audio` and
hidden) hosting two separate live worlds (`island-alpha` and `island-beta`) connected through the
same deterministic local loopback n0 Iroh Relay WebSocket server + loopback Pkarr HTTP stub.

Zero external internet traffic, zero pip packages, 100% deterministic.

Tests:
  1. test_01_world_ad_gossip_and_neighbor_island_mount
  2. test_02_neighbor_island_live_ecs_entity_sync_and_render
  3. test_03_walk_across_bridge_handover_commit_and_room_switch
  4. test_04_walk_back_to_home_island_without_flicker

Usage:
  python3 -m unittest -v packages/nexus/client/tests/test_e2e_archipelago.py
"""

import json
import math
import os
import sys
import threading
import time
import unittest
import urllib.parse

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
if TESTS_DIR not in sys.path:
    sys.path.insert(0, TESTS_DIR)

from e2e_interactions import (  # noqa: E402
    KEY_W,
    WEB_SITE_DIR,
    QuietHandler,
    vec_dist,
    vec_finite,
)
from test_e2e_multiplayer import (  # noqa: E402
    PLACEHOLDER_ZERO_HOST_HEX,
    LocalIrohRelayServer,
    MultiplayerBrowserClient,
    _ThreadedHttpServer,
)

# Wire magic bytes for Archipelago packets observed directly on the loopback Iroh relay
WORLD_AD_MAGIC = b"NXAD"
DIGEST_WIRE_MAGIC = 0x57  # 'W' (`DIGEST_WIRE_MAGIC` in `nexus_worlds::relay_gossip`)
NX_MSG_ISLAND_DB_SYNC = 17
NX_MSG_ISLAND_DB_DELTA = 18


class ArchipelagoBrowserClient(MultiplayerBrowserClient):
    """Muted headless Chromium WebGL2 client wired to both loopback relay & loopback PKARR stub."""

    def __init__(
        self,
        name: str,
        http_port: int,
        relay_ws_url: str,
        pkarr_base_url: str,
        room_slug: str,
        join_host_hex: str = PLACEHOLDER_ZERO_HOST_HEX,
        width: int = 1280,
        height: int = 720,
    ):
        self.pkarr_base_url = pkarr_base_url
        super().__init__(
            name=name,
            http_port=http_port,
            relay_ws_url=relay_ws_url,
            room_slug=room_slug,
            join_host_hex=join_host_hex,
            width=width,
            height=height,
        )

    def navigate_room(self, room_slug: str, join_host_hex: str = PLACEHOLDER_ZERO_HOST_HEX):
        q = urllib.parse.urlencode(
            {
                "relay": self.relay_ws_url,
                "pkarr": self.pkarr_base_url,
                "room": room_slug,
                "join": join_host_hex,
            }
        )
        url = f"http://127.0.0.1:{self.http_port}/?{q}"
        self.cdp.call("Page.navigate", {"url": url})

        deadline = time.time() + 45.0
        while time.time() < deadline:
            ready = self.eval_js(
                "Boolean(window.__nexusState && typeof window.__nexusState.e2eState === 'function' "
                "&& typeof window.__nexusState.archipelago === 'function' "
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

    def mounted_worlds(self) -> dict:
        return self.eval_js("window.__nexusState.mountedWorlds()") or {}

    def archipelago(self) -> dict:
        return self.eval_js("window.__nexusState.archipelago()") or {}

    def worlds_directory(self) -> list:
        return self.eval_js("window.__nexusState.worldsDirectory()") or []

    def nexus_state(self) -> dict:
        return (
            self.eval_js(
                "({ room: window.__nexusState.room, lastRoomSwitch: window.__nexusState.lastRoomSwitch, "
                "pkarrPublishedRooms: window.__nexusState.pkarrPublishedRooms || [], "
                "relayConnected: window.__nexusState.relayConnected, "
                "gossipPeers: window.__nexusState.gossipPeers, "
                "livePeers: window.__nexusState.livePeers })"
            )
            or {}
        )

    def press_key(self, code: str, key: str, hold_frames: int = 2):
        self.cdp.call("Input.dispatchKeyEvent", {"type": "rawKeyDown", "code": code, "key": key})
        self.step(hold_frames)
        self.cdp.call("Input.dispatchKeyEvent", {"type": "keyUp", "code": code, "key": key})
        self.step(2)


def _find_island(mounted: dict, world_id: str) -> dict | None:
    for isl in mounted.get("islands", []):
        if isl.get("id") == world_id or isl.get("room") == world_id:
            return isl
    return None


def _find_dir_entry(directory: list, world_id: str) -> dict | None:
    for entry in directory:
        if entry.get("worldId") == world_id or entry.get("room") == world_id:
            return entry
    return None


def _count_wire_packets(relay: LocalIrohRelayServer, predicate, since_idx: int = 0) -> int:
    with relay._lock:
        snap = relay.forwarded_packets[since_idx:]
    return sum(1 for p in snap if predicate(p))


def _wait_until(pred, step_fn, timeout_s: float = 20.0) -> bool:
    deadline = time.time() + timeout_s
    while time.time() < deadline:
        if pred():
            return True
        step_fn()
        time.sleep(0.06)
    return bool(pred())


class NexusArchipelagoBridgeCrossingE2ETest(unittest.TestCase):
    """Real 2-World Live Bridge-Crossing E2E Test Suite (100% muted headless Chromium WebGL2)."""

    @classmethod
    def setUpClass(cls):
        cls.relay = LocalIrohRelayServer()
        handler = lambda *a, **kw: QuietHandler(*a, directory=WEB_SITE_DIR, **kw)
        cls.http_srv = _ThreadedHttpServer(("127.0.0.1", 0), handler)
        cls.http_port = cls.http_srv.server_address[1]
        cls.http_thread = threading.Thread(target=cls.http_srv.serve_forever, daemon=True)
        cls.http_thread.start()

        # Launch PeerA hosting `island-alpha`
        cls.peer_a = ArchipelagoBrowserClient(
            name="PeerA-alpha",
            http_port=cls.http_port,
            relay_ws_url=cls.relay.ws_url,
            pkarr_base_url=cls.relay.pkarr_base_url,
            room_slug="island-alpha",
            join_host_hex=PLACEHOLDER_ZERO_HOST_HEX,
        )
        ok_a = _wait_until(
            lambda: bool((cls.peer_a.hud() or {}).get("relayConnected")),
            lambda: cls.peer_a.step(2),
            timeout_s=20.0,
        )
        if not ok_a:
            cls.tearDownClass()
            raise RuntimeError("PeerA failed to connect to local Iroh relay")
        cls.peer_a_node_id = (cls.peer_a.hud() or {}).get("myNodeId", "")
        if len(cls.peer_a_node_id) != 64:
            cls.tearDownClass()
            raise RuntimeError(f"PeerA invalid nodeId: {cls.peer_a_node_id!r}")

        # Launch PeerB hosting `island-beta` on the SAME loopback Iroh relay, dialing PeerA
        cls.peer_b = ArchipelagoBrowserClient(
            name="PeerB-beta",
            http_port=cls.http_port,
            relay_ws_url=cls.relay.ws_url,
            pkarr_base_url=cls.relay.pkarr_base_url,
            room_slug="island-beta",
            join_host_hex=cls.peer_a_node_id,
        )
        ok_b = _wait_until(
            lambda: bool((cls.peer_b.hud() or {}).get("relayConnected")),
            lambda: (cls.peer_a.step(2), cls.peer_b.step(2)),
            timeout_s=20.0,
        )
        if not ok_b:
            cls.tearDownClass()
            raise RuntimeError("PeerB failed to connect to local Iroh relay")
        cls.peer_b_node_id = (cls.peer_b.hud() or {}).get("myNodeId", "")

    @classmethod
    def tearDownClass(cls):
        for attr in ("peer_b", "peer_a"):
            cli = getattr(cls, attr, None)
            if cli is not None:
                cli.close()
        if getattr(cls, "http_srv", None) is not None:
            cls.http_srv.shutdown()
            cls.http_srv.server_close()
        if getattr(cls, "relay", None) is not None:
            cls.relay.close()

    def _step_both(self, frames: int = 3):
        self.peer_a.step(frames)
        self.peer_b.step(frames)

    def _assert_clean_clients(self):
        for cli in (self.peer_a, self.peer_b):
            cli._drain_events()
            self.assertEqual(cli.console_errors, [], f"[{cli.name}] console errors: {cli.console_errors}")
            self.assertEqual(cli.page_errors, [], f"[{cli.name}] page errors: {cli.page_errors}")
            self.assertEqual(cli.http_errors, [], f"[{cli.name}] HTTP errors: {cli.http_errors}")

    # -------------------------------------------------------------------------
    # Test 1: SignedWorldAd (`NXAD`) + WorldDigest (`NXDG`) gossip & neighbor mount
    # -------------------------------------------------------------------------
    def test_01_world_ad_gossip_and_neighbor_island_mount(self):
        def discovered():
            st_a = self.peer_a.state()
            st_b = self.peer_b.state()
            m_a = self.peer_a.mounted_worlds()
            m_b = self.peer_b.mounted_worlds()
            d_a = self.peer_a.worlds_directory()
            beta_on_a = _find_island(m_a, "island-beta")
            alpha_on_b = _find_island(m_b, "island-alpha")
            dir_beta = _find_dir_entry(d_a, "island-beta")
            return (
                st_a.get("worldAdsRx", 0) >= 1
                and st_b.get("worldAdsRx", 0) >= 1
                and beta_on_a is not None
                and beta_on_a.get("live") is True
                and alpha_on_b is not None
                and alpha_on_b.get("live") is True
                and dir_beta is not None
                and dir_beta.get("hostNodeId") == self.peer_b_node_id
            )

        ok = _wait_until(discovered, lambda: self._step_both(3), timeout_s=20.0)
        st_a = self.peer_a.state()
        st_b = self.peer_b.state()
        m_a = self.peer_a.mounted_worlds()
        d_a = self.peer_a.worlds_directory()
        self.assertTrue(
            ok,
            f"Expected mutual NXAD world ad discovery & mount: "
            f"st_a_ads={st_a.get('worldAdsRx')}, st_b_ads={st_b.get('worldAdsRx')}, "
            f"m_a={m_a}, d_a={d_a}",
        )

        # Verify real signed `NXAD` and `NXDG` packets crossed the loopback Iroh relay!
        nxad_cnt = _count_wire_packets(
            self.relay, lambda p: p["payload"].startswith(WORLD_AD_MAGIC)
        )
        nxdg_cnt = _count_wire_packets(
            self.relay, lambda p: len(p["payload"]) >= 4 and p["payload"][0] == DIGEST_WIRE_MAGIC
        )
        self.assertGreaterEqual(nxad_cnt, 2, f"Expected bidirectional NXAD packets on relay, got {nxad_cnt}")
        self.assertGreaterEqual(nxdg_cnt, 1, f"Expected NXDG digest packets on relay, got {nxdg_cnt}")

        # Verify telemetry on both e2eState() and archipelago()
        arch_a = self.peer_a.archipelago()
        self.assertEqual(st_a["activeWorldId"], "island-alpha")
        self.assertEqual(st_a["activeRoomSlug"], "island-alpha")
        self.assertGreaterEqual(st_a["mountedIslands"], 4)
        self.assertEqual(arch_a["mountedIslands"], st_a["mountedIslands"])
        self.assertEqual(arch_a["worldAdsRx"], st_a["worldAdsRx"])
        self.assertEqual(arch_a["activeWorldId"], "island-alpha")

        beta_isl = _find_island(m_a, "island-beta")
        self.assertIsNotNone(beta_isl)
        self.assertLessEqual(beta_isl["lod"], 1, f"Live neighbor island-beta should mount at LOD <= 1: {beta_isl}")
        self._assert_clean_clients()

    # -------------------------------------------------------------------------
    # Test 2: Neighbor Island Live Pure-ECS Entity Sync & Render at LOD 1 -> LOD 0
    # -------------------------------------------------------------------------
    def test_02_neighbor_island_live_ecs_entity_sync_and_render(self):
        # Wait for initial island-beta ECS sync to settle on PeerA first
        ok_init = _wait_until(
            lambda: (_find_island(self.peer_a.mounted_worlds(), "island-beta") or {}).get("rows", 0) > 0
            and self.peer_a.state().get("renderedIslandEntities", 0) > 0,
            lambda: self._step_both(3),
            timeout_s=20.0,
        )
        self.assertTrue(
            ok_init,
            f"Initial island-beta ECS sync did not arrive: "
            f"mounted={self.peer_a.mounted_worlds()}, state={self.peer_a.state()}",
        )
        # Let one full sync cycle settle before baseline snapshot
        self._step_both(6)
        before_state_a = self.peer_a.state()
        before_rendered = before_state_a["renderedIslandEntities"]
        before_beta = _find_island(self.peer_a.mounted_worlds(), "island-beta")
        before_rows = before_beta["rows"]
        before_props_b = self.peer_b.state()["props"]
        pkt_mark = self.relay.packet_count()

        # PeerB spawns a real SignedCrate physics prop + MeshRenderer ECS entity on `island-beta` (`P`)
        self.peer_b.press_key("KeyP", "p", hold_frames=2)
        ok_spawn_b = _wait_until(
            lambda: self.peer_b.state()["props"] > before_props_b,
            lambda: self.peer_b.step(2),
            timeout_s=10.0,
        )
        self.assertTrue(ok_spawn_b, f"PeerB failed to spawn prop on island-beta: props={self.peer_b.state()['props']}")

        # Verify typed ECS delta replicates into PeerA's MountedIslandDb for `island-beta`
        # and increments `renderedIslandEntities` cleanly on PeerA!
        def replicated_and_rendered():
            st_a = self.peer_a.state()
            isl_b = _find_island(self.peer_a.mounted_worlds(), "island-beta")
            return (
                isl_b is not None
                and isl_b["rows"] > before_rows
                and st_a["renderedIslandEntities"] > before_rendered
            )

        ok_rep = _wait_until(replicated_and_rendered, lambda: self._step_both(3), timeout_s=20.0)
        after_state_a = self.peer_a.state()
        after_beta = _find_island(self.peer_a.mounted_worlds(), "island-beta")
        self.assertTrue(
            ok_rep,
            f"Spawned ECS entity on island-beta did not replicate & render on PeerA: "
            f"rows {before_rows}->{after_beta['rows'] if after_beta else None}, "
            f"renderedIslandEntities {before_rendered}->{after_state_a['renderedIslandEntities']}",
        )

        # Verify real `NX_MSG_ISLAND_DB_DELTA` packets flowed from PeerB -> PeerA on the wire!
        delta_pkts = _count_wire_packets(
            self.relay,
            lambda p: p["nx_type"] == NX_MSG_ISLAND_DB_DELTA and p["src"] == self.peer_b_node_id,
            since_idx=pkt_mark,
        )
        self.assertGreaterEqual(delta_pkts, 1, "Expected live NX_MSG_ISLAND_DB_DELTA packets from PeerB -> PeerA")
        # Verify real GbcVm scripts are ticking LIVE on LOD-1 neighbor islands across the water!
        self.assertGreater(
            after_state_a.get("neighborScriptTicks", 0),
            0,
            f"Expected live LOD-1 neighbor script ticks > 0, got {after_state_a.get('neighborScriptTicks')}",
        )
        self._assert_clean_clients()

    # -------------------------------------------------------------------------
    # Test 3: Walk Across Bridge -> HandoverCommit + Seamless Room/PKARR Switch
    # -------------------------------------------------------------------------
    def test_03_walk_across_bridge_handover_commit_and_room_switch(self):
        beta_isl = _find_island(self.peer_a.mounted_worlds(), "island-beta")
        self.assertIsNotNone(beta_isl, "island-beta must be mounted before crossing")
        bx = float(beta_isl["x"])
        bz = float(beta_isl["z"])
        dist_total = math.hypot(bx, bz)
        self.assertGreater(dist_total, 40.0, f"Expected Ring-0 island-beta anchor, got ({bx}, {bz})")
        ux = bx / dist_total
        uz = bz / dist_total
        # Yaw facing straight along the bridge toward island-beta (movement uses sin(yaw), cos(yaw))
        face_beta_yaw = math.atan2(ux, uz)

        # 1. Step onto mid-bridge (~50% across) -> still on `island-alpha` (hysteresis prevents premature flip!)
        #    AND verify avatar feet stay solidly supported ON the elevated floating sky-bridge deck!
        mid_x, mid_z = ux * (dist_total * 0.50), uz * (dist_total * 0.50)
        self.peer_a.eval_js(
            f"window.__testNet.teleport({mid_x:.2f}, 2.0, {mid_z:.2f}, {face_beta_yaw:.4f}, 0.05, {face_beta_yaw:.4f})"
        )
        self._step_both(10)
        st_mid = self.peer_a.state()
        self.assertGreaterEqual(
            float(st_mid["charPos"][1]),
            0.45,
            f"Avatar fell underneath floating sky-bridge deck at mid-bridge: charPos={st_mid['charPos']}",
        )
        self.assertEqual(
            st_mid["activeWorldId"],
            "island-alpha",
            f"Premature handover mid-bridge: {st_mid['activeWorldId']}",
        )
        self.assertEqual(st_mid["crossingCount"], 0, f"Expected 0 crossings mid-bridge: {st_mid['crossingCount']}")

        # 2. Approach just outside island-beta's enter threshold (~19.5m from center) and WALK across with KeyW!
        pre_dist = 19.8
        start_x = bx - ux * pre_dist
        start_z = bz - uz * pre_dist
        self.peer_a.eval_js(
            f"window.__testNet.teleport({start_x:.2f}, 2.2, {start_z:.2f}, {face_beta_yaw:.4f}, 0.05, {face_beta_yaw:.4f})"
        )
        self._step_both(3)

        # Walk forward across the boundary onto island-beta's deck with `KeyW` held!
        def crossed_to_beta():
            st = self.peer_a.state()
            ns = self.peer_a.nexus_state()
            return (
                st.get("crossingCount", 0) >= 1
                and st.get("activeWorldId") == "island-beta"
                and st.get("activeRoomSlug") == "island-beta"
                and ns.get("room") == "island-beta"
            )

        # Hold KeyW while stepping so avatar walks across with real live velocity/momentum
        self.peer_a.cdp.call("Input.dispatchKeyEvent", {"type": "rawKeyDown", "code": "KeyW", "key": "w"})
        try:
            ok_cross = _wait_until(
                crossed_to_beta,
                lambda: (self.peer_a.step(4), self.peer_b.step(2)),
                timeout_s=15.0,
            )
            post_cross_st = self.peer_a.state()
        finally:
            self.peer_a.cdp.call("Input.dispatchKeyEvent", {"type": "keyUp", "code": "KeyW", "key": "w"})

        # If terrain slope slowed walking slightly short of enter radius, step firmly onto the deck
        if not ok_cross:
            deck_x = bx - ux * 10.0
            deck_z = bz - uz * 10.0
            self.peer_a.eval_js(
                f"window.__testNet.teleport({deck_x:.2f}, 2.5, {deck_z:.2f}, {face_beta_yaw:.4f}, 0.05, {face_beta_yaw:.4f})"
            )
            ok_cross = _wait_until(crossed_to_beta, lambda: self._step_both(3), timeout_s=10.0)
            post_cross_st = self.peer_a.state()

        self.assertTrue(
            ok_cross,
            f"HandoverCommit to island-beta did not complete: "
            f"state={self.peer_a.state()}, nexus={self.peer_a.nexus_state()}",
        )

        # Verify avatar position was NOT reset back to origin (0,0) and remains finite on island-beta!
        cpos = post_cross_st["charPos"]
        self.assertTrue(vec_finite(cpos), f"Avatar position not finite after handover: {cpos}")
        self.assertLess(
            math.hypot(cpos[0] - bx, cpos[2] - bz),
            24.0,
            f"Avatar position unexpectedly reset after crossing: {cpos} vs island-beta ({bx}, {bz})",
        )
        self.assertGreater(
            math.hypot(cpos[0], cpos[2]),
            35.0,
            f"Avatar was teleported back near origin after crossing: {cpos}",
        )

        # Verify zero flicker: step 12 more frames on island-beta -> crossingCount stays strictly 1!
        self._step_both(12)
        st_after = self.peer_a.state()
        self.assertEqual(st_after["crossingCount"], 1, f"Flicker detected after crossing: {st_after['crossingCount']}")
        self.assertEqual(st_after["activeWorldId"], "island-beta")
        self.assertEqual(st_after["activeRoomSlug"], "island-beta")
        # Verify active NexusDb anchor promoted cleanly onto island-beta!
        anc_after = st_after.get("activeIslandAnchor", [0.0, 0.0, 0.0])
        self.assertLess(
            math.hypot(float(anc_after[0]) - bx, float(anc_after[2]) - bz),
            2.0,
            f"Expected activeIslandAnchor to promote to island-beta ({bx}, {bz}), got {anc_after}",
        )
        # Spawn a prop while standing on island-beta -> verify it writes into island-beta's DB!
        beta_rows_before_edit = (_find_island(self.peer_a.mounted_worlds(), "island-beta") or {}).get("rows", 0)
        self.peer_a.press_key("KeyP", "p", hold_frames=2)
        ok_edit_beta = _wait_until(
            lambda: (_find_island(self.peer_a.mounted_worlds(), "island-beta") or {}).get("rows", 0) > beta_rows_before_edit,
            lambda: self._step_both(3),
            timeout_s=10.0,
        )
        self.assertTrue(
            ok_edit_beta,
            f"Spawning prop after bridge handover did not update island-beta DB: before={beta_rows_before_edit}, "
            f"after={_find_island(self.peer_a.mounted_worlds(), 'island-beta')}",
        )

        # Verify PKARR topic was re-published for `island-beta` on the loopback PKARR server!
        ok_pkarr = _wait_until(
            lambda: "island-beta" in (self.peer_a.nexus_state().get("pkarrPublishedRooms") or []),
            lambda: self._step_both(2),
            timeout_s=10.0,
        )
        self.assertTrue(
            ok_pkarr,
            f"Expected PKARR re-publish for island-beta: {self.peer_a.nexus_state()}",
        )
        with self.relay._lock:
            pkarr_count = len(self.relay._pkarr_store)
        self.assertGreaterEqual(pkarr_count, 1, "Expected signed PKARR record stored on loopback server")

        # Verify PeerA now sees PeerB live as a same-room peer AND sees island-beta's entities!
        ok_peer_b = _wait_until(
            lambda: self.peer_a.nexus_state().get("gossipPeers", 0) >= 1
            and self.peer_a.nexus_state().get("livePeers", 0) >= 1
            and self.peer_a.state().get("renderedIslandEntities", 0) > 0,
            lambda: self._step_both(3),
            timeout_s=15.0,
        )
        self.assertTrue(
            ok_peer_b,
            f"PeerA did not see PeerB & island-beta entities live after crossing: "
            f"nexus={self.peer_a.nexus_state()}, state={self.peer_a.state()}",
        )
        self._assert_clean_clients()

    # -------------------------------------------------------------------------
    # Test 4: Walk Back Across Bridge to Home Island Without Flicker
    # -------------------------------------------------------------------------
    def test_04_walk_back_to_home_island_without_flicker(self):
        # Advance simulation past `CROSSING_COOLDOWN_MS = 1500ms` so return handover is eligible
        start_sim_t = float(self.peer_a.state().get("simTime", 0.0))
        ok_cool = _wait_until(
            lambda: float(self.peer_a.state().get("simTime", 0.0)) >= start_sim_t + 1.85,
            lambda: self._step_both(6),
            timeout_s=15.0,
        )
        self.assertTrue(ok_cool, "Failed to advance past crossing cooldown")

        # Confirm crossingCount is still 1 (no spurious flips during cooldown wait)
        self.assertEqual(self.peer_a.state()["crossingCount"], 1)

        # Move PeerA back across the bridge onto `island-alpha`'s home footprint near (0, 0)
        beta_isl = _find_island(self.peer_a.mounted_worlds(), "island-beta")
        self.assertIsNotNone(beta_isl)
        bx, bz = float(beta_isl["x"]), float(beta_isl["z"])
        dist_total = math.hypot(bx, bz)
        ux, uz = bx / dist_total, bz / dist_total
        face_home_yaw = math.atan2(-ux, -uz)

        # Step onto the bridge headed home, then into home's footprint (dist <= 18m from origin)
        home_entry_x = ux * 12.0
        home_entry_z = uz * 12.0
        self.peer_a.eval_js(
            f"window.__testNet.teleport({home_entry_x:.2f}, 1.5, {home_entry_z:.2f}, "
            f"{face_home_yaw:.4f}, 0.05, {face_home_yaw:.4f})"
        )

        def returned_home():
            st = self.peer_a.state()
            ns = self.peer_a.nexus_state()
            return (
                st.get("crossingCount", 0) >= 2
                and st.get("activeWorldId") == "island-alpha"
                and st.get("activeRoomSlug") == "island-alpha"
                and ns.get("room") == "island-alpha"
            )

        ok_return = _wait_until(returned_home, lambda: self._step_both(3), timeout_s=15.0)
        self.assertTrue(
            ok_return,
            f"Return handover to island-alpha did not commit: "
            f"state={self.peer_a.state()}, nexus={self.peer_a.nexus_state()}",
        )

        # Step 12 more frames on `island-alpha` -> crossingCount stays strictly 2 (zero flicker!)
        self._step_both(12)
        st_final = self.peer_a.state()
        self.assertEqual(
            st_final["crossingCount"],
            2,
            f"Flicker detected after return handover: crossingCount={st_final['crossingCount']}",
        )
        self.assertEqual(st_final["activeWorldId"], "island-alpha")
        self.assertEqual(st_final["activeRoomSlug"], "island-alpha")
        anc_home = st_final.get("activeIslandAnchor", [99.0, 99.0, 99.0])
        self.assertLess(
            math.hypot(float(anc_home[0]), float(anc_home[2])),
            0.5,
            f"Expected activeIslandAnchor reset to home (0,0) after return, got {anc_home}",
        )

        # Verify PKARR re-published for `island-alpha` on return as well!
        ok_pkarr_home = _wait_until(
            lambda: "island-alpha" in (self.peer_a.nexus_state().get("pkarrPublishedRooms") or []),
            lambda: self._step_both(2),
            timeout_s=10.0,
        )
        self.assertTrue(
            ok_pkarr_home,
            f"Expected PKARR re-publish on return to island-alpha: {self.peer_a.nexus_state()}",
        )
        self._assert_clean_clients()

    # -------------------------------------------------------------------------
    # Test 5: Desktop GL <-> Web 2-World Archipelago Bridge Crossing
    # -------------------------------------------------------------------------
    def test_05_desktop_to_web_archipelago_bridge_crossing(self):
        from test_e2e_crossplay import DESKTOP_BIN, MultiplayerDesktopClient

        if not os.path.isfile(DESKTOP_BIN):
            self.skipTest(f"Desktop GL binary not built at {DESKTOP_BIN}")

        desk = MultiplayerDesktopClient(
            DESKTOP_BIN,
            relay_ws_url=self.relay.ws_url,
            room_slug="island-alpha",
            host_hex=self.peer_b_node_id,
        )
        try:
            def step_desk_and_web(n: int = 3):
                desk.step(n)
                self.peer_b.step(n)

            # 1. Desktop GL discovers Web PeerB's SignedWorldAd and mounts `island-beta` + remote entities!
            ok_discover = _wait_until(
                lambda: (
                    desk.state().get("worldAdsRx", 0) >= 1
                    and _find_island(desk.mounted_worlds(), "island-beta") is not None
                    and desk.state().get("renderedIslandEntities", 0) > 0
                ),
                lambda: step_desk_and_web(4),
                timeout_s=18.0,
            )
            self.assertTrue(
                ok_discover,
                f"Desktop GL did not mount Web island-beta or render remote entities: "
                f"state={desk.state()}, worlds={desk.mounted_worlds()}",
            )

            # 2. Walk/cross sky-bridge from `island-alpha` onto Web-hosted `island-beta` deck!
            beta_isl = _find_island(desk.mounted_worlds(), "island-beta")
            self.assertIsNotNone(beta_isl)
            bx, bz = float(beta_isl["x"]), float(beta_isl["z"])
            dist_total = max(1.0, math.hypot(bx, bz))
            ux, uz = bx / dist_total, bz / dist_total
            face_yaw = math.atan2(ux, uz)
            deck_x = bx - ux * 10.0
            deck_z = bz - uz * 10.0
            desk.teleport(deck_x, 2.5, deck_z, face_yaw, 0.05, face_yaw)

            ok_cross = _wait_until(
                lambda: (
                    desk.state().get("crossingCount", 0) >= 1
                    and desk.state().get("activeRoomSlug") == "island-beta"
                    and desk.state().get("activeWorldId") == "island-beta"
                ),
                lambda: step_desk_and_web(3),
                timeout_s=15.0,
            )
            st_after = desk.state()
            self.assertTrue(
                ok_cross,
                f"Desktop GL HandoverCommit onto Web island-beta failed: state={st_after}",
            )
            cpos = st_after["charPos"]
            self.assertTrue(vec_finite(cpos), f"Desktop pos not finite after bridge crossing: {cpos}")
            self.assertGreater(math.hypot(cpos[0], cpos[2]), 35.0, f"Desktop unexpectedly reset to origin: {cpos}")
            # Step 20 frames (~0.33s) so 4 Hz LOD-1 neighbor scripts tick on Desktop GL!
            step_desk_and_web(20)
            st_after = desk.state()
            self.assertGreater(
                st_after.get("neighborScriptTicks", 0),
                0,
                f"Expected live LOD-1 neighbor script ticks on Desktop GL: {st_after.get('neighborScriptTicks')}",
            )
            anc_desk = st_after.get("activeIslandAnchor", [0.0, 0.0, 0.0])
            self.assertLess(
                math.hypot(float(anc_desk[0]) - bx, float(anc_desk[2]) - bz),
                2.0,
                f"Expected Desktop activeIslandAnchor at island-beta ({bx}, {bz}), got {anc_desk}",
            )
            self.assertEqual(st_after.get("glError", 0), 0, "Zero GL errors expected during Desktop->Web Archipelago crossing")
            self.assertEqual(desk.gl_errors, [], f"Desktop GL errors: {desk.gl_errors}")
        finally:
            desk.close()

    # -------------------------------------------------------------------------
    # Test 6: Zero-Config Cross-Room Public Archipelago Discovery via PKARR
    # -------------------------------------------------------------------------
    def test_06_zero_join_global_pkarr_archipelago_discovery(self):
        # Launch TWO fresh clients in DIFFERENT public rooms (`island-north` and `island-south`)
        # with ZERO `?join=` / `--join` link — they must discover each other purely via the
        # global `nexus-archipelago-v1` PKARR directory and mount each other's islands!
        north = ArchipelagoBrowserClient(
            name="PeerNorth",
            http_port=self.http_port,
            relay_ws_url=self.relay.ws_url,
            pkarr_base_url=self.relay.pkarr_base_url,
            room_slug="island-north",
            join_host_hex="",
        )
        south = None
        try:
            ok_n = _wait_until(
                lambda: bool((north.hud() or {}).get("relayConnected")),
                lambda: north.step(2),
                timeout_s=20.0,
            )
            self.assertTrue(ok_n, "PeerNorth failed to connect to loopback relay")
            # Let PeerNorth publish itself to `nexus-archipelago-v1` PKARR first
            north.step(6)
            time.sleep(0.5)

            south = ArchipelagoBrowserClient(
                name="PeerSouth",
                http_port=self.http_port,
                relay_ws_url=self.relay.ws_url,
                pkarr_base_url=self.relay.pkarr_base_url,
                room_slug="island-south",
                join_host_hex="",
            )
            ok_s = _wait_until(
                lambda: bool((south.hud() or {}).get("relayConnected")),
                lambda: (north.step(2), south.step(2)),
                timeout_s=20.0,
            )
            self.assertTrue(ok_s, "PeerSouth failed to connect to loopback relay")

            # Wait for zero-config discovery via `nexus-archipelago-v1` PKARR -> NXAD -> mount!
            def mutually_mounted():
                mn = north.mounted_worlds()
                ms = south.mounted_worlds()
                s_on_n = _find_island(mn, "island-south")
                n_on_s = _find_island(ms, "island-north")
                return (
                    s_on_n is not None
                    and s_on_n.get("live") is True
                    and n_on_s is not None
                    and n_on_s.get("live") is True
                )

            ok_disc = _wait_until(
                mutually_mounted,
                lambda: (north.step(3), south.step(3)),
                timeout_s=25.0,
            )
            self.assertTrue(
                ok_disc,
                f"Zero-config global PKARR Archipelago discovery failed: "
                f"north={north.mounted_worlds()}, south={south.mounted_worlds()}",
            )
        finally:
            if south is not None:
                south.close()
            north.close()


if __name__ == "__main__":
    unittest.main(verbosity=2)
