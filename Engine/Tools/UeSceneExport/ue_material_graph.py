# UE のマテリアル(アセットのノードグラフ)を JSON に書き出す(Docs/Design/UeSceneComparison.md P3: マテリアルの対応表を作るため)。
#
# UE の Python 環境で動かす(uv ではない)。UE の公開 Python API(MaterialEditingLibrary)だけを使い、読むのはアセットのデータだけ。
#   UnrealEditor-Cmd.exe <uproject> -run=pythonscript -script="<this.py> --out <dir> <material or function path>..."
# プロジェクトのマテリアル関数(/Game/...)は中身も辿る。エンジン同梱の関数(/Engine/...)は名前と入出力だけ記録する。
# 出力: <out>/<name>.json(nodes: id・クラス・主な値・入力の接続 / outputs: マテリアル属性 → ノード)

import json
import os
import sys
import traceback
import warnings

import unreal

warnings.filterwarnings("ignore", category=DeprecationWarning)
MEL = unreal.MaterialEditingLibrary

PROPERTIES = ["MP_BASE_COLOR", "MP_METALLIC", "MP_SPECULAR", "MP_ROUGHNESS", "MP_ANISOTROPY", "MP_EMISSIVE_COLOR",
              "MP_OPACITY", "MP_OPACITY_MASK", "MP_NORMAL", "MP_TANGENT", "MP_WORLD_POSITION_OFFSET",
              "MP_SUBSURFACE_COLOR", "MP_AMBIENT_OCCLUSION", "MP_REFRACTION", "MP_PIXEL_DEPTH_OFFSET",
              "MP_SHADING_MODEL", "MP_DISPLACEMENT"]
SIMPLE_KEYS = ["parameter_name", "group", "default_value", "r", "g", "b", "a", "constant", "texture", "sampler_type",
               "material_function", "code", "description", "output_type", "coordinate_index", "u_tiling", "v_tiling",
               "const_a", "const_b", "const_coordinate", "speed_x", "speed_y", "collection", "mask_r", "mask_g", "mask_b", "mask_a",
               "default_value_a", "default_value_b", "exponent", "threshold", "red", "green", "blue", "alpha", "input_name",
               "world_position_shader_offset", "space", "transform_source_type", "transform_type", "source", "destination",
               "is_default_enabled", "default_value_bool", "chosen_index", "variable_name"]


def plain(v):
    if v is None or isinstance(v, (bool, int, float, str)):
        return v
    if isinstance(v, unreal.EnumBase):
        return v.name
    if isinstance(v, (unreal.Name, unreal.Text)):
        return str(v)
    if isinstance(v, unreal.LinearColor):
        return [v.r, v.g, v.b, v.a]
    if isinstance(v, unreal.Object):
        return v.get_path_name()
    if isinstance(v, unreal.StructBase):
        out = {}
        for k in ("parameter_name", "name", "x", "y", "z", "w"):
            try:
                out[k] = plain(v.get_editor_property(k))
            except Exception:
                pass
        return out or str(v)
    return str(v)


def describe(expr):
    info = {"class": expr.get_class().get_name()}
    for k in SIMPLE_KEYS:
        try:
            info[k] = plain(expr.get_editor_property(k))
        except Exception:
            pass
    return info


def dump_graph(owner, expressions, is_function):
    ids = {}
    for e in expressions:
        ids[e.get_path_name()] = f"n{len(ids)}"
    nodes = []
    for e in expressions:
        node = {"id": ids[e.get_path_name()]}
        node.update(describe(e))
        try:
            names = [str(n) for n in MEL.get_material_expression_input_names(e)]
            inputs = (MEL.get_inputs_for_material_function_expression(owner, e) if is_function
                      else MEL.get_inputs_for_material_expression(owner, e))
            conns = {}
            for i, src in enumerate(inputs):
                if src is None:
                    continue
                name = names[i] if i < len(names) else f"in{i}"
                try:
                    out_name = str(MEL.get_input_node_output_name_for_material_expression(e, src))
                except Exception:
                    out_name = ""
                conns[name] = {"from": ids.get(src.get_path_name(), src.get_path_name()), "output": out_name}
            node["inputs"] = conns
        except Exception as ex:
            node["inputs_error"] = str(ex)
        nodes.append(node)
    return nodes, ids


def main():
    argv = sys.argv[1:]
    out_dir = argv[argv.index("--out") + 1]
    targets = [a for i, a in enumerate(argv) if a != "--out" and (i == 0 or argv[i - 1] != "--out")]
    os.makedirs(out_dir, exist_ok=True)
    done = set()
    queue = list(targets)
    engine_functions = {}
    while queue:
        path = queue.pop(0)
        if path in done:
            continue
        done.add(path)
        try:
            asset = unreal.load_asset(path)
            is_function = isinstance(asset, unreal.MaterialFunction)
            expressions = MEL.get_material_function_expressions(asset) if is_function else MEL.get_material_expressions(asset)
            nodes, ids = dump_graph(asset, expressions, is_function)
            result = {"path": path, "kind": "function" if is_function else "material", "nodes": nodes}
            if not is_function:
                outs = {}
                for prop in PROPERTIES:
                    try:
                        src = MEL.get_material_property_input_node(asset, getattr(unreal.MaterialProperty, prop))
                    except Exception:
                        continue
                    if src is not None:
                        outs[prop] = {"from": ids.get(src.get_path_name(), src.get_path_name()),
                                      "output": str(MEL.get_material_property_input_node_output_name(asset, getattr(unreal.MaterialProperty, prop)))}
                result["outputs"] = outs
                for k in ["blend_mode", "shading_model", "two_sided", "opacity_mask_clip_value", "use_material_attributes"]:
                    try:
                        result[k] = plain(asset.get_editor_property(k))
                    except Exception:
                        pass
            for n in nodes:
                fn = n.get("material_function")
                if isinstance(fn, str) and fn:
                    if fn.startswith("/Game/"):
                        queue.append(fn)
                    else:
                        engine_functions.setdefault(fn, []).append(path)
            name = path.split(".")[-1]
            with open(os.path.join(out_dir, name + ".json"), "w", encoding="utf-8") as f:
                json.dump(result, f, ensure_ascii=False, indent=1)
        except Exception:
            with open(os.path.join(out_dir, "errors.txt"), "a", encoding="utf-8") as f:
                f.write(path + "\n" + traceback.format_exc() + "\n")
    with open(os.path.join(out_dir, "_engine_functions.json"), "w", encoding="utf-8") as f:
        json.dump(engine_functions, f, ensure_ascii=False, indent=1)
    unreal.log(f"[ue_material_graph] wrote {len(done)} graphs, engine functions {len(engine_functions)}")


main()
