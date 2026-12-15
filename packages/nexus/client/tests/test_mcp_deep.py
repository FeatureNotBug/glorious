#!/usr/bin/env python3
"""
Deep Automated Test Suite for the Always-On Desktop MCP Server (`127.0.0.1:<port>/mcp`).

Exercises ALL 7 legacy MCP tools + `nexus_load_gbc_slot` + ALL 9 new deep inspection &
world manipulation MCP tools live against `nexus-desktop-gl` (`NEXUS_HIDDEN=1 SDL_AUDIODRIVER=dummy`):
  Legacy (7 + 1):
    - nexus_db_stats
    - nexus_list_slots
    - nexus_spawn_prop
    - nexus_reparent_slot
    - nexus_set_time_of_day
    - nexus_set_script
    - nexus_run_gbc
    - nexus_load_gbc_slot
  Deep New (9):
    - nexus_get_component
    - nexus_set_component_field
    - nexus_compile_shader
    - nexus_list_worlds
    - nexus_create_world
    - nexus_switch_world
    - nexus_get_scene_summary
    - nexus_eval_script_fn
    - nexus_script_console

Usage:
  NEXUS_DESKTOP_BIN=/tmp/nexus-desktop-gl-wt-mcp/nexus-desktop-gl \
      python3 -m unittest -v packages/nexus/client/tests/test_mcp_deep.py
"""

import json
import os
import sys
import unittest
import urllib.error
import urllib.request

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
if TESTS_DIR not in sys.path:
    sys.path.insert(0, TESTS_DIR)

from e2e_interactions import (  # noqa: E402
    DEFAULT_DESKTOP_BIN,
    DesktopDriver,
    build_minimal_gbc1_answer42_hex,
)

DESKTOP_BIN = os.environ.get("NEXUS_DESKTOP_BIN", DEFAULT_DESKTOP_BIN)
OUT_DIR = os.environ.get("NEXUS_MCP_TEST_OUT", "/tmp/nexus-mcp-deep-test")


