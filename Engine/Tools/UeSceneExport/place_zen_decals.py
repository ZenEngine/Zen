# /// script
# requires-python = ">=3.11"
# ///
"""UE のデカール(decals.json)を Zen のレベルへ置く(Findings F-025。Docs/Design/Decal.md §4)。

    Engine\\Thirdparty\\uv\\uv.exe run --script Engine/Tools/UeSceneExport/place_zen_decals.py \\
        --package <ue_export の出力> --project <.znproj> --level /Game/VeniceAll/PL_Venice [--limit N] [--dry-run]

- 入力: decals.json(ue_export.py --decals-only)と zen_decals_report.json(apply_zen_decals.py。MI → Zen のマテリアルと AssetId)。
- 親のエンティティ "UeDecals" の下に、デカール 1 個 = エンティティ 1 個(Transform + Decal)を作る。既に "UeDecals" があれば
  中身ごと消して作り直す(何度流しても重ならない)。
- 写し方(1 m 四方の同じ平面で UE と撮り比べて確かめた。Decal.md §4):
    UE の DecalComponent は投影がローカル +X、UV の u = ローカル +Z・v = ローカル +Y、decal_size は半分の大きさ(cm)。
    Zen は投影がローカル -Z、u = ローカル +x・v = ローカル -y。
    → Zen の x = UE の Z、y = -(UE の Y)、z = -(UE の X)(いずれも UE → Zen の軸の入れ替え (x, z, y) を通したワールドの向き)。
      extents = (UE の Z 側, Y 側, X 側)の decal_size × 軸のスケール / 100。位置は (x, z, y) / 100。
- 鏡映(負のスケール)のデカールは、u の軸(Zen の x)を反転して回転に直し、u を左右反転して引く版のマテリアル
  (apply_zen_decals.py の M_<MI 名>_MirrorU)を使う(鏡映 = 軸 1 本の反転 × 回転)。
- UE のデカールは縁で薄めない = 縁のフェードは小さく(1 cm)、角度のフェードは真横近く(85〜90°)だけにする。
"""

import argparse
import json
import math
import os
import subprocess
import sys

EDGE_FADE_M = 0.01
ANGLE_FADE_START = 85.0
ANGLE_FADE_END = 90.0


def run(zen, project, args, check=True):
    cmd = [zen, "--project", project, "--json"] + args
    p = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    try:
        env = json.loads(p.stdout)
    except json.JSONDecodeError:
        env = {"ok": False, "error": {"message": (p.stdout + p.stderr)[-800:]}}
    if check and not env.get("ok"):
        raise RuntimeError(f"zen {' '.join(args[:3])} failed: {json.dumps(env.get('error'), ensure_ascii=False)[:600]}")
    return env


def ue_to_zen(v):
    return [v[0], v[2], v[1]]


def norm(v):
    length = math.sqrt(sum(c * c for c in v))
    return [c / length for c in v], length


