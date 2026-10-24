# UE のレベルを「書き出しパッケージ」にする(Docs/Design/UeSceneComparison.md §4.1 / P2)。
#
# UE の Python 環境で動かす(uv ではない)。UE の公開 Python API だけを使う。
#   UnrealEditor-Cmd.exe <uproject> -run=pythonscript -script="<this.py> --map /Game/... --out <dir> [--bounds x0 y0 z0 x1 y1 z1] [--placements-only | --decals-only]"
#
# 出力(<out>/):
#   placements.json  全インスタンス(UE のワールド行列 = 行ベクトル規約の 4x4・cm)+ メッシュ + スロットごとのマテリアル
#   meshes/<name>.glb  メッシュ単位の glTF(エクスポータの座標変換済み。マテリアルは焼かない)
#   textures/<name>.png
#   materials.json   マテリアルごとの親の連鎖と実効パラメータ(スカラー・ベクトル・テクスチャ・静的スイッチ)
#   decals.json      デカール(DecalComponent): ワールド行列(placements と同じ規約)・decal_size(UE の値そのまま)・マテリアル・描く順
#   export_report.json  書き出せなかったもの(unsupported / errors)
# --bounds は UE のワールド座標(cm)の AABB。インスタンスの位置が中に入るものだけを対象にする。
# --placements-only は placements.json だけを書く(範囲を選ぶ下見用)。
# --decals-only は decals.json と、デカールのマテリアル(decal_materials.json)・テクスチャ(decal_textures.json と textures/)だけを書く
#   (メッシュを書き出し直さずにデカールを足す用。materials.json / textures.json は書き換えない)。
# 出力先に同名の glb / png が既にあれば書き直さない(4K が多く 1 枚 1〜2 秒かかるため。作り直すときはフォルダを消す)。

import json
import os
import re
import sys
import traceback
import warnings

import unreal

warnings.filterwarnings("ignore", category=DeprecationWarning)

ERRORS = []
UNSUPPORTED = []


def note_error(where, exc):
    ERRORS.append({"where": where, "error": f"{type(exc).__name__}: {exc}"})


def parse_args(argv):
    args = {"map": None, "out": None, "bounds": None, "placements_only": False, "decals_only": False}
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == "--map":
            args["map"] = argv[i + 1]
            i += 2
        elif a == "--out":
            args["out"] = argv[i + 1]
            i += 2
        elif a == "--bounds":
            args["bounds"] = [float(v) for v in argv[i + 1:i + 7]]
            i += 7
        elif a == "--placements-only":
            args["placements_only"] = True
        elif a == "--decals-only":
            args["decals_only"] = True
            i += 1
        else:
            raise SystemExit(f"不明な引数: {a}")
    if not args["map"] or not args["out"]:
        raise SystemExit("usage: ue_export.py --map /Game/... --out <dir> [--bounds x0 y0 z0 x1 y1 z1] [--placements-only]")
    return args


def path_of(obj):
    return None if obj is None else obj.get_path_name()


def safe_name(asset_path):
    # /Game/Venice/Env/sm_X.sm_X → Venice_Env_sm_X(フォルダ違いの同名を区別する)
    p = asset_path.split(".")[0]
    p = re.sub(r"^/(Game|Engine)/", lambda m: "" if m.group(1) == "Game" else "Engine_", p)
    return re.sub(r"[^A-Za-z0-9_]", "_", p)


def matrix_rows(transform):
    m = transform.to_matrix()
    rows = []
    for plane in (m.x_plane, m.y_plane, m.z_plane, m.w_plane):
        rows.append([plane.x, plane.y, plane.z, plane.w])
    return rows


def inside(bounds, loc):
    if bounds is None:
        return True
    return (bounds[0] <= loc.x <= bounds[3] and bounds[1] <= loc.y <= bounds[4] and bounds[2] <= loc.z <= bounds[5])


