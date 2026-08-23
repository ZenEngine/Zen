// 法線の octahedral パッキング(単位ベクトル ⇔ 2 成分)。G-Buffer 書き込み(OctEncode)と
// ライティング/デバッグ/SSAO の読み出し(OctDecode)が共有する。RG16F へ格納する規約。
module "ZnShaders.Core.Normal";

float2 SignNotZero(float2 v)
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
