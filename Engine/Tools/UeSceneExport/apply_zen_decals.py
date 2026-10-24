# /// script
# requires-python = ">=3.11"
# ///
"""UE のデカールのマテリアルを Zen のデカールのマテリアル(Blend Mode = Decal。Docs/Design/Decal.md)で作る(Findings F-025)。

    Engine\\Thirdparty\\uv\\uv.exe run --script Engine/Tools/UeSceneExport/apply_zen_decals.py \\
        --package <ue_export の出力> --project <.znproj> --folder /Game/VeniceAll [--extra <ue_export_textures の出力>]... [--dry-run]

- 入力: ue_export.py --decals-only の decal_materials.json・decal_textures.json(+ グラフに埋め込まれたテクスチャ =
  ue_export_textures.py の extra_textures.json。--extra で渡す)。
- 親マテリアルごとにレシピ(DECAL_RECIPES)で UE の式をグラフに写し、MI ごとのパラメータを既定値に入れて
  <folder>/decals/M_<MI 名> を作る(既にあれば同じ AssetId のまま上書き)。cook まで通す(グラフの型の誤りを cook で見つける)。
- テクスチャは <folder>/decal_textures へ `assets import --replace` で取り込み、役割(圧縮)を当てる。
- 鏡映(負のスケール)のデカール用に、u を左右反転して引く版 M_<MI 名>_MirrorU も作る(配置の道具が u の軸を反転して回転に直す)。
出力: <package>/zen_decals_report.json(MI → Zen のマテリアルのパスと AssetId。配置の道具 place_zen_decals.py が読む)
"""

import argparse
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from apply_zen_materials import GraphBuilder, LUMINANCE, run_zen  # noqa: E402

# グラフに埋め込まれたテクスチャ(MI のパラメータに出てこない)
PUDDLE_MASK = "/Game/Venice/Decals/Puddle_01/t_Puddle_01_01_m.t_Puddle_01_01_m"

TEXTURE_ROLE = {"DecalTexture": "BaseColor", "PuddleMask": "PackedMask"}


def leaf(path):
    return path.split(".")[-1] if path else None


def unary(g, type_, x):
    nid = g.node(type_)
    g.link(nid + ".X", x)
    return nid + ".Out"


def decal_uv(g, mirror_u):
    """デカールの UV0。mirror_u なら (1 − u, v)(鏡映のデカールを回転 + u の反転で写すため)。"""
    uv = g.node("TextureCoordinate") + ".UV"
    if not mirror_u:
        return uv
    u = g.node("ComponentMask", R=True, G=False, B=False, A=False)
    g.link(u + ".In", uv)
    v = g.node("ComponentMask", R=False, G=True, B=False, A=False)
    g.link(v + ".In", uv)
    return g.binary("Append", g.one_minus(u + ".Out"), v + ".Out")


