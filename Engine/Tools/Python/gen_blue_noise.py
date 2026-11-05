# /// script
# requires-python = ">=3.11"
# ///
"""出力のディザ用のブルーノイズ(64×64・256 段)を生成する(Engine/Sources/Renderer/Private/Post/BlueNoise64.inl)。

方法: void-and-cluster(R. Ulichney, "The void-and-cluster method for dither array generation", SPIE 1913, 1993)。
トーラス上のガウス(σ = 1.5)のエネルギーで、最も密な所を抜き・最も疎な所を埋める順を順位にする。
順位 r(0..4095)を 256 段に写した値 = r * 256 // 4096(各値がちょうど 16 回ずつ出る = 一様分布)。

なぜ表を埋め込むか: 実行時に生成すると起動が遅くなり、構成(Debug / Profile)で結果が変わりうる。乱数の種は固定(下の SEED)で、
同じスクリプトからは必ず同じ表ができる(テスト BlueNoiseTable.* が分布と周波数の性質を確かめる)。

使い方: Engine\\Thirdparty\\uv\\uv.exe run --script Engine/Tools/Python/gen_blue_noise.py
"""
import math
import pathlib

N = 64
SIGMA = 1.5
SEED = 0x5A3F_1E27  # 初期の 2 値パターンを決める種(固定)
OUT = pathlib.Path(__file__).resolve().parents[2] / "Sources" / "Renderer" / "Private" / "Post" / "BlueNoise64.inl"


def lcg(state: int) -> int:
    return (state * 6364136223846793005 + 1442695040888963407) & 0xFFFF_FFFF_FFFF_FFFF


def main() -> None:
    radius = int(math.ceil(SIGMA * 4))
    kernel = []
    for dy in range(-radius, radius + 1):
        for dx in range(-radius, radius + 1):
            kernel.append((dx, dy, math.exp(-(dx * dx + dy * dy) / (2.0 * SIGMA * SIGMA))))

    size = N * N
    energy = [0.0] * size
    on = [False] * size

    def add(index: int, sign: float) -> None:
        x0, y0 = index % N, index // N
        for dx, dy, w in kernel:
            energy[((y0 + dy) % N) * N + (x0 + dx) % N] += sign * w

    def tightest_cluster() -> int:  # 点のある所で最もエネルギーが高い所
        best, best_e = -1, -1e30
        for i in range(size):
            if on[i] and energy[i] > best_e:
                best, best_e = i, energy[i]
        return best

    def largest_void() -> int:  # 点の無い所で最もエネルギーが低い所
        best, best_e = -1, 1e30
        for i in range(size):
            if not on[i] and energy[i] < best_e:
                best, best_e = i, energy[i]
        return best

    # 1. 初期の 2 値パターン(10%)を固定の種で置き、密集を抜いて空所へ移すのを収束まで繰り返す。
    state = SEED
    initial = size // 10
    placed = 0
    while placed < initial:
        state = lcg(state)
        i = (state >> 33) % size
        if not on[i]:
            on[i] = True
            add(i, 1.0)
            placed += 1
    while True:
        c = tightest_cluster()
        on[c] = False
        add(c, -1.0)
        v = largest_void()
        if v == c:
            on[c] = True
            add(c, 1.0)
            break
        on[v] = True
        add(v, 1.0)

    rank = [0] * size
    prototype = on[:]
    proto_energy = energy[:]
    # 2. 初期パターンから密集を抜いた順に、順位を上から下へ付ける。
    ones = sum(on)
    r = ones - 1
    while r >= 0:
        c = tightest_cluster()
        on[c] = False
        add(c, -1.0)
        rank[c] = r
        r -= 1
    # 3. 初期パターンに戻し、空所を埋めた順に残りの順位を付ける。
    on[:] = prototype
    energy[:] = proto_energy
    r = ones
    while r < size:
        v = largest_void()
        on[v] = True
        add(v, 1.0)
        rank[v] = r
        r += 1

    values = [rk * 256 // size for rk in rank]
    lines = [
        "// 生成物。手で編集しない。生成 = Engine/Tools/Python/gen_blue_noise.py(void-and-cluster・64×64・σ 1.5・256 段)。",
        "// 出力のディザ(TonemapPass)が読む。行優先(index = y * 64 + x)。",
        "inline constexpr uint8_t kBlueNoise64[64 * 64]{",
    ]
    for y in range(N):
        lines.append("\t" + ", ".join(str(v) for v in values[y * N:(y + 1) * N]) + ",")
    lines.append("};")
    OUT.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
    print(f"wrote {OUT}")


if __name__ == "__main__":
    main()