def to_plain(v):
    if isinstance(v, (bool, int, float, str)) or v is None:
        return v
    if isinstance(v, unreal.EnumBase):
        return v.name  # "BLEND_MASKED"(str() だと "<BlendMode.BLEND_MASKED: 1>" になる)
    if isinstance(v, unreal.LinearColor):
        return [v.r, v.g, v.b, v.a]
    if isinstance(v, unreal.Object):
        return path_of(v)
    return str(v)


# ---------------------------------------------------------------- 配置

def collect_placements(world, bounds):
    placements = []
    actors = unreal.GameplayStatics.get_all_actors_of_class(world, unreal.Actor)
    for actor in actors:
        try:
            if actor.get_editor_property("hidden"):
                continue
            level = actor.get_level()
            level_name = path_of(level.get_outer()) if level else None
            for comp in actor.get_components_by_class(unreal.StaticMeshComponent):
                mesh = comp.get_editor_property("static_mesh")
                if mesh is None or not comp.is_visible() or comp.get_editor_property("hidden_in_game"):
                    continue
                mats = [path_of(comp.get_material(i)) for i in range(comp.get_num_materials())]
                base = {"actor": actor.get_actor_label(), "level": level_name, "mesh": path_of(mesh),
                        "materials": mats, "component": comp.get_class().get_name()}
                if isinstance(comp, unreal.InstancedStaticMeshComponent):
                    for i in range(comp.get_instance_count()):
                        t = comp.get_instance_transform(i, True)
                        if inside(bounds, t.translation):
                            placements.append(dict(base, instance=i, matrix=matrix_rows(t)))
                else:
                    t = comp.get_world_transform()
                    if inside(bounds, t.translation):
                        placements.append(dict(base, matrix=matrix_rows(t)))
        except Exception as e:
            note_error(f"actor {path_of(actor)}", e)
    return placements


def collect_decals(world, bounds):
    decals = []
    for actor in unreal.GameplayStatics.get_all_actors_of_class(world, unreal.Actor):
        try:
            if actor.get_editor_property("hidden"):
                continue
            level = actor.get_level()
            level_name = path_of(level.get_outer()) if level else None
            for comp in actor.get_components_by_class(unreal.DecalComponent):
                if not comp.is_visible() or comp.get_editor_property("hidden_in_game"):
                    continue
                t = comp.get_world_transform()
                if not inside(bounds, t.translation):
                    continue
                size = comp.get_editor_property("decal_size")
                decal = {"actor": actor.get_actor_label(), "level": level_name,
                         "material": path_of(comp.get_editor_property("decal_material")),
                         "matrix": matrix_rows(t), "decal_size": [size.x, size.y, size.z],
                         "sort_order": comp.get_editor_property("sort_order")}
                for k in ["fade_screen_size", "fade_start_delay", "fade_duration", "fade_in_start_delay", "fade_in_duration"]:
                    try:
                        decal[k] = to_plain(comp.get_editor_property(k))
                    except Exception:
                        pass
                decals.append(decal)
        except Exception as e:
            note_error(f"decal actor {path_of(actor)}", e)
    return decals


def load_materials(paths):
    objs = {}
    for mp in paths:
        if mp and mp not in objs:
            try:
                objs[mp] = unreal.load_object(None, mp)
            except Exception as e:
                note_error(f"load material {mp}", e)
    return {k: v for k, v in objs.items() if v is not None}


# ---------------------------------------------------------------- メッシュ

