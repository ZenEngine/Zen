"""基準画像(このディレクトリの *.png)と候補ディレクトリの同名 PNG を NVIDIA FLIP(LDR)で比較する。
使い方: python flip_compare.py <candidate_dir> [--out <dir>]
要: pip install numpy pillow flip-evaluator(社内網では --trusted-host pypi.org --trusted-host files.pythonhosted.org)

ゲート(TerrainSurfaceComposite.md §4.2、2026-09-06 改訂):
  - 画像全体の FLIP 平均 < 0.02
  - 地形内部(基準画像の緑優勢画素を 3px 侵食した領域)の FLIP p99 < 0.2
  画像全体の max は使わない: TAA のジッタ位相差がシルエット 1px に 0.2〜0.4 の孤立スパイクを作るため
  (地形の描画差ではない)。wire は形状のみなので参考値(ゲート外)。
"""
import sys, os, json, argparse
import numpy as np
from PIL import Image
import flip_evaluator as flip

def load(path):
    return np.asarray(Image.open(path).convert("RGB"), dtype=np.float32) / 255.0

def terrain_interior(ref):
    """基準画像から地形画素(緑優勢)を取り、3px 侵食してシルエットを除く。"""
    terr = (ref[..., 1] > ref[..., 2] + 0.03) & (ref[..., 1] > 0.15)
    er = terr.copy()
    for dy in (-3, 0, 3):
        for dx in (-3, 0, 3):
            er &= np.roll(np.roll(terr, dy, 0), dx, 1)
    return er

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("candidate")
    ap.add_argument("--out", default=None, help="誤差マップ PNG と flip_results.json の出力先")
    ap.add_argument("--mean", type=float, default=0.02)
    ap.add_argument("--p99", type=float, default=0.2)
    args = ap.parse_args()
    base_dir = os.path.dirname(os.path.abspath(__file__))
    names = sorted(f for f in os.listdir(base_dir) if f.endswith(".png") and f != "probe.png")
    if args.out:
        os.makedirs(args.out, exist_ok=True)
    results = {}
    ok = True
    for name in names:
        cand = os.path.join(args.candidate, name)
        if not os.path.exists(cand):
            print(f"{name:28s} MISSING")
            ok = False
            continue
        ref = load(os.path.join(base_dir, name))
        tst = load(cand)
        if ref.shape != tst.shape:
            print(f"{name:28s} SIZE MISMATCH ref={ref.shape} cand={tst.shape}")
            ok = False
            continue
        err_map, mean, _ = flip.evaluate(ref, tst, "LDR")
        err_map = np.asarray(err_map)
        mx = float(err_map.max())
        interior = terrain_interior(ref)
        if interior.sum() > 0:
            in_mean = float(err_map[interior].mean())
            in_p99 = float(np.percentile(err_map[interior], 99))
        else:
            in_mean, in_p99 = 0.0, 0.0
        gate = "wire" not in name
        passed = (mean < args.mean and in_p99 < args.p99) if gate else True
        ok = ok and passed
        results[name] = {"mean": float(mean), "max": mx, "interior_mean": in_mean, "interior_p99": in_p99,
                         "gated": gate, "pass": passed}
        print(f"{name:28s} mean={mean:.4f} max={mx:.3f} interior mean={in_mean:.4f} p99={in_p99:.3f} "
              f"{'PASS' if passed else 'FAIL'}{'' if gate else ' (ref only)'}")
        if args.out:
            Image.fromarray((np.clip(err_map, 0, 1) * 255).astype(np.uint8)).save(
                os.path.join(args.out, name.replace(".png", "_flip.png")))
    if args.out:
        with open(os.path.join(args.out, "flip_results.json"), "w", encoding="utf-8") as f:
            json.dump(results, f, indent=2)
    print("GATE", "PASS" if ok else "FAIL")
    sys.exit(0 if ok else 1)

if __name__ == "__main__":
    main()
