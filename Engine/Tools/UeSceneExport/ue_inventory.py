# UE のレベルを棚卸しして JSON に書く(Docs/Design/UeSceneComparison.md の P1)。
#
# UE の Python 環境で動かす(uv ではない)。UE の公開 Python API だけを使う。
#   UnrealEditor-Cmd.exe <uproject> -run=pythonscript -script="<this.py> --map /Game/... --out <dir>" -unattended -nullrhi -nosplash
#
# 出力: <out>/inventory.json(アクタ・コンポーネント・メッシュ・マテリアル・テクスチャ・環境の値)
# 取れなかったものは黙って落とさず errors[] に(どこで・何が)残す。

import json
import os
import sys
import traceback
from collections import Counter, defaultdict

import warnings

import unreal

warnings.filterwarnings("ignore", category=DeprecationWarning)


def parse_args(argv):
    args = {"map": None, "out": None}
    i = 0
    while i < len(argv):
        if argv[i] == "--map" and i + 1 < len(argv):
            args["map"] = argv[i + 1]
            i += 2
        elif argv[i] == "--out" and i + 1 < len(argv):
            args["out"] = argv[i + 1]
            i += 2
        else:
            i += 1
    if not args["map"] or not args["out"]:
        raise SystemExit("usage: ue_inventory.py --map /Game/... --out <dir>")
    return args


ERRORS = []


def note_error(where, exc):
    ERRORS.append({"where": where, "error": f"{type(exc).__name__}: {exc}"})


def path_of(obj):
    if obj is None:
        return None
    try:
        return obj.get_path_name()
    except Exception:
        return str(obj)


def to_json(value, depth=0):
    """UE の値を JSON にできる形へ。構造体は 2 段まで開く。"""
    if value is None or isinstance(value, (bool, int, float, str)):
        return value
    if isinstance(value, (unreal.Name, unreal.Text)):
        return str(value)
    if isinstance(value, unreal.EnumBase):
        return value.name
    if isinstance(value, unreal.Object):
        return path_of(value)
    if isinstance(value, (list, tuple, unreal.Array)):
        return [to_json(v, depth + 1) for v in value][:64]
    if isinstance(value, unreal.StructBase):
        if depth >= 2:
            return str(value)
        return struct_to_dict(value, depth + 1)
    return str(value)


def prop_names(obj):
    names = []
    for n in dir(obj):
        if n.startswith("_"):
            continue
        try:
            attr = getattr(type(obj), n, None)
        except Exception:
            attr = None
        if callable(attr):
            continue
        names.append(n)
    return names


def struct_to_dict(st, depth):
    out = {}
    for n in prop_names(st):
        try:
            out[n] = to_json(st.get_editor_property(n), depth)
        except Exception:
            pass
    return out


def dump_props(obj, depth=0):
    out = {}
    for n in prop_names(obj):
        try:
            out[n] = to_json(obj.get_editor_property(n), depth)
        except Exception:
            pass
    return out


def try_prop(obj, name, default=None):
    try:
        return obj.get_editor_property(name)
    except Exception:
        return default


# ---------------------------------------------------------------- レベル

def load_map(map_path):
    world = unreal.EditorLoadingAndSavingUtils.load_map(map_path)
    if world is None:
        raise SystemExit(f"マップを開けない: {map_path}")
    return world


def all_actors(world):
    return unreal.GameplayStatics.get_all_actors_of_class(world, unreal.Actor)


ENV_CLASSES = [
    "DirectionalLight", "SkyLight", "SkyAtmosphere", "VolumetricCloud",
    "ExponentialHeightFog", "PostProcessVolume", "LocalFogVolume",
]


def light_info(comp):
    keys = [
        "intensity", "intensity_units", "light_color", "use_temperature", "temperature",
        "attenuation_radius", "source_radius", "soft_source_radius", "source_length",
        "inner_cone_angle", "outer_cone_angle", "source_width", "source_height", "barn_door_angle",
        "barn_door_length", "cast_shadows", "mobility", "ies_texture", "use_ies_brightness",
        "light_function_material", "volumetric_scattering_intensity", "indirect_lighting_intensity",
        "specular_scale", "light_source_angle", "light_source_soft_angle", "atmosphere_sun_light",
        "cast_cloud_shadows", "use_inverse_squared_falloff", "light_falloff_exponent",
        "affects_world", "visible",
    ]
    out = {"class": comp.get_class().get_name()}
    for k in keys:
        v = try_prop(comp, k, "__missing__")
        if v != "__missing__":
            out[k] = to_json(v)
    return out