def export_meshes(mesh_paths, out_dir):
    os.makedirs(out_dir, exist_ok=True)
    options = unreal.GLTFExportOptions()
    options.set_editor_property("export_source_model", True)  # Nanite の縮退メッシュではなく元の解像度
    options.set_editor_property("bake_material_inputs", unreal.GLTFMaterialBakeMode.DISABLED)
    options.set_editor_property("export_vertex_colors", True)
    options.set_editor_property("export_lights", False)
    options.set_editor_property("export_cameras", False)
    options.set_editor_property("export_level_sequences", False)
    options.set_editor_property("export_animation_sequences", False)
    options.set_editor_property("export_proxy_materials", False)
    meshes = {}
    for mp in sorted(mesh_paths):
        info = {}
        try:
            mesh = unreal.load_asset(mp)
            box = mesh.get_bounding_box()
            info["bounds_cm"] = [[box.min.x, box.min.y, box.min.z], [box.max.x, box.max.y, box.max.z]]
            info["slots"] = [str(s.get_editor_property("material_slot_name")) for s in mesh.get_editor_property("static_materials")]
            nanite = mesh.get_editor_property("nanite_settings")
            info["nanite"] = bool(nanite.get_editor_property("enabled"))
            file_name = safe_name(mp) + ".glb"
            if not os.path.exists(os.path.join(out_dir, file_name)):  # 前回の書き出しを使い回す
                ok = unreal.GLTFExporter.export_to_gltf(mesh, os.path.join(out_dir, file_name), options, set())
                if isinstance(ok, tuple):
                    ok = ok[0]
                if not ok:
                    raise RuntimeError("export_to_gltf が失敗を返した")
            info["file"] = "meshes/" + file_name
        except Exception as e:
            note_error(f"mesh {mp}", e)
        meshes[mp] = info
    return meshes


# ---------------------------------------------------------------- マテリアル

MEL = unreal.MaterialEditingLibrary


def material_params(m):
    is_mi = isinstance(m, unreal.MaterialInstance)
    out = {"scalars": {}, "vectors": {}, "textures": {}, "switches": {}}

    def each(names_fn, get_mi, get_def, key):
        try:
            names = names_fn(m)
        except Exception as e:
            note_error(f"{key} names {path_of(m)}", e)
            return
        for n in names:
            try:
                v = get_mi(m, n) if is_mi else get_def(m, n)
                out[key][str(n)] = to_plain(v)
            except Exception as e:
                note_error(f"{key} {n} {path_of(m)}", e)

    each(MEL.get_scalar_parameter_names, MEL.get_material_instance_scalar_parameter_value,
         MEL.get_material_default_scalar_parameter_value, "scalars")
    each(MEL.get_vector_parameter_names, MEL.get_material_instance_vector_parameter_value,
         MEL.get_material_default_vector_parameter_value, "vectors")
    each(MEL.get_texture_parameter_names, MEL.get_material_instance_texture_parameter_value,
         MEL.get_material_default_texture_parameter_value, "textures")
    each(MEL.get_static_switch_parameter_names, MEL.get_material_instance_static_switch_parameter_value,
         MEL.get_material_default_static_switch_parameter_value, "switches")
    return out


def describe_materials(material_objs):
    materials = {}
    textures = set()
    for mp, m in material_objs.items():
        info = {"class": m.get_class().get_name()}
        try:
            chain = []
            cur = m
            while isinstance(cur, unreal.MaterialInstance):
                parent = cur.get_editor_property("parent")
                if parent is None:
                    break
                chain.append(path_of(parent))
                cur = parent
            info["parent_chain"] = chain
            info["root"] = path_of(cur)
            for k in ["blend_mode", "shading_model", "two_sided"]:
                try:
                    info[k] = to_plain(cur.get_editor_property(k))
                except Exception:
                    pass
            info.update(material_params(m))
            for t in info["textures"].values():
                if t:
                    textures.add(t)
        except Exception as e:
            note_error(f"material {mp}", e)
        materials[mp] = info
    return materials, textures


# ---------------------------------------------------------------- テクスチャ

