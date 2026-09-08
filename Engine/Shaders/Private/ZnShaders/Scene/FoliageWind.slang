// 植生の風(Foliage.md M4)。**エンジン側の頂点プログラム**(マテリアル WPO ではない)= メッシュレット経路の
// 全消費者(HW/SW ラスタ・リゾルブの位置復元・影・velocity)が同じ関数で同じ変位を評価する。
//
// 入力:
//  - インスタンスフラグ kMeshletInstanceFlagFoliageWind(cook が植生ストリームを持つメッシュに立つ)。
//  - 頂点バッファ先頭ヘッダ +16 = 植生ストリームの byte offset(0 = 無し)。ストリームは頂点 index 並列 8B:
//      half3 pivotOffset(要素重心 - 頂点位置。葉は自分の重心、幹/枝は 0)/ u8 phase / u8 kind(0=幹枝 1=葉)。
//  - FoliageWindGpu(MeshletScene が毎フレーム書く 32B): 方向・速度・時刻(cur/prev)・ガスト・強さ。
// モデル(HZD の 3 階層頂点プログラムと同じ分解。係数は独自):
//  1. 幹の曲げ: 高さ比 h² × 半径 × 強さ(全体が風下へ倒れる。ガストで振幅が脈動)。
//  2. 枝の揺れ: 高さ × sin(時間 + 位相 + 幹からの距離)(要素ごとに位相が違う)。
//  3. 葉の細動: 葉(kind=1)は要素重心まわりの小さな剛体回転(伸びずに揺れる)。
// 時刻は cur/prev を切り替えて同じ式で評価する = velocity が風の動きを正しく出す。
module "ZnShaders.Scene.FoliageWind";

import ZnShaders.Scene.MeshletGpuScene;
import ZnShaders.Core.Math;
import ZnShaders.Scene.FoliageFade; // 風スケール(フラグ bit 16..31。M8 プロファイル)

public struct FoliageWindGpu
{
    public float3 direction; // ワールド(正規化)
    public float speed;      // 0..∞(揺れの周波数スケール)
    public float time;       // 今フレーム 秒
    public float prevTime;   // 前フレーム 秒
    public float gust;       // 0..1(脈動の深さ)
    public float strength;   // 0..∞(振幅スケール。0 = 無風)
};

public FoliageWindGpu LoadFoliageWind(uint windSrv)
{
    FoliageWindGpu w;
    if (windSrv == 0xFFFFFFFFu)
    {
        w.direction = float3(1.0, 0.0, 0.0);
        w.speed = 0.0; w.time = 0.0; w.prevTime = 0.0; w.gust = 0.0; w.strength = 0.0;
        return w;
    }
    ByteAddressBuffer buffer = (DescriptorHandle<ByteAddressBuffer>)windSrv;
    const uint4 a = buffer.Load4(0);
    const uint4 b = buffer.Load4(16);
    w.direction = asfloat(a.xyz);
    w.speed = asfloat(a.w);
    w.time = asfloat(b.x);
    w.prevTime = asfloat(b.y);
    w.gust = asfloat(b.z);
    w.strength = asfloat(b.w);
    return w;
}

/** 頂点バッファヘッダ +16 の植生ストリーム offset(0 = 無し)。 */
public uint LoadFoliageStreamOffset(ByteAddressBuffer vertices)
{
    return vertices.Load(16);
}

struct FoliageVertexData
{
    float3 pivotOffset; // 要素重心 - 頂点位置(オブジェクト空間)
    float phase;        // 0..1
    uint kind;          // 0 = 幹/枝, 1 = 葉
};

FoliageVertexData LoadFoliageVertex(ByteAddressBuffer vertices, uint streamOffset, uint vertexIndex)
{
    const uint2 words = vertices.Load2(streamOffset + vertexIndex * 8);
    FoliageVertexData d;
    d.pivotOffset = float3(f16tof32(words.x & 0xFFFFu), f16tof32(words.x >> 16), f16tof32(words.y & 0xFFFFu));
    d.phase = float((words.y >> 16) & 0xFFu) / 255.0;
    d.kind = (words.y >> 24) & 0xFFu;
    return d;
}

// ロドリゲスの回転(単位軸 axis まわりに angle)。
float3 RotateAroundAxis(float3 v, float3 axis, float angle)
{
    float s, c;
    sincos(angle, s, c);
    return v * c + cross(axis, v) * s + axis * dot(axis, v) * (1.0 - c);
}