def main():
    args = parse_args(sys.argv[1:])
    os.makedirs(args["out"], exist_ok=True)

    world = load_map(args["map"])
    actors = all_actors(world)

    levels = Counter()
    actor_classes = Counter()
    actor_classes_by_level = defaultdict(Counter)
    mesh_use = defaultdict(lambda: {"components": 0, "instances": 0, "levels": Counter(), "component_classes": Counter()})
    material_use = Counter()
    material_objs = {}
    lights = []
    environment = []
    decals = []
    niagara = []
    level_instances = []
    sequences = []
    hidden_in_game = 0

    for actor in actors:
        try:
            level = actor.get_level()
            level_name = path_of(level.get_outer()) if level else "?"
        except Exception as e:
            level_name = "?"
            note_error(f"level of {path_of(actor)}", e)
        cls = actor.get_class().get_name()
        levels[level_name] += 1
        actor_classes[cls] += 1
        actor_classes_by_level[level_name][cls] += 1
        if try_prop(actor, "hidden", False):
            hidden_in_game += 1

        try:
            if isinstance(actor, unreal.LevelInstance):
                level_instances.append({
                    "actor": actor.get_actor_label(), "class": cls, "level": level_name,
                    "world_asset": to_json(try_prop(actor, "world_asset")),
                })
            if cls in ENV_CLASSES or any(cls.startswith(c) for c in ENV_CLASSES):
                env = {"actor": actor.get_actor_label(), "class": cls, "level": level_name, "actor_props": {}}
                comps = actor.get_components_by_class(unreal.ActorComponent)
                env["components"] = [{"class": c.get_class().get_name(), "props": dump_props(c)} for c in comps]
                if cls.startswith("PostProcessVolume"):
                    settings = try_prop(actor, "settings")
                    if settings is not None:
                        d = struct_to_dict(settings, 0)
                        env["post_process_overrides"] = {k: v for k, v in d.items()
                                                         if not k.startswith("override_")
                                                         and d.get("override_" + k) is True}
                    for k in ["unbound", "priority", "blend_weight", "blend_radius", "enabled"]:
                        env["actor_props"][k] = to_json(try_prop(actor, k))
                environment.append(env)
            if cls == "LevelSequenceActor":
                sequences.append({"actor": actor.get_actor_label(), "level": level_name,
                                  "sequence": to_json(try_prop(actor, "level_sequence_asset"))})
        except Exception as e:
            note_error(f"actor {path_of(actor)}", e)

        try:
            for comp in actor.get_components_by_class(unreal.LightComponentBase):
                info = light_info(comp)
                info.update({"actor": actor.get_actor_label(), "level": level_name})
                lights.append(info)
            for comp in actor.get_components_by_class(unreal.DecalComponent):
                decals.append({"actor": actor.get_actor_label(), "level": level_name,
                               "material": to_json(try_prop(comp, "decal_material")),
                               "size": to_json(try_prop(comp, "decal_size"))})
            niagara_cls = getattr(unreal, "NiagaraComponent", None)
            if niagara_cls is not None:
                for comp in actor.get_components_by_class(niagara_cls):
                    niagara.append({"actor": actor.get_actor_label(), "level": level_name,
                                    "asset": to_json(try_prop(comp, "asset"))})
            for comp in actor.get_components_by_class(unreal.StaticMeshComponent):
                mesh = comp.get_editor_property("static_mesh")
                if mesh is None:
                    continue
                mp = path_of(mesh)
                count = 1
                if isinstance(comp, unreal.InstancedStaticMeshComponent):
                    count = comp.get_instance_count()
                use = mesh_use[mp]
                use["components"] += 1
                use["instances"] += count
                use["levels"][level_name] += count
                use["component_classes"][comp.get_class().get_name()] += 1
                n = comp.get_num_materials()
                for i in range(n):
                    m = comp.get_material(i)
                    if m is not None:
                        material_use[path_of(m)] += count
                        material_objs[path_of(m)] = m
        except Exception as e:
            note_error(f"components of {path_of(actor)}", e)

    # ------------------------------------------------------------ メッシュ
    meshes = {}
    for mp, use in mesh_use.items():
        info = {"components": use["components"], "instances": use["instances"],
                "levels": dict(use["levels"]), "component_classes": dict(use["component_classes"])}
        try:
            mesh = unreal.load_asset(mp)
            nanite = try_prop(mesh, "nanite_settings")
            info["nanite"] = bool(try_prop(nanite, "enabled", False)) if nanite is not None else None
            # コマンドレットでは StaticMeshEditorSubsystem が None になるので、アセット自身の関数を使う
            info["lods"] = mesh.get_num_lods()
            info["triangles_lod0"] = mesh.get_num_triangles(0) if hasattr(mesh, "get_num_triangles") else None
            info["sections_lod0"] = mesh.get_num_sections(0)
            info["material_slots"] = [path_of(s.get_editor_property("material_interface"))
                                      for s in try_prop(mesh, "static_materials", [])]
            bounds = mesh.get_bounds()
            info["extent_cm"] = to_json(bounds.box_extent)
        except Exception as e:
            note_error(f"mesh {mp}", e)
        meshes[mp] = info
        for slot in info.get("material_slots", []) or []:
            if slot:
                material_use.setdefault(slot, 0)

    # ------------------------------------------------------------ マテリアル
    registry = unreal.AssetRegistryHelpers.get_asset_registry()
    dep_opts = unreal.AssetRegistryDependencyOptions(include_soft_package_references=True,
                                                     include_hard_package_references=True)

    def package_of(p):
        return p.split(".")[0]

    def deps_of(p):
        try:
            return [str(d) for d in registry.get_dependencies(package_of(p), dep_opts) or []]
        except Exception as e:
            note_error(f"deps {p}", e)
            return []

    materials = {}
    roots = {}
    textures = set()
    for mp in list(material_use.keys()):
        info = {"uses": material_use[mp]}
        try:
            # BP が作る動的 MI(MID)はアセットではないので、コンポーネントから取った実体を使う
            m = material_objs.get(mp) or unreal.load_asset(mp)
            info["class"] = m.get_class().get_name()
            chain = []
            cur = m
            while isinstance(cur, unreal.MaterialInstance):
                parent = cur.get_editor_property("parent")
                if parent is None:
                    break
                chain.append(path_of(parent))
                cur = parent
            info["parent_chain"] = chain
            root = cur
            info["root"] = path_of(root)
            if isinstance(m, unreal.MaterialInstance):
                info["scalars"] = {str(v.parameter_info.name): v.parameter_value
                                   for v in try_prop(m, "scalar_parameter_values", [])}
                info["vectors"] = {str(v.parameter_info.name): to_json(v.parameter_value)
                                   for v in try_prop(m, "vector_parameter_values", [])}
                info["textures"] = {str(v.parameter_info.name): path_of(v.parameter_value)
                                    for v in try_prop(m, "texture_parameter_values", [])}
                for t in info["textures"].values():
                    if t:
                        textures.add(t)
                switches = {}
                try:
                    for name in unreal.MaterialEditingLibrary.get_static_switch_parameter_names(m):
                        switches[str(name)] = unreal.MaterialEditingLibrary.get_material_instance_static_switch_parameter_value(m, name)
                except Exception as e:
                    note_error(f"static switches {mp}", e)
                info["static_switches"] = switches
            rp = path_of(root)
            if root is not None and rp not in roots:
                r = {}
                for k in ["material_domain", "blend_mode", "shading_model", "two_sided", "use_material_attributes",
                          "is_thin_surface", "dithered_lod_transition", "tangent_space_normal",
                          "used_with_nanite", "used_with_instanced_static_meshes", "used_with_virtual_heightfield_mesh",
                          "opacity_mask_clip_value", "translucency_lighting_mode"]:
                    v = try_prop(root, k, "__missing__")
                    if v != "__missing__":
                        r[k] = to_json(v)
                try:
                    r["num_expressions"] = unreal.MaterialEditingLibrary.get_num_material_expressions(root)
                except Exception as e:
                    note_error(f"expr count {rp}", e)
                r["dependencies"] = deps_of(rp)
                roots[rp] = r
        except Exception as e:
            note_error(f"material {mp}", e)
        materials[mp] = info

    # 親マテリアルの依存(MF・テクスチャ・RVT)からテクスチャも拾う
    for rp, r in roots.items():
        for d in r.get("dependencies", []):
            try:
                data = registry.get_assets_by_package_name(d)
                for a in data or []:
                    cls = str(a.asset_class_path.asset_name)
                    if cls.startswith("Texture"):
                        textures.add(str(a.package_name) + "." + str(a.asset_name))
            except Exception as e:
                note_error(f"dep class {d}", e)

    tex_info = {}
    for tp in sorted(textures):
        try:
            t = unreal.load_asset(tp)
            ti = {"class": t.get_class().get_name()}
            for k in ["compression_settings", "srgb", "lod_group", "virtual_texture_streaming", "mip_gen_settings"]:
                v = try_prop(t, k, "__missing__")
                if v != "__missing__":
                    ti[k] = to_json(v)
            if isinstance(t, unreal.Texture2D):
                ti["size"] = [t.blueprint_get_size_x(), t.blueprint_get_size_y()]
            tex_info[tp] = ti
        except Exception as e:
            note_error(f"texture {tp}", e)

    result = {
        "map": args["map"],
        "actor_count": len(actors),
        "hidden_in_game": hidden_in_game,
        "levels": dict(levels),
        "actor_classes": dict(actor_classes.most_common()),
        "actor_classes_by_level": {k: dict(v.most_common()) for k, v in actor_classes_by_level.items()},
        "level_instances": level_instances,
        "meshes": meshes,
        "materials": materials,
        "root_materials": roots,
        "textures": tex_info,
        "lights": lights,
        "environment": environment,
        "decals": decals,
        "niagara": niagara,
        "sequences": sequences,
        "errors": ERRORS,
    }
    out_path = os.path.join(args["out"], "inventory.json")
    with open(out_path, "w", encoding="utf-8") as f:
        json.dump(result, f, ensure_ascii=False, indent=1)
    unreal.log(f"[ue_inventory] wrote {out_path}: actors={len(actors)} meshes={len(meshes)} "
               f"materials={len(materials)} roots={len(roots)} textures={len(tex_info)} errors={len(ERRORS)}")


try:
    main()
except SystemExit:
    raise
except Exception:
    unreal.log_error("[ue_inventory] failed:\n" + traceback.format_exc())
    raise
