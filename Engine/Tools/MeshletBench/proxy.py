#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""代理の物差し(Docs/Design/MeshletCookQuality.md §54)を 1 回回す。

依頼(Samples/Sandbox/Saved/MeshletProxyRequest.txt)を資産の一覧と変種から組み立て、Zen-RendererTests の
MeshletProxyMetric.DISABLED_Evaluate を回し、標準出力と result.json を出力先へ写す。先頭の変種が基準。印 "-" = 既定。

例:
    uv run --script Engine/Tools/MeshletBench/proxy.py --name a57 --assets Engine/Tools/MeshletBench/samples/broad1.txt \
        base:C0.5 full:C0.5+G16+GC+GG+H+HWD+EN0.25
終了コード: 0 = 回った(テストの失敗は stdout.txt に残し 1)、2 = 引数・ファイルの誤り。
"""
import argparse
import shutil
import subprocess
import sys
from pathlib import Path

from bench_common import BENCH_OUT, SAMPLES_DIR, SAVED, binaries


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--name", required=True, help="実験名(出力先のフォルダ名)")
    parser.add_argument("--assets", default=str(SAMPLES_DIR / "representative11.txt"), help="資産の一覧(asset / views の行)")
    parser.add_argument("--config", default="Profile", help="Zen-RendererTests の構成(既定 Profile = 速い)")
    parser.add_argument("--out", default=None, help="出力先(既定 Samples/Sandbox/Saved/MeshletBench/proxy/<名前>)")
    parser.add_argument("--cooked", default=None,
                        help="マテリアル・テクスチャを読む cooked のフォルダ(§59 の Masked の抜き。既定 = Sandbox の Intermediate/Cooked)")
    parser.add_argument("--masks", choices=("on", "off"), default="on", help="Masked を抜きのテクスチャで描く(off = 塗りつぶし = §58 までの代理)")
    parser.add_argument("--silhouette", action="append", default=[],
                        help="<ラベル>=<係数>: その変種の切り口で、輪郭にかからないクラスタの誤差に係数を掛ける(§63 の提案 3。代理の中だけの試作)")
    parser.add_argument("variants", nargs="+", help="<ラベル>:<変種の印>(先頭が基準)")
    args = parser.parse_args()

    assets = Path(args.assets)
    if not assets.is_file():
        print(f"資産の一覧が無い: {assets}", file=sys.stderr)
        return 2
    exe = binaries(args.config) / "Zen-RendererTests.exe"
    if not exe.is_file():
        print(f"Zen-RendererTests が無い: {exe}(先にビルドする)", file=sys.stderr)
        return 2
    out = Path(args.out) if args.out else BENCH_OUT / "proxy" / args.name
    out.mkdir(parents=True, exist_ok=True)
    lines = assets.read_text(encoding="utf-8").splitlines()
    if args.cooked:
        cooked = Path(args.cooked).resolve()
        if not cooked.is_dir():
            print(f"cooked のフォルダが無い: {cooked}", file=sys.stderr)
            return 2
        lines.append(f"cooked {cooked.as_posix()}")
    lines.append(f"masks {args.masks}")
    for item in args.silhouette:
        label, factor = item.split("=", 1)
        lines.append(f"silhouette {label} {float(factor)}")
    for pair in args.variants:
        if ":" not in pair:
            print(f"変種は <ラベル>:<印>: {pair}", file=sys.stderr)
            return 2
        label, tokens = pair.split(":", 1)
        lines.append(f"variant {label} {tokens}")
    request = SAVED / "MeshletProxyRequest.txt"
    request.write_text("\n".join(lines) + "\n", encoding="utf-8")
    shutil.copy(request, out / "request.txt")
    with open(out / "stdout.txt", "w", encoding="utf-8", errors="replace") as log:
        rc = subprocess.run([str(exe), "--gtest_also_run_disabled_tests", "--gtest_filter=MeshletProxyMetric.DISABLED_Evaluate"],
                            cwd=exe.parent, stdout=log, stderr=subprocess.STDOUT).returncode
    result = SAVED / "MeshletProxyResult.json"
    if result.is_file():
        shutil.copy(result, out / "result.json")
    text = (out / "stdout.txt").read_text(encoding="utf-8", errors="replace")
    for line in text.splitlines():
        if line.startswith("[proxy] 合計") or "同じバイトにならない" in line or "FAILED" in line:
            print(line)
    print(f"出力: {out}")
    return 0 if rc == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