/**
* 風の変位(オブジェクト空間)。column0..2 = インスタンス行列の列(回転+スケール)、bounds = ローカル球。
* useCurrentTime=false は前フレーム時刻で評価(velocity の prev 位置)。
*/
public float3 ApplyFoliageWindRaw(
    float3 column0, float3 column1, float3 column2, float4 boundsCenterRadius, float3 instanceOrigin, uint flags,
    ByteAddressBuffer vertices, uint vertexIndex, float3 positionLocal, uint windSrv, bool useCurrentTime)
{
    if ((flags & kMeshletInstanceFlagFoliageWind) == 0 || windSrv == 0xFFFFFFFFu)
    {
        return positionLocal;
    }
    const uint streamOffset = LoadFoliageStreamOffset(vertices);
    if (streamOffset == 0)
    {
        return positionLocal;
    }
    const FoliageWindGpu wind = LoadFoliageWind(windSrv);
    if (wind.strength <= 0.0)
    {
        return positionLocal;
    }
    const float time = useCurrentTime ? wind.time : wind.prevTime;
    const FoliageVertexData d = LoadFoliageVertex(vertices, streamOffset, vertexIndex);
    const float3 pivot = positionLocal + d.pivotOffset;

    // ワールド風向 → オブジェクト空間(回転の逆 = 転置。スケールは normalize で消す)。
    const float3 windLocal = normalize(float3(
        dot(column0, wind.direction), dot(column1, wind.direction), dot(column2, wind.direction)) + 1e-6);
    const float radius = max(boundsCenterRadius.w, 1e-3);
    const float baseY = boundsCenterRadius.y - radius;
    const float h = saturate((pivot.y - baseY) / (2.0 * radius));
    // インスタンス位相(原点ハッシュ)= 隣の木と同期しない。
    const float instancePhase = frac(dot(instanceOrigin, float3(0.1031, 0.1131, 0.0973)) * 43758.5453) * TWO_PI;
    // M8: インスタンス(範囲)ごとの強さ/速さスケール(フラグ上位ビット。CPU インスタンスは 0 = 1.0)。
    const float strengthScale = FoliageWindStrengthScale(flags);
    const float speedScale = FoliageWindSpeedScale(flags);
    const float speed = wind.speed * speedScale;
    const float gust = 1.0 + wind.gust * sin(time * (0.35 + 0.15 * speed) + instancePhase);
    const float amplitude = wind.strength * strengthScale * gust;

    // 1. 幹の曲げ(風下へ。h² で先端ほど)。
    float3 displacement = windLocal * (h * h * radius * 0.03 * amplitude);
    // 2. 枝の揺れ(要素位相 + 幹からの距離で位相がずれる)。
    const float radial = length((pivot - boundsCenterRadius.xyz).xz);
    const float sway = sin(time * (1.3 + 0.7 * speed) + d.phase * TWO_PI + radial * 0.8 + instancePhase)
        * radius * 0.012 * amplitude * h;
    displacement += windLocal * sway;
    displacement.y -= abs(sway) * 0.35; // 揺れの端で僅かに垂れる(弧を描く)
    // 3. 葉の細動(重心まわりの剛体回転。風向と上向きに直交する軸)。
    float3 p = positionLocal;
    if (d.kind == 1)
    {
        float3 axis = cross(windLocal, float3(0.0, 1.0, 0.0));
        const float axisLength = length(axis);
        axis = axisLength > 1e-4 ? axis / axisLength : float3(1.0, 0.0, 0.0);
        const float angle = sin(time * (3.5 + 2.5 * speed) + d.phase * 12.566 + pivot.x * 2.0)
            * 0.12 * amplitude;
        p = pivot + RotateAroundAxis(positionLocal - pivot, axis, angle);
    }
    return p + displacement;
}

public float3 ApplyFoliageWind(MeshletInstanceRecord instance, ByteAddressBuffer vertices, uint vertexIndex,
    float3 positionLocal, uint windSrv, bool useCurrentTime)
{
    return ApplyFoliageWindRaw(instance.column0.xyz, instance.column1.xyz, instance.column2.xyz,
        instance.boundsCenterRadius, instance.column3.xyz, instance.flags,
        vertices, vertexIndex, positionLocal, windSrv, useCurrentTime);
}

/** カリング用: 風の最大変位に相当する球の膨らみ(ローカル半径単位)。 */
public float FoliageWindBoundsSlack(uint flags, float instanceRadius)
{
    return (flags & kMeshletInstanceFlagFoliageWind) != 0 ? instanceRadius * 0.08 : 0.0;
}
