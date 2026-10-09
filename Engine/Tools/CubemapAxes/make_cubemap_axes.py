# /// script
# requires-python = ">=3.11"
# dependencies = ["numpy", "pillow"]
# ///
"""キューブマップの向きを確かめる画像を作る(各面に色と軸の名前。Zen の座標系に合わせる)。

    Engine\\Thirdparty\\uv\\uv.exe run --script Engine/Tools/CubemapAxes/make_cubemap_axes.py [--out Engine/Content/Debug]

出力:
- CubemapAxes.hdr       緯度経度の Radiance HDR(TextureCube の取り込み = TextureCubeImporter がそのまま受ける形)
- CubemapAxes_cross.png 展開図(人が見る用。中央 = -Z = カメラの既定の前方)

Zen の座標系: 右手系・Y が上・カメラの既定の前方は -Z。各面は「その軸の方向を向いて、内側から見たとき」に文字が正しく読める
向きで描く(右 = 前方 × 上)。上の向き: 横の 4 面は +Y、+Y の面は +Z、-Y の面は -Z(-Z を向いたカメラを上下に 90 度
振ったときの画面の上)。各面の上端に「up: 軸」、右端に「right: 軸」を書く。鏡写し・回転・面の取り違えは文字で分かる。
緯度経度の写像は cook(TextureCook/Private/EquirectToCube.cpp の SampleEquirect)と同じ:
u = atan2(z, x) / 2π + 0.5、v = acos(y) / π。
"""

import argparse
import os

import numpy as np
from PIL import Image, ImageDraw, ImageFont

FACE_SIZE = 1024

# (名前, 前方, 上, 地の色(リニア), 文字の色)
FACES = [
    ("+X", (1, 0, 0), (0, 1, 0), (1.0, 1.0, 1.0), (0, 0, 0)),
    ("-X", (-1, 0, 0), (0, 1, 0), (1.0, 0.0, 0.0), (0, 0, 0)),
    ("+Y", (0, 1, 0), (0, 0, 1), (0.0, 0.05, 1.0), (255, 255, 255)),
    ("-Y", (0, -1, 0), (0, 0, -1), (0.05, 1.0, 0.0), (0, 0, 0)),
    ("+Z", (0, 0, 1), (0, 1, 0), (1.0, 0.85, 0.0), (0, 0, 0)),
    ("-Z", (0, 0, -1), (0, 1, 0), (0.08, 0.08, 0.08), (255, 255, 255)),
]
SUBTITLE = {"+Y": "up", "-Y": "down", "-Z": "camera forward", "+Z": "camera back"}


def axis_name(v):
    i = int(np.argmax(np.abs(v)))
    return ("+" if v[i] > 0 else "-") + "XYZ"[i]


def linear_to_srgb8(c):
    c = np.clip(np.asarray(c, dtype=np.float32), 0.0, 1.0)
    s = np.where(c <= 0.0031308, c * 12.92, 1.055 * np.power(c, 1 / 2.4) - 0.055)
    return tuple(int(round(x * 255)) for x in s)


