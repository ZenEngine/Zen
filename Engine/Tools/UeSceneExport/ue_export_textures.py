# UE のテクスチャを名前で指定して書き出す(Docs/Design/UeSceneComparison.md。Findings F-023: マテリアルのグラフに直接埋め込まれた
# テクスチャ = ue_export.py の materials.json / textures.json に載らないもの)。
#
# UE の Python 環境で動かす(uv ではない)。UE の公開 Python API(AssetExportTask と標準のエクスポータ)だけを使う。
#   UnrealEditor.exe <uproject> -ExecCmds="py <this.py> --out <dir> [--wait-ticks N] <texture path>..."
# エディタ本体で動かす。TextureCube の .hdr エクスポータはレンダーターゲットへ描いてから書くので、描画の無いコマンドレット
# (UnrealEditor-Cmd -run=pythonscript)では大きさ 0 のアサートで落ちる。読み込んですぐ書くとテクスチャのビルドが終わる前の
# 仮のもの(64×32)が描かれるため、エディタを N フレーム回してから書き、終わったらエディタを閉じる(UE 5.8 で確認)。
# -ExecutePythonScript はスクリプトが戻った直後に閉じてフレームが回らないので使わない。
#
# 出力: <out>/textures/<name>.png(Texture2D)・<out>/textures/<name>.hdr(TextureCube。緯度経度の Radiance HDR = Zen の
#       TextureCube の取り込みがそのまま受ける形)と、<out>/extra_textures.json(パス → {class, file, size / srgb など})。
#       既存の textures.json には書き足さない(混ぜない)。

import json
import os
import sys
import traceback
import warnings

import unreal

warnings.filterwarnings("ignore", category=DeprecationWarning)


def safe_name(path):
    return path.split("/")[-1].split(".")[-1]


def to_plain(v):
    if v is None or isinstance(v, (bool, int, float, str)):
        return v
    if isinstance(v, unreal.EnumBase):
        return v.name
    return str(v)


def export_one(tp, out_dir):
    info = {}
    t = unreal.load_asset(tp)
    if t is None:
        raise RuntimeError("アセットを開けない")
    info["class"] = t.get_class().get_name()
    for k in ["compression_settings", "srgb", "lod_group"]:
        try:
            info[k] = to_plain(t.get_editor_property(k))
        except Exception:
            pass
    if isinstance(t, unreal.TextureCube):
        file_name = safe_name(tp) + ".hdr"
        exporter = unreal.TextureCubeExporterHDR()
    elif isinstance(t, unreal.Texture2D):
        file_name = safe_name(tp) + ".png"
        exporter = unreal.TextureExporterPNG()
        info["size"] = [t.blueprint_get_size_x(), t.blueprint_get_size_y()]
    else:
        raise RuntimeError(f"{info['class']} は書き出さない(Texture2D / TextureCube だけ)")
    task = unreal.AssetExportTask()
    task.set_editor_property("object", t)
    task.set_editor_property("filename", os.path.join(out_dir, file_name))
    task.set_editor_property("automated", True)
    task.set_editor_property("prompt", False)
    task.set_editor_property("replace_identical", True)
    task.set_editor_property("exporter", exporter)
    if not unreal.Exporter.run_asset_export_task(task):
        raise RuntimeError("書き出しが失敗を返した: " + "; ".join(str(e) for e in task.get_editor_property("errors")))
    info["file"] = "textures/" + file_name
    if file_name.endswith(".hdr"):
        info["hdr_size"] = hdr_size(os.path.join(out_dir, file_name))  # 仮のテクスチャを描いていないかの確認用
    return info


def hdr_size(path):
    with open(path, "rb") as f:
        head = f.read(256)
    for line in head.split(b"\n"):
        parts = line.split()
        if len(parts) == 4 and parts[0] in (b"-Y", b"+Y"):
            return [int(parts[3]), int(parts[1])]
    return None


def take_option(argv, name, default):
    if name not in argv:
        return default
    i = argv.index(name)
    value = argv[i + 1]
    del argv[i:i + 2]
    return value


def export_all(out, paths):
    out_dir = os.path.join(out, "textures")
    os.makedirs(out_dir, exist_ok=True)
    result, errors = {}, []
    for tp in paths:
        try:
            result[tp] = export_one(tp, out_dir)
            unreal.log(f"[ue_export_textures] {tp} -> {result[tp]['file']}")
        except Exception as e:
            errors.append({"texture": tp, "error": str(e), "trace": traceback.format_exc()[-800:]})
            unreal.log_error(f"[ue_export_textures] {tp}: {e}")
    with open(os.path.join(out, "extra_textures.json"), "w", encoding="utf-8") as f:
        json.dump({"textures": result, "errors": errors}, f, ensure_ascii=False, indent=1)



def main():
    argv = sys.argv[1:]
    out = take_option(argv, "--out", None)
    wait_ticks = int(take_option(argv, "--wait-ticks", "300"))
    if out is None or not argv:
        raise SystemExit("--out <dir> <texture path>... が要る")
    for tp in argv:
        unreal.load_asset(tp)  # 先に読み込んでビルドを始めさせる
    state = {"ticks": 0}

    def on_tick(_dt):
        state["ticks"] += 1
        if state["ticks"] < wait_ticks:
            return
        unreal.unregister_slate_post_tick_callback(state["handle"])
        try:
            export_all(out, argv)
        except Exception:
            unreal.log_error("[ue_export_textures] " + traceback.format_exc())
        unreal.SystemLibrary.quit_editor()

    state["handle"] = unreal.register_slate_post_tick_callback(on_tick)


try:
    main()
except Exception:
    unreal.log_error("[ue_export_textures] " + traceback.format_exc())
    unreal.SystemLibrary.quit_editor()
