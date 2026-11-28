# /// script
# requires-python = ">=3.11"
# dependencies = ["numpy>=1.26", "pillow>=10"]
# ///
"""UE の書き出しパッケージ(ue_export.py の出力)を 1 つの glTF シーンにまとめる(Docs/Design/UeSceneComparison.md §4.2)。

    Engine\\Thirdparty\\uv\\uv.exe run --script Engine/Tools/UeSceneExport/build_gltf_scene.py <package dir> [--inventory <inventory.json>]

出力: <package>/gltf/scene.gltf + scene.bin + textures/*.png、<package>/gltf/build_report.json
Zen では `zen level import-scene <scene.gltf> /Game/<Folder>` で取り込む(glTF の経路 = 右手系・Y 上・m)。

座標変換はこのファイルだけで行う:
- メッシュの頂点は UE の glTF エクスポータが glTF の空間(右手系・Y 上・m)へ変換済み。その対応 = 符号付きの軸の入れ替え P と
  倍率 s を、UE のメッシュ境界(cm)と glb の POSITION の min/max から求め、全メッシュで同じになることを確かめる。
- 配置は UE のワールド行列(行ベクトル規約・cm)。列ベクトルの A・t にして、glTF のノード行列 = [P A P^T | s P t]。
- 法線マップ: UE は DirectX 流(+Y = 画像の下)、glTF は OpenGL 流。G を反転した PNG を書く(Zen の glTF 取り込みが cook で戻す)。
変換できなかったもの(テクスチャの無いマテリアル・役割の分からないパラメータ)は build_report.json に全部書く。
"""

import argparse
import itertools
import json
import math
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ue_names  # noqa: E402

import numpy as np
from PIL import Image

GLB_MAGIC = 0x46546C67
CHUNK_JSON = 0x4E4F534A
CHUNK_BIN = 0x004E4942

# 役割 → UE のパラメータ名の候補(先に見つかったものを使う)。見つからない役割は report に残す。
BASE_COLOR_PARAMS = ["Albedo", "Albedo Texture", "BaseColor", "Base Color", "Diffuse", "Color"]
NORMAL_PARAMS = ["NormalMap", "Normal Texture", "Normal", "Normal Map"]


def read_glb(path):
    with open(path, "rb") as f:
        data = f.read()
    magic, version, length = struct.unpack_from("<III", data, 0)
    if magic != GLB_MAGIC or version != 2:
        raise ValueError(f"glb ではない: {path}")
    offset = 12
    doc, binary = None, b""
    while offset < length:
        chunk_len, chunk_type = struct.unpack_from("<II", data, offset)
        body = data[offset + 8: offset + 8 + chunk_len]
        if chunk_type == CHUNK_JSON:
            doc = json.loads(body.decode("utf-8"))
        elif chunk_type == CHUNK_BIN:
            binary = body
        offset += 8 + chunk_len
    if doc is None:
        raise ValueError(f"JSON チャンクが無い: {path}")
    return doc, binary


COMPONENT_DTYPE = {5120: np.int8, 5121: np.uint8, 5122: np.int16, 5123: np.uint16, 5125: np.uint32, 5126: np.float32}
TYPE_COUNT = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}


def read_accessor(doc, binary, index):
    acc = doc["accessors"][index]
    view = doc["bufferViews"][acc["bufferView"]]
    dtype = np.dtype(COMPONENT_DTYPE[acc["componentType"]])
    n = TYPE_COUNT[acc["type"]]
    start = view.get("byteOffset", 0) + acc.get("byteOffset", 0)
    stride = view.get("byteStride", 0)
    if stride and stride != dtype.itemsize * n:
        rows = [np.frombuffer(binary, dtype=dtype, count=n, offset=start + i * stride) for i in range(acc["count"])]
        return np.stack(rows).astype(np.float32 if dtype == np.float32 else dtype)
    return np.frombuffer(binary, dtype=dtype, count=acc["count"] * n, offset=start).copy()


def ue_rows_to_columns(rows):
    """UE の行ベクトル行列 → 列ベクトルの A(3x3)と t。"""
    a = [[rows[c][r] for c in range(3)] for r in range(3)]
    t = [rows[3][0], rows[3][1], rows[3][2]]
    return a, t


def matmul(x, y):
    return [[sum(x[i][k] * y[k][j] for k in range(3)) for j in range(3)] for i in range(3)]


def transpose(x):
    return [[x[j][i] for j in range(3)] for i in range(3)]


def matvec(x, v):
    return [sum(x[i][k] * v[k] for k in range(3)) for i in range(3)]