def draw_face(name, forward, up, color, text):
    """内側から見た面(画像の右 = 前方 × 上、画像の上 = 上)。戻り値はリニアの float RGB。"""
    right = np.cross(np.array(forward), np.array(up))
    img = Image.new("RGB", (FACE_SIZE, FACE_SIZE), linear_to_srgb8(color))
    d = ImageDraw.Draw(img)
    big = ImageFont.load_default(size=FACE_SIZE // 4)
    mid = ImageFont.load_default(size=FACE_SIZE // 14)
    small = ImageFont.load_default(size=FACE_SIZE // 18)
    c = FACE_SIZE // 2
    d.text((c, c - FACE_SIZE // 16), name, fill=text, font=big, anchor="mm")
    if name in SUBTITLE:
        d.text((c, c + FACE_SIZE // 4), SUBTITLE[name], fill=text, font=mid, anchor="mm")
    # 上と右の向き(三角の矢印 + 軸の名前)
    m = FACE_SIZE // 40
    d.polygon([(c, m), (c - 3 * m, 4 * m), (c + 3 * m, 4 * m)], fill=text)
    d.text((c, 5 * m), "up: " + axis_name(up), fill=text, font=small, anchor="ma")
    d.polygon([(FACE_SIZE - m, c), (FACE_SIZE - 4 * m, c - 3 * m), (FACE_SIZE - 4 * m, c + 3 * m)], fill=text)
    d.text((FACE_SIZE - 2 * m, c - 5 * m), "right: " + axis_name(right), fill=text, font=small, anchor="rb")
    # 面の境目(継ぎ目のずれが見える細い枠)
    d.rectangle([0, 0, FACE_SIZE - 1, FACE_SIZE - 1], outline=(128, 128, 128), width=max(2, FACE_SIZE // 256))
    srgb = np.asarray(img, dtype=np.float32) / 255.0
    return np.where(srgb <= 0.04045, srgb / 12.92, np.power((srgb + 0.055) / 1.055, 2.4)), right


def build_equirect(faces, width):
    height = width // 2
    ss = 2  # 2×2 の超標本化(文字の縁のギザギザを減らす)
    w, h = width * ss, height * ss
    uu, vv = np.meshgrid((np.arange(w) + 0.5) / w, (np.arange(h) + 0.5) / h)
    phi = (uu - 0.5) * 2.0 * np.pi
    theta = vv * np.pi
    dirs = np.stack([np.sin(theta) * np.cos(phi), np.cos(theta), np.sin(theta) * np.sin(phi)], axis=-1)
    out = np.zeros((h, w, 3), dtype=np.float32)
    best = np.full((h, w), -np.inf, dtype=np.float32)
    for (name, forward, up, _color, _text), (pixels, right) in zip(FACES, faces):
        f = np.array(forward, dtype=np.float32)
        u = np.array(up, dtype=np.float32)
        along = dirs @ f
        mask = (along > best) & (along > 0)
        best = np.where(mask, along, best)
        s = (dirs @ right.astype(np.float32)) / np.maximum(along, 1e-6)
        t = (dirs @ u) / np.maximum(along, 1e-6)
        px = np.clip(((s + 1) * 0.5 * FACE_SIZE).astype(np.int64), 0, FACE_SIZE - 1)
        py = np.clip(((1 - t) * 0.5 * FACE_SIZE).astype(np.int64), 0, FACE_SIZE - 1)
        out[mask] = pixels[py[mask], px[mask]]
    return out.reshape(height, ss, width, ss, 3).mean(axis=(1, 3))


def write_hdr(path, rgb):
    """Radiance RGBE(圧縮なしの走査線)。"""
    h, w = rgb.shape[:2]
    rgb = np.maximum(rgb, 0.0)
    m = rgb.max(axis=-1)
    valid = m > 1e-32
    exponent = np.where(valid, np.floor(np.log2(np.where(valid, m, 1.0))) + 1, 0)
    scale = np.where(valid, 256.0 / np.exp2(exponent), 0.0)
    rgbe = np.zeros((h, w, 4), dtype=np.uint8)
    rgbe[..., :3] = np.clip(rgb * scale[..., None], 0, 255).astype(np.uint8)
    rgbe[..., 3] = np.where(valid, exponent + 128, 0).astype(np.uint8)
    with open(path, "wb") as f:
        f.write(b"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n" + f"-Y {h} +X {w}\n".encode("ascii"))
        f.write(rgbe.tobytes())


def write_cross(path, faces):
    """展開図: 中央 = -Z(カメラの前方)、左 = -X、右 = +X、その右 = +Z、上 = +Y、下 = -Y(どれも内側から見た向き)。"""
    n = FACE_SIZE // 2
    cell = {"-X": (0, 1), "-Z": (1, 1), "+X": (2, 1), "+Z": (3, 1), "+Y": (1, 0), "-Y": (1, 2)}
    img = Image.new("RGB", (4 * n, 3 * n), (40, 40, 40))
    for (name, *_rest), (pixels, _right) in zip(FACES, faces):
        srgb = np.where(pixels <= 0.0031308, pixels * 12.92, 1.055 * np.power(pixels, 1 / 2.4) - 0.055)
        face = Image.fromarray((np.clip(srgb, 0, 1) * 255).astype(np.uint8)).resize((n, n), Image.LANCZOS)
        cx, cy = cell[name]
        img.paste(face, (cx * n, cy * n))
    img.save(path)


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", default=os.path.normpath(os.path.join(here, "..", "..", "Content", "Debug")))
    ap.add_argument("--width", type=int, default=1024, help="緯度経度の幅(高さはその半分)")
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    faces = [draw_face(name, f, u, c, t) for name, f, u, c, t in FACES]
    write_hdr(os.path.join(args.out, "CubemapAxes.hdr"), build_equirect(faces, args.width))
    write_cross(os.path.join(args.out, "CubemapAxes_cross.png"), faces)
    print(os.path.join(args.out, "CubemapAxes.hdr"))


main()
