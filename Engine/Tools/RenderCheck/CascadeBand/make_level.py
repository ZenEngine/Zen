#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""受光面のスライス(r.Shadow.Meshlet.Occlusion.ReceiverSlices)の RenderCheck 用レベル PL_ShadowCascadeBand を作って cook する
(Docs/Design/ShadowReceiverReprojectionGpuFit.md §9・Docs/Design/RenderCheck.md §6e)。

  Engine\\Thirdparty\\uv\\uv.exe run --script Engine/Tools/RenderCheck/CascadeBand/make_level.py [--skip-cook] [--cook-tools-config debug|profile] [--zen-dll <zen.dll>]

zen.dll は既定で ZenEditor.CLI の bin の新しい方。**古い CLI で cook すると、共有の平面メッシュのマテリアル(SR_Grey)を古い形式で書き直し、
ランタイムが decode できなくなる**(PL_ShadowReceivers も巻き込む)。CLI の bin が他のプロセスにロックされていて作り直せないときは、別の出力先に
ビルドして --zen-dll で渡す(例: dotnet build <ZenEditor.CLI.csproj> -p:BaseOutputPath=<リポジトリ>/Engine/Intermediate/EditorAltBin/。
cook ツールを探すため Engine の下に置く)。

狙い: **カスケードの境目の帯(スライス末尾 20%)だけに影を落とすキャスター**を作る。帯の画素はディザで次のカスケード k + 1 を引くので、
受光面を k + 1 に印さないと、そのキャスターは k + 1 で落ち、帯の影が欠ける(k + 1 を外した実装 = ReceiverSlices 2 の負例が作れる)。
- 受光面の判定は粗い(受光面の HZB = 影の解像度の 1/8 + 受光面の広げ ReceiverReachTexels)ので、帯が狭いとキャスターの足跡が次のスライスの受光面に
  掛かって残り、負例が効かない(最初の版 = 地面 120m・影 1.6m おきでは帯の幅 1〜2m で、k だけにしても画は同じだった)。
- そこで影の距離を延ばして(太陽のライトの _shadowDistance 300。既定 60m では帯が 1〜3m で負例が効かなかった)SDSM の分割を広げ、
  地面を 1km まで伸ばし、影の列を 6〜280m に幾何級数(1.12 倍おき)で並べる(2026-11-03 実測: k だけにすると 67 画素・最大差 48 が欠ける)。
  分割距離は SDSM(見えている深度)で決まり先に決め打ちできないので、列を細かく並べて、どれかが帯の中ほどに落ちるようにする。

作るもの(Samples/Sandbox。アセットは git 管理外なので、検証機ごとにこのスクリプトで作る):
  - 平面メッシュは PL_ShadowReceivers と同じ /Game/AnalyticTest/ShadowReceivers/SR_Plane(無ければ ../ShadowReceivers/make_level.py の手順で取り込む)
  - /Game/AnalyticTest/PL_ShadowCascadeBand  太陽(高度 45°・光は -Z へ進む)+ SkyAtmosphere + 地面(不透明・x ∈ [-20, 20]・z ∈ [-1000, 12])+
      BandRow_ii(横長の板 × 35・高さ 40 = 画面の上の外。影は視点から 6 × 1.12^i m 先の地面。幅 = max(1, 0.05 × 距離)・奥行き = max(0.3, 0.012 × 距離))
    海は置かない(海があると撮影が 2 状態に割れる = MeshletCookQuality.md §78.5)。
  - cook(--runtime --closure)= Zen-Entry --level が読む Intermediate/Cooked
カメラ(シナリオ側): camera.set 0 4 12 0 -25 60(-Z を 25° 見下ろす。画面の上端は水平より 5° 上 = 高さ 40 のキャスターは 400m より先でないと映らない)。