def signed_permutations():
    for perm in itertools.permutations(range(3)):
        for signs in itertools.product((1, -1), repeat=3):
            p = [[0, 0, 0] for _ in range(3)]
            for row, (col, sign) in enumerate(zip(perm, signs)):
                p[row][col] = sign
            yield p


def transform_box(p, s, box):
    """UE の AABB(cm)を P・s で写した AABB。"""
    corners = [[box[i][0], box[j][1], box[k][2]] for i in (0, 1) for j in (0, 1) for k in (0, 1)]
    pts = [[s * c for c in matvec(p, v)] for v in corners]
    return [[min(q[a] for q in pts) for a in range(3)], [max(q[a] for q in pts) for a in range(3)]]


def box_error(a, b):
    return max(abs(a[i][k] - b[i][k]) for i in range(2) for k in range(3))


def glb_position_box(doc):
    lo, hi = [float("inf")] * 3, [float("-inf")] * 3
    for mesh in doc.get("meshes", []):
        for prim in mesh["primitives"]:
            acc = doc["accessors"][prim["attributes"]["POSITION"]]
            for k in range(3):
                lo[k] = min(lo[k], acc["min"][k])
                hi[k] = max(hi[k], acc["max"][k])
    return [lo, hi]


def solve_basis(samples, scale):
    """全サンプルで最大誤差が最小になる P を選ぶ。誤差も返す。"""
    best = None
    for p in signed_permutations():
        err = max(box_error(transform_box(p, scale, ue), gl) for ue, gl in samples)
        if best is None or err < best[1]:
            best = (p, err)
    return best