def recipe_decal_01_01(info, tex, mirror_u=False):
    """m_Decal_01_01(汚れ・アーチの影): UV = UV0 × (Scale X, Scale Y) + (Offset X, Offset Y)、テクスチャ 1 枚(DecalTexture)。
    色 = Desaturation(RGB × Decal Color, Desaturation)。粗さ = R^RoughnessContrast × RoughnessBrightness(RoughnessInvert なら 1 − R)。
    不透明度 = A^AlphaContrast × AlphaMultiply(スイッチ AlphaTexture が真なら AlphaTexture の値。Venice の MI は全部偽)。
    Decal Color = デカールの色(Zen では Vertex Color)。UE のパラメータ名 "Scalet X" は綴りのまま。"""
    s, t, sw = info.get("scalars", {}), info.get("textures", {}), info.get("switches", {})
    g = GraphBuilder()
    uv = decal_uv(g, mirror_u)
    scale = g.binary("Append", g.scalar("Scalet X", s.get("Scalet X", 1.0)), g.scalar("Scale Y", s.get("Scale Y", 1.0)))
    offset = g.binary("Append", g.scalar("Offset X", s.get("Offset X", 1.0)), g.scalar("Offset Y", s.get("Offset Y", 1.0)))
    atlas_uv = g.binary("Add", g.binary("Multiply", uv, scale), offset)
    decal = g.node("TextureSample", ParameterName="DecalTexture", SamplerKind="Color", Texture=tex(t.get("DecalTexture"), "DecalTexture"))
    g.link(decal + ".UV", atlas_uv)

    color = g.binary("Multiply", decal + ".RGB", g.node("VertexColor") + ".RGB")
    lum = g.binary("Dot", color, g.vec3(*LUMINANCE))
    base = g.lerp(color, lum, g.scalar("Desaturation", s.get("Desaturation", 0.0)))

    rough_src = g.one_minus(decal + ".R") if sw.get("RoughnessInvert") else decal + ".R"
    rough = g.binary("Multiply", g.binary("Power", rough_src, g.scalar("RoughnessContrast", s.get("RoughnessContrast", 1.0))),
                     g.scalar("RoughnessBrightness", s.get("RoughnessBrightness", 10.0)))
    if sw.get("AlphaTexture"):
        alpha_tex = g.node("TextureSample", ParameterName="AlphaTexture", SamplerKind="Linear",
                           Texture=tex(t.get("AlphaTexture"), "PuddleMask"))
        g.link(alpha_tex + ".UV", atlas_uv)
        alpha = alpha_tex + ".R"
    else:
        alpha = g.binary("Multiply", g.binary("Power", decal + ".A", g.scalar("AlphaContrast", s.get("AlphaContrast", 1.0))),
                         g.scalar("AlphaMultiply", s.get("AlphaMultiply", 1.0)))
    g.link("Output.Base Color", base)
    g.link("Output.Roughness", rough)
    g.link("Output.Alpha", alpha)
    return g.spec(output={"BlendMode": "Decal"})


def recipe_puddle_01_01(info, tex, mirror_u=False):
    """m_Puddle_01_01(水たまり): マスク 1 枚(グラフに埋め込み = t_Puddle_01_01_m)。色 = AlbedoBrightness(灰の一定値)、
    粗さ = (1 − マスク) × RoughnessBrightness、不透明度 = saturate(マスク × OpacityBrightness)。マスクの R を使う。"""
    s = info.get("scalars", {})
    g = GraphBuilder()
    mask = g.node("TextureSample", ParameterName="PuddleMask", SamplerKind="Linear", Texture=tex(PUDDLE_MASK, "PuddleMask"))
    g.link(mask + ".UV", decal_uv(g, mirror_u))
    brightness = g.scalar("AlbedoBrightness", s.get("AlbedoBrightness", 0.03))
    base = g.binary("Multiply", g.vec3(1.0, 1.0, 1.0), brightness)
    rough = g.binary("Multiply", g.one_minus(mask + ".R"), g.scalar("RoughnessBrightness", s.get("RoughnessBrightness", 0.05)))
    alpha = unary(g, "Saturate", g.binary("Multiply", mask + ".R", g.scalar("OpacityBrightness", s.get("OpacityBrightness", 2.0))))
    g.link("Output.Base Color", base)
    g.link("Output.Roughness", rough)
    g.link("Output.Alpha", alpha)
    return g.spec(output={"BlendMode": "Decal"})


