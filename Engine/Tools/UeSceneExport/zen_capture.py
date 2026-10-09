# /// script
# requires-python = ">=3.11"
# ///
"""Zen で比較用の画像を撮る(Docs/Design/UeSceneComparison.md §4.3)。ue_capture.py の Zen 側。

    Engine\\Thirdparty\\uv\\uv.exe run --script Engine/Tools/UeSceneExport/zen_capture.py \\
        --project <.znproj> --level /Game/.../PL_X.znasset --cameras <gltf/cameras_zen.json> --out <dir> [--config debug]

カメラ × 層ごとに `zen runtime run` を 1 回ずつ起動して撮る(1 回に撮れるのは 1 枚)。出力は <out>/<camera>/<layer>.png。
撮影の条件をそろえる: 内部解像度の自動引き下げを止める・統計/グリッド/アイコン/軸の表示を消す・自由カメラ(--play false)。
zen.exe と Zen-Entry.exe はこのスクリプトの場所(リポジトリ)から引く。見つからなければ失敗する。
"""

import argparse
import json
import os
import shutil
import subprocess
import sys

LAYERS = [("lit", 0), ("base_color", 2), ("world_normal", 3), ("rt_albedo", 10)]
NEUTRAL_LAYERS = [("lit", 0), ("scene_hdr", 9), ("direct_only", 32), ("indirect_only", 33)]
OPTIONAL_LAYERS = [("emissive", 40)]  # --layers で名前を挙げたときだけ撮る
COMMON = "r.RenderScale.VramLimit 0;stats.FPS 0;viewport.viewaxes 0;viewport.grid 0;viewport.icons 0;r.DebugView.Label 0"
# 中立モード: 露出を固定し、ブルーム・DOF・モーションブラー・ローカル露出を切る(UE 側は ue_capture.py --neutral-ev が同じものを切る)。
# 露出は r.AutoExposure 0(Manual。ExposureParams.manualEV100 の既定 16)+ r.AutoExposure.Compensation(16 - EV)で固定する。
# レベルに ExposureEffect を置くと CLI の cook が失敗するため(Findings F-013)。
DEFAULT_MANUAL_EV100 = 16.0
NEUTRAL = "r.Bloom 0;r.DOF 0;r.LocalExposure 0;viewport.show motionblur 0;r.AutoExposure 0;r.AutoExposure.Compensation {comp}"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--project", required=True)
    ap.add_argument("--level", required=True)
    ap.add_argument("--cameras", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--config", default="debug", choices=["debug", "profile"], help="Zen-Entry と cook ツールの構成")
    ap.add_argument("--frames", type=int, default=400)
    ap.add_argument("--only", nargs="*", help="撮るカメラ名(省略で全部)")
    ap.add_argument("--layers", nargs="*", help="撮る層の名前(省略でモードの全部)")
    ap.add_argument("--extra", default="", help="撮影前に追加で実行するコンソール行(; 区切り。例 gi.bakevolume)")
    ap.add_argument("--extra-frame", type=int, default=5,
                    help="--extra を実行するフレーム(RT のヒット面の焼きが揃ってから GI を焼くなら遅らせる)")
    ap.add_argument("--neutral-ev", type=float, default=None,
                    help="中立モード: 露出を EV100 に固定しポストを切る(層は lit / scene_hdr / direct_only / indirect_only)")
    args = ap.parse_args()

    engine = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    zen = os.path.join(engine, "Sources", "Editor", "ZenEditor.CLI", "bin", "Debug", "net10.0", "zen.exe")
    entry = os.path.join(engine, "Binaries", "win64", args.config, "Zen-Entry.exe")
    for path in (zen, entry):
        if not os.path.exists(path):
            sys.exit(f"見つからない: {path}")

    cameras = json.load(open(args.cameras, encoding="utf-8"))
    failures = []
    for cam in cameras:
        if args.only and cam["name"] not in args.only:
            continue
        out_dir = os.path.join(args.out, cam["name"])
        os.makedirs(out_dir, exist_ok=True)
        neutral = args.neutral_ev is not None
        prefix = NEUTRAL.format(comp=DEFAULT_MANUAL_EV100 - args.neutral_ev) + ";" if neutral else ""
        for layer, mode in (NEUTRAL_LAYERS if neutral else LAYERS) + OPTIONAL_LAYERS:
            if (args.layers and layer not in args.layers) or (not args.layers and (layer, mode) in OPTIONAL_LAYERS):
                continue
            extra = args.extra.strip().rstrip(";")
            at_args = []
            if extra and args.extra_frame != 5:
                at_args = ["--at", f"5:{COMMON};{prefix}{cam['camera_set']};viewport.viewmode {mode}",
                           "--at", f"{args.extra_frame}:{extra}"]
            else:
                extra = extra + ";" if extra else ""
                at_args = ["--at", f"5:{COMMON};{prefix}{extra}{cam['camera_set']};viewport.viewmode {mode}"]
            cmd = [zen, "--project", args.project, "--cook-tools-config", args.config, "--json", "runtime", "run", args.level,
                   "--play", "false", "--frames", str(args.frames), "--screenshot-frame", str(args.frames - 20),
                   *at_args, "--exe", entry, "--timeout-seconds", "3000"]
            proc = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
            try:
                envelope = json.loads(proc.stdout)
            except json.JSONDecodeError:
                failures.append({"camera": cam["name"], "layer": layer, "error": proc.stdout[-500:] + proc.stderr[-500:]})
                continue
            result = envelope.get("result") or {}
            shot = result.get("screenshotPath")
            if not envelope.get("ok") or not shot or not os.path.exists(shot):
                failures.append({"camera": cam["name"], "layer": layer, "error": envelope.get("error"),
                                 "exitCode": result.get("exitCode"), "logTail": result.get("logTail")})
                continue
            shutil.copyfile(shot, os.path.join(out_dir, layer + ".png"))
            warnings = [line for line in (result.get("logTail") or []) if "[Warning]" in line or "[Error]" in line]
            print(f"{cam['name']}/{layer}: ok (warnings/errors in tail: {len(warnings)})", flush=True)
    with open(os.path.join(args.out, "capture_report.json"), "w", encoding="utf-8") as f:
        json.dump({"failures": failures}, f, ensure_ascii=False, indent=1)
    if failures:
        print(json.dumps(failures, ensure_ascii=False, indent=1)[:4000])
        sys.exit(1)


if __name__ == "__main__":
    main()
