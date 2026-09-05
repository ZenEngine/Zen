// 法線の octahedral パッキング(単位ベクトル ⇔ 2 成分)。G-Buffer 書き込み(OctEncode)と
// ライティング/デバッグ/SSAO の読み出し(OctDecode)が共有する。RG16F へ格納する規約。
module "ZnShaders.Core.Normal";

public float2 SignNotZero(float2 v)
{
    return float2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
}

// 単位法線 → 2 成分の octahedral 符号([0,1] 域。RG16F 格納用)。
public float2 OctEncode(float3 n)
{
    n /= (abs(n.x) + abs(n.y) + abs(n.z));
    float2 e = (n.z >= 0.0) ? n.xy : ((1.0 - abs(n.yx)) * SignNotZero(n.xy));
    return e * 0.5 + 0.5;
}

// ノーマルマップのサンプル値([0,1] 符号化)→ タンジェント空間の単位法線。
// **z は必ず xy から再構成する**: 法線テクスチャの cook 既定は BC5(RG 2ch)で B チャンネルは
// 存在しない(読むと 0 → z=-1 = 面の内側向きに破綻する)。全消費経路がこの関数を通ること
// (独自に xyz*2-1 で展開しない)。
public float3 UnpackNormalMap(float2 encodedXY)
{
    const float2 nxy = encodedXY * 2.0 - 1.0;
    return float3(nxy, sqrt(saturate(1.0 - dot(nxy, nxy))));
}

// OctEncode の逆。2 成分の octahedral 符号 → 正規化した単位法線。
public float3 OctDecode(float2 f)
{
    f = f * 2.0 - 1.0;
    float3 n = float3(f.x, f.y, 1.0 - abs(f.x) - abs(f.y));
    const float t = saturate(-n.z);
    n.x += n.x >= 0.0 ? -t : t;
    n.y += n.y >= 0.0 ? -t : t;
    return normalize(n);
}

// ---- 八面体スナップ 2×snorm16(uint 1 個)⇔ 単位法線。頂点フォーマット(MeshVertexPack.h)の法線規約。 ----
// C++ の EncodeOctNormalSnorm16 と対称。[Cigolle 2014] "A Survey of Efficient Representations for
// Independent Unit Vectors" の oct decode。頂点デコード(MeshVertex)/GPU 頂点生成(地形・海洋)/
// コンピュートスキニングの再量子化が共有する = 単一真実。
public float3 DecodeOctNormalSnorm16(uint packed)
{
    // 下位/上位 16bit を符号拡張して [-1,1] へ(int16 → float / 32767)。
    const int2 s = int2(packed << 16, packed & 0xFFFF0000u) >> 16;
    const float2 e = clamp(float2(s) / 32767.0, -1.0, 1.0);

    float3 n = float3(e.x, e.y, 1.0 - abs(e.x) - abs(e.y));
    if (n.z < 0.0)
    {
        n.xy = (1.0 - abs(float2(n.y, n.x))) * SignNotZero(n.xy);
    }
    return normalize(n);
}

// エンコード(同じ丸め・同じ基底。round(clamped·32767))。
public uint EncodeOctNormalSnorm16(float3 n)
{
    const float absSum = abs(n.x) + abs(n.y) + abs(n.z);
    const float inv = absSum > 0.0 ? 1.0 / absSum : 0.0;
    float2 e = n.xy * inv;
    if (n.z < 0.0)
    {
        e = (1.0 - abs(float2(e.y, e.x))) * SignNotZero(e);
    }
    const int2 s = int2(round(clamp(e, -1.0, 1.0) * 32767.0));
    return (uint(s.x) & 0xFFFFu) | (uint(s.y) << 16);
}