class TestDesktopMcpDeep(unittest.TestCase):
    drv = None
    base = ""
    _rpc_id = 100

    @classmethod
    def setUpClass(cls):
        if not (os.path.isfile(DESKTOP_BIN) and os.access(DESKTOP_BIN, os.X_OK)):
            raise RuntimeError(f"Desktop binary not found or not executable: {DESKTOP_BIN}")
        cls.drv = DesktopDriver(DESKTOP_BIN, OUT_DIR)
        assert cls.drv.mcp_port > 0, "Desktop MCP server failed to bind"
        cls.base = f"http://127.0.0.1:{cls.drv.mcp_port}"

    @classmethod
    def tearDownClass(cls):
        if cls.drv is not None:
            cls.drv.close()
            cls.drv = None

    def _next_id(self) -> int:
        type(self)._rpc_id += 1
        return type(self)._rpc_id

    def _mcp_rpc(self, method: str, params=None, mid=None):
        body = {"jsonrpc": "2.0", "id": mid if mid is not None else self._next_id(), "method": method}
        if params is not None:
            body["params"] = params
        req = urllib.request.Request(
            self.base + "/mcp",
            data=json.dumps(body).encode("utf-8"),
            headers={"Content-Type": "application/json"},
            method="POST",
        )
        with urllib.request.urlopen(req, timeout=5) as r:
            raw = r.read().decode("utf-8")
            return r.status, (json.loads(raw) if raw.strip() else {})

    def _call_tool(self, name: str, args: dict):
        status, resp = self._mcp_rpc("tools/call", {"name": name, "arguments": args})
        res = resp.get("result", {})
        txt = res.get("content", [{}])[0].get("text", "")
        is_err = bool(res.get("isError", False))
        return status, is_err, txt

    def _call_tool_json(self, name: str, args: dict):
        status, is_err, txt = self._call_tool(name, args)
        self.assertEqual(status, 200)
        return is_err, json.loads(txt)

    # =========================================================================
    # 1. Protocol, Health & Complete Tool Discovery
    # =========================================================================

    def test_01_health_and_protocol(self):
        with urllib.request.urlopen(self.base + "/health", timeout=5) as r:
            self.assertEqual(r.status, 200)
            health = json.loads(r.read().decode("utf-8"))
        self.assertTrue(health.get("ok"))
        self.assertEqual(health.get("server"), "nexus-desktop")
        self.assertIn("merkle", health.get("db", {}))

        c_init, r_init = self._mcp_rpc("initialize", {"protocolVersion": "2024-11-05"})
        self.assertEqual(c_init, 200)
        self.assertIn("serverInfo", r_init.get("result", {}))

        c_ping, r_ping = self._mcp_rpc("ping", {})
        self.assertEqual(c_ping, 200)
        self.assertEqual(r_ping.get("result"), {})

        c_notif, _ = self._mcp_rpc("notifications/initialized", {})
        self.assertEqual(c_notif, 202)

        c_unk, r_unk = self._mcp_rpc("unknown/method", {})
        self.assertEqual(c_unk, 200)
        self.assertEqual(r_unk.get("error", {}).get("code"), -32601)

        c_bad, err_bad, txt_bad = self._call_tool("nonexistent_tool", {})
        self.assertEqual(c_bad, 200)
        self.assertTrue(err_bad)
        self.assertIn("unknown tool", txt_bad)

    def test_02_tools_list_advertises_all_legacy_and_new_tools(self):
        c, resp = self._mcp_rpc("tools/list", {})
        self.assertEqual(c, 200)
        tools = resp.get("result", {}).get("tools", [])
        by_name = {t["name"]: t for t in tools}
        expected = {
            # Pure-ECS primary names + backward-compat aliases
            "nexus_db_stats",
            "nexus_list_entities",
            "nexus_list_slots",
            "nexus_spawn_prop",
            "nexus_reparent_entity",
            "nexus_reparent_slot",
            "nexus_set_time_of_day",
            "nexus_set_script",
            "nexus_run_gbc",
            "nexus_load_gbc_slot",
            # New 9
            "nexus_get_component",
            "nexus_set_component_field",
            "nexus_compile_shader",
            "nexus_list_worlds",
            "nexus_create_world",
            "nexus_switch_world",
            "nexus_get_scene_summary",
            "nexus_eval_script_fn",
            "nexus_script_console",
        }
        self.assertTrue(expected.issubset(by_name.keys()), f"Missing tools: {expected - set(by_name.keys())}")
        for name in expected:
            self.assertIn("description", by_name[name])
            self.assertIn("inputSchema", by_name[name])
        err_ent, ents = self._call_tool_json("nexus_list_entities", {})
        self.assertFalse(err_ent)
        self.assertIsInstance(ents, list)
        self.assertGreater(len(ents), 0, "nexus_list_entities must return live Pure-ECS EntityMeta rows")

    # =========================================================================
    # 2. All 7 Legacy Tools (100% Backward Compatibility)
    # =========================================================================

    def test_03_legacy_db_stats_and_list_slots(self):
        err, stats = self._call_tool_json("nexus_db_stats", {})
        self.assertFalse(err)
        self.assertGreaterEqual(stats["tables"], 5)
        self.assertGreater(stats["rows"], 0)
        self.assertEqual(len(stats["merkle"]), 16)

        err_s, slots = self._call_tool_json("nexus_list_slots", {})
        self.assertFalse(err_s)
        self.assertIsInstance(slots, list)
        self.assertGreaterEqual(len(slots), 2)
        for sl in slots[:5]:
            self.assertIn("id", sl)
            self.assertIn("name", sl)
            self.assertIn("parent", sl)
            self.assertEqual(len(sl["pos"]), 3)

    def test_04_legacy_spawn_prop_and_reparent_with_cycle_guard(self):
        b0 = self.drv.state()["bodies"]
        err_a, res_a = self._call_tool_json("nexus_spawn_prop", {"shape": 0, "x": 1.5, "y": 2.2, "z": 1.5})
        err_b, res_b = self._call_tool_json("nexus_spawn_prop", {"shape": 1, "x": 2.5, "y": 2.2, "z": 1.5})
        self.assertFalse(err_a, res_a)
        self.assertFalse(err_b, res_b)
        self.drv.step(2)
        self.assertGreaterEqual(self.drv.state()["bodies"], b0 + 2)

        _, slots = self._call_tool_json("nexus_list_slots", {})
        parent_id = slots[-2]["id"]
        child_id = slots[-1]["id"]

        err_rp, res_rp = self._call_tool_json(
            "nexus_reparent_slot", {"child_id": child_id, "parent_id": parent_id}
        )
        self.assertFalse(err_rp, res_rp)
        self.assertTrue(res_rp["ok"])

        _, slots2 = self._call_tool_json("nexus_list_slots", {})
        by_id = {s["id"]: s for s in slots2}
        self.assertEqual(by_id[child_id]["parent"], parent_id)

        # Cycle reparent must fail cleanly with isError=True
        err_cyc, res_cyc = self._call_tool_json(
            "nexus_reparent_slot", {"child_id": parent_id, "parent_id": child_id}
        )
        self.assertTrue(err_cyc)
        self.assertFalse(res_cyc["ok"])

        # Missing child_id must fail cleanly
        _, err_miss, _ = self._call_tool("nexus_reparent_slot", {})
        self.assertTrue(err_miss)

    def test_05_legacy_time_of_day_and_gbc(self):
        err_n, res_n = self._call_tool_json("nexus_set_time_of_day", {"time": "night"})
        self.assertFalse(err_n, res_n)
        self.assertEqual(self.drv.state()["tod"], 2)

        err_d, res_d = self._call_tool_json("nexus_set_time_of_day", {"time": "noon"})
        self.assertFalse(err_d, res_d)
        self.assertEqual(self.drv.state()["tod"], 1)

        _, err_miss_tod, _ = self._call_tool("nexus_set_time_of_day", {})
        self.assertTrue(err_miss_tod)

        gbc_hex = build_minimal_gbc1_answer42_hex()
        err_g, res_g = self._call_tool_json(
            "nexus_run_gbc", {"gbc_hex": gbc_hex, "export_sym": "answer", "fuel": 5000}
        )
        self.assertFalse(err_g, res_g)
        self.assertEqual(res_g["status"], "OK")
        self.assertEqual(res_g["value"], 42)
        self.assertGreater(res_g["fuel_used"], 0)

        # Missing params for nexus_run_gbc
        _, err_g_miss, _ = self._call_tool("nexus_run_gbc", {"gbc_hex": gbc_hex})
        self.assertTrue(err_g_miss)

        # Load GBC onto a slot
        _, slots = self._call_tool_json("nexus_list_slots", {})
        target_sid = slots[-1]["id"]
        err_l, res_l = self._call_tool_json(
            "nexus_load_gbc_slot", {"slot_id": target_sid, "bytecode_hex": gbc_hex}
        )
        self.assertFalse(err_l, res_l)
        self.assertTrue(res_l["ok"])

        # And evaluate the loaded GBC export directly via nexus_eval_script_fn!
        err_ev, res_ev = self._call_tool_json(
            "nexus_eval_script_fn", {"slot_id": target_sid, "fn_name": "answer"}
        )
        self.assertFalse(err_ev, res_ev)
        self.assertEqual(res_ev["status"], "OK")
        self.assertEqual(res_ev["value"], 42)

    # =========================================================================
    # 3. nexus_get_component & nexus_set_component_field
    # =========================================================================

    def test_06_get_component_all_and_single_column(self):
        # Spawn a fresh prop so it exists in both `Slots` and `DynamicBody`
        err_sp, _ = self._call_tool_json("nexus_spawn_prop", {"shape": 0, "x": 4.0, "y": 3.0, "z": -2.0})
        self.assertFalse(err_sp)
        self.drv.step(1)
        _, slots = self._call_tool_json("nexus_list_slots", {})
        sid = slots[-1]["id"]

        # Read ALL columns of `Slots` row
        err, comp = self._call_tool_json("nexus_get_component", {"table": "Slots", "slot_id": sid})
        self.assertFalse(err, comp)
        self.assertTrue(comp["ok"])
        self.assertEqual(comp["table"], "Slots")
        self.assertEqual(comp["table_policy"], "Standard")
        self.assertEqual(comp["ref_id"], sid)
        self.assertIn("clock", comp["row_stamp"])
        self.assertEqual(len(comp["columns"]), 3)
        col_by_name = {c["name"]: c for c in comp["columns"]}
        self.assertEqual(col_by_name["name"]["type"], "string")
        self.assertEqual(col_by_name["name"]["policy"], "CrdtLww")
        self.assertIn("clock", col_by_name["name"]["stamp"])
        self.assertIn("peer_tag", col_by_name["name"]["stamp"])
        self.assertIsInstance(col_by_name["active"]["value"], bool)

        # Read single column by name and by index
        err_c1, col1 = self._call_tool_json(
            "nexus_get_component", {"table": "Slots", "ref_id": sid, "col": "active"}
        )
        self.assertFalse(err_c1, col1)
        self.assertEqual(col1["col"], "active")
        self.assertEqual(col1["type"], "bool")
        self.assertEqual(col1["policy"], "CrdtLww")
        self.assertIsInstance(col1["value"], bool)

        err_c0, col0 = self._call_tool_json(
            "nexus_get_component", {"table": "Slots", "ref_id": sid, "col": 0}
        )
        self.assertFalse(err_c0, col0)
        self.assertEqual(col0["col"], "name")
        self.assertEqual(col0["col_index"], 0)

        # Read `DynamicBody` via `slot_id` (verifies automatic slot -> prop_id lookup!)
        err_db, body = self._call_tool_json(
            "nexus_get_component", {"table": "DynamicBody", "slot_id": sid}
        )
        self.assertFalse(err_db, body)
        self.assertEqual(body["table"], "DynamicBody")
        self.assertEqual(body["table_policy"], "Predicted")
        bcols = {c["name"]: c for c in body["columns"]}
        self.assertEqual(bcols["pos"]["type"], "vec3")
        self.assertEqual(len(bcols["pos"]["value"]), 3)
        self.assertEqual(bcols["vel"]["policy"], "Volatile")

    def test_07_get_component_error_cases(self):
        # Unknown table
        err, res = self._call_tool_json("nexus_get_component", {"table": "NoSuchTable", "ref_id": 1})
        self.assertTrue(err)
        self.assertIn("unknown table", res["error"])

        # Missing table param
        _, err_mt, _ = self._call_tool("nexus_get_component", {"ref_id": 1})
        self.assertTrue(err_mt)

        # Missing ref_id / slot_id
        err_mr, res_mr = self._call_tool_json("nexus_get_component", {"table": "Slots"})
        self.assertTrue(err_mr)
        self.assertIn("missing", res_mr["error"])

        # Nonexistent row
        err_nr, res_nr = self._call_tool_json(
            "nexus_get_component", {"table": "Slots", "ref_id": 99999999}
        )
        self.assertTrue(err_nr)
        self.assertIn("row not found", res_nr["error"])

        # Unknown column on existing row
        _, slots = self._call_tool_json("nexus_list_slots", {})
        sid = slots[-1]["id"]
        err_uc, res_uc = self._call_tool_json(
            "nexus_get_component", {"table": "Slots", "ref_id": sid, "col": "does_not_exist"}
        )
        self.assertTrue(err_uc)
        self.assertIn("unknown column", res_uc["error"])

    def test_08_set_component_field_all_types_merkle_and_scene_mirror(self):
        err_sp, _ = self._call_tool_json("nexus_spawn_prop", {"shape": 0, "x": 0.0, "y": 3.0, "z": 3.0})
        self.assertFalse(err_sp)
        self.drv.step(1)
        _, slots = self._call_tool_json("nexus_list_slots", {})
        sid = slots[-1]["id"]

        _, stats_before = self._call_tool_json("nexus_db_stats", {})
        merkle_before = stats_before["merkle"]

        # 1. String mutation on `Slots.name` -> Merkle changes + mirrored to `nexus_list_slots`
        err_nm, res_nm = self._call_tool_json(
            "nexus_set_component_field",
            {"table": "Slots", "ref_id": sid, "col": "name", "value": "McpRenamedCube"},
        )
        self.assertFalse(err_nm, res_nm)
        self.assertTrue(res_nm["ok"])
        self.assertTrue(res_nm["mirrored"])
        self.assertEqual(res_nm["value"], "McpRenamedCube")
        self.assertGreater(res_nm["stamp"]["clock"], 1)
        self.assertNotEqual(res_nm["merkle"], merkle_before)

        _, slots_after = self._call_tool_json("nexus_list_slots", {})
        by_id = {s["id"]: s for s in slots_after}
        self.assertEqual(by_id[sid]["name"], "McpRenamedCube")

        # 2. Bool mutation on `Slots.active`
        err_act, res_act = self._call_tool_json(
            "nexus_set_component_field",
            {"table": "Slots", "ref_id": sid, "col": "active", "value": False},
        )
        self.assertFalse(err_act, res_act)
        self.assertTrue(res_act["mirrored"])
        self.assertFalse(res_act["value"])
        _, rd_act = self._call_tool_json(
            "nexus_get_component", {"table": "Slots", "ref_id": sid, "col": "active"}
        )
        self.assertFalse(rd_act["value"])
        # Restore active = true
        self._call_tool_json(
            "nexus_set_component_field",
            {"table": "Slots", "ref_id": sid, "col": "active", "value": True},
        )

        # 3. Vec3 mutation on `DynamicBody.pos` (array form AND object form)
        err_pos, res_pos = self._call_tool_json(
            "nexus_set_component_field",
            {"table": "DynamicBody", "slot_id": sid, "col": "pos", "value": [7.5, 4.25, -3.5]},
        )
        self.assertFalse(err_pos, res_pos)
        self.assertTrue(res_pos["mirrored"])
        _, rd_pos = self._call_tool_json(
            "nexus_get_component", {"table": "DynamicBody", "slot_id": sid, "col": "pos"}
        )
        self.assertAlmostEqual(rd_pos["value"][0], 7.5, places=2)
        self.assertAlmostEqual(rd_pos["value"][1], 4.25, places=2)
        self.assertAlmostEqual(rd_pos["value"][2], -3.5, places=2)

        # Vec3 object form `{x, y, z}`
        err_pos2, res_pos2 = self._call_tool_json(
            "nexus_set_component_field",
            {
                "table": "DynamicBody",
                "slot_id": sid,
                "col": "pos",
                "value": {"x": -1.25, "y": 5.0, "z": 2.75},
            },
        )
        self.assertFalse(err_pos2, res_pos2)
        self.assertAlmostEqual(res_pos2["value"][0], -1.25, places=2)

        # 4. f32 mutation on `PointLight.intensity` with upsert=True
        err_f32, res_f32 = self._call_tool_json(
            "nexus_set_component_field",
            {
                "table": "PointLight",
                "ref_id": sid,
                "col": "intensity",
                "value": 4.75,
                "upsert": True,
            },
        )
        self.assertFalse(err_f32, res_f32)
        self.assertTrue(res_f32["mirrored"])
        self.assertAlmostEqual(res_f32["value"], 4.75, places=2)
        _, rd_f32 = self._call_tool_json(
            "nexus_get_component", {"table": "PointLight", "ref_id": sid, "col": "intensity"}
        )
        self.assertAlmostEqual(rd_f32["value"], 4.75, places=2)

        # 5. i64 mutation on `ScriptTiles.column` with upsert=True
        err_i64, res_i64 = self._call_tool_json(
            "nexus_set_component_field",
            {
                "table": "ScriptTiles",
                "ref_id": 77701,
                "col": "column",
                "value": 3,
                "upsert": True,
            },
        )
        self.assertFalse(err_i64, res_i64)
        self.assertEqual(res_i64["value"], 3)
        _, rd_i64 = self._call_tool_json(
            "nexus_get_component", {"table": "ScriptTiles", "ref_id": 77701, "col": "column"}
        )
        self.assertEqual(rd_i64["value"], 3)

    def test_09_set_component_field_error_cases(self):
        # Unknown table
        err1, res1 = self._call_tool_json(
            "nexus_set_component_field",
            {"table": "BogusTable", "ref_id": 1, "col": "x", "value": 1},
        )
        self.assertTrue(err1)
        self.assertIn("unknown table", res1["error"])

        # Missing value
        _, err2, _ = self._call_tool(
            "nexus_set_component_field", {"table": "Slots", "ref_id": 1, "col": "name"}
        )
        self.assertTrue(err2)

        # Type mismatch (passing string for bool column)
        _, slots = self._call_tool_json("nexus_list_slots", {})
        sid = slots[-1]["id"]
        err3, res3 = self._call_tool_json(
            "nexus_set_component_field",
            {"table": "Slots", "ref_id": sid, "col": "active", "value": "not_a_bool"},
        )
        self.assertTrue(err3)
        self.assertIn("boolean", res3["error"])

        # Nonexistent row without upsert
        err4, res4 = self._call_tool_json(
            "nexus_set_component_field",
            {"table": "Slots", "ref_id": 88888888, "col": "name", "value": "Ghost"},
        )
        self.assertTrue(err4)
        self.assertIn("row not found", res4["error"])

    # =========================================================================
    # 4. nexus_compile_shader (Valid Source, Presets & Exact Diagnostics)
    # =========================================================================

    def test_10_compile_shader_source_preset_and_error_diagnostics(self):
        _, slots = self._call_tool_json("nexus_list_slots", {})
        sid = slots[-1]["id"]

        # Valid custom Glorious `#[gpu]` shader
        valid_src = (
            "#[gpu]\n"
            "let wave = 0.5 + 0.5 * sin(uv.x * 12.0 + time * 3.0);\n"
            "color = vec3(wave, 0.4, 1.0 - wave);\n"
            "emissive = vec3(0.2, 0.8, 1.0) * wave;\n"
            "alpha = 0.85;\n"
        )
        err, res = self._call_tool_json(
            "nexus_compile_shader", {"slot_id": sid, "source": valid_src}
        )
        self.assertFalse(err, res)
        self.assertTrue(res["ok"])
        self.assertEqual(res["slot_id"], sid)
        self.assertGreaterEqual(res["material_id"], 0)
        self.assertTrue(res["uses_time"])
        self.assertTrue(res["has_emissive"])
        self.assertTrue(res["has_alpha"])
        self.assertGreater(len(res["wgsl_body"]), 20)
        self.assertGreater(len(res["glsl_body"]), 20)

        # Valid preset by canonical name and snake_case alias
        err_p1, res_p1 = self._call_tool_json(
            "nexus_compile_shader", {"slot_id": sid, "preset": "PortalVortex"}
        )
        self.assertFalse(err_p1, res_p1)
        self.assertEqual(res_p1["preset"], "PortalVortex")

        err_p2, res_p2 = self._call_tool_json(
            "nexus_compile_shader", {"slot_id": sid, "preset": "hologram_grid"}
        )
        self.assertFalse(err_p2, res_p2)
        self.assertEqual(res_p2["preset"], "HologramGrid")

        # Reject forbidden `@gpu` syntax with exact line & col!
        err_at, res_at = self._call_tool_json(
            "nexus_compile_shader",
            {"source": "@gpu\ncolor = vec3(1.0, 0.0, 0.0);\n"},
        )
        self.assertTrue(err_at)
        self.assertFalse(res_at["ok"])
        self.assertEqual(res_at["line"], 1)
        self.assertEqual(res_at["col"], 1)
        self.assertIn("@", res_at["error"])

        # Reject forbidden `unsafe` keyword on line 2 with exact line & col!
        err_un, res_un = self._call_tool_json(
            "nexus_compile_shader",
            {"source": "#[gpu]\nlet x = unsafe;\ncolor = vec3(1.0, 0.0, 0.0);\n"},
        )
        self.assertTrue(err_un)
        self.assertFalse(res_un["ok"])
        self.assertEqual(res_un["line"], 2)
        self.assertEqual(res_un["col"], 9)
        self.assertIn("unsafe", res_un["error"])

        # Reject forbidden `loop` keyword
        err_lp, res_lp = self._call_tool_json(
            "nexus_compile_shader",
            {"source": "#[gpu]\nloop { color = vec3(1.0, 0.0, 0.0); }\n"},
        )
        self.assertTrue(err_lp)
        self.assertEqual(res_lp["line"], 2)
        self.assertIn("loop", res_lp["error"])

        # Reject unknown preset & missing params
        err_up, res_up = self._call_tool_json(
            "nexus_compile_shader", {"preset": "DoesNotExistPreset"}
        )
        self.assertTrue(err_up)
        self.assertIn("unknown shader preset", res_up["error"])

        err_mp, _ = self._call_tool_json("nexus_compile_shader", {})
        self.assertTrue(err_mp)

    # =========================================================================
    # 5. Archipelago Worlds: nexus_list_worlds, nexus_create_world, nexus_switch_world
    # =========================================================================

    def test_11_list_create_and_switch_worlds(self):
        # 1. List initial worlds
        err_lw, worlds = self._call_tool_json("nexus_list_worlds", {})
        self.assertFalse(err_lw, worlds)
        self.assertTrue(worlds["ok"])
        orig_room = worlds["active_room"]
        self.assertTrue(len(orig_room) > 0)
        self.assertGreaterEqual(len(worlds["mounted_islands"]), 3)
        for isl in worlds["mounted_islands"]:
            self.assertIn("world_id", isl)
            self.assertIn("room_slug", isl)
            self.assertIn("lod", isl)
            self.assertIn("distance", isl)
            self.assertIn("active", isl)
            self.assertIsInstance(isl["active"], bool)

        # 2. Create a new world (also verifies `arguments.name` does not collide with `params.name`!)
        err_cw, created = self._call_tool_json(
            "nexus_create_world",
            {"name": "Crystal Observatory", "template": "FloatingSkyIslands"},
        )
        self.assertFalse(err_cw, created)
        self.assertTrue(created["ok"])
        self.assertEqual(created["title"], "Crystal Observatory")
        self.assertEqual(created["template"], "Floating Sky Islands")
        self.assertTrue(created["world_id"].startswith("w-"))
        self.assertEqual(created["room_slug"], created["world_id"])

        # Create a second world by integer template id
        err_cw2, created2 = self._call_tool_json(
            "nexus_create_world", {"name": "Builder Lab", "template": 2}
        )
        self.assertFalse(err_cw2, created2)
        self.assertEqual(created2["template"], "Studio Build Grid")
        self.assertNotEqual(created2["world_id"], created["world_id"])

        # Verify created worlds appear in directory & saved_worlds
        err_lw2, worlds2 = self._call_tool_json("nexus_list_worlds", {"filter": "Crystal"})
        self.assertFalse(err_lw2, worlds2)
        dir_ids = {w["worldId"] for w in worlds2["directory"]}
        saved_ids = {w["worldId"] for w in worlds2["saved_worlds"]}
        self.assertIn(created["world_id"], dir_ids)
        self.assertIn(created["world_id"], saved_ids)

        # 3. Switch active world to the created world's room_slug
        err_sw, sw = self._call_tool_json(
            "nexus_switch_world", {"room_slug": created["room_slug"]}
        )
        self.assertFalse(err_sw, sw)
        self.assertTrue(sw["ok"])
        self.assertEqual(sw["previous_room"], orig_room)
        self.assertEqual(sw["room_slug"], created["room_slug"])
        self.assertEqual(sw["active_world"], created["room_slug"])

        # Verify /health & scene summary reflect the switched room immediately
        with urllib.request.urlopen(self.base + "/health", timeout=5) as r:
            health = json.loads(r.read().decode("utf-8"))
        self.assertEqual(health["room"], created["room_slug"])

        _, summary = self._call_tool_json("nexus_get_scene_summary", {})
        self.assertEqual(summary["room_slug"], created["room_slug"])
        self.assertEqual(summary["active_world"], created["room_slug"])

        # Switch back cleanly
        err_sw_back, sw_back = self._call_tool_json(
            "nexus_switch_world", {"room_slug": orig_room}
        )
        self.assertFalse(err_sw_back, sw_back)
        self.assertEqual(sw_back["room_slug"], orig_room)

        # Error cases: missing name, unknown template, missing room_slug
        err_mn, _ = self._call_tool_json("nexus_create_world", {"template": "SanctuaryValley"})
        self.assertTrue(err_mn)

        err_bt, res_bt = self._call_tool_json(
            "nexus_create_world", {"name": "Bad", "template": "MarsVolcano"}
        )
        self.assertTrue(err_bt)
        self.assertIn("unknown world template", res_bt["error"])

        err_ms, _ = self._call_tool_json("nexus_switch_world", {})
        self.assertTrue(err_ms)

    # =========================================================================
    # 6. nexus_get_scene_summary (Live Pose, Camera, Tool, 3D UI Panels, Merkle, Avatars)
    # =========================================================================

    def test_12_get_scene_summary_live_ui_and_merkle(self):
        _, stats = self._call_tool_json("nexus_db_stats", {})
        err, summary = self._call_tool_json("nexus_get_scene_summary", {})
        self.assertFalse(err, summary)
        self.assertTrue(summary["ok"])

        # Local avatar pose & VRM name
        av = summary["local_avatar"]
        self.assertTrue(len(av["name"]) > 0)
        self.assertEqual(len(av["pos"]), 3)
        self.assertIn("yaw", av)
        self.assertIn("emote", av)

        # Camera mode & pose
        cam = summary["camera"]
        self.assertIn(cam["mode"], ("first_person", "third_person"))
        self.assertEqual(len(cam["eye"]), 3)
        self.assertEqual(len(cam["forward"]), 3)

        # Active tool
        self.assertIn("id", summary["active_tool"])
        self.assertIn("name", summary["active_tool"])

        # World counts & Merkle root consistency with nexus_db_stats
        self.assertGreaterEqual(summary["slot_count"], 2)
        self.assertGreaterEqual(summary["script_count"], 1)
        self.assertEqual(len(summary["merkle_root"]), 64)
        self.assertTrue(summary["merkle_root"].startswith(stats["merkle"]))

        # Nearby avatars list (bot is enabled by default)
        self.assertIsInstance(summary["nearby_avatars"], list)
        self.assertGreaterEqual(len(summary["nearby_avatars"]), 1)
        self.assertEqual(summary["nearby_avatars"][0]["kind"], "bot")

        # Open 3D Worldspace Dash via Tab and verify summary reflects it live!
        self.drv.key("tab")
        self.drv.step(3)
        _, summary_dash = self._call_tool_json("nexus_get_scene_summary", {})
        self.assertTrue(summary_dash["ui_panels"]["dash_open"])
        self.assertGreaterEqual(summary_dash["ui_panels"]["active_panel_count"], 1)

        self.drv.key("escape")
        self.drv.step(2)
        _, summary_closed = self._call_tool_json("nexus_get_scene_summary", {})
        self.assertFalse(summary_closed["ui_panels"]["dash_open"])

    # =========================================================================
    # 7. nexus_eval_script_fn & nexus_script_console
    # =========================================================================

    def test_13_eval_script_fn_and_script_console(self):
        # Spawn a fresh prop slot and attach a live multi-function script
        err_sp, _ = self._call_tool_json("nexus_spawn_prop", {"shape": 0, "x": 0.0, "y": 2.5, "z": -3.0})
        self.assertFalse(err_sp)
        self.drv.step(1)
        _, slots = self._call_tool_json("nexus_list_slots", {})
        sid = slots[-1]["id"]

        script_src = (
            "let mut counter: i64 = 10;\n"
            "fn add_nums(a: i64, b: i64) -> i64 {\n"
            "    counter = counter + a + b;\n"
            "    log(\"mcp_eval_add_called\");\n"
            "    return a + b;\n"
            "}\n"
            "fn scale_half(x: f32) -> f32 {\n"
            "    return x * 2.5;\n"
            "}\n"
            "fn on_start() {\n"
            "    log(\"mcp_eval_start_log\");\n"
            "    set_ui_text(\"EvalReady\");\n"
            "}\n"
            "fn spin_forever() {\n"
            "    let mut i: i64 = 0;\n"
            "    while i < 100000 {\n"
            "        i = i + 1;\n"
            "    }\n"
            "}\n"
        )
        err_set, res_set = self._call_tool_json(
            "nexus_set_script", {"slot_id": sid, "source": script_src}
        )
        self.assertFalse(err_set, res_set)
        self.assertTrue(res_set["ok"])

        # 1. Invoke i64-returning function with arguments
        err_add, res_add = self._call_tool_json(
            "nexus_eval_script_fn",
            {"slot_id": sid, "fn_name": "add_nums", "args": [19, 23]},
        )
        self.assertFalse(err_add, res_add)
        self.assertTrue(res_add["ok"])
        self.assertEqual(res_add["status"], "OK")
        self.assertEqual(res_add["ret_type"], "i64")
        self.assertEqual(res_add["value"], 42)
        self.assertGreater(res_add["fuel_used"], 0)
        self.assertIn("mcp_eval_add_called", res_add["console"])

        # 2. Invoke f32-returning function with float argument
        err_f, res_f = self._call_tool_json(
            "nexus_eval_script_fn",
            {"slot_id": sid, "fn_name": "scale_half", "args": [4.0]},
        )
        self.assertFalse(err_f, res_f)
        self.assertEqual(res_f["ret_type"], "f32")
        self.assertAlmostEqual(res_f["value"], 10.0, places=2)

        # 3. Invoke void hook emitting console log + UI text command
        err_st, res_st = self._call_tool_json(
            "nexus_eval_script_fn", {"slot_id": sid, "fn_name": "on_start"}
        )
        self.assertFalse(err_st, res_st)
        self.assertEqual(res_st["ret_type"], "void")
        self.assertIsNone(res_st["value"])
        self.assertGreaterEqual(res_st["commands_emitted"], 1)
        self.assertIn("mcp_eval_start_log", res_st["console"])

        # 4. Inspect active scripts & console logs via `nexus_script_console`
        err_con, con = self._call_tool_json("nexus_script_console", {"slot_id": sid, "limit": 20})
        self.assertFalse(err_con, con)
        self.assertTrue(con["ok"])
        self.assertGreaterEqual(con["script_count"], 1)
        scripts_by_sid = {s["slot_id"]: s for s in con["scripts"]}
        self.assertIn(sid, scripts_by_sid)
        self.assertIn("add_nums", scripts_by_sid[sid]["functions"])
        self.assertIn("on_start", scripts_by_sid[sid]["functions"])
        log_texts = [ln["text"] for ln in con["console"]]
        self.assertIn("mcp_eval_add_called", log_texts)
        self.assertIn("mcp_eval_start_log", log_texts)

        # 5. Clear console via `clear: true` and verify empty
        err_clr, _ = self._call_tool_json("nexus_script_console", {"clear": True})
        self.assertFalse(err_clr)
        _, con_after = self._call_tool_json("nexus_script_console", {})
        self.assertEqual(len(con_after["console"]), 0)

        # 6. Error cases: fuel exhaustion, unknown function, unknown slot, missing fn_name
        err_fuel, res_fuel = self._call_tool_json(
            "nexus_eval_script_fn",
            {"slot_id": sid, "fn_name": "spin_forever", "fuel": 32},
        )
        self.assertTrue(err_fuel)
        self.assertEqual(res_fuel["status"], "FUEL_EXHAUSTED")

        err_nf, res_nf = self._call_tool_json(
            "nexus_eval_script_fn", {"slot_id": sid, "fn_name": "no_such_fn"}
        )
        self.assertTrue(err_nf)
        self.assertIn("function not found", res_nf["error"])

        err_ns, _ = self._call_tool_json(
            "nexus_eval_script_fn", {"slot_id": 99999999, "fn_name": "on_start"}
        )
        self.assertTrue(err_ns)

        err_mf, _ = self._call_tool_json("nexus_eval_script_fn", {"slot_id": sid})
        self.assertTrue(err_mf)


if __name__ == "__main__":
    unittest.main(verbosity=2)
