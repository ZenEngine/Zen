# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""compare_memory の単体テスト。小さな memreport・ダンプ・資産のヘッダを一時ディレクトリに作って確かめる。

    Engine\\Thirdparty\\uv\\uv.exe run --script Engine/Tools/UeSceneExport/test_compare_memory.py
"""
import contextlib
import io
import json
import os
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import compare_memory  # noqa: E402

MB = 1024 * 1024
TILE = 64 * 1024

# 実在の 1 組(Samples/Sandbox の資産。C++ の Guid::ToString がダンプに書く表記 ↔ .znasset のヘッダの下位・上位)。
REAL_LOW = 0x46451AB61912F430
REAL_HIGH = 0xA6ECFDA68F6764BB
REAL_ID = "a6ecfda6-8f67-64bb-4645-1ab61912f430"


def texture_line(name, cur, cur_kb, max_size=None, max_kb=None, streaming="YES", usage=3, fmt="PF_BC5", group="TEXTUREGROUP_World"):
    max_size = max_size or cur
    max_kb = max_kb or cur_kb
    return (f"{max_size}x{max_size} ({max_kb} KB, 0), {cur}x{cur} ({cur_kb} KB), {fmt}, {group}, {name}, "
            f"{streaming}, NO, NO, {usage}, 13, NO")


def make_memreport(textures, res=(1920, 1080), scene_color=(1920, 1080), wanted_mb=None, sections=None):
    streaming_kb = sum(int(line.split("(")[2].split(" KB")[0]) for line in textures if ", YES, NO, NO, " in line)
    wanted_mb = streaming_kb / 1024 if wanted_mb is None else wanted_mb
    blocks = {
        "Mem FromReport": [
            f"      {wanted_mb:.3f}MB  -  Wanted Mips - STAT_Streaming12_WantedMips - STATGROUP_Streaming - STATCAT_Advanced",
            "       10.000MB  -  Visible Mips - STAT_Streaming06_VisibleMips - STATGROUP_Streaming - STATCAT_Advanced",
            "     1000.000MB  -  Streaming Pool - STAT_Streaming03_StreamingPool - STATGROUP_Streaming - STATCAT_Advanced",
            "     4091.230MB  -  Used Video Memory - STAT_D3DUsedVideoMemory - STATGROUP_D3DMemory - STATCAT_Advanced",
            "     5840.862MB  -  Total Video Memory (Budget) - STAT_D3DTotalVideoMemory - STATGROUP_D3DMemory - STATCAT_Advanced",
            "        0.000MB  -  RayTracing Acceleration Structure Memory - STAT_RTAccelerationStructureMemory - STATGROUP_RHI - STATCAT_Advanced",
        ],
        "r.DumpRenderTargetPoolMemory": [
            "Pooled Render Targets:",
            "  512.000MB 16384x4096    [  2]  1mip(s) Shadow.Virtual.PhysicalPagePool (R32_UINT) Unused frames: 0",
            f"  10.438MB {scene_color[0]}x {scene_color[1]}           1mip(s) SceneColor (FloatRGBA) Unused frames: 0",
        ],
        "ListTextures": ["Listing all textures.", "MaxAllowedSize: Width x Height (Size in KB, Authored Bias), ...", *textures,
                         "Total PF_BC5 size: InMem= 1.00 MB  OnDisk= 2.00 MB "],
    }
    lines = ["Changelist: 1", "Config: Development", "Device Name: WindowsEditor",
             f"CommandLine Options: /Game/Map -game -windowed -ResX={res[0]} -ResY={res[1]}",
             "Time Since Boot: 30.55 Seconds", "Local PlayerController: PC_0 View Location: X=1.0 Y=2.0 Z=3.0", ""]
    for name in sections if sections is not None else list(blocks):
        lines += [f'MemReport: Begin command "{name}"', *blocks[name], f'MemReport: End command "{name}"', ""]
    return "\r\n".join(lines)


def zen_texture(asset_id, resident_tiles, full_tiles=342, target_tiles=None, wanted_tiles=None, size=4096, resident_mip=0, required=None, name="Texture"):
    texture = {"name": name, "assetId": asset_id, "width": size, "height": size, "mips": 13, "format": "Bc5",
               "fullBytes": full_tiles * TILE, "residentBytes": resident_tiles * TILE, "residentMip": resident_mip, "tailMip": 5,
               "demanded": True, "wantedMip": resident_mip,
               "wantedBytes": (resident_tiles if wanted_tiles is None else wanted_tiles) * TILE,
               "targetMip": resident_mip, "targetBytes": (resident_tiles if target_tiles is None else target_tiles) * TILE}
    if required is not None:
        texture["requiredMip"] = required
    return texture


def make_dump(textures, view=(1920, 1080, 1920, 1080), version=2, streaming_extra=None):
    streaming = {"residentBytes": sum(t["residentBytes"] for t in textures), "tileHeapBytes": 512 * MB, "enabled": True,
                 "poolLimitBytes": 0, "forceTopMip": -1, "unsettledTextures": 0, "pendingTails": 0, "inFlightMips": 0, "textures": textures}
    streaming.update(streaming_extra or {})
    views = [] if view is None else [{"width": view[0], "height": view[1], "outputWidth": view[2], "outputHeight": view[3],
                                      "cameraX": 1.0, "cameraY": 2.0, "cameraZ": 3.0, "projectionScaleY": 1.5, "orthographic": False}]
    return {"format": "zen.gpu-memory", "version": version, "capturedAt": "2026-11-28T00:00:00", "frameIndex": 300, "backend": "d3d12",
            "capture": {"views": views, "changedCVars": [{"name": "r.AA", "value": "0", "setBy": "console"}], "cvarWritesDeferred": False},
            "os": {"budgetBytes": 7250 * MB, "usageBytes": 3145 * MB},
            "categories": [{"id": "accelStruct", "label": "as", "allocatedBytes": 0, "count": 0}],
            "blocks": {"tileHeapBytes": 512 * MB}, "streaming": streaming}


def write_asset(root, relative_path, low, high, magic=b"ZNAS"):
    path = os.path.join(root, relative_path)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as file:
        file.write(magic + b"\x02\x00\x00\x00" + b"\x00" * 8 + struct.pack("<QQ", low, high) + b"\x00" * 64)


class GuidAndKeys(unittest.TestCase):
    def test_guid_notation_matches_the_runtime_for_a_real_asset(self):
        self.assertEqual(compare_memory.format_guid(REAL_LOW, REAL_HIGH), REAL_ID)

    def test_scan_reads_low_then_high_from_the_header(self):
        with tempfile.TemporaryDirectory() as root:
            write_asset(root, "Venice/a.znasset", REAL_LOW, REAL_HIGH)
            write_asset(root, "Venice/not_an_asset.znasset", 1, 2, magic=b"XXXX")
            with open(os.path.join(root, "Venice", "readme.txt"), "w", encoding="utf-8") as file:
                file.write("x")
            self.assertEqual(compare_memory.scan_assets(root), {REAL_ID: ["Venice/a.znasset"]})

    def test_scan_fails_when_nothing_is_there(self):
        with tempfile.TemporaryDirectory() as root:
            with self.assertRaises(compare_memory.InputError):
                compare_memory.scan_assets(root)
            with self.assertRaises(compare_memory.InputError):
                compare_memory.scan_assets(os.path.join(root, "missing"))

    def test_keys(self):
        self.assertEqual(compare_memory.ue_package_key("/Game/Venice/Environment/Arcade_01/t_Arcade_01_01_n.t_Arcade_01_01_n"),
                         "Venice_Environment_Arcade_01_t_Arcade_01_01_n")
        self.assertEqual(compare_memory.ue_leaf_name("/Game/Venice/Environment/Sky_01/t_Sky_01_02_bc.t_Sky_01_02_bc"), "t_Sky_01_02_bc")
        self.assertEqual(compare_memory.zen_asset_key("VeniceAll/scene/Venice_Environment_Arcade_01_t_Arcade_01_01_n_gl.znasset"),
                         "Venice_Environment_Arcade_01_t_Arcade_01_01_n")
        self.assertEqual(compare_memory.zen_asset_key("VeniceAll/scene/Venice_Environment_Arcade_01_t_Arcade_01_01_bc.znasset"),
                         "Venice_Environment_Arcade_01_t_Arcade_01_01_bc")


class MemreportParsing(unittest.TestCase):
    def test_reads_textures_stats_render_targets_and_header(self):
        ue = compare_memory.parse_memreport(make_memreport([
            texture_line("/Game/V/t_a.t_a", 4096, 21888, usage=53),
            texture_line("/Game/V/t_b.t_b", 1024, 1368, max_size=4096, max_kb=21888, streaming="NO", fmt="PF_DXT1"),
        ], res=(1920, 1080), scene_color=(1520, 856)))
        self.assertEqual(len(ue["textures"]), 2)
        first, second = ue["textures"]
        self.assertEqual(first["bytes"], 21888 * 1024)  # KB は 1024 バイト
        self.assertEqual((first["width"], first["usageCount"], first["streaming"]), (4096, 53, True))
        self.assertEqual((second["width"], second["maxWidth"], second["maxBytes"], second["streaming"], second["format"]),
                         (1024, 4096, 21888 * 1024, False, "PF_DXT1"))
        self.assertEqual(ue["stats"]["STAT_D3DUsedVideoMemory"], 4091.230 * MB)  # MB は 1024 * 1024 バイト
        self.assertEqual(ue["outputResolution"], (1920, 1080))
        scene_color = compare_memory.find_render_target(ue, "SceneColor")
        self.assertEqual((scene_color["width"], scene_color["height"]), (1520, 856))
        self.assertEqual(ue["unparsedTextureLines"], [])

    def test_unreadable_texture_lines_are_reported_not_dropped(self):
        ue = compare_memory.parse_memreport(make_memreport([texture_line("/Game/V/t_a.t_a", 4096, 21888), "this line has a new format"]))
        self.assertEqual(ue["unparsedTextureLines"], ["this line has a new format"])

    def test_missing_sections_fail_with_their_names(self):
        with self.assertRaises(compare_memory.InputError) as raised:
            compare_memory.parse_memreport(make_memreport([texture_line("/Game/V/t_a.t_a", 64, 8)], sections=["Mem FromReport"]))
        self.assertIn("ListTextures", str(raised.exception))
        self.assertIn("r.DumpRenderTargetPoolMemory", str(raised.exception))

    def test_an_empty_texture_list_fails(self):
        with self.assertRaises(compare_memory.InputError):
            compare_memory.parse_memreport(make_memreport([]))


class DumpLoading(unittest.TestCase):
    def test_old_or_foreign_dumps_are_rejected(self):
        with self.assertRaises(compare_memory.InputError):
            compare_memory.load_zen_dump(make_dump([], version=1))
        with self.assertRaises(compare_memory.InputError):
            compare_memory.load_zen_dump({"format": "something-else", "version": 2})
        without_target = make_dump([zen_texture(REAL_ID, 10)])
        del without_target["streaming"]["textures"][0]["targetBytes"]
        with self.assertRaises(compare_memory.InputError) as raised:
            compare_memory.load_zen_dump(without_target)
        self.assertIn("targetBytes", str(raised.exception))


class Matching(unittest.TestCase):
    def setUp(self):
        self.ids = {name: compare_memory.format_guid(index + 1, 0x1000 + index) for index, name in enumerate(
            ["normal", "color", "leaf", "dupA", "dupB", "zenOnly", "noFile"])}
        self.assets = {
            self.ids["normal"]: ["VeniceAll/scene/V_Env_t_wall_n_gl.znasset"],
            self.ids["color"]: ["VeniceAll/scene/V_Env_t_wall_bc.znasset"],
            self.ids["leaf"]: ["VeniceAll/ue_textures/t_Sky_bc.znasset"],
            self.ids["dupA"]: ["Venice/scene/V_Env_t_dup.znasset"],
            self.ids["dupB"]: ["VeniceAll/scene/V_Env_t_dup.znasset"],
            self.ids["zenOnly"]: ["VeniceAll/scene/CubemapAxes.znasset"],
        }
        self.ue = compare_memory.parse_memreport(make_memreport([
            texture_line("/Game/V/Env/t_wall_n.t_wall_n", 4096, 21888),
            texture_line("/Game/V/Env/t_wall_bc.t_wall_bc", 2048, 2736, max_size=4096, max_kb=10944),
            texture_line("/Game/V/Sky/t_Sky_bc.t_Sky_bc", 2048, 32832, streaming="NO"),
            texture_line("/Game/V/Env/t_dup.t_dup", 1024, 1368),
            texture_line("/Engine/EditorResources/Icon.Icon", 64, 8, streaming="NO"),
        ]))
        self.zen_textures = [
            zen_texture(self.ids["normal"], 342),
            zen_texture(self.ids["color"], 171, full_tiles=171, target_tiles=171, wanted_tiles=11, required=0),
            zen_texture(self.ids["leaf"], 500),
            zen_texture(self.ids["dupA"], 20),
            zen_texture(self.ids["dupB"], 20),
            zen_texture(self.ids["zenOnly"], 3),
            zen_texture(self.ids["noFile"], 2),
            zen_texture("", 1, name="Procedural"),
        ]

    def test_matches_by_path_then_by_name_and_reports_everything_else(self):
        result = compare_memory.match_textures(self.ue["textures"], self.zen_textures, self.assets)
        kinds = {compare_memory.ue_leaf_name(pair["ue"]["name"]): pair["kind"] for pair in result["matched"]}
        self.assertEqual(kinds, {"t_wall_n": "パス", "t_wall_bc": "パス", "t_Sky_bc": "名前だけ"})
        self.assertEqual([entry["key"] for entry in result["ambiguous"]], ["V_Env_t_dup"])
        self.assertEqual(len(result["ambiguous"][0]["zen"]), 2)
        self.assertEqual([texture["name"] for texture in result["ueOnly"]], ["/Engine/EditorResources/Icon.Icon"])
        self.assertEqual([record["path"] for record in result["zenOnly"]], ["VeniceAll/scene/CubemapAxes.znasset"])
        self.assertEqual({record["reason"] for record in result["zenUnresolved"]}, {"資産のルートに無い", "資産の id が無い"})
        self.assertEqual(len(result["zenUnresolved"]), 2)
        # どのテクスチャも、どれか 1 つの区分に入る(黙って消えない)。
        counted = len(result["matched"]) + sum(len(e["zen"]) for e in result["ambiguous"]) + len(result["zenOnly"]) + len(result["zenUnresolved"])
        self.assertEqual(counted, len(self.zen_textures))
        counted_ue = len(result["matched"]) + sum(len(e["ue"]) for e in result["ambiguous"]) + len(result["ueOnly"])
        self.assertEqual(counted_ue, len(self.ue["textures"]))

    def test_report_totals_and_rows(self):
        report, summary = compare_memory.build_report(self.ue, compare_memory.load_zen_dump(make_dump(self.zen_textures)), self.assets, top=10)
        self.assertEqual(summary["matched"], 3)
        self.assertEqual(summary["resolvable"], 6)
        self.assertAlmostEqual(summary["matchRate"], 0.5)
        self.assertEqual(summary["ueMatchedBytes"], (21888 + 2736 + 32832) * 1024)
        self.assertEqual(summary["zenMatchedBytes"], (342 + 171 + 500) * TILE)
        self.assertEqual((summary["ueOnly"], summary["ueOnlyBytes"]), (1, 8 * 1024))
        self.assertEqual((summary["zenOnly"], summary["zenOnlyBytes"]), (1, 3 * TILE))
        self.assertEqual((summary["zenUnresolved"], summary["ambiguous"]), (2, 1))
        # 常駐要求が守っている分(目標 − 見積もり)は「追い出し待ち」に入らない。
        self.assertEqual(summary["heldBytes"], (171 - 11) * TILE)
        self.assertEqual(summary["evictPendingBytes"], 0)
        self.assertEqual(summary["loadPendingBytes"], 0)
        self.assertEqual(summary["warnings"], [])
        self.assertIsNone(summary["budgetShortfallBytes"])  # 欄の無いダンプ(古い版 2)は「無い」と出す
        self.assertIn("上限に収めるために諦めた分 | (無い)", report)
        dump = make_dump(self.zen_textures, streaming_extra={"budgetShortfallBytes": 64 * TILE, "budgetLimitedTextures": 3})
        report, summary = compare_memory.build_report(self.ue, compare_memory.load_zen_dump(dump), self.assets, top=10)
        self.assertEqual(summary["budgetShortfallBytes"], 64 * TILE)
        self.assertEqual(len(summary["warnings"]), 1)  # 上限で削られたダンプは警告する
        self.assertIn("上限に収めるために諦めた分 | 4.0 MB | プール上限に収まるよう目標を粗くした分(3 枚", report)
        self.assertIn("| t_wall_bc | 2048x2048 | 4096x4096 | 2.7 MB |", report)
        self.assertIn("mip 0", report)  # 常駐要求の欄
        self.assertIn("t_Sky_bc(名前だけ一致)", report)
        self.assertIn("V_Env_t_dup", report)
        self.assertIn("/Engine/EditorResources/Icon", report)
        self.assertIn("r.AA", report)

    def test_pending_eviction_and_load_are_separate(self):
        textures = [zen_texture(self.ids["normal"], 342, target_tiles=22, wanted_tiles=22),
                    zen_texture(self.ids["color"], 11, target_tiles=171, wanted_tiles=171)]
        _, summary = compare_memory.build_report(self.ue, compare_memory.load_zen_dump(make_dump(textures)), self.assets, top=10)
        self.assertEqual(summary["evictPendingBytes"], 320 * TILE)
        self.assertEqual(summary["loadPendingBytes"], 160 * TILE)
        self.assertEqual(summary["heldBytes"], 0)


class Conditions(unittest.TestCase):
    def conditions(self, ue_kwargs=None, dump_kwargs=None, streaming_extra=None):
        ue = compare_memory.parse_memreport(make_memreport([texture_line("/Game/V/t_a.t_a", 4096, 21888)], **(ue_kwargs or {})))
        zen = compare_memory.load_zen_dump(make_dump([zen_texture(REAL_ID, 342)], streaming_extra=streaming_extra, **(dump_kwargs or {})))
        return compare_memory.collect_conditions(ue, zen)[1]

    def test_same_conditions_have_no_warnings(self):
        self.assertEqual(self.conditions(), [])

    def test_resolution_differences_are_warned(self):
        warnings = self.conditions(ue_kwargs={"scene_color": (1520, 856)})
        self.assertEqual(len(warnings), 1)
        self.assertIn("内部解像度", warnings[0])
        warnings = self.conditions(dump_kwargs={"view": (1280, 720, 1280, 720)})
        self.assertTrue(any("出力解像度" in warning for warning in warnings))

    def test_unsettled_disabled_and_viewless_dumps_are_warned(self):
        self.assertTrue(any("収束していません" in w for w in self.conditions(streaming_extra={"unsettledTextures": 4})))
        self.assertTrue(any("無効" in w for w in self.conditions(streaming_extra={"enabled": False})))
        self.assertTrue(any("ビューがありません" in w for w in self.conditions(dump_kwargs={"view": None})))
        self.assertTrue(any("5% 以上" in w for w in self.conditions(ue_kwargs={"wanted_mb": 100.0})))
        limited = self.conditions(streaming_extra={"budgetShortfallBytes": 64 * TILE, "budgetLimitedTextures": 3})
        self.assertEqual(len(limited), 1)
        self.assertIn("4.0 MB", limited[0])
        self.assertIn("3 枚", limited[0])

    def test_pool_limit_row_distinguishes_unlimited_from_missing(self):
        ue = compare_memory.parse_memreport(make_memreport([texture_line("/Game/V/t_a.t_a", 4096, 21888)]))

        def pool_row(dump):
            rows = compare_memory.collect_conditions(ue, compare_memory.load_zen_dump(dump))[0]
            return next(row for row in rows if row[0] == "テクスチャのプール上限")[2]

        self.assertEqual(pool_row(make_dump([zen_texture(REAL_ID, 342)])), "上限なし(OS の予算にだけ従う)")
        self.assertEqual(pool_row(make_dump([zen_texture(REAL_ID, 342)], streaming_extra={"poolLimitBytes": 512 * MB})), "512.0 MB")
        without = make_dump([zen_texture(REAL_ID, 342)])
        del without["streaming"]["poolLimitBytes"]
        self.assertEqual(pool_row(without), "(ダンプに無い)")


class CommandLine(unittest.TestCase):
    def run_main(self, root, textures, min_rate=None, write_ue=True):
        ue_path = os.path.join(root, "ue.memreport")
        zen_path = os.path.join(root, "zen.json")
        out_path = os.path.join(root, "report.md")
        if write_ue:
            with open(ue_path, "w", encoding="utf-8", newline="") as file:
                file.write(make_memreport([texture_line("/Game/V/Env/t_wall_n.t_wall_n", 4096, 21888)]))
        with open(zen_path, "w", encoding="utf-8") as file:
            json.dump(make_dump(textures), file)
        argv = ["--ue", ue_path, "--zen", zen_path, "--assets-root", os.path.join(root, "Assets"), "--out", out_path]
        if min_rate is not None:
            argv += ["--min-match-rate", str(min_rate)]
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr), contextlib.redirect_stdout(io.StringIO()):
            code = compare_memory.main(argv)
        return code, stderr.getvalue(), out_path

    def test_end_to_end_and_exit_codes(self):
        with tempfile.TemporaryDirectory() as root:
            write_asset(root, "Assets/VeniceAll/scene/V_Env_t_wall_n_gl.znasset", REAL_LOW, REAL_HIGH)
            write_asset(root, "Assets/VeniceAll/scene/Other.znasset", 7, 8)
            code, _, out_path = self.run_main(root, [zen_texture(REAL_ID, 342)])
            self.assertEqual(code, 0)
            with open(out_path, encoding="utf-8") as file:
                self.assertIn("1 / 1 = 100.0%", file.read())
            # 突き合わせ率が下限未満なら失敗(資産のルート違い・鍵の規則違いを黙って通さない)。
            code, stderr, _ = self.run_main(root, [zen_texture(REAL_ID, 342), zen_texture(compare_memory.format_guid(7, 8), 5)], min_rate=0.9)
            self.assertEqual(code, 3)
            self.assertIn("突き合わせ率", stderr)
            # 入力が無ければ、何が無いかを出して失敗。
            os.remove(os.path.join(root, "ue.memreport"))
            code, stderr, _ = self.run_main(root, [zen_texture(REAL_ID, 342)], write_ue=False)
            self.assertEqual(code, 2)
            self.assertIn("--ue", stderr)


if __name__ == "__main__":
    unittest.main()
