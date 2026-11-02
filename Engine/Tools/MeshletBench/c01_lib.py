"""c01(Venice の c01_canal_ew)を Zen-Entry で 1 run 回す部品(Docs/Design/MeshletMultiMaterialClusters.md §9.1、MeshletCookQuality.md §58)。

1 run = Profile の Zen-Entry を --cooked-dir で起動し、固定の時間刻み・r.AA 0・pool 512・c01 のカメラで、指定の CVar を当てる。
stats.Meshlet(主ビュー / カスケードのクラスタ・三角形・Masked)、rendergraph.dump(パスごとの GPU 時間)、[GpuFrame]、最終色と法線ビューの撮影を集める。
"""
import json
import os
import re
import shutil
import statistics
import subprocess
import threading
import time
from pathlib import Path

from bench_common import SANDBOX, binaries

LEVEL = "/Game/VeniceAll/PL_Venice"
CAMERA = "camera.set 20.0000 4.0000 29.4000 -90.0000 -5.0000 58.7155"
COMMON = ("r.RenderScale.VramLimit 0;stats.FPS 0;viewport.viewaxes 0;viewport.grid 0;viewport.icons 0;r.DebugView.Label 0;"
          "r.Streaming.PoolSizeMB 512;r.AA 0")
DUMP = SANDBOX / "Saved" / "RenderGraphDump.json"
SHOTS = SANDBOX / "Saved" / "ScreenShots"
STATS_RE = re.compile(r"\[MeshletStats\] (\d+)f avg (\S+): clusters (\d+) triangles (\d+) \(SW clusters (\d+) triangles (\d+) / Masked clusters (\d+) "
                      r"triangles (\d+)\) instances (\d+) slots (\d+) judged (\d+) leaves (\d+) root clusters (\d+) triangles (\d+)")
GPU_RE = re.compile(r"\[GpuFrame\] 100f avg\(max\) ms: ([0-9.]+)\(([0-9.]+)\)")
CAP_RE = re.compile(r"予約 capacity=(\d+)")
STAT_KEYS = ("clusters", "triangles", "swClusters", "swTriangles", "maskedClusters", "maskedTriangles", "instances", "slots", "judged", "leaves",
             "rootClusters", "rootTriangles")


def run(out_dir: Path, name: str, cooked: Path, cvars: str = "", frames: int = 712, shots: bool = True, dumps: bool = True,
        frame_phases: bool = False, config: str = "Profile", camera: str = CAMERA) -> dict:
    """1 run。cooked = 置き場の Cooked フォルダ。返り値 = rc・capacity・stats(ビューごとの最後の平均)・passes(パスの中央値)・gpu([GpuFrame])・shots。"""
    out_dir.mkdir(parents=True, exist_ok=True)
    entry = binaries(config) / "Zen-Entry.exe"
    stamp = f"mb_{os.getpid()}_{int(time.time() * 1000)}"
    cv = COMMON + (";" + cvars.strip().strip(";") if cvars.strip() else "") + ";stats.Meshlet 100;" + camera + ";r.MaxFPS 0"
    if frame_phases:
        cv += ";stats.FramePhases 100"
    shot = frames - 22
    cmd = [str(entry), "--unattended", "--noeditorlink", f"--project={SANDBOX}", f"--level={LEVEL}", f"--exit-frame={frames}",
           "--cvars=app.FixedDeltaSeconds=0.0166667", f"--exec-at=5:{cv}", f"--cooked-dir={cooked}"]
    if shots:
        cmd += [f"--exec-at={shot}:TakeScreenShot {stamp}_lit", f"--exec-at={shot + 2}:viewport.viewmode 3",
                f"--exec-at={shot + 5}:TakeScreenShot {stamp}_nrm", f"--exec-at={shot + 7}:viewport.viewmode 0"]
    dump_frames = tuple(range(300, shot - 10, 40)) if dumps else ()
    cmd += [f"--exec-at={f}:rendergraph.dump" for f in dump_frames]
    if DUMP.exists():
        DUMP.unlink()
    collected = []
    stop = threading.Event()

    def watch():
        last = None
        while not stop.is_set():
            try:
                m = DUMP.stat().st_mtime
                if m != last:
                    time.sleep(0.2)
                    collected.append(json.loads(DUMP.read_text(encoding="utf-8")))
                    last = m
            except (OSError, ValueError):
                pass
            time.sleep(0.05)

    thread = threading.Thread(target=watch, daemon=True)
    thread.start()
    log = out_dir / f"{name}.log"
    with open(log, "w", encoding="utf-8", errors="replace") as f:
        rc = subprocess.run(cmd, stdout=f, stderr=subprocess.STDOUT, timeout=1800).returncode
    time.sleep(0.5)
    stop.set()
    thread.join()
    text = log.read_text(encoding="utf-8", errors="replace")
    stats = {m.group(2): dict(zip(STAT_KEYS, map(int, m.groups()[2:]))) for m in STATS_RE.finditer(text)}
    passes = {}
    for d in collected:
        acc = {}
        for t in d.get("gpuTimings", []):
            acc[t["name"]] = acc.get(t["name"], 0.0) + t["milliseconds"]
        for k, v in acc.items():
            passes.setdefault(k, []).append(v)
    result_shots = {}
    for kind in ("lit", "nrm"):
        src = SHOTS / f"{stamp}_{kind}.png"
        if src.exists():
            dst = out_dir / f"{name}_{kind}.png"
            shutil.move(str(src), dst)
            result_shots[kind] = str(dst)
    result = {"rc": rc, "capacity": sorted(set(CAP_RE.findall(text))), "stats": stats,
              "passes": {k: statistics.median(v) for k, v in passes.items()}, "gpu": [float(m.group(1)) for m in GPU_RE.finditer(text)],
              "dumpGpu": [d.get("gpuFrameMs") for d in collected], "shots": result_shots, "log": str(log)}
    if rc == 0 and "main.phase1" not in stats:
        raise RuntimeError(f"統計が空(レベルを読めていない): {log}")
    return result