def export_textures(texture_paths, out_dir):
    os.makedirs(out_dir, exist_ok=True)
    result = {}
    for tp in sorted(texture_paths):
        info = {}
        try:
            t = unreal.load_asset(tp)
            info["class"] = t.get_class().get_name()
            for k in ["compression_settings", "srgb", "lod_group"]:
                try:
                    info[k] = to_plain(t.get_editor_property(k))
                except Exception:
                    pass
            if not isinstance(t, unreal.Texture2D):
                UNSUPPORTED.append({"kind": "texture", "path": tp, "reason": f"{info['class']} は PNG に書かない"})
                result[tp] = info
                continue
            info["size"] = [t.blueprint_get_size_x(), t.blueprint_get_size_y()]
            file_name = safe_name(tp) + ".png"
            info["file"] = "textures/" + file_name
            if os.path.exists(os.path.join(out_dir, file_name)):  # 前回の書き出しを使い回す
                result[tp] = info
                continue
            task = unreal.AssetExportTask()
            task.set_editor_property("object", t)
            task.set_editor_property("filename", os.path.join(out_dir, file_name))
            task.set_editor_property("automated", True)
            task.set_editor_property("prompt", False)
            task.set_editor_property("replace_identical", True)
            task.set_editor_property("exporter", unreal.TextureExporterPNG())
            if not unreal.Exporter.run_asset_export_task(task):
                raise RuntimeError("PNG の書き出しが失敗を返した: " + "; ".join(str(e) for e in task.get_editor_property("errors")))
            info["file"] = "textures/" + file_name
        except Exception as e:
            note_error(f"texture {tp}", e)
        result[tp] = info
    return result


def write_json(path, data):
    with open(path, "w", encoding="utf-8") as f:
        json.dump(data, f, ensure_ascii=False, indent=1)


def main():
    args = parse_args(sys.argv[1:])
    out = args["out"]
    os.makedirs(out, exist_ok=True)
    world = unreal.EditorLoadingAndSavingUtils.load_map(args["map"])
    if world is None:
        raise SystemExit(f"マップを開けない: {args['map']}")

    decals = collect_decals(world, args["bounds"])
    write_json(os.path.join(out, "decals.json"),
               {"version": 1, "map": args["map"], "bounds_cm": args["bounds"],
                "matrix_convention": "placements.json と同じ(UE ワールド行列・行ベクトル規約・cm・左手系 Z 上)",
                "decal_size_convention": "UE の DecalComponent.decal_size をそのまま(cm)",
                "decals": decals})
    if args["decals_only"]:
        materials, texture_paths = describe_materials(load_materials(d["material"] for d in decals))
        textures = export_textures(texture_paths, os.path.join(out, "textures"))
        write_json(os.path.join(out, "decal_materials.json"), materials)
        write_json(os.path.join(out, "decal_textures.json"), textures)
        write_json(os.path.join(out, "export_report.json"), {"errors": ERRORS, "unsupported": UNSUPPORTED})
        unreal.log(f"[ue_export] decals only: {len(decals)} decals, {len(materials)} materials, {len(textures)} textures")
        return

    placements = collect_placements(world, args["bounds"])
    write_json(os.path.join(out, "placements.json"),
               {"version": 1, "map": args["map"], "bounds_cm": args["bounds"],
                "matrix_convention": "UE ワールド行列。行ベクトル規約(v' = v * M)。4 行目が平行移動(cm)。左手系 Z 上",
                "placements": placements})
    if args["placements_only"]:
        unreal.log(f"[ue_export] placements only: {len(placements)}")
        write_json(os.path.join(out, "export_report.json"), {"errors": ERRORS, "unsupported": UNSUPPORTED})
        return

    mesh_paths = {p["mesh"] for p in placements}
    meshes = export_meshes(mesh_paths, os.path.join(out, "meshes"))

    material_objs = load_materials([mp for p in placements for mp in p["materials"]] + [d["material"] for d in decals])
    materials, texture_paths = describe_materials(material_objs)
    textures = export_textures(texture_paths, os.path.join(out, "textures"))

    write_json(os.path.join(out, "meshes.json"), meshes)
    write_json(os.path.join(out, "materials.json"), materials)
    write_json(os.path.join(out, "textures.json"), textures)
    write_json(os.path.join(out, "export_report.json"), {"errors": ERRORS, "unsupported": UNSUPPORTED})
    unreal.log(f"[ue_export] placements={len(placements)} meshes={len(meshes)} materials={len(materials)} "
               f"textures={len(textures)} errors={len(ERRORS)} unsupported={len(UNSUPPORTED)}")


try:
    main()
except SystemExit:
    raise
except Exception:
    unreal.log_error("[ue_export] failed:\n" + traceback.format_exc())
    raise
