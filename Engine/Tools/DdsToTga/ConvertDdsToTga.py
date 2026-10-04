"""DDS → TGA 一括変換(Zen のテクスチャインポータは DDS を読めないため)。

NVIDIA Texture Tools Exporter(nvtt_export.exe)で mip 0 だけを展開し、次の後処理をして TGA に書く:
  - BC5(ATI2/BC5U)は RG しか無いので、B に Z = sqrt(1 - x^2 - y^2) を再構成して埋める(タンジェント空間ノーマル)。
  - アルファが全画素 255 なら 24bit に落とす。

TGA は DDS と同じフォルダに同じステムで出す。FBX が `xxx.dds` を参照していても、Zen の FBX 取り込みは
拡張子を `.tga` に差し替えて探すので、FBX は書き換えなくてよい。

使い方:
  python ConvertDdsToTga.py <DDS のフォルダ> [--nvtt <nvtt_export.exe>] [--jobs N] [--force]
nvtt_export.exe は --nvtt → 環境変数 NVTT_EXPORT → PATH → %ProgramFiles%\\NVIDIA Corporation\\NVIDIA Texture Tools の順に探す。
"""

import argparse
import concurrent.futures
import os
import shutil
import struct
import subprocess
import sys
import tempfile

import numpy as np


def find_nvtt(explicit):
    candidates = []
    if explicit:
        candidates.append(explicit)
    if os.environ.get("NVTT_EXPORT"):
        candidates.append(os.environ["NVTT_EXPORT"])
    on_path = shutil.which("nvtt_export")
    if on_path:
        candidates.append(on_path)
    program_files = os.environ.get("ProgramFiles")
    if program_files:
        candidates.append(os.path.join(program_files, "NVIDIA Corporation", "NVIDIA Texture Tools", "nvtt_export.exe"))
    for c in candidates:
        if os.path.isfile(c):
            return c
    sys.exit("nvtt_export.exe が見つからない(--nvtt か環境変数 NVTT_EXPORT で指定する)。探した場所: " + ", ".join(candidates))


def is_bc5(dds_path):
    with open(dds_path, "rb") as f:
        header = f.read(148)
    if len(header) < 128 or header[:4] != b"DDS ":
        raise ValueError("DDS ではない: " + dds_path)
    fourcc = header[84:88]
    if fourcc in (b"ATI2", b"BC5U", b"BC5S"):
        return True
    if fourcc == b"DX10" and len(header) >= 132:
        dxgi = struct.unpack("<I", header[128:132])[0]
        return dxgi in (82, 83, 84)  # BC5_TYPELESS / UNORM / SNORM
    return False


def read_tga(path):
    data = open(path, "rb").read()
    id_len, cmap_type, image_type = data[0], data[1], data[2]
    width, height = struct.unpack("<HH", data[12:16])
    bpp, desc = data[16], data[17]
    if cmap_type != 0 or image_type != 2 or bpp not in (24, 32):
        raise ValueError(f"想定外の TGA(nvtt の出力): type={image_type} cmap={cmap_type} bpp={bpp}: {path}")
    offset = 18 + id_len
    channels = bpp // 8
    pixels = np.frombuffer(data, dtype=np.uint8, count=width * height * channels, offset=offset)
    return pixels.reshape(height, width, channels).copy(), desc


def write_tga(path, pixels, desc):
    height, width, channels = pixels.shape
    origin_bits = desc & 0x30
    alpha_bits = 8 if channels == 4 else 0
    header = struct.pack("<BBBHHBHHHHBB", 0, 0, 2, 0, 0, 0, 0, 0, width, height, channels * 8, origin_bits | alpha_bits)
    tmp = path + ".tmp"
    with open(tmp, "wb") as f:
        f.write(header)
        f.write(np.ascontiguousarray(pixels).tobytes())
    os.replace(tmp, path)


def reconstruct_normal_z(bgra):
    # TGA は BGRA 順。R = X, G = Y。
    x = bgra[..., 2].astype(np.float32) / 255.0 * 2.0 - 1.0
    y = bgra[..., 1].astype(np.float32) / 255.0 * 2.0 - 1.0
    z = np.sqrt(np.clip(1.0 - x * x - y * y, 0.0, 1.0))
    bgra[..., 0] = np.clip(np.rint((z * 0.5 + 0.5) * 255.0), 0, 255).astype(np.uint8)


def convert(nvtt, dds_path, force):
    tga_path = os.path.splitext(dds_path)[0] + ".tga"
    if not force and os.path.isfile(tga_path) and os.path.getmtime(tga_path) >= os.path.getmtime(dds_path):
        return dds_path, "skip", None
    bc5 = is_bc5(dds_path)
    with tempfile.TemporaryDirectory() as tmp_dir:
        raw_path = os.path.join(tmp_dir, "raw.tga")
        result = subprocess.run([nvtt, dds_path, "--no-mips", "-o", raw_path], capture_output=True, text=True)
        if result.returncode != 0 or not os.path.isfile(raw_path):
            return dds_path, "fail", (result.stdout + result.stderr).strip()
        pixels, desc = read_tga(raw_path)
    if pixels.shape[2] == 4:
        if bc5:
            reconstruct_normal_z(pixels)
        if np.all(pixels[..., 3] == 255):
            pixels = pixels[..., :3]
    elif bc5:
        return dds_path, "fail", "BC5 なのに nvtt の出力が 24bit"
    write_tga(tga_path, pixels, desc)
    return dds_path, "normal" if bc5 else "ok", None


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder")
    parser.add_argument("--nvtt")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--force", action="store_true")
    args = parser.parse_args()

    nvtt = find_nvtt(args.nvtt)
    files = sorted(
        os.path.join(args.folder, f) for f in os.listdir(args.folder) if f.lower().endswith(".dds"))
    if not files:
        sys.exit("DDS が無い: " + args.folder)

    counts = {"ok": 0, "normal": 0, "skip": 0, "fail": 0}
    failures = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        futures = [pool.submit(convert, nvtt, f, args.force) for f in files]
        for i, fut in enumerate(concurrent.futures.as_completed(futures), 1):
            path, status, message = fut.result()
            counts[status] += 1
            if status == "fail":
                failures.append((path, message))
            if i % 25 == 0 or i == len(files):
                print(f"[{i}/{len(files)}] {counts}", flush=True)

    for path, message in failures:
        print(f"FAIL {path}: {message}", file=sys.stderr)
    print(f"done: {counts}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