def image_error(a_png: str, b_png: str, water_row: int = 560, exclude=None) -> dict:
    """2 枚の差: 水面(行 water_row 以降)を除き、画素ごとの 3 成分の差の最大の平均と、> 8 / > 32 の画素数。
    exclude = 除く画素(bool の 2 次元配列。画像と同じ大きさ。葉の資産の画素 = leaf_mask)。平均は残った画素で割る。"""
    import numpy as np
    from PIL import Image
    a = np.asarray(Image.open(a_png).convert("RGB")).astype(np.int16)[:water_row]
    b = np.asarray(Image.open(b_png).convert("RGB")).astype(np.int16)[:water_row]
    m = np.abs(a - b).max(axis=2)
    if exclude is not None:
        keep = ~exclude[:water_row]
        m = m[keep]
    return {"mean": float(m.mean()), "diff8": int((m > 8).sum()), "diff32": int((m > 32).sum())}


def leaf_mask(out_dir: Path, cooked: Path, lod_pixel_error: float = 0.8, dilate: int = 1, camera: str = CAMERA):
    """葉の資産(Masked の材質の三角形)の画素のマスク(MeshletCookQuality.md §62)。r.VisBuffer.SwRaster 1(全 SW。Masked の材質の三角形だけ HW)で
    RasterClass 表示(viewport.viewmode 19)を撮り、HW の色(シアン)の画素を葉とする。dilate 画素だけ膨らませる(輪郭の 1 画素の揺れ)。
    out_dir/leafmask.npy に保存し、あればそれを読む。"""
    import numpy as np
    from PIL import Image
    path = out_dir / "leafmask.npy"
    if path.exists():
        return np.load(path)
    r = run(out_dir, "leafmask", cooked, f"r.VisBuffer.LodPixelError {lod_pixel_error:.4f};r.VisBuffer.SwRaster 1;viewport.viewmode 19", dumps=False,
            camera=camera)
    img = np.asarray(Image.open(r["shots"]["lit"]).convert("RGB")).astype(np.int16)
    mask = (img[:, :, 2] > img[:, :, 0] + 40) & (img[:, :, 1] > img[:, :, 0] + 20)
    for _ in range(dilate):
        grown = mask.copy()
        grown[1:, :] |= mask[:-1, :]
        grown[:-1, :] |= mask[1:, :]
        grown[:, 1:] |= mask[:, :-1]
        grown[:, :-1] |= mask[:, 1:]
        mask = grown
    np.save(path, mask)
    Image.fromarray((mask * 255).astype(np.uint8)).save(out_dir / "leafmask.png")
    return mask
