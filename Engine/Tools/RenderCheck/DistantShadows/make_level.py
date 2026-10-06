#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""遠景影(Docs/Design/DistantShadows.md)の RenderCheck 用レベル PL_DistantShadows を合成して cook する。

  Engine\\Thirdparty\\uv\\uv.exe run --script Engine/Tools/RenderCheck/DistantShadows/make_level.py [--skip-cook] [--cook-tools-config debug|profile]

作るもの(Samples/Sandbox。アセットは git 管理外なので、検証機ごとにこのスクリプトで作る):
  - /Game/AnalyticTest/T_DistantShadows   地形 2048m 角(16×16 セクタ・0.5m・4097² サンプル)。式から合成した .r16 を取り込む
  - /Game/AnalyticTest/PL_DistantShadows  地形 + 太陽(高度 10°、光は -Z へ進む)+ SkyAtmosphere
  - cook(--runtime --closure)= Zen-Entry --level が読む Intermediate/Cooked

地形の式(m。x, z ∈ [0, 2048)):
  - 稜線: z = 1600 を中心に半幅 120m の cos 断面。頂の高さ 220 + 40·sin(2πx/700)(影の縁が波打つ = 遠景の texel 密度が見える)
  - 丘: (700, 800) 中心の高さ 120m のガウス(σ 90m)。谷の中で自分の影(10° で約 680m)を落とす
  - うねり: 20 + 6·sin(x/60)·sin(z/75) + 3·sin(x/23)。受光面がただの平面にならない程度
  太陽高度 10° の稜線の影は 220/tan10° ≈ 1250m 伸び、谷底(z ≈ 350〜1480)の大半を覆う。CSM(60m)の外の影が主題。