DECAL_RECIPES = {"m_Decal_01_01": recipe_decal_01_01, "m_Puddle_01_01": recipe_puddle_01_01}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--package", required=True)
    ap.add_argument("--project", required=True)
    ap.add_argument("--folder", required=True)
    ap.add_argument("--extra", nargs="*", default=[], help="ue_export_textures.py の出力フォルダ(extra_textures.json を読む)")
    ap.add_argument("--only", nargs="*", help="作る MI の名前(省略で全部)")
    ap.add_argument("--dry-run", action="store_true")
    args = ap.parse_args()

    here = os.path.dirname(os.path.abspath(__file__))
    zen = os.path.join(here, "..", "..", "Sources", "Editor", "ZenEditor.CLI", "bin", "Debug", "net10.0", "zen.exe")
    zen = os.path.normpath(zen)
    if not os.path.exists(zen):
        sys.exit(f"見つからない: {zen}")
    project_dir = os.path.dirname(os.path.abspath(args.project))
    rel = args.folder.strip("/").split("/")[1:]
    for sub in ("decals", "decal_textures"):
        os.makedirs(os.path.join(project_dir, "Assets", *rel, sub), exist_ok=True)  # 無いフォルダへの取り込み・作成は失敗する(F-012)
    decal_folder = args.folder.rstrip("/") + "/decals"
    texture_folder = args.folder.rstrip("/") + "/decal_textures"

    materials = json.load(open(os.path.join(args.package, "decal_materials.json"), encoding="utf-8"))
    textures = {k: dict(v, base=args.package)
                for k, v in json.load(open(os.path.join(args.package, "decal_textures.json"), encoding="utf-8")).items()}
    for extra in args.extra:
        for k, v in json.load(open(os.path.join(extra, "extra_textures.json"), encoding="utf-8")).get("textures", {}).items():
            textures.setdefault(k, dict(v, base=extra))

    report = {"materials": {}, "missing_texture": [], "skipped_root": {}, "errors": []}
    imported = {}

    def tex(ue_path, role):
        if not ue_path:
            return ""
        info = textures.get(ue_path, {})
        if "file" not in info:
            report["missing_texture"].append({"texture": ue_path, "role": role})
            return ""
        stem = os.path.splitext(os.path.basename(info["file"]))[0]
        virtual = f"{texture_folder}/{stem}"
        if args.dry_run or stem in imported:
            return virtual
        run_zen(zen, args.project, ["assets", "import", texture_folder,
                                    os.path.abspath(os.path.join(info["base"], info["file"])), "--replace"])
        compression = TEXTURE_ROLE.get(role, "BaseColor")
        run_zen(zen, args.project, ["texture", "set", virtual, "--values", json.dumps({"Compression": compression})])
        imported[stem] = virtual
        return virtual

    for ue_path, info in sorted(materials.items()):
        root = leaf(info.get("root"))
        name = leaf(ue_path)
        if args.only and name not in args.only:
            continue
        recipe = DECAL_RECIPES.get(root)
        if recipe is None:
            report["skipped_root"].setdefault(root, []).append(name)
            continue
        base_name = "M_" + re.sub(r"[^A-Za-z0-9_]", "_", name)
        try:
            entry = {}
            for mirror_u, suffix, key in ((False, "", ""), (True, "_MirrorU", "mirrorU")):
                zen_name = base_name + suffix
                graph = recipe(info, tex, mirror_u)
                graph_file = os.path.join(args.package, "zen_decal_graphs", zen_name + ".json")
                os.makedirs(os.path.dirname(graph_file), exist_ok=True)
                with open(graph_file, "w", encoding="utf-8") as f:
                    json.dump(graph, f, ensure_ascii=False, indent=1)
                asset_id = None
                if not args.dry_run:
                    created = run_zen(zen, args.project, ["material", "create", f"{decal_folder}/{zen_name}", "--replace",
                                                          "--graph-file", os.path.abspath(graph_file)])
                    asset_id = (created.get("result") or {}).get("assetId")
                    run_zen(zen, args.project, ["cook", f"{decal_folder}/{zen_name}.znasset", "--runtime"])
                # レベルの値はアセットを GUID で指す(level set)= 配置の道具のために記録する
                entry[key + "path" if key else "path"] = f"{decal_folder}/{zen_name}"
                entry[key + "AssetId" if key else "assetId"] = asset_id
            report["materials"][ue_path] = entry
            print(f"{base_name}: ok", flush=True)
        except Exception as e:
            report["errors"].append({"material": ue_path, "error": str(e)})
            print(f"{base_name}: {e}", flush=True)

    with open(os.path.join(args.package, "zen_decals_report.json"), "w", encoding="utf-8") as f:
        json.dump(report, f, ensure_ascii=False, indent=1)
    print(json.dumps({k: len(v) for k, v in report.items()}, ensure_ascii=False))
    if report["errors"] or report["missing_texture"]:
        sys.exit(1)


if __name__ == "__main__":
    main()