def quaternion_from_columns(x, y, z):
    """回転行列(列 = 回した基底)→ 四元数 (x, y, z, w)。"""
    m00, m01, m02 = x[0], y[0], z[0]
    m10, m11, m12 = x[1], y[1], z[1]
    m20, m21, m22 = x[2], y[2], z[2]
    trace = m00 + m11 + m22
    if trace > 0.0:
        s = math.sqrt(trace + 1.0) * 2.0
        return [(m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s, 0.25 * s]
    if m00 > m11 and m00 > m22:
        s = math.sqrt(1.0 + m00 - m11 - m22) * 2.0
        return [0.25 * s, (m01 + m10) / s, (m02 + m20) / s, (m21 - m12) / s]
    if m11 > m22:
        s = math.sqrt(1.0 + m11 - m00 - m22) * 2.0
        return [(m01 + m10) / s, 0.25 * s, (m12 + m21) / s, (m02 - m20) / s]
    s = math.sqrt(1.0 + m22 - m00 - m11) * 2.0
    return [(m02 + m20) / s, (m12 + m21) / s, 0.25 * s, (m10 - m01) / s]


def zen_decal_from_ue(decal):
    """UE のワールド行列(行 = 軸 × スケール、4 行目 = 位置 cm)と decal_size → Zen の位置・回転・extents。"""
    rows = decal["matrix"]
    ax_x, sx = norm(ue_to_zen(rows[0][:3]))
    ax_y, sy = norm(ue_to_zen(rows[1][:3]))
    ax_z, sz = norm(ue_to_zen(rows[2][:3]))
    zx = ax_z
    zy = [-c for c in ax_y]
    zz = [-c for c in ax_x]
    det = (zx[0] * (zy[1] * zz[2] - zy[2] * zz[1]) - zx[1] * (zy[0] * zz[2] - zy[2] * zz[0])
           + zx[2] * (zy[0] * zz[1] - zy[1] * zz[0]))
    mirrored = det < 0.0
    if mirrored:
        zx = [-c for c in zx]  # u の軸を反転して回転に直す(マテリアルは u を左右反転して引く版)
    size = decal["decal_size"]
    return {
        "translation": [c / 100.0 for c in ue_to_zen(rows[3][:3])],
        "rotation": quaternion_from_columns(zx, zy, zz),
        "extents": [size[2] * sz / 100.0, size[1] * sy / 100.0, size[0] * sx / 100.0],
        "mirrored": mirrored,
    }


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--package", required=True)
    ap.add_argument("--project", required=True)
    ap.add_argument("--level", required=True)
    ap.add_argument("--limit", type=int, default=0)
    ap.add_argument("--dry-run", action="store_true")
    args = ap.parse_args()
    here = os.path.dirname(os.path.abspath(__file__))
    zen = os.path.normpath(os.path.join(here, "..", "..", "Sources", "Editor", "ZenEditor.CLI", "bin", "Debug", "net10.0", "zen.exe"))
    if not os.path.exists(zen):
        sys.exit(f"見つからない: {zen}")

    decals = json.load(open(os.path.join(args.package, "decals.json"), encoding="utf-8"))["decals"]
    materials = json.load(open(os.path.join(args.package, "zen_decals_report.json"), encoding="utf-8"))["materials"]
    if args.limit:
        decals = decals[:args.limit]

    report = {"placed": 0, "skipped_material": [], "mirrored": [], "errors": []}
    listing = run(zen, args.project, ["level", "entity", "list", args.level])
    for entity in listing["result"]["entities"]:
        if entity["name"] == "UeDecals" and entity["parent"] == 0 and not args.dry_run:
            run(zen, args.project, ["level", "entity", "delete", args.level, str(entity["id"])])
    parent = None
    if not args.dry_run:
        created = run(zen, args.project, ["level", "entity", "create", args.level, "--name", "UeDecals"])
        parent = created["result"]["entity"]

    for index, decal in enumerate(decals):
        material = materials.get(decal["material"])
        if not material or not material.get("assetId"):
            report["skipped_material"].append(decal["material"])
            continue
        placed = zen_decal_from_ue(decal)
        material_id = material["assetId"]
        if placed["mirrored"]:
            report["mirrored"].append(decal["actor"])
            material_id = material.get("mirrorUAssetId")
            if not material_id:
                report["skipped_material"].append(decal["material"] + " (MirrorU)")
                continue
        if args.dry_run:
            report["placed"] += 1
            continue
        try:
            created = run(zen, args.project, ["level", "entity", "create", args.level, "--name", f"Decal_{index:03d}_{decal['actor']}",
                                              "--parent", str(parent), "--components", "TransformComponent", "DecalComponent"])
            entity = str(created["result"]["entity"])
            t, r, e = placed["translation"], placed["rotation"], placed["extents"]
            run(zen, args.project, ["level", "set", args.level, entity, "TransformComponent", json.dumps({
                "_translation": {"_x": t[0], "_y": t[1], "_z": t[2]},
                "_rotation": {"_x": r[0], "_y": r[1], "_z": r[2], "_w": r[3]}})])
            run(zen, args.project, ["level", "set", args.level, entity, "DecalComponent", json.dumps({
                "_material": material_id, "_extents": {"_x": e[0], "_y": e[1], "_z": e[2]},
                "_edgeFade": EDGE_FADE_M, "_angleFadeStart": ANGLE_FADE_START, "_angleFadeEnd": ANGLE_FADE_END,
                "_sortOrder": int(decal.get("sort_order", 0))})])
            report["placed"] += 1
            print(f"{index}: ok", flush=True)
        except Exception as ex:
            report["errors"].append({"decal": decal["actor"], "error": str(ex)})
            print(f"{index}: {ex}", flush=True)

    with open(os.path.join(args.package, "zen_decals_placement.json"), "w", encoding="utf-8") as f:
        json.dump(report, f, ensure_ascii=False, indent=1)
    print(json.dumps({k: (v if isinstance(v, int) else len(v)) for k, v in report.items()}, ensure_ascii=False))
    if report["errors"]:
        sys.exit(1)


if __name__ == "__main__":
    main()
