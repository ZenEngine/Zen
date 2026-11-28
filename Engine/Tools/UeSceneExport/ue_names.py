"""UE の資産パス ↔ 書き出しファイル / Zen の資産の名前の規則(1 か所)。

UE 側の書き出し(ue_export.py。UE の Python で動くのでこのモジュールは読めない)が glb / png のファイル名に使う `safe_name` と
**同じ規則**を、UE の外で動く道具(build_gltf_scene.py のメッシュ名・compare_memory.py の突き合わせの鍵)が使う。
ue_export.py の safe_name を変えたら、ここも同じに直す(test_ue_names.py が例で固定している)。
"""
import re


def safe_name(asset_path):
    """/Game/Venice/Env/sm_X.sm_X → Venice_Env_sm_X(フォルダ違いの同名を区別する)。/Engine/A/B.B → Engine_A_B。"""
    package = asset_path.split(".")[0]
    package = re.sub(r"^/(Game|Engine)/", lambda m: "" if m.group(1) == "Game" else "Engine_", package)
    return re.sub(r"[^A-Za-z0-9_]", "_", package)


def leaf_name(asset_path):
    """/Game/Venice/Env/sm_X.sm_X → sm_X(末尾の名前。資産名がパスを持たない取り込みの予備の鍵)。"""
    return asset_path.split(".")[0].rstrip("/").split("/")[-1]


# 同じメッシュをマテリアルの組み合わせ違いで複数の glTF メッシュにするとき、2 個目以降に付ける接尾辞(1 個目は付けない)。
VARIANT_SEPARATOR = "__v"


def mesh_variant_name(asset_path, variant_index):
    """メッシュの資産名(0 始まりの組み合わせ番号)。0 → Venice_Env_sm_X、1 → Venice_Env_sm_X__v2。"""
    base = safe_name(asset_path)
    return base if variant_index == 0 else f"{base}{VARIANT_SEPARATOR}{variant_index + 1}"


def strip_mesh_variant(name):
    """mesh_variant_name の逆(接尾辞を外す)。接尾辞が無ければそのまま。"""
    head, separator, tail = name.rpartition(VARIANT_SEPARATOR)
    return head if separator and tail.isdigit() else name