class SceneBuilder:
    def __init__(self, out_dir):
        self.out_dir = out_dir
        self.doc = {"asset": {"version": "2.0", "generator": "Zen UeSceneExport/build_gltf_scene.py"},
                    "scene": 0, "scenes": [{"nodes": []}], "nodes": [], "meshes": [], "materials": [],
                    "textures": [], "images": [], "samplers": [{"magFilter": 9729, "minFilter": 9987, "wrapS": 10497, "wrapT": 10497}],
                    "accessors": [], "bufferViews": [], "buffers": []}
        self.bin = bytearray()
        self.image_index = {}
        self.material_index = {}
        self.normals_filled = 0

    def add_glb_geometry(self, doc, binary):
        """glb の bufferView / accessor を取り込み、メッシュの primitive(属性と index だけ)を返す。"""
        base_offset = len(self.bin)
        self.bin += binary
        while len(self.bin) % 4:
            self.bin += b"\0"
        view_map = {}
        for i, view in enumerate(doc.get("bufferViews", [])):
            v = dict(view)
            v["buffer"] = 0
            v["byteOffset"] = view.get("byteOffset", 0) + base_offset
            view_map[i] = len(self.doc["bufferViews"])
            self.doc["bufferViews"].append(v)
        acc_map = {}
        for i, acc in enumerate(doc.get("accessors", [])):
            a = dict(acc)
            if "bufferView" in a:
                a["bufferView"] = view_map[a["bufferView"]]
            acc_map[i] = len(self.doc["accessors"])
            self.doc["accessors"].append(a)
        prims = []
        for mesh in doc.get("meshes", []):
            for prim in mesh["primitives"]:
                q = {"attributes": {k: acc_map[v] for k, v in prim["attributes"].items()}}
                if "indices" in prim:
                    q["indices"] = acc_map[prim["indices"]]
                if "mode" in prim:
                    q["mode"] = prim["mode"]
                if "NORMAL" not in prim["attributes"]:
                    # UE のエクスポータは primitive の一部だけ NORMAL を出さないことがある。面積重みの頂点法線で埋める
                    q["attributes"]["NORMAL"] = self._computed_normals(doc, binary, prim)
                    self.normals_filled += 1
                q["_src_material"] = prim.get("material")
                prims.append(q)
        return prims

    def _computed_normals(self, doc, binary, prim):
        pos = read_accessor(doc, binary, prim["attributes"]["POSITION"]).reshape(-1, 3)
        if "indices" in prim:
            idx = read_accessor(doc, binary, prim["indices"]).astype(np.int64).reshape(-1, 3)
        else:
            idx = np.arange(len(pos), dtype=np.int64).reshape(-1, 3)
        face = np.cross(pos[idx[:, 1]] - pos[idx[:, 0]], pos[idx[:, 2]] - pos[idx[:, 0]])
        # UE の glTF は 3 頂点 / 三角形(溶接なし)で来るので、頂点番号ごとに足すと面法線(平坦)になる(MeshletCookQuality.md §110.5: 街灯 02_01 が位置あたり 6 頂点・
        # 法線の割れ 100% で取り込まれた原因)。位置(量子化)で溶接してから面積重みで足し、滑らかな法線にする。
        key = np.round(pos * 1.0e4).astype(np.int64)
        _, inverse = np.unique(key, axis=0, return_inverse=True)
        inverse = inverse.reshape(-1)
        accum = np.zeros((int(inverse.max()) + 1, 3), dtype=np.float64)
        for k in range(3):
            np.add.at(accum, inverse[idx[:, k]], face.astype(np.float64))
        normals = accum[inverse].astype(np.float32)
        length = np.linalg.norm(normals, axis=1, keepdims=True)
        normals = np.where(length > 1e-12, normals / np.maximum(length, 1e-12), np.array([0.0, 1.0, 0.0], dtype=np.float32))
        data = normals.astype(np.float32).tobytes()
        offset = len(self.bin)
        self.bin += data
        self.doc["bufferViews"].append({"buffer": 0, "byteOffset": offset, "byteLength": len(data), "target": 34962})
        self.doc["accessors"].append({"bufferView": len(self.doc["bufferViews"]) - 1, "componentType": 5126,
                                      "count": int(len(normals)), "type": "VEC3"})
        return len(self.doc["accessors"]) - 1

    def image(self, png_path, flip_green):
        key = (png_path, flip_green)
        if key in self.image_index:
            return self.image_index[key]
        if flip_green:
            # 4K が多いので、書き直すのは G を反転する法線マップだけ
            tex_dir = os.path.join(self.out_dir, "textures")
            os.makedirs(tex_dir, exist_ok=True)
            name = os.path.splitext(os.path.basename(png_path))[0] + "_gl.png"
            dst = os.path.join(tex_dir, name)
            if not os.path.exists(dst):
                img = Image.open(png_path).convert("RGB")
                r, g, b = img.split()
                g = g.point(lambda x: 255 - x)
                Image.merge("RGB", (r, g, b)).save(dst)
            uri = "textures/" + name
        else:
            uri = os.path.relpath(png_path, self.out_dir).replace(os.sep, "/")
        self.doc["images"].append({"uri": uri})
        self.doc["textures"].append({"sampler": 0, "source": len(self.doc["images"]) - 1})
        idx = len(self.doc["textures"]) - 1
        self.image_index[key] = idx
        return idx

    def finish(self):
        self.doc["buffers"] = [{"uri": "scene.bin", "byteLength": len(self.bin)}]
        for mesh in self.doc["meshes"]:
            for prim in mesh["primitives"]:
                prim.pop("_src_material", None)
        with open(os.path.join(self.out_dir, "scene.bin"), "wb") as f:
            f.write(self.bin)
        with open(os.path.join(self.out_dir, "scene.gltf"), "w", encoding="utf-8") as f:
            json.dump(self.doc, f, ensure_ascii=False)


def enum_name(value):
    """UE の列挙値の名前。古い書き出しは "<BlendMode.BLEND_MASKED: 1>" の形で入っているので、そこからも取り出す。"""
    if not value:
        return None
    text = str(value)
    if text.startswith("<") and "." in text:
        return text.split(".", 1)[1].split(":", 1)[0]
    return text


