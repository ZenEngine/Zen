# /// script
# requires-python = ">=3.11"
# ///
"""マテリアルを UE と Zen で同じ条件で比べるための 1 m 四方の平面(glTF)を書く(UeSceneComparison_Findings.md F-023)。

    Engine\\Thirdparty\\uv\\uv.exe run --script Engine/Tools/UeSceneExport/make_test_plane.py <out.gltf>

Y が上・+Z を向く(Zen の座標)。UV は左上 (0,0)・右下 (1,1)。材質名 InteriorPlane。
Zen: `zen level import-scene <out.gltf> <フォルダ> --no-environment` でレベルにし、M_InteriorPlane を比べたいグラフで置き換える。
UE: `ue_capture.py --new-level --spawn-mesh <out.gltf> <マテリアル>`(取り込みも配置も撮影のプロセスの中だけ。保存しない)。
カメラの対応は cameras_zen.json と同じ(UE の (x, y, z) cm = Zen の (x, z, y) m × 100、Zen の yaw = -90 - UE の yaw)。
"""
import base64, json, struct, sys
pos = [(-0.5, 0.5, 0), (0.5, 0.5, 0), (0.5, -0.5, 0), (-0.5, -0.5, 0)]
uv = [(0, 0), (1, 0), (1, 1), (0, 1)]
nrm = [(0, 0, 1)] * 4
idx = [0, 3, 2, 0, 2, 1]  # 反時計回り(+Z から見て)
b = b"".join(struct.pack("<3f", *p) for p in pos) + b"".join(struct.pack("<3f", *n) for n in nrm) \
    + b"".join(struct.pack("<2f", *t) for t in uv) + b"".join(struct.pack("<H", i) for i in idx)
gltf = {
 "asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}],
 "nodes": [{"mesh": 0, "name": "InteriorPlane"}],
 "materials": [{"name": "InteriorPlane", "pbrMetallicRoughness": {"baseColorFactor": [0.5, 0.5, 0.5, 1]}}],
 "meshes": [{"name": "InteriorPlane", "primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2}, "indices": 3, "material": 0}]}],
 "buffers": [{"byteLength": len(b), "uri": "data:application/octet-stream;base64," + base64.b64encode(b).decode()}],
 "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": 48}, {"buffer": 0, "byteOffset": 48, "byteLength": 48},
                 {"buffer": 0, "byteOffset": 96, "byteLength": 32}, {"buffer": 0, "byteOffset": 128, "byteLength": 12}],
 "accessors": [{"bufferView": 0, "componentType": 5126, "count": 4, "type": "VEC3", "min": [-0.5, -0.5, 0], "max": [0.5, 0.5, 0]},
               {"bufferView": 1, "componentType": 5126, "count": 4, "type": "VEC3"},
               {"bufferView": 2, "componentType": 5126, "count": 4, "type": "VEC2"},
               {"bufferView": 3, "componentType": 5123, "count": 6, "type": "SCALAR"}],
}
json.dump(gltf, open(sys.argv[1], "w"), indent=1)
print("ok")
