# /// script
# requires-python = ">=3.11"
# ///
"""sRGB <-> リニア変換の定数表を生成する(Engine/Sources/TextureCook/Private/SrgbTables.inl)。

なぜ表を埋め込むか: mip 生成で std::pow(float) を実行時に使うと、最適化の有無(Debug / Profile)で結果の最後のビットが変わり、
cook の出力が構成によって 1 バイトずれることがあった(EditorPerfMeasurement.md §9。cook キャッシュを構成間で共有する前提が崩れる)。
表を定数にして、リニア → sRGB はしきい値との比較だけにすれば、どの最適化でも同じ結果になる。

使い方: Engine\\Thirdparty\\uv\\uv.exe run --script Engine/Tools/Python/gen_srgb_tables.py
"""
import pathlib
import struct


def srgb_to_linear(c: float) -> float:
    # IEC 61966-2-1(倍精度で計算してから float32 に丸める)
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def to_float32(value: float) -> float:
    return struct.unpack("<f", struct.pack("<f", value))[0]


def literal(value: float) -> str:
    # float32 の値を正確に表す 16 進浮動小数点リテラル(10 進の丸めに頼らない)。
    f = to_float32(value)
    return "0.0f" if f == 0.0 else f.hex() + "f"


def main() -> None:
    to_linear = [srgb_to_linear(i / 255.0) for i in range(256)]
    # バイト b(1..255)になるリニア値の下限 = srgbToLinear((b - 0.5) / 255)。
    # 旧実装の round(255 * linearToSrgb(x)) と同じ割り当て(単調なので境目の逆像で区切れる)。
    thresholds = [srgb_to_linear((b - 0.5) / 255.0) for b in range(1, 256)]
    floats = [to_float32(t) for t in thresholds]
    assert all(a < b for a, b in zip(floats, floats[1:])), "thresholds must be strictly increasing after rounding"

    def rows(values: list[float]) -> str:
        items = [literal(v) for v in values]
        return "\n".join("\t\t" + ", ".join(items[i:i + 6]) + "," for i in range(0, len(items), 6))

    out = pathlib.Path(__file__).resolve().parents[2] / "Sources" / "TextureCook" / "Private" / "SrgbTables.inl"
    out.write_text(
        "// 生成ファイル: Engine/Tools/Python/gen_srgb_tables.py(手で編集しない)。\n"
        "// sRGB <-> リニア(IEC 61966-2-1)の定数表。実行時に pow を使わず、最適化の有無で結果が変わらないようにする\n"
        "// (cook の出力を Debug / Profile で同じにする。EditorPerfMeasurement.md §9)。\n"
        "#pragma once\n\n"
        "namespace zen::SrgbTables\n{\n"
        "\t// sRGB 8bit 値 → リニア [0, 1]。\n"
        "\tinline constexpr float ToLinear[256]{\n" + rows(to_linear) + "\n\t};\n\n"
        "\t// リニア → sRGB 8bit の境目。ToSrgbThreshold[b - 1] = バイト b(1..255)になるリニア値の下限。\n"
        "\t// バイト = この表で「値以下のしきい値の個数」(比較だけで決まる)。\n"
        "\tinline constexpr float ToSrgbThreshold[255]{\n" + rows(thresholds) + "\n\t};\n"
        "}\n",
        encoding="utf-8",
        newline="\n",
    )
    print(f"wrote {out}")


if __name__ == "__main__":
    main()