既に同名のアセットがあれば作り直さず、ハイトマップの取り込みとレベルの値の設定だけをやり直す(何度走らせても同じ結果)。
環境のパスは書かない: リポジトリルートはこのファイルの位置から、zen.exe は Debug/Release の新しい方。
"""
from __future__ import annotations

import argparse
import json
import math
import os
import subprocess
import sys
import uuid
from array import array
from pathlib import Path

ROOT = Path(__file__).resolve().parents[4]
PROJECT = ROOT / "Samples" / "Sandbox" / "Sandbox.znproj"
ASSET_DIR = ROOT / "Samples" / "Sandbox" / "Assets" / "AnalyticTest"
FOLDER = "/Game/AnalyticTest"
TERRAIN_NAME = "T_DistantShadows"
LEVEL_NAME = "PL_DistantShadows"

SECTORS = 16                 # 16 × 128m = 2048m 角
SIDE = SECTORS * 256 + 1     # 4097 サンプル(境界共有)
SPACING = 0.5
HEIGHT_SCALE = 400.0         # r16 の 65535 = 400m
SUN_ELEVATION_DEG = 10.0


def zen_exe() -> Path:
    cands = [ROOT / "Engine" / "Sources" / "Editor" / "ZenEditor.CLI" / "bin" / c / "net10.0" / "zen.exe" for c in ("Debug", "Release")]
    cands = [c for c in cands if c.exists()]
    if not cands:
        sys.exit("zen.exe がありません(ZenEditor.CLI をビルドしてください)")
    return max(cands, key=lambda c: c.stat().st_mtime)


GLOBAL_ARGS: list[str] = []  # main が --cook-tools-config を足す


def zen(*args: str, timeout: int = 1800) -> dict:
    """zen --json を 1 回。ok でなければ止める(黙って続けない)。"""
    cmd = [str(zen_exe()), "--project", str(PROJECT), "--json", *GLOBAL_ARGS, *args]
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


def write_r16(path: Path) -> None:
    """地形の式(ドキュメント文字列と同じ)を行ごとに評価して書く。row = z、col = x。
    式は x だけ / z だけの因子の積の和なので、因子を先に表にして 1 行 4097 サンプルを zip で組む(標準ライブラリだけ・約 20 秒)。"""
    xs = [i * SPACING for i in range(SIDE)]
    crest = [220.0 + 40.0 * math.sin(2.0 * math.pi * x / 700.0) for x in xs]
    hill_x = [120.0 * math.exp(-((x - 700.0) ** 2) / (2.0 * 90.0**2)) for x in xs]
    und_x = [6.0 * math.sin(x / 60.0) for x in xs]
    base_x = [20.0 + 3.0 * math.sin(x / 23.0) for x in xs]
    scale = 65535.0 / HEIGHT_SCALE
    path.parent.mkdir(parents=True, exist_ok=True)
    max_h = 0.0
    with path.open("wb") as f:
        for row in range(SIDE):
            z = row * SPACING
            t = min(abs(z - 1600.0) / 120.0, 1.0)
            prof = 0.5 + 0.5 * math.cos(math.pi * t)
            hill_z = math.exp(-((z - 800.0) ** 2) / (2.0 * 90.0**2))
            und_z = math.sin(z / 75.0)
            heights = [max(c * prof, hx * hill_z) + ux * und_z + bx for c, hx, ux, bx in zip(crest, hill_x, und_x, base_x)]
            row_max = max(heights)
            if row_max > max_h:
                max_h = row_max
            if row_max >= HEIGHT_SCALE:
                sys.exit(f"高さが HEIGHT_SCALE を超えた: {row_max}")
            array("H", [int(h * scale + 0.5) for h in heights]).tofile(f)  # ヘッダ無し raw(正方形 = 取り込みが辺を逆算する)
    print(f"heightmap: {path} ({SIDE}x{SIDE}, max {max_h:.1f}m)")


def asset_guid(path: Path) -> str:
    """.znasset の GUID(ZNAS ヘッダの +16 に little-endian 16 バイト。level.set の参照はこの文字列形)。"""
    with path.open("rb") as f:
        head = f.read(32)
    if head[:4] != b"ZNAS":
        sys.exit(f"ZNAS ではありません: {path}")
    return str(uuid.UUID(bytes_le=head[16:32]))


def ensure_asset(kind: str, name: str) -> Path:
    file = ASSET_DIR / f"{name}.znasset"
    if not file.exists():
        zen("assets", "create", kind, FOLDER, "--name", name)
        if not file.exists():
            sys.exit(f"assets create の後にファイルがありません: {file}")
        print(f"created {kind}: {FOLDER}/{name}")
    return file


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


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--skip-cook", action="store_true", help="アセットだけ作り、cook は行わない")
    ap.add_argument("--cook-tools-config", choices=("debug", "profile"),
                    help="cook ツール(Zen-TerrainCooker.exe)の構成。省略 = プロジェクト設定(既定 profile)")
    args = ap.parse_args()
    if args.cook_tools_config:
        GLOBAL_ARGS.extend(["--cook-tools-config", args.cook_tools_config])

    r16 = ROOT / "Samples" / "Sandbox" / "Saved" / "DistantShadows" / f"distant_shadows_{SIDE}.r16"
    write_r16(r16)

    terrain_file = ensure_asset("Terrain", TERRAIN_NAME)
    zen("terrain", "import-heightmap", f"{FOLDER}/{TERRAIN_NAME}", str(r16),
        "--height-scale", str(HEIGHT_SCALE), "--height-offset", "0")
    terrain_guid = asset_guid(terrain_file)
    print(f"terrain: {FOLDER}/{TERRAIN_NAME} guid {terrain_guid}")

    ensure_asset("Level", LEVEL_NAME)
    level = f"{FOLDER}/{LEVEL_NAME}"

    terrain_entity = entity_id(level, "Terrain", ["TransformComponent", "TerrainComponent"])
    level_set(level, terrain_entity, "TerrainComponent", {"_terrain": terrain_guid, "_collisionEnabled": False})

    # 太陽: 進行方向 = 回転 × (0,0,-1)。X 軸回りに -(高度) 回すと、光は高度 e で -Z へ進む(影は -Z 側へ伸びる)。
    half = math.radians(-SUN_ELEVATION_DEG) * 0.5
    sun = entity_id(level, "Sun", ["TransformComponent", "DirectionalLightComponent"])
    level_set(level, sun, "TransformComponent", {"_rotation": {"_x": math.sin(half), "_y": 0.0, "_z": 0.0, "_w": math.cos(half)}})
    level_set(level, sun, "DirectionalLightComponent", {"_intensity": 100000.0, "_castShadows": True})

    sky = entity_id(level, "Sky", ["TransformComponent", "SkyAtmosphereComponent"])
    level_set(level, sky, "SkyAtmosphereComponent", {"_useDirectionalLightAsSun": True, "_renderSunDisk": True})

    if not args.skip_cook:
        r = zen("cook", f"{level}.znasset", "--runtime", "--closure", timeout=3600)
        print(f"cooked: {r.get('OutputFile') or r.get('outputFile')}")
    print("done")


if __name__ == "__main__":
    os.chdir(ROOT)
    main()