def pick_param(params, candidates):
    for c in candidates:
        if params.get(c):
            return c, params[c]
    return None, None


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("package", help="ue_export.py の出力フォルダ")
    ap.add_argument("--inventory", help="ue_inventory.py の inventory.json(メッシュのスロットごとの既定マテリアル)", required=True)
    ap.add_argument("--max-basis-error-m", type=float, default=0.01, help="軸の対応を検査するときの許容誤差(m)")
    args = ap.parse_args()

    pkg = args.package
    load = lambda name: json.load(open(os.path.join(pkg, name), encoding="utf-8"))
    placements = load("placements.json")["placements"]
    meshes = load("meshes.json")
    materials = load("materials.json")
    textures = load("textures.json")
    inventory = json.load(open(args.inventory, encoding="utf-8"))
    report = {"basis": None, "missing_meshes": [], "basis_outliers": [], "materials": {}, "slot_mismatch": [],
              "unmapped_textures": {}, "translucent_approximated": [], "counts": {}}

    out_dir = os.path.join(pkg, "gltf")
    os.makedirs(out_dir, exist_ok=True)
    builder = SceneBuilder(out_dir)

    # 1) glb を読み、軸の対応を求める
    glbs = {}
    for mp, info in meshes.items():
        if "file" not in info:
            report["missing_meshes"].append({"mesh": mp, "reason": "UE で書き出せていない"})
            continue
        glbs[mp] = read_glb(os.path.join(pkg, info["file"]))
    samples = [(meshes[mp]["bounds_cm"], glb_position_box(doc)) for mp, (doc, _) in glbs.items()]
    scale = 0.01
    p, err = solve_basis(samples[:64], scale)
    for (mp, (doc, _)), (ue, gl) in zip(glbs.items(), samples):
        e = box_error(transform_box(p, scale, ue), gl)
        if e > args.max_basis_error_m:
            report["basis_outliers"].append({"mesh": mp, "error_m": e})
    report["basis"] = {"P": p, "scale": scale, "max_error_m_first64": err}
    if err > args.max_basis_error_m:
        sys.exit(f"UE とエクスポータの軸の対応が決まらない(最小誤差 {err:.4f} m)。build_report を見る")
    pt = transpose(p)

    # 2) マテリアル(UE のパス → glTF の material)
    def material_for(ue_path):
        if ue_path in builder.material_index:
            return builder.material_index[ue_path]
        info = materials.get(ue_path, {})
        tex_params = info.get("textures", {})
        m = {"name": ue_path.split(".")[-1] if ue_path else "None",
             "pbrMetallicRoughness": {"metallicFactor": 0.0, "roughnessFactor": 1.0}}
        used = []
        name, tp = pick_param(tex_params, BASE_COLOR_PARAMS)
        if tp and textures.get(tp, {}).get("file"):
            m["pbrMetallicRoughness"]["baseColorTexture"] = {"index": builder.image(os.path.join(pkg, textures[tp]["file"]), False)}
            used.append(name)
        name, tp = pick_param(tex_params, NORMAL_PARAMS)
        if tp and textures.get(tp, {}).get("file"):
            m["normalTexture"] = {"index": builder.image(os.path.join(pkg, textures[tp]["file"]), True)}
            used.append(name)
        blend = enum_name(info.get("blend_mode"))
        if blend == "BLEND_MASKED":
            m["alphaMode"] = "MASK"
        elif blend in ("BLEND_TRANSLUCENT", "BLEND_ADDITIVE", "BLEND_MODULATE"):
            # 霧の板・ガラス。UE のグラフは写せないので、薄い半透明で置く(GBuffer の層には出ない = UE と同じ)
            m["alphaMode"] = "BLEND"
            m["pbrMetallicRoughness"]["baseColorFactor"] = [1.0, 1.0, 1.0, 0.25]
            report["translucent_approximated"].append(ue_path)
        if info.get("two_sided"):
            m["doubleSided"] = True
        unmapped = {k: v for k, v in tex_params.items() if v and k not in used}
        if unmapped:
            report["unmapped_textures"][ue_path] = unmapped
        report["materials"][ue_path] = {"root": info.get("root"), "used": used,
                                        "has_base_color": "baseColorTexture" in m["pbrMetallicRoughness"]}
        builder.doc["materials"].append(m)
        idx = len(builder.doc["materials"]) - 1
        builder.material_index[ue_path] = idx
        return idx

    # 3) メッシュ(形状は 1 回だけ取り込み、マテリアルの組み合わせごとに glTF の mesh を作る)
    geometry = {}
    mesh_variant = {}
    variant_count = {}  # UE のメッシュ → 作った組み合わせの数(メッシュ名の番号)
    inv_meshes = inventory.get("meshes", {})

    def mesh_for(mp, mats):
        key = (mp, tuple(mats))
        if key in mesh_variant:
            return mesh_variant[key]
        if mp not in geometry:
            doc, binary = glbs[mp]
            geometry[mp] = (builder.add_glb_geometry(doc, binary), doc)
        prims, doc = geometry[mp]
        slot_defaults = inv_meshes.get(mp, {}).get("material_slots") or []
        out_prims = []
        for prim in prims:
            q = {k: v for k, v in prim.items() if k != "_src_material"}
            # primitive → スロット: エクスポータは glb の materials をスロット順に並べる(material = スロット番号)。
            # glb の materials 数がスロット数と違うメッシュは対応が保証できないので report に出す。
            slot = None
            src = prim["_src_material"]
            if src is not None and len(doc.get("materials", [])) == len(slot_defaults):
                slot = src
            if slot is None or slot >= len(mats):
                report["slot_mismatch"].append({"mesh": mp, "primitive": prims.index(prim),
                                                "glb_material": None if src is None else doc["materials"][src].get("name")})
                slot = 0
            q["material"] = material_for(mats[slot] if mats else None)
            out_prims.append(q)
        # メッシュ名 = UE のパッケージパスをつないだもの(テクスチャのファイル名と同じ規約。ue_names.safe_name)。同じメッシュの
        # マテリアルの組み合わせ違いは 2 個目から __v2, __v3 …。`zen level import-scene --mesh-names-from-mesh` で、この名前が
        # Zen のメッシュ資産の名前になる(付けないと、最初に使ったアクタの名前になる)。
        variant = variant_count.get(mp, 0)
        variant_count[mp] = variant + 1
        builder.doc["meshes"].append({"name": ue_names.mesh_variant_name(mp, variant), "primitives": out_prims})
        idx = len(builder.doc["meshes"]) - 1
        mesh_variant[key] = idx
        return idx

    # 4) ノード
    skipped = 0
    for pl in placements:
        if pl["mesh"] not in glbs:
            skipped += 1
            continue
        a, t = ue_rows_to_columns(pl["matrix"])
        r = matmul(matmul(p, a), pt)
        tr = [scale * c for c in matvec(p, t)]
        matrix = [r[0][0], r[1][0], r[2][0], 0.0,
                  r[0][1], r[1][1], r[2][1], 0.0,
                  r[0][2], r[1][2], r[2][2], 0.0,
                  tr[0], tr[1], tr[2], 1.0]
        builder.doc["nodes"].append({"name": pl["actor"], "mesh": mesh_for(pl["mesh"], pl["materials"]), "matrix": matrix})
        builder.doc["scenes"][0]["nodes"].append(len(builder.doc["nodes"]) - 1)

    # 5) カメラ(あれば): UE の位置・回転・横 FOV → Zen の camera.set x y z yaw pitch fovY
    #    Zen の自由カメラは yaw 0 で -Z を向き、pitch 正で上を向く(EditorViewportClient::ApplyRotation)。FOV は縦。
    cameras_path = os.path.join(pkg, "cameras.json")
    if os.path.exists(cameras_path):
        zen_cams = []
        for cam in json.load(open(cameras_path, encoding="utf-8")):
            pitch, yaw = (math.radians(v) for v in cam["rotation_deg"][:2])
            forward_ue = [math.cos(pitch) * math.cos(yaw), math.cos(pitch) * math.sin(yaw), math.sin(pitch)]
            f = matvec(p, forward_ue)
            pos = [scale * c for c in matvec(p, cam["location_cm"])]
            aspect = 16.0 / 9.0
            fov_y = 2.0 * math.atan(math.tan(math.radians(cam["fov_h_deg"]) / 2.0) / aspect)
            z_yaw = math.degrees(math.atan2(-f[0], -f[2]))
            z_pitch = math.degrees(math.asin(max(-1.0, min(1.0, f[1]))))
            zen_cams.append({"name": cam["name"], "camera_set": f"camera.set {pos[0]:.4f} {pos[1]:.4f} {pos[2]:.4f} "
                                                                f"{z_yaw:.4f} {z_pitch:.4f} {math.degrees(fov_y):.4f}"})
            if cam.get("rotation_deg", [0, 0, 0])[2] != 0:
                report.setdefault("camera_warnings", []).append(f"{cam['name']}: roll は Zen の camera.set で表せない")
        with open(os.path.join(out_dir, "cameras_zen.json"), "w", encoding="utf-8") as fp:
            json.dump(zen_cams, fp, ensure_ascii=False, indent=1)

    builder.finish()
    report["counts"] = {"nodes": len(builder.doc["nodes"]), "meshes": len(builder.doc["meshes"]), "geometry": len(geometry),
                        "materials": len(builder.doc["materials"]), "textures": len(builder.doc["textures"]),
                        "skipped_placements": skipped, "normals_filled": builder.normals_filled, "bin_mb": round(len(builder.bin) / 1e6, 1)}
    with open(os.path.join(out_dir, "build_report.json"), "w", encoding="utf-8") as f:
        json.dump(report, f, ensure_ascii=False, indent=1)
    print(json.dumps({"counts": report["counts"], "basis": report["basis"], "basis_outliers": len(report["basis_outliers"]),
                      "missing_meshes": len(report["missing_meshes"]), "slot_mismatch": len(report["slot_mismatch"]),
                      "materials_without_base_color": sum(1 for v in report["materials"].values() if not v["has_base_color"]),
                      "materials_with_unmapped_textures": len(report["unmapped_textures"])}, ensure_ascii=False, indent=1))


if __name__ == "__main__":
    main()
