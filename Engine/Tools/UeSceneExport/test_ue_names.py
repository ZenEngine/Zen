# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""ue_names の単体テスト(名前の規則を例で固定する)。

    Engine\\Thirdparty\\uv\\uv.exe run --script Engine/Tools/UeSceneExport/test_ue_names.py
"""
import os
import re
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ue_names  # noqa: E402


class Names(unittest.TestCase):
    def test_safe_name_flattens_the_package_path(self):
        self.assertEqual(ue_names.safe_name("/Game/Venice/Environment/Arcade_01/t_Arcade_01_01_n.t_Arcade_01_01_n"),
                         "Venice_Environment_Arcade_01_t_Arcade_01_01_n")
        self.assertEqual(ue_names.safe_name("/Game/Venice/Env/sm_X.sm_X"), "Venice_Env_sm_X")
        self.assertEqual(ue_names.safe_name("/Engine/EngineMaterials/DefaultMaterial.DefaultMaterial"), "Engine_EngineMaterials_DefaultMaterial")
        self.assertEqual(ue_names.safe_name("/Game/A-B/c d.c d"), "A_B_c_d")  # 英数字と _ 以外は _
        self.assertEqual(ue_names.safe_name("/Game/A/B"), "A_B")  # オブジェクト名の無いパッケージパス

    def test_safe_name_matches_the_exporter_source(self):
        # UE 側の書き出し(ue_export.py)は UE の Python でしか動かないので読み込めない。同じ規則であることを、ソースの式で確かめる。
        source = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "ue_export.py"), encoding="utf-8").read()
        body = source[source.index("def safe_name(asset_path):"):]
        body = body[:body.index("\n\n\n")]
        self.assertIn('p = asset_path.split(".")[0]', body)
        self.assertIn('re.sub(r"^/(Game|Engine)/", lambda m: "" if m.group(1) == "Game" else "Engine_", p)', body)
        self.assertIn('re.sub(r"[^A-Za-z0-9_]", "_", p)', body)

    def test_leaf_name(self):
        self.assertEqual(ue_names.leaf_name("/Game/Venice/Environment/Sky_01/t_Sky_01_02_bc.t_Sky_01_02_bc"), "t_Sky_01_02_bc")
        self.assertEqual(ue_names.leaf_name("/Game/A/B"), "B")

    def test_mesh_variants_round_trip(self):
        path = "/Game/Venice/Env/sm_Wall_01.sm_Wall_01"
        self.assertEqual(ue_names.mesh_variant_name(path, 0), "Venice_Env_sm_Wall_01")
        self.assertEqual(ue_names.mesh_variant_name(path, 1), "Venice_Env_sm_Wall_01__v2")
        self.assertEqual(ue_names.mesh_variant_name(path, 11), "Venice_Env_sm_Wall_01__v12")
        for index in (0, 1, 11):
            self.assertEqual(ue_names.strip_mesh_variant(ue_names.mesh_variant_name(path, index)), "Venice_Env_sm_Wall_01")
        # 接尾辞に見えるが数字でないもの・UE の名前の末尾の数字は外さない。
        self.assertEqual(ue_names.strip_mesh_variant("Venice_Env_sm_Wall__vx"), "Venice_Env_sm_Wall__vx")
        self.assertEqual(ue_names.strip_mesh_variant("Venice_Env_sm_Wall_02"), "Venice_Env_sm_Wall_02")
        # 資産名に使える文字だけ(取り込みで別名に直されない)。
        self.assertTrue(re.fullmatch(r"[A-Za-z0-9_]+", ue_names.mesh_variant_name(path, 3)))


if __name__ == "__main__":
    unittest.main()