既に同名のアセットがあれば作り直さず、値の設定だけをやり直す(何度走らせても同じ結果)。
環境のパスは書かない: リポジトリルートはこのファイルの位置から。
"""
from __future__ import annotations

import argparse
import importlib.util
import math
import os
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
LEVEL_NAME = "PL_ShadowCascadeBand"
CAMERA_Z = 12.0           # シナリオのカメラの z(影の距離の基準)
CASTER_HEIGHT = 40.0      # 太陽高度 45° = 影は -Z へ 40m ずれる
ROW_COUNT = 35
ROW_FIRST_DISTANCE = 6.0  # 影の列の視点からの距離 = 6 × 1.12^i
ROW_RATIO = 1.12
SHADOW_DISTANCE = 300.0   # 近景の影の距離(m)。帯を広げる(既定 60m では帯が 1〜3m で負例が効かない)


def load_receivers_module():
    """PL_ShadowReceivers の生成スクリプトの道具(zen 呼び出し・平面メッシュの取り込み・配置)を使う(同じ平面メッシュを共有する)。"""
    path = HERE.parent / "ShadowReceivers" / "make_level.py"
    spec = importlib.util.spec_from_file_location("shadow_receivers_make_level", path)
    if spec is None or spec.loader is None:
        sys.exit(f"読めません: {path}")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--skip-cook", action="store_true", help="アセットだけ作り、cook は行わない")
    ap.add_argument("--cook-tools-config", choices=("debug", "profile"),
                    help="cook ツールの構成。省略 = プロジェクト設定(既定 profile)")
    ap.add_argument("--zen-dll", type=Path, help="使う zen.dll(省略 = ZenEditor.CLI の bin の新しい方)")
    args = ap.parse_args()
    sr = load_receivers_module()
    if args.zen_dll is not None:
        if not args.zen_dll.is_file():
            sys.exit(f"zen.dll がありません: {args.zen_dll}")
        sr.zen_dll = lambda: args.zen_dll
    if args.cook_tools_config:
        sr.GLOBAL_ARGS.extend(["--cook-tools-config", args.cook_tools_config])

    mesh_file = sr.find_mesh_asset()
    if mesh_file is None:
        gltf = ROOT / "Samples" / "Sandbox" / "Saved" / "ShadowReceivers" / f"{sr.PLANE_NAME}.gltf"
        sr.write_plane_gltf(gltf)
        (sr.ASSET_ROOT / "AnalyticTest" / "ShadowReceivers").mkdir(parents=True, exist_ok=True)
        sr.zen("assets", "import", sr.MESH_FOLDER, str(gltf))
        mesh_file = sr.find_mesh_asset()
        if mesh_file is None:
            sys.exit(f"取り込みの後に {sr.PLANE_NAME} の StaticMesh が見つかりません({sr.MESH_FOLDER} の下)")
        print(f"imported: {mesh_file}")
    mesh_guid = sr.asset_guid(mesh_file)

    sr.ensure_level(LEVEL_NAME)
    level = f"{sr.FOLDER}/{LEVEL_NAME}"

    half = math.radians(-sr.SUN_ELEVATION_DEG) * 0.5
    sun = sr.entity_id(level, "Sun", ["TransformComponent", "DirectionalLightComponent"])
    sr.level_set(level, sun, "TransformComponent", {"_rotation": {"_x": math.sin(half), "_y": 0.0, "_z": 0.0, "_w": math.cos(half)}})
    sr.level_set(level, sun, "DirectionalLightComponent", {"_intensity": 100000.0, "_castShadows": True, "_shadowDistance": SHADOW_DISTANCE})
    sky = sr.entity_id(level, "Sky", ["TransformComponent", "SkyAtmosphereComponent"])
    sr.level_set(level, sky, "SkyAtmosphereComponent", {"_useDirectionalLightAsSun": True, "_renderSunDisk": True})

    sr.place_plane(level, "Ground", mesh_guid, (0.0, 0.0, -494.0), (40.0, 1.0, 1012.0))
    for i in range(ROW_COUNT):
        # 影の列の中心 = 視点から distance 先(z = CAMERA_Z − distance)。キャスターはそこから光の向きに 40m 戻した高さ 40 の位置。
        # 板の大きさは距離に比例(遠くても数画素の影になる)。足跡(クラスタの球)は幅の半分 = 帯の幅より十分小さい。
        distance = ROW_FIRST_DISTANCE * ROW_RATIO ** i
        width = max(1.0, 0.05 * distance)
        depth = max(0.3, 0.012 * distance)
        z = CAMERA_Z - distance + CASTER_HEIGHT
        sr.place_plane(level, f"BandRow_{i:02d}", mesh_guid, (0.0, CASTER_HEIGHT, z), (width, 1.0, depth))

    if not args.skip_cook:
        r = sr.zen("cook", f"{sr.FOLDER}/{LEVEL_NAME}.znasset", "--runtime", "--closure", timeout=3600)
        print(f"cooked: {r.get('OutputFile') or r.get('outputFile')}")
    print("done")


if __name__ == "__main__":
    os.chdir(ROOT)
    main()
