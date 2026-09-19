// **地形ブラシ適用 CS**(ProceduralLandscape.md §3.3。CPU 正本 = ZnTerrainCook/BrushApply.h)。
// LOD0 セクタ 1 個の Paint 層差分(R16_SINT 257²)へ、最大 32 スタンプのストロークを適用する。
// テクセルごとに全スタンプを float で逐次加算し、最後に 1 回だけ int16 へ丸める(CPU と同式・同順・precise)。
struct TerrainBrushApplyConstants
{
    uint deltaUav;       // RWTexture2D<int> R16_SINT 257²
    uint baseSrv;        // Texture2D<float> R32F(Flatten 用。他は未使用)
    uint mode;           // 0 Raise / 1 Lower / 2 Flatten
    uint stampCount;     // ≤ 32

    float sectorOriginX; // セクタ (-x,-z) 角のワールド XZ(entity 平行移動込み)
    float sectorOriginZ;
    float spacing;       // LOD0 サンプル間隔
    float radius;

    float hardness;
    float strength;
    float targetHeight;
    float heightAlpha;

    float heightUnit;
    uint samples;        // 257
    uint _pad0;
    uint _pad1;

    float4 stamps[32];   // xy = ワールド XZ / z = 筆圧 / w = 未使用
};
ConstantBuffer<TerrainBrushApplyConstants> gBrush : register(b2);

float BrushWeightSq(float distanceSq, float radius, float hardness)
{
    if (radius <= 0.0) return 0.0;
    precise float radiusSq = radius * radius;
    if (distanceSq >= radiusSq) return 0.0;
    precise float innerR = radius * clamp(hardness, 0.0, 0.999);
    precise float innerSq = innerR * innerR;
    if (distanceSq <= innerSq) return 1.0;
    precise float t = (distanceSq - innerSq) / (radiusSq - innerSq);
    precise float s = t * t * (3.0 - 2.0 * t);
    precise float w = 1.0 - s;
    return w;
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsTerrainBrushApply(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gBrush.samples || dtid.y >= gBrush.samples)
    {
        return;
    }
    RWTexture2D<int> delta = (DescriptorHandle<RWTexture2D<int>>)gBrush.deltaUav;
    precise float x = gBrush.sectorOriginX + float(dtid.x) * gBrush.spacing;
    precise float z = gBrush.sectorOriginZ + float(dtid.y) * gBrush.spacing;
    precise float alphaUnit = gBrush.heightAlpha * gBrush.heightUnit;
    precise float invAlphaUnit = alphaUnit != 0.0 ? 1.0 / alphaUnit : 0.0;
    precise float invUnit = gBrush.heightUnit != 0.0 ? 1.0 / gBrush.heightUnit : 0.0;
    precise float startDelta = float(delta[dtid.xy]);
    precise float d = startDelta;
    [loop]
    for (uint s = 0; s < gBrush.stampCount; ++s)
    {
        const float4 stamp = gBrush.stamps[s];
        precise float dx = x - stamp.x;
        precise float dz = z - stamp.y;
        precise float distSq = dx * dx + dz * dz;
        precise float w = BrushWeightSq(distSq, gBrush.radius, gBrush.hardness);
        if (w <= 0.0) continue;
        precise float k = w * stamp.z;
        if (gBrush.mode == 0u)
        {
            d = d + (gBrush.strength * k) * invUnit;
        }
        else if (gBrush.mode == 1u)
        {
            d = d - (gBrush.strength * k) * invUnit;
        }
        else
        {
            Texture2D<float> baseTex = (DescriptorHandle<Texture2D<float>>)gBrush.baseSrv;
            precise float base = baseTex.Load(int3(dtid.xy, 0));
            precise float c = base + alphaUnit * d;
            d = d + ((gBrush.targetHeight - c) * k) * invAlphaUnit;
        }
    }
    if (d != startDelta)
    {
        precise float rounded = d + (d >= 0.0 ? 0.5 : -0.5);
        precise float clamped = clamp(rounded, -32768.0, 32767.0);
        delta[dtid.xy] = int(clamped);
    }
}
