#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""影の受光面の再投影(r.Shadow.Meshlet.Occlusion 2)の RenderCheck 用レベル PL_ShadowReceivers を作って cook する
(Docs/Design/ShadowReceiverReprojectionGpuFit.md §7・Docs/Design/RenderCheck.md §6e)。

  Engine\\Thirdparty\\uv\\uv.exe run --script Engine/Tools/RenderCheck/ShadowReceivers/make_level.py [--skip-cook] [--cook-tools-config debug|profile]

狙い: **深度に無い受光面**(海の水面・半透明のガラス)にだけ影を落とすキャスターを置く。キャスターは画面の外(カメラの上)なので、
深度にある受光面だけで判定すると「受光面ゼロ」で消え、水面・ガラスの影が欠ける(印が効いていることの負例が作れる)。

作るもの(Samples/Sandbox。アセットは git 管理外なので、検証機ごとにこのスクリプトで作る):
  - /Game/AnalyticTest/ShadowReceivers/SR_Plane  1m 角の水平クアッド(XZ 平面・法線 +Y)。glTF を合成して取り込む
  - /Game/AnalyticTest/PL_ShadowReceivers        太陽(高度 45°・光は -Z へ進む)+ SkyAtmosphere + 海(OceanComponent・y=0)+
      WaterCaster_ij(0.6m 角の小板 4×4・高さ 9。影は海の z∈[-7.4,-3.8])/ Glass(4m 角の立てた板・(6,2,-6)。M_MatBlend = 半透明)/
      GlassCaster_ij(0.6m 角 2×2・高さ 10。影はガラスの中央と、その奥の海)/ Pier(不透明の細長い板・x=-7・z∈[-32,8]。SDSM の
      可視深度を作る = 影の外)
  - /Game/AnalyticTest/PL_ShadowReceiversFog     同じ配置 + 体積霧 + FogCaster(4m 角・(0,25,-15)。影は霧の中だけ = 見えている
      受光面には落ちない。体積霧を受光面として印さない判断の影響を測る。RenderCheck の検査には使わない)
  - cook(--runtime --closure)= Zen-Entry --level が読む Intermediate/Cooked
カメラ(シナリオ側): camera.set 0 6 12 0 -35 60(-Z を 35° 見下ろす。キャスター 2 枚はカメラより高い = 画面の上の外)。

