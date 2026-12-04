# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""UE の memreport と Zen の GPU メモリのダンプを突き合わせる(Docs/Design/UeSceneComparison.md「メモリの比較」)。

    Engine\\Thirdparty\\uv\\uv.exe run --script Engine/Tools/UeSceneExport/compare_memory.py \\
        --ue <xxx.memreport> --zen <Saved/GpuMemory/xxx.json> --assets-root <Project>/Assets [--out report.md] [--top 40]

入力:
- UE: `memreport -full` の出力(テクスチャの一覧 `ListTextures`・統計 `Mem FromReport`・`r.DumpRenderTargetPoolMemory` の節を読む)。
- Zen: `gpu.memdump` の JSON(形式 "zen.gpu-memory" 版 2 以上。`streaming.textures[]` と `capture` を読む)。
- 資産のルート: ダンプの `assetId` を資産のパスへ引くために `*.znasset` のヘッダ(GUID)を走査する。

出力(Markdown)は 3 節: 条件(違いは警告)/ 合計 / テクスチャ 1 枚ずつ。突き合わなかったもの・曖昧なものは件数とバイト数を必ず出す。
数字の物差し: UE の一覧の KB もZen のタイル(64 KB)も GPU 上の大きさ。Zen は mip tail が 1 タイル以上なので、小さいテクスチャは
UE より大きく出る(下限の違い)。Zen の `wanted` は距離と画面の大きさの見積もりで、視錐台の外・遮蔽されている物は 1 段粗く数える(見えているものだけではない)。
"""

import argparse
import json
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ue_names  # noqa: E402

MB = 1024 * 1024
KB = 1024

# Zen の取り込みで資産のファイル名に付く接尾辞(UE の名前には無い)。法線は向きを変えて `_gl` が付く。
ZEN_NAME_SUFFIXES = ("_gl",)

REQUIRED_UE_SECTIONS = ("Mem FromReport", "ListTextures", "r.DumpRenderTargetPoolMemory")


class InputError(Exception):
    """入力が足りない・形式が違う(何が無いかを伝えて非ゼロ終了する)。"""


# ---------------------------------------------------------------------------------------------------------------------
# UE の memreport
# ---------------------------------------------------------------------------------------------------------------------

_SECTION_BEGIN = re.compile(r'^MemReport: Begin command "(.+)"\s*$')
_SECTION_END = re.compile(r'^MemReport: End command "(.+)"\s*$')
_STAT_LINE = re.compile(r"^\s*([\d.]+)MB\s+-\s+(.+?)\s+-\s+((?:STAT|MCR)_\w+)\s+-\s+STATGROUP_")
_TEXTURE_LINE = re.compile(
    r"^(\d+)x(\d+) \((\d+) KB, (-?\d+)\), (\d+)x(\d+) \((\d+) KB\), (\w+), (\w+), (.+), "
    r"(YES|NO), (YES|NO), (YES|NO), (\d+), (\d+), (YES|NO)\s*$")
_RT_LINE = re.compile(r"^\s*([\d.]+)MB\s+(\d+)x\s*(\d+)(?:x\s*(\d+))?\s.*?mip\(s\)\s+(\S+)\s+\(")
_COMMAND_LINE_RES = re.compile(r"-Res([XY])=(\d+)", re.IGNORECASE)


def parse_memreport(text):
    """memreport を読む。必須の節が無ければ InputError(`-full` でない memreport は一覧の節を持たない)。"""
    lines = text.splitlines()
    header = {}
    for line in lines:
        if not line.strip():
            break
        key, separator, value = line.partition(":")
        if separator:
            header[key.strip()] = value.strip()

    sections = {}
    current = None
    for line in lines:
        begin = _SECTION_BEGIN.match(line)
        if begin:
            current = begin.group(1)
            sections.setdefault(current, [])
            continue
        if _SECTION_END.match(line):
            current = None
            continue
        if current is not None:
            sections[current].append(line)
    missing = [name for name in REQUIRED_UE_SECTIONS if name not in sections]
    if missing:
        raise InputError("memreport に節がありません: " + ", ".join(missing) + "(`memreport -full` で撮ったものが要ります)")

    stats = {}
    for line in sections["Mem FromReport"]:
        match = _STAT_LINE.match(line)
        if match and match.group(3) not in stats:
            stats[match.group(3)] = float(match.group(1)) * MB

    textures = []
    unparsed = []
    for line in sections["ListTextures"]:
        match = _TEXTURE_LINE.match(line)
        if match:
            textures.append({
                "name": match.group(10).strip(),
                "maxWidth": int(match.group(1)), "maxHeight": int(match.group(2)), "maxBytes": int(match.group(3)) * KB,
                "width": int(match.group(5)), "height": int(match.group(6)), "bytes": int(match.group(7)) * KB,
                "format": match.group(8), "group": match.group(9),
                "streaming": match.group(11) == "YES", "usageCount": int(match.group(14)), "mips": int(match.group(15)),
            })
        elif line.strip() and not line.startswith(("Listing ", "MaxAllowedSize", "Total ")):
            unparsed.append(line)
    if not textures:
        raise InputError("memreport の ListTextures の節からテクスチャを 1 枚も読めません(書式が変わった可能性)")

    render_targets = []
    for line in sections["r.DumpRenderTargetPoolMemory"]:
        match = _RT_LINE.match(line)
        if match:
            render_targets.append({"name": match.group(5), "width": int(match.group(2)), "height": int(match.group(3)),
                                   "bytes": float(match.group(1)) * MB})

    command_line = header.get("CommandLine Options", "")
    resolution = {axis.upper(): int(value) for axis, value in _COMMAND_LINE_RES.findall(command_line)}
    return {"header": header, "stats": stats, "textures": textures, "unparsedTextureLines": unparsed,
            "renderTargets": render_targets, "outputResolution": (resolution.get("X"), resolution.get("Y"))}


def ue_package_key(object_path):
    """UE のオブジェクトパス → 突き合わせの鍵。`/Game/A/B/t_x.t_x` → `A_B_t_x`(パッケージパスを `_` でつなぐ)。"""
    return ue_names.safe_name(object_path)  # 書き出し側がファイル名に使う規則と同じ(ue_names.py)


def ue_leaf_name(object_path):
    """UE のオブジェクトパス → 末尾の名前(`t_x`)。資産名がパスを持たない取り込みの予備の鍵。"""
    return ue_names.leaf_name(object_path)


# ---------------------------------------------------------------------------------------------------------------------
# Zen の資産とダンプ
# ---------------------------------------------------------------------------------------------------------------------

def format_guid(low, high):
    """資産の id(下位・上位の 64 bit)→ ダンプの `assetId` の表記(Guid::ToString = 上位・下位の順の 16 進を 8-4-4-4-12 で区切る)。
    エディタ・cooked のファイル名の表記(.NET の Guid)とは並びが違う。"""
    digits = f"{high:016x}{low:016x}"
    return f"{digits[0:8]}-{digits[8:12]}-{digits[12:16]}-{digits[16:20]}-{digits[20:32]}"


def scan_assets(root):
    """資産のルートを走査して assetId → 相対パスの一覧を作る。`.znasset` のヘッダ: 0 = "ZNAS"、0x10 = id の下位、0x18 = 上位。"""
    if not os.path.isdir(root):
        raise InputError(f"資産のルートがありません: {root}")
    by_id = {}
    scanned = 0
    for directory, _, files in os.walk(root):
        for name in files:
            if not name.endswith(".znasset"):
                continue
            path = os.path.join(directory, name)
            with open(path, "rb") as file:
                head = file.read(0x20)
            if len(head) < 0x20 or head[0:4] != b"ZNAS":
                continue
            scanned += 1
            low, high = struct.unpack_from("<QQ", head, 0x10)
            by_id.setdefault(format_guid(low, high), []).append(os.path.relpath(path, root).replace("\\", "/"))
    if scanned == 0:
        raise InputError(f"資産のルートに .znasset がありません: {root}")
    return by_id


def zen_asset_key(relative_path):
    """資産の相対パス → 突き合わせの鍵(ファイル名から拡張子と Zen の接尾辞を除く)。"""
    stem = os.path.splitext(os.path.basename(relative_path))[0]
    for suffix in ZEN_NAME_SUFFIXES:
        if stem.endswith(suffix):
            return stem[: -len(suffix)]
    return stem


def load_zen_dump(obj):
    """ダンプを検査する。版 1(テクスチャごとの一覧が無い)は比較できないので InputError。"""
    if not isinstance(obj, dict) or obj.get("format") != "zen.gpu-memory":
        raise InputError("Zen の GPU メモリのダンプではありません(format が zen.gpu-memory でない)")
    version = obj.get("version")
    if not isinstance(version, int) or version < 2:
        raise InputError(f"ダンプの版が古く、テクスチャごとの一覧がありません(version = {version})。今のビルドで gpu.memdump を撮り直してください")
    streaming = obj.get("streaming")
    if not isinstance(streaming, dict) or "textures" not in streaming:
        raise InputError("ダンプに streaming.textures がありません")
    required = ("assetId", "residentBytes", "fullBytes", "wantedBytes", "targetBytes", "residentMip", "width", "height")
    for texture in streaming["textures"]:
        absent = [field for field in required if field not in texture]
        if absent:
            raise InputError("ダンプの streaming.textures に欄がありません: " + ", ".join(absent) + "(今のビルドで撮り直してください)")
    return obj


# ---------------------------------------------------------------------------------------------------------------------
# 突き合わせ
# ---------------------------------------------------------------------------------------------------------------------

def match_textures(ue_textures, zen_textures, assets_by_id):
    """テクスチャを突き合わせる。鍵は完全一致(パッケージパス)→ 残りを末尾の名前。同じ鍵に複数が当たるものは曖昧として外す。"""
    zen_records = []
    zen_unresolved = []
    for texture in zen_textures:
        paths = assets_by_id.get(texture["assetId"], []) if texture["assetId"] else []
        if len(paths) != 1:
            zen_unresolved.append({"zen": texture, "reason": "資産の id が無い" if not texture["assetId"]
                                   else ("資産のルートに無い" if not paths else "同じ id の資産が複数ある")})
            continue
        zen_records.append({"zen": texture, "path": paths[0], "key": zen_asset_key(paths[0])})

    def group(records, key_of):
        groups = {}
        for record in records:
            groups.setdefault(key_of(record), []).append(record)
        return groups

    matched = []
    ambiguous = []
    ue_left = list(ue_textures)
    zen_left = zen_records
    for kind, ue_key in (("パス", lambda t: ue_package_key(t["name"])), ("名前だけ", lambda t: ue_leaf_name(t["name"]))):
        ue_groups = group(ue_left, ue_key)
        zen_groups = group(zen_left, lambda r: r["key"])
        ue_left, zen_left = [], []
        for key, ue_group in ue_groups.items():
            zen_group = zen_groups.pop(key, None)
            if zen_group is None:
                ue_left.extend(ue_group)
            elif len(ue_group) == 1 and len(zen_group) == 1:
                matched.append({"ue": ue_group[0], "zen": zen_group[0]["zen"], "path": zen_group[0]["path"], "kind": kind})
            else:
                ambiguous.append({"key": key, "ue": ue_group, "zen": zen_group})
        for zen_group in zen_groups.values():
            zen_left.extend(zen_group)
    return {"matched": matched, "ambiguous": ambiguous, "ueOnly": ue_left, "zenOnly": zen_left, "zenUnresolved": zen_unresolved}


# ---------------------------------------------------------------------------------------------------------------------
# 条件
# ---------------------------------------------------------------------------------------------------------------------

def find_render_target(ue, name):
    for target in ue["renderTargets"]:
        if target["name"] == name:
            return target
    return None


def collect_conditions(ue, zen):
    """撮影条件を並べ、比較を歪める違いを警告として返す。"""
    warnings = []
    rows = []
    capture = zen.get("capture") or {}
    views = capture.get("views") or []
    streaming = zen["streaming"]
    categories = {category["id"]: category for category in zen.get("categories", [])}

    def view_text(width_key, height_key):
        return " / ".join(f'{view[width_key]}x{view[height_key]}' for view in views) if views else "(ビューなし)"

    ue_output = ue["outputResolution"]
    ue_output_text = f"{ue_output[0]}x{ue_output[1]}" if all(ue_output) else "(コマンドラインに無い)"
    rows.append(("出力解像度", ue_output_text, view_text("outputWidth", "outputHeight")))
    scene_color = find_render_target(ue, "SceneColor")
    ue_internal_text = f'{scene_color["width"]}x{scene_color["height"]}' if scene_color else "(SceneColor が RT の一覧に無い)"
    rows.append(("内部解像度", ue_internal_text + "(RT の一覧の SceneColor)", view_text("width", "height")))
    rows.append(("カメラ位置", ue["header"].get("Local PlayerController", "(無い)"),
                 " / ".join(f'({view["cameraX"]:.2f}, {view["cameraY"]:.2f}, {view["cameraZ"]:.2f})' for view in views) or "(ビューなし)"))
    rows.append(("投影の縦の倍率", "(memreport に無い)", " / ".join(f'{view["projectionScaleY"]:.3f}' for view in views) or "(ビューなし)"))
    rows.append(("VRAM の予算", mb(ue["stats"].get("STAT_D3DTotalVideoMemory")), mb(zen["os"]["budgetBytes"])))
    ue_rt_bytes = ue["stats"].get("STAT_RTAccelerationStructureMemory", 0.0)
    zen_rt_bytes = sum(categories.get(name, {}).get("allocatedBytes", 0) for name in ("accelStruct", "accelStructScratch"))
    rows.append(("レイトレの加速構造", mb(ue_rt_bytes), mb(zen_rt_bytes)))
    pool_limit = streaming.get("poolLimitBytes")
    rows.append(("テクスチャのプール上限", mb(ue["stats"].get("STAT_Streaming03_StreamingPool")),
                 "(ダンプに無い)" if pool_limit is None else (mb(pool_limit) if pool_limit else "上限なし(OS の予算にだけ従う)")))
    rows.append(("ストリーミング", "有効(一覧に Streaming = YES がある)" if any(t["streaming"] for t in ue["textures"]) else "無効",
                 ("有効" if streaming.get("enabled", True) else "無効(全 mip を求める)")
                 + (f'・ForceTopMip {streaming["forceTopMip"]}' if streaming.get("forceTopMip", -1) >= 0 else "")))
    ue_streaming_bytes = sum(texture["bytes"] for texture in ue["textures"] if texture["streaming"])
    ue_wanted = ue["stats"].get("STAT_Streaming12_WantedMips")
    rows.append(("収束", f"ストリーミング中の常駐 {mb(ue_streaming_bytes)} / 要求 {mb(ue_wanted)}",
                 f'未収束 {streaming.get("unsettledTextures", "?")} 枚・mip tail 読み込み中 {streaming.get("pendingTails", "?")} 枚・'
                 f'転送中 {streaming.get("inFlightMips", "?")} mip'))
    rows.append(("構成", f'{ue["header"].get("Config", "?")} / {ue["header"].get("Device Name", "?")} / 起動から {ue["header"].get("Time Since Boot", "?")}',
                 f'{zen.get("backend", "?")} / フレーム {zen.get("frameIndex", "?")} / {zen.get("capturedAt", "?")}'))

    if not views:
        warnings.append("Zen のダンプに見積もりのビューがありません(描画していないフレームで撮ったか、撮影条件が無い)。")
    for view in views:
        if all(ue_output) and (view["outputWidth"], view["outputHeight"]) != tuple(ue_output):
            warnings.append(f'出力解像度が違います(UE {ue_output_text} / Zen {view["outputWidth"]}x{view["outputHeight"]})。'
                            "要る mip は出力の高さで決まるので、テクスチャの差に効きます。")
        if scene_color and (view["width"], view["height"]) != (scene_color["width"], scene_color["height"]):
            warnings.append(f'内部解像度が違います(UE {ue_internal_text} / Zen {view["width"]}x{view["height"]})。'
                            "RT・履歴テクスチャの量に効きます(UE がアップスケール前提なら、要る mip の決め方も違います)。")
    if len(views) > 1:
        warnings.append(f"Zen は {len(views)} 個のビューで見積もっています(エディタのプレビューやサムネイルが混ざっていないか確かめてください)。")
    if streaming.get("unsettledTextures", 0) or streaming.get("pendingTails", 0) or streaming.get("inFlightMips", 0):
        warnings.append("Zen のストリーミングが収束していません。落ち着いてから撮り直すと常駐量が変わります。")
    if not streaming.get("enabled", True) or streaming.get("forceTopMip", -1) >= 0:
        warnings.append("Zen のストリーミングが無効か mip 固定です(常駐量は見積もりと無関係に決まっています)。")
    if ue_wanted and abs(ue_streaming_bytes - ue_wanted) > 0.05 * ue_wanted:
        warnings.append("UE のストリーミング中の常駐量が要求量と 5% 以上違います(UE が収束する前の memreport かもしれません)。")
    if (ue_rt_bytes > 0) != (zen_rt_bytes > 0):
        warnings.append("レイトレの加速構造が片方にしかありません(VRAM の合計を比べるときは差し引いてください)。")
    if streaming.get("budgetShortfallBytes", 0) > 0:
        warnings.append(f'Zen はプール上限に収めるために {mb(streaming["budgetShortfallBytes"])} ぶんの目標を粗くしています'
                        f'({streaming.get("budgetLimitedTextures", "?")} 枚)。常駐量は要求ではなく上限で決まっています。')
    if capture.get("cvarWritesDeferred"):
        warnings.append("Zen のダンプは CVar の書き込みが繰り延べ中に要求されました。CVar の一覧が描いたフレームとずれているかもしれません。")
    return rows, warnings, capture.get("changedCVars")


# ---------------------------------------------------------------------------------------------------------------------
# 出力
# ---------------------------------------------------------------------------------------------------------------------

def mb(value):
    return "(無い)" if value is None else f"{value / MB:,.1f} MB"


def signed_mb(value):
    return f"{value / MB:+,.1f} MB"


def table(headers, rows):
    lines = ["| " + " | ".join(headers) + " |", "|" + "|".join("---" for _ in headers) + "|"]
    lines.extend("| " + " | ".join(str(cell) for cell in row) + " |" for row in rows)
    return lines


def zen_resident_size(texture):
    shift = texture["residentMip"]
    return f'{max(texture["width"] >> shift, 1)}x{max(texture["height"] >> shift, 1)}'


def build_report(ue, zen, assets_by_id, top):
    zen_textures = zen["streaming"]["textures"]
    result = match_textures(ue["textures"], zen_textures, assets_by_id)
    matched = result["matched"]
    lines = ["# UE と Zen のメモリの比較", ""]

    # ---- 1. 条件
    rows, warnings, changed_cvars = collect_conditions(ue, zen)
    lines += ["## 1. 条件", ""] + table(["項目", "UE", "Zen"], rows) + [""]
    if changed_cvars is None:
        lines += ["Zen の既定から設定された CVar: (ダンプに無い)", ""]
    elif changed_cvars:
        lines += ["Zen の既定から設定された CVar(値が既定と同じでも、設定されていれば載る):", ""]
        lines += table(["名前", "値", "設定元"], [(c["name"], c["value"], c["setBy"]) for c in changed_cvars]) + [""]
    else:
        lines += ["Zen の既定から設定された CVar: なし", ""]
    if warnings:
        lines += ["**警告(比較を歪める違い)**", ""] + [f"- {warning}" for warning in warnings] + [""]
    else:
        lines += ["条件の違いは見つかりませんでした(カメラ位置は座標系が違うので、機械では比べていません)。", ""]

    # ---- 2. 合計
    def total(items, key="bytes"):
        return sum(item[key] for item in items)

    ue_all = total(ue["textures"])
    ue_matched = sum(pair["ue"]["bytes"] for pair in matched)
    zen_all = sum(texture["residentBytes"] for texture in zen_textures)
    zen_matched = sum(pair["zen"]["residentBytes"] for pair in matched)
    zen_only_bytes = sum(record["zen"]["residentBytes"] for record in result["zenOnly"])
    zen_unresolved_bytes = sum(record["zen"]["residentBytes"] for record in result["zenUnresolved"])
    ambiguous_ue = sum(texture["bytes"] for entry in result["ambiguous"] for texture in entry["ue"])
    ambiguous_zen = sum(record["zen"]["residentBytes"] for entry in result["ambiguous"] for record in entry["zen"])
    resolvable = len(zen_textures) - len(result["zenUnresolved"])
    match_rate = len(matched) / resolvable if resolvable else 0.0

    lines += ["## 2. 合計", ""]
    lines += table(["項目", "UE", "Zen"], [
        ("VRAM の OS 使用量", mb(ue["stats"].get("STAT_D3DUsedVideoMemory")), mb(zen["os"]["usageBytes"])),
        ("テクスチャの常駐量(一覧の合計)", f'{mb(ue_all)}({len(ue["textures"])} 枚)',
         f"{mb(zen_all)}({len(zen_textures)} 枚・ストリーミング中だけ)"),
        ("突き合ったテクスチャ", f"{mb(ue_matched)}({len(matched)} 枚)", f"{mb(zen_matched)}({len(matched)} 枚)"),
        ("相手が無い", f'{mb(total(result["ueOnly"]))}({len(result["ueOnly"])} 枚)',
         f'{mb(zen_only_bytes)}({len(result["zenOnly"])} 枚)'),
        ("曖昧(同じ鍵に複数)", f'{mb(ambiguous_ue)}({sum(len(e["ue"]) for e in result["ambiguous"])} 枚)',
         f'{mb(ambiguous_zen)}({sum(len(e["zen"]) for e in result["ambiguous"])} 枚)'),
        ("資産を引けない", "—", f'{mb(zen_unresolved_bytes)}({len(result["zenUnresolved"])} 枚)'),
    ]) + [""]
    lines += [f"突き合わせ率(Zen の資産を引けたテクスチャのうち): {len(matched)} / {resolvable} = {match_rate:.1%}", ""]
    if ue["unparsedTextureLines"]:
        lines += [f'memreport の ListTextures に読めない行が {len(ue["unparsedTextureLines"])} 行あります(例: `{ue["unparsedTextureLines"][0][:120]}`)。', ""]

    zen_wanted = sum(texture["wantedBytes"] for texture in zen_textures)
    zen_target = sum(texture["targetBytes"] for texture in zen_textures)
    evict_pending = sum(max(texture["residentBytes"] - texture["targetBytes"], 0) for texture in zen_textures)
    load_pending = sum(max(texture["targetBytes"] - texture["residentBytes"], 0) for texture in zen_textures)
    held = sum(max(texture["targetBytes"] - texture["wantedBytes"], 0) for texture in zen_textures)
    stats = ue["stats"]
    lines += ["ストリーミングの要求と常駐(memreport の統計の行 ↔ Zen の一覧の合計):", ""]
    lines += table(["項目", "UE", "Zen"], [
        ("要求(見えているもの)", mb(stats.get("STAT_Streaming06_VisibleMips")) + "(Visible Mips)", mb(zen_wanted) + "(見積もり。見えていない物の粗い要求を含む)"),
        ("要求(全部)", mb(stats.get("STAT_Streaming12_WantedMips")) + "(Wanted Mips = Visible + Hidden + UnkownRef)", mb(zen_target) + "(決定の目標 = 見積もり + 常駐要求 + ポリシー)"),
        ("常駐", mb(sum(t["bytes"] for t in ue["textures"] if t["streaming"])) + "(一覧の Streaming = YES)", mb(zen_all)),
        ("プール", mb(stats.get("STAT_Streaming03_StreamingPool")), mb(zen["blocks"]["tileHeapBytes"]) + "(タイルヒープ)"),
    ]) + [""]
    lines += ["Zen の常駐の内訳:", ""]
    lines += table(["項目", "量", "意味"], [
        ("見積もりより多く持たせている分", mb(held), "常駐要求が守る mip・ストリーミング無効など。**落とすには要求側を変える**"),
        ("追い出し待ち", mb(evict_pending), "目標より細かく常駐している分。待てば落ちる(収束していれば 0)"),
        ("読み込み待ち", mb(load_pending), "目標に届いていない分(読み込み中・予算で保留・読めない mip)"),
        ("上限に収めるために諦めた分", mb(zen["streaming"].get("budgetShortfallBytes")),
         f'プール上限に収まるよう目標を粗くした分({zen["streaming"].get("budgetLimitedTextures", "?")} 枚。上限を上げるか、要求を減らすと戻る)'),
    ]) + [""]

    # ---- 3. テクスチャ 1 枚ずつ
    lines += ["## 3. テクスチャ 1 枚ずつ", ""]
    ordered = sorted(matched, key=lambda pair: -abs(pair["zen"]["residentBytes"] - pair["ue"]["bytes"]))
    diff_total = zen_matched - ue_matched
    lines += [f"突き合った {len(matched)} 枚の差の合計(Zen − UE): {signed_mb(diff_total)}。差の絶対値の大きい順に上位 {min(top, len(ordered))} 枚:", ""]
    rows = []
    for pair in ordered[:top]:
        ue_texture, zen_texture = pair["ue"], pair["zen"]
        rows.append((
            ue_leaf_name(ue_texture["name"]) + ("(名前だけ一致)" if pair["kind"] != "パス" else ""),
            f'{ue_texture["width"]}x{ue_texture["height"]}', f'{ue_texture["maxWidth"]}x{ue_texture["maxHeight"]}', mb(ue_texture["bytes"]),
            ue_texture["usageCount"], zen_resident_size(zen_texture), f'{zen_texture["width"]}x{zen_texture["height"]}',
            mb(zen_texture["residentBytes"]), mb(zen_texture["targetBytes"]), mb(zen_texture["wantedBytes"]),
            f'mip {zen_texture["requiredMip"]}' if "requiredMip" in zen_texture else "—",
            signed_mb(zen_texture["residentBytes"] - ue_texture["bytes"])))
    lines += table(["名前", "UE 今", "UE 最大", "UE 量", "UE 使用数", "Zen 今", "Zen 最大", "Zen 常駐", "Zen 目標", "Zen 見積もり", "Zen 常駐要求", "差"], rows) + [""]

    def top_list(title, items, name_of, bytes_of, detail_of):
        if not items:
            return []
        ordered_items = sorted(items, key=lambda item: -bytes_of(item))
        block = [f"{title}({len(items)} 枚・{mb(sum(bytes_of(item) for item in items))})。大きい順に上位 {min(top, len(items))} 枚:", ""]
        block += table(["名前", "量", "補足"], [(name_of(item), mb(bytes_of(item)), detail_of(item)) for item in ordered_items[:top]]) + [""]
        return block

    lines += top_list("UE にあって Zen に相手が無い", result["ueOnly"], lambda t: t["name"].split(".")[0], lambda t: t["bytes"],
                      lambda t: f'{t["width"]}x{t["height"]} {t["format"]} {t["group"]}' + ("" if t["streaming"] else "・ストリーミング対象外"))
    lines += top_list("Zen にあって UE に相手が無い", result["zenOnly"], lambda r: r["path"], lambda r: r["zen"]["residentBytes"],
                      lambda r: f'{zen_resident_size(r["zen"])} {r["zen"].get("format", "")}')
    lines += top_list("Zen で資産を引けない", result["zenUnresolved"], lambda r: r["zen"].get("name", ""), lambda r: r["zen"]["residentBytes"],
                      lambda r: r["reason"])
    if result["ambiguous"]:
        lines += [f'曖昧な鍵({len(result["ambiguous"])} 個。突き合わせから外しました):', ""]
        lines += table(["鍵", "UE", "Zen"], [(entry["key"], "<br>".join(t["name"].split(".")[0] for t in entry["ue"]),
                                             "<br>".join(r["path"] for r in entry["zen"])) for entry in result["ambiguous"][:top]]) + [""]

    summary = {"matched": len(matched), "resolvable": resolvable, "matchRate": match_rate, "warnings": warnings,
               "ueMatchedBytes": ue_matched, "zenMatchedBytes": zen_matched,
               "ueOnly": len(result["ueOnly"]), "ueOnlyBytes": total(result["ueOnly"]),
               "zenOnly": len(result["zenOnly"]), "zenOnlyBytes": zen_only_bytes,
               "zenUnresolved": len(result["zenUnresolved"]), "ambiguous": len(result["ambiguous"]),
               "heldBytes": held, "evictPendingBytes": evict_pending, "loadPendingBytes": load_pending,
               "budgetShortfallBytes": zen["streaming"].get("budgetShortfallBytes")}
    return "\n".join(lines) + "\n", summary


def main(argv=None):
    parser = argparse.ArgumentParser(description="UE の memreport と Zen の GPU メモリのダンプを突き合わせる")
    parser.add_argument("--ue", required=True, help="UE の memreport(-full)")
    parser.add_argument("--zen", required=True, help="Zen の gpu.memdump の JSON(版 2 以上)")
    parser.add_argument("--assets-root", required=True, help="Zen のプロジェクトの資産のルート(.znasset を走査する)")
    parser.add_argument("--out", help="出力先の Markdown(省略で標準出力)")
    parser.add_argument("--top", type=int, default=40, help="一覧に出す件数(既定 40)")
    parser.add_argument("--min-match-rate", type=float, default=0.5,
                        help="突き合わせ率(Zen の資産を引けたテクスチャのうち)がこれ未満なら失敗にする(既定 0.5)")
    args = parser.parse_args(argv)
    try:
        for label, path in (("--ue", args.ue), ("--zen", args.zen)):
            if not os.path.isfile(path):
                raise InputError(f"{label} のファイルがありません: {path}")
        with open(args.ue, encoding="utf-8-sig", errors="replace") as file:
            ue = parse_memreport(file.read())
        with open(args.zen, encoding="utf-8-sig") as file:
            zen = load_zen_dump(json.load(file))
        report, summary = build_report(ue, zen, scan_assets(args.assets_root), args.top)
    except (InputError, json.JSONDecodeError) as error:
        print(f"[compare_memory] 失敗: {error}", file=sys.stderr)
        return 2
    if args.out:
        with open(args.out, "w", encoding="utf-8", newline="\n") as file:
            file.write(report)
        print(f"[compare_memory] {args.out} を書きました(突き合わせ {summary['matched']} / {summary['resolvable']} = {summary['matchRate']:.1%}・"
              f"警告 {len(summary['warnings'])} 件)")
    else:
        sys.stdout.reconfigure(encoding="utf-8")
        sys.stdout.write(report)
    if summary["matchRate"] < args.min_match_rate:
        print(f"[compare_memory] 失敗: 突き合わせ率 {summary['matchRate']:.1%} が下限 {args.min_match_rate:.0%} 未満です"
              "(資産のルートが違うか、鍵の規則が合っていません)", file=sys.stderr)
        return 3
    return 0


if __name__ == "__main__":
    sys.exit(main())
