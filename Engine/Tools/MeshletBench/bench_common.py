"""MeshletBench の共通部品(Docs/Design/MeshletCookQuality.md §54〜§58)。

リポジトリの場所はこのファイルから求める(Engine/Tools/MeshletBench → 3 つ上)。環境由来の固定パスは使わない。
"""
import json
import math
import re
import sys
from pathlib import Path

# 出力は UTF-8(Windows のパイプ先では既定が CP932 になり日本語が化ける)。
for _stream in (sys.stdout, sys.stderr):
    if hasattr(_stream, "reconfigure"):
        _stream.reconfigure(encoding="utf-8")

ROOT = Path(__file__).resolve().parents[3]
SANDBOX = ROOT / "Samples" / "Sandbox"
SAVED = SANDBOX / "Saved"
BENCH_OUT = SAVED / "MeshletBench"  # 既定の出力先(Samples/Sandbox は git 管理外)
ZEN_DLL = ROOT / "Engine" / "Sources" / "Editor" / "ZenEditor.CLI" / "bin" / "Debug" / "net10.0" / "zen.dll"
SAMPLES_DIR = Path(__file__).resolve().parent / "samples"

# 代理の物差しが当てにならない葉(Masked のカード)の資産の名前(§54.4)。
FOLIAGE = re.compile(r"Ivy|Tree|FlowerPot|Plant|Bush|Leaf|Grass", re.IGNORECASE)


def binaries(config: str) -> Path:
    return ROOT / "Engine" / "binaries" / "win64" / config.lower()


def at_quality(q, n, target):
    """T 昇順の (画質 q, 三角形 n) の列から、画質 target に達する三角形を対数線形で補間する。届かなければ NaN。"""
    for i in range(len(q) - 1):
        a, b = q[i], q[i + 1]
        if (a <= target <= b) or (b <= target <= a):
            if a == b or n[i] <= 0 or n[i + 1] <= 0:
                return n[i]
            s = (target - a) / (b - a)
            return math.exp(math.log(n[i]) + s * (math.log(n[i + 1]) - math.log(n[i])))
    return float("nan")


def load_proxy_results(files, labels):
    """代理の物差しの result.json を読み、(資産名, {ラベル: 変種}) の列にする(labels を全部持つ資産だけ)。返り値 = (thresholds, assets)。
    資産の付帯情報(maskedShare など)は辞書の "__asset" に入れる。"""
    assets = []
    thresholds = None
    for f in files:
        r = json.load(open(f, encoding="utf-8"))
        thresholds = r["thresholds"]
        for a in r["assets"]:
            d = {v["label"]: v for v in a["variants"]}
            if all(l in d for l in labels):
                d["__asset"] = {k: v for k, v in a.items() if k != "variants"}
                assets.append((a["name"], d))
    return thresholds, assets


def is_masked_asset(name, d):
    """Masked の資産か: 代理が記録した Masked の割合(§59)≥ 0.5。記録が無い古い結果は名前で推測する(FOLIAGE)。"""
    share = d.get("__asset", {}).get("maskedShare")
    return share >= 0.5 if share is not None else bool(FOLIAGE.search(name))