既に同名のアセットがあれば作り直さず、値の設定だけをやり直す(何度走らせても同じ結果)。
環境のパスは書かない: リポジトリルートはこのファイルの位置から。zen は `dotnet zen.dll`(apphost の zen.exe は起動で固まることがある)。
"""
from __future__ import annotations

import argparse
import base64
import json
import math
import os
import struct
import subprocess
import sys
import uuid
from pathlib import Path

ROOT = Path(__file__).resolve().parents[4]
PROJECT = ROOT / "Samples" / "Sandbox" / "Sandbox.znproj"
ASSET_ROOT = ROOT / "Samples" / "Sandbox" / "Assets"
FOLDER = "/Game/AnalyticTest"
MESH_FOLDER = "/Game/AnalyticTest/ShadowReceivers"
LEVEL_NAME = "PL_ShadowReceivers"
FOG_LEVEL_NAME = "PL_ShadowReceiversFog"  # 同じ配置 + 体積霧 + 霧の中だけに影を落とすキャスター(Occlusion 0 / 2 の差の測定用)
PLANE_NAME = "SR_Plane"
GLASS_MATERIAL = "/Game/GltfFeatureTests/AlphaBlendModeTest/M_MatBlend"  # glTF の BLEND = 半透明(gltf-feature-tests の資産)
SUN_ELEVATION_DEG = 45.0


def zen_dll() -> Path:
    cands = [ROOT / "Engine" / "Sources" / "Editor" / "ZenEditor.CLI" / "bin" / c / "net10.0" / "zen.dll" for c in ("Debug", "Release")]
    cands = [c for c in cands if c.exists()]
    if not cands:
        sys.exit("zen.dll がありません(ZenEditor.CLI をビルドしてください)")
    return max(cands, key=lambda c: c.stat().st_mtime)


GLOBAL_ARGS: list[str] = []  # main が --cook-tools-config を足す


def zen(*args: str, timeout: int = 1800) -> dict:
    """zen --json を 1 回。ok でなければ止める(黙って続けない)。"""
    cmd = ["dotnet", str(zen_dll()), "--project", str(PROJECT), "--json", *GLOBAL_ARGS, *args]
    proc = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=timeout)
    line = next((l for l in proc.stdout.splitlines() if l.startswith("{")), None)
    if line is None:
        sys.exit(f"zen の応答が JSON ではありません: {' '.join(args)}\n{proc.stdout}\n{proc.stderr}")
    env = json.loads(line)
    if not env.get("ok"):
        sys.exit(f"zen {' '.join(args)} が失敗: {json.dumps(env.get('error'), ensure_ascii=False)}")
    for d in env.get("diagnostics") or []:
        print(f"  [diag] {d}")
    return env["result"]


def write_plane_gltf(path: Path) -> None:
    """1m 角の水平クアッド(y=0・x,z ∈ [-0.5, 0.5]・法線 +Y・反時計回り = 上から見て表)。不透明の灰色のマテリアル 1 つ。"""
    positions = [(-0.5, 0.0, -0.5), (0.5, 0.0, -0.5), (0.5, 0.0, 0.5), (-0.5, 0.0, 0.5)]
    normals = [(0.0, 1.0, 0.0)] * 4
    uvs = [(0.0, 0.0), (1.0, 0.0), (1.0, 1.0), (0.0, 1.0)]
    indices = [0, 2, 1, 0, 3, 2]  # +Y から見て反時計回り
    blob = b"".join(struct.pack("<3f", *p) for p in positions)
    blob += b"".join(struct.pack("<3f", *n) for n in normals)
    blob += b"".join(struct.pack("<2f", *t) for t in uvs)
    blob += struct.pack("<6H", *indices) + b"\0\0"
    gltf = {
        "asset": {"version": "2.0", "generator": "Zen RenderCheck ShadowReceivers"},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"name": PLANE_NAME, "mesh": 0}],
        "meshes": [{"name": PLANE_NAME, "primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2}, "indices": 3, "material": 0}]}],
        "materials": [{"name": "SR_Grey", "pbrMetallicRoughness": {"baseColorFactor": [0.6, 0.6, 0.6, 1.0], "metallicFactor": 0.0, "roughnessFactor": 0.8}}],
        "buffers": [{"byteLength": len(blob), "uri": "data:application/octet-stream;base64," + base64.b64encode(blob).decode("ascii")}],
        "bufferViews": [
            {"buffer": 0, "byteOffset": 0, "byteLength": 48, "target": 34962},
            {"buffer": 0, "byteOffset": 48, "byteLength": 48, "target": 34962},
            {"buffer": 0, "byteOffset": 96, "byteLength": 32, "target": 34962},
            {"buffer": 0, "byteOffset": 128, "byteLength": 12, "target": 34963},
        ],
        "accessors": [
            {"bufferView": 0, "componentType": 5126, "count": 4, "type": "VEC3", "min": [-0.5, 0.0, -0.5], "max": [0.5, 0.0, 0.5]},
            {"bufferView": 1, "componentType": 5126, "count": 4, "type": "VEC3"},
            {"bufferView": 2, "componentType": 5126, "count": 4, "type": "VEC2"},
            {"bufferView": 3, "componentType": 5123, "count": 6, "type": "SCALAR"},
        ],
    }
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(gltf, indent=1), encoding="utf-8")


def asset_guid(path: Path) -> str:
    """.znasset の GUID(ZNAS ヘッダの +16 に little-endian 16 バイト。level.set の参照はこの文字列形)。"""
    with path.open("rb") as f:
        head = f.read(32)
    if head[:4] != b"ZNAS":
        sys.exit(f"ZNAS ではありません: {path}")
    return str(uuid.UUID(bytes_le=head[16:32]))


def virtual_to_file(virtual: str) -> Path:
    assert virtual.startswith("/Game/")
    return ASSET_ROOT / (virtual[len("/Game/"):] + ".znasset")


def find_mesh_asset() -> Path | None:
    """取り込みが作った SR_Plane の StaticMesh(取り込みはシーンなら名前のサブフォルダを作る)を探す。無ければ None。"""
    folder = ASSET_ROOT / "AnalyticTest" / "ShadowReceivers"
    for cand in (folder / PLANE_NAME / f"{PLANE_NAME}.znasset", folder / f"{PLANE_NAME}.znasset"):
        if cand.is_file():
            return cand
    return None


def ensure_level(name: str) -> None:
    file = ASSET_ROOT / "AnalyticTest" / f"{name}.znasset"
    if not file.exists():
        zen("assets", "create", "Level", FOLDER, "--name", name)
        if not file.exists():
            sys.exit(f"assets create の後にファイルがありません: {file}")
        print(f"created Level: {FOLDER}/{name}")


def entity_id(level: str, name: str, components: list[str]) -> int:
    listing = zen("level", "entity", "list", level, "--name", name)
    for e in listing.get("entities") or []:
        if e.get("name") == name:
            return int(e["id"])
    r = zen("level", "entity", "create", level, "--name", name, "--components", *components)
    for key in ("entityId", "entity", "id"):
        if key in r:
            return int(r[key])
    listing = zen("level", "entity", "list", level, "--name", name)
    for e in listing.get("entities") or []:
        if e.get("name") == name:
            return int(e["id"])
    sys.exit(f"エンティティ {name} の id が取れません: {r}")


def level_set(level: str, entity: int, component: str, values: dict) -> None:
    zen("level", "set", level, str(entity), component, json.dumps(values))


def place_plane(level: str, name: str, mesh_guid: str, position: tuple[float, float, float], scale: tuple[float, float, float],
                material_guid: str | None = None, rotate_x_deg: float = 0.0) -> None:
    entity = entity_id(level, name, ["TransformComponent", "StaticMeshComponent"])
    half = math.radians(rotate_x_deg) * 0.5
    level_set(level, entity, "TransformComponent", {
        "_translation": {"_x": position[0], "_y": position[1], "_z": position[2]},
        "_rotation": {"_x": math.sin(half), "_y": 0.0, "_z": 0.0, "_w": math.cos(half)},
        "_scale": {"_x": scale[0], "_y": scale[1], "_z": scale[2]}})
    values: dict = {"_mesh": mesh_guid}
    if material_guid is not None:
        values["_overrideMaterials"] = [material_guid]
    level_set(level, entity, "StaticMeshComponent", values)


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--skip-cook", action="store_true", help="アセットだけ作り、cook は行わない")
    ap.add_argument("--cook-tools-config", choices=("debug", "profile"),
                    help="cook ツールの構成。省略 = プロジェクト設定(既定 profile)")
    args = ap.parse_args()
    if args.cook_tools_config:
        GLOBAL_ARGS.extend(["--cook-tools-config", args.cook_tools_config])

    mesh_file = find_mesh_asset()
    if mesh_file is None:
        gltf = ROOT / "Samples" / "Sandbox" / "Saved" / "ShadowReceivers" / f"{PLANE_NAME}.gltf"
        write_plane_gltf(gltf)
        (ASSET_ROOT / "AnalyticTest" / "ShadowReceivers").mkdir(parents=True, exist_ok=True)  # 仮想フォルダ = ディレクトリ
        zen("assets", "import", MESH_FOLDER, str(gltf))
        mesh_file = find_mesh_asset()
        if mesh_file is None:
            sys.exit(f"取り込みの後に {PLANE_NAME} の StaticMesh が見つかりません({MESH_FOLDER} の下)")
        print(f"imported: {mesh_file}")
    mesh_guid = asset_guid(mesh_file)
    glass_file = virtual_to_file(GLASS_MATERIAL)
    if not glass_file.exists():
        sys.exit(f"半透明のマテリアルがありません: {GLASS_MATERIAL}(gltf-feature-tests のステージを先に作る)")
    glass_guid = asset_guid(glass_file)

    for name, with_fog in ((LEVEL_NAME, False), (FOG_LEVEL_NAME, True)):
        build_level(name, with_fog, mesh_guid, glass_guid)
        if not args.skip_cook:
            r = zen("cook", f"{FOLDER}/{name}.znasset", "--runtime", "--closure", timeout=3600)
            print(f"cooked: {r.get('OutputFile') or r.get('outputFile')}")
    print("done")


def build_level(name: str, with_fog: bool, mesh_guid: str, glass_guid: str) -> None:
    ensure_level(name)
    level = f"{FOLDER}/{name}"

    # 太陽: 進行方向 = 回転 × (0,0,-1)。X 軸回りに -(高度) 回すと、光は高度 e で -Z へ進む(影は -Z 側へ伸びる)。
    half = math.radians(-SUN_ELEVATION_DEG) * 0.5
    sun = entity_id(level, "Sun", ["TransformComponent", "DirectionalLightComponent"])
    level_set(level, sun, "TransformComponent", {"_rotation": {"_x": math.sin(half), "_y": 0.0, "_z": 0.0, "_w": math.cos(half)}})
    level_set(level, sun, "DirectionalLightComponent", {"_intensity": 100000.0, "_castShadows": True})

    sky = entity_id(level, "Sky", ["TransformComponent", "SkyAtmosphereComponent"])
    level_set(level, sky, "SkyAtmosphereComponent", {"_useDirectionalLightAsSun": True, "_renderSunDisk": True})

    ocean = entity_id(level, "Ocean", ["TransformComponent", "OceanComponent"])
    level_set(level, ocean, "OceanComponent", {"_windSpeed": 5.0, "_amplitude": 0.5})

    # 高度 45° = 高さ h の影は -Z へ h だけずれる。キャスターはカメラ(0, 6, 12)より高い = 画面の上の外。
    # キャスターは 0.6m 角の小板の格子(影のカリングは footprint がカスケードに比べて大きいと粗い mip の保守化で判定しない
    # = r.Shadow.Meshlet.Occlusion.MinHzbTexels。小さい板なら既定の閾値でも判定され、印が無いと消える)。
    for i in range(4):
        for j in range(4):
            # 影 = 海の x ∈ [-2.4, 1.2]・z ∈ [-7.4, -3.8]
            place_plane(level, f"WaterCaster_{i}{j}", mesh_guid, (-2.4 + 1.2 * i, 9.0, 1.6 + 1.2 * j), (0.6, 1.0, 0.6))
    # 半透明のガラス: 立てた板(X 軸回りに +90° = 法線 +Z = カメラ向き)。x ∈ [4, 8]・y ∈ [0, 4]・z = -6。
    place_plane(level, "Glass", mesh_guid, (6.0, 2.0, -6.0), (4.0, 1.0, 4.0), glass_guid, rotate_x_deg=90.0)
    for i in range(2):
        for j in range(2):
            # 影 = ガラスの x ∈ {5.4, 6.6}・y ∈ {1.4, 2.6}(高さ 10 - 8 = 2 の上下)/ その奥の海
            place_plane(level, f"GlassCaster_{i}{j}", mesh_guid, (5.4 + 1.2 * i, 10.0, 1.4 + 1.2 * j), (0.6, 1.0, 0.6))
    place_plane(level, "Pier", mesh_guid, (-7.0, 0.3, -12.0), (2.0, 1.0, 40.0))                  # 不透明(SDSM の可視深度。影の外)

    if with_fog:
        # 体積霧の測定用(受光面として印さない = overnight の判断): 霧の中の影の筋だけを作るキャスター。影の落ちる海 (0, 0, -40) は
        # カスケードの範囲(不透明の桟橋の奥行き ≈ 44m)の外 = 見えている受光面に影を落とさない → Occlusion 2 では消え、霧の筋だけが違う。
        fog = entity_id(level, "Fog", ["TransformComponent", "VolumetricFogComponent"])
        level_set(level, fog, "VolumetricFogComponent", {"_density": 0.03})
        place_plane(level, "FogCaster", mesh_guid, (0.0, 25.0, -15.0), (4.0, 1.0, 4.0))


if __name__ == "__main__":
    os.chdir(ROOT)
    main()
