// **地形ブラシ適用 CS**(ProceduralLandscape.md §3.3。CPU 正本 = ZnTerrainCook/BrushApply.h)。
// LOD0 セクタ 1 個の Paint 層差分(R16_SINT 257²)へ、最大 32 スタンプのストロークを適用する。
// テクセルごとに全スタンプを float で逐次加算し、最後に 1 回だけ int16 へ丸める(CPU と同式・同順・precise)。
// Smooth は周囲 (2r+1)² のストローク前の合成高さ(composed R32F)の平均へ寄せる(r = ブラシ半径の 1/4・1..8 サンプル)。隣のセクタは neighborSrv で読む
// (共有境界のサンプルは両セクタで同じ値 = 継ぎ目なし)。Erase は差分を 0 へ寄せ、0 方向へ切り捨てる。
struct TerrainBrushApplyConstants
{
    uint deltaUav;       // RWTexture2D<int> R16_SINT 257²
    uint baseSrv;        // Texture2D<float> R32F(Flatten 用。他は未使用)
    uint mode;           // 0 Raise / 1 Lower / 2 Flatten / 3 Smooth / 4 Erase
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
    // Smooth 用: 3×3 セクタの composed SRV(添字 = (dz+1)·3 + (dx+1)、4 = このセクタ。0xFFFFFFFF = 無い)。
    uint neighborSrv0;
    uint neighborSrv1;

    uint neighborSrv2;
    uint neighborSrv3;
    uint neighborSrv4;
    uint neighborSrv5;

    uint neighborSrv6;
    uint neighborSrv7;
    uint neighborSrv8;
    uint smoothRadius;   // Smooth の平均の半径(サンプル数。CPU TerrainBrushSmoothRadiusFor = 1..8)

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

static const uint kInvalidSrv = 0xFFFFFFFFu;

uint NeighborSrv(int index)
{
    switch (index)
    {
    case 0: return gBrush.neighborSrv0;
    case 1: return gBrush.neighborSrv1;
    case 2: return gBrush.neighborSrv2;
    case 3: return gBrush.neighborSrv3;
    case 4: return gBrush.neighborSrv4;
    case 5: return gBrush.neighborSrv5;
    case 6: return gBrush.neighborSrv6;
    case 7: return gBrush.neighborSrv7;
    default: return gBrush.neighborSrv8;
    }
}

// CPU TerrainBrushSmoothMean と同じ走査順(z 外側・x 内側)・同じ逐次加算。
bool SmoothMean(int i, int j, out float mean)
{
    const int quads = int(gBrush.samples) - 1;
    precise float sum = 0.0;
    precise float count = 0.0;
    mean = 0.0;
    if (gBrush.neighborSrv4 == kInvalidSrv)
    {
        return false;
    }
    const int smoothRadius = int(gBrush.smoothRadius);
    for (int oz = -smoothRadius; oz <= smoothRadius; ++oz)
    {
        for (int ox = -smoothRadius; ox <= smoothRadius; ++ox)
        {
            int li = i + ox;
            int lj = j + oz;
            int sdx = 0;
            int sdz = 0;
            if (li < 0) { sdx = -1; li += quads; } else if (li > quads) { sdx = 1; li -= quads; }
            if (lj < 0) { sdz = -1; lj += quads; } else if (lj > quads) { sdz = 1; lj -= quads; }
            uint srv = NeighborSrv((sdz + 1) * 3 + (sdx + 1));
            if (srv == kInvalidSrv)
            {
                srv = gBrush.neighborSrv4; // 地形の端 = 自セクタの端でクランプ
                li = clamp(i + ox, 0, quads);
                lj = clamp(j + oz, 0, quads);
            }
            Texture2D<float> composed = (DescriptorHandle<Texture2D<float>>)srv;
            precise float h = composed.Load(int3(li, lj, 0));
            if (h >= 3.0e38)
            {
                continue; // 穴は平均に入れない
            }
            sum = sum + h;
            count = count + 1.0;
        }
    }
    if (count <= 0.0)
    {
        return false;
    }
    mean = sum / count;
    return true;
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
    precise float rate = clamp(gBrush.strength, 0.0, 1.0); // Smooth / Erase の寄せる割合
    precise float startDelta = float(delta[dtid.xy]);
    precise float d = startDelta;
    float smoothMean = 0.0;
    bool smoothValid = false;
    if (gBrush.mode == 3u)
    {
        Texture2D<float> center = (DescriptorHandle<Texture2D<float>>)gBrush.neighborSrv4;
        const bool centerHole = gBrush.neighborSrv4 != kInvalidSrv && center.Load(int3(dtid.xy, 0)) >= 3.0e38;
        smoothValid = !centerHole && SmoothMean(int(dtid.x), int(dtid.y), smoothMean);
    }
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
        else if (gBrush.mode == 2u)
        {
            Texture2D<float> baseTex = (DescriptorHandle<Texture2D<float>>)gBrush.baseSrv;
            precise float base = baseTex.Load(int3(dtid.xy, 0));
            precise float c = base + alphaUnit * d;
            d = d + ((gBrush.targetHeight - c) * k) * invAlphaUnit;
        }
        else if (gBrush.mode == 3u)
        {
            if (smoothValid)
            {
                Texture2D<float> baseTex = (DescriptorHandle<Texture2D<float>>)gBrush.baseSrv;
                precise float base = baseTex.Load(int3(dtid.xy, 0));
                precise float c = base + alphaUnit * d;
                precise float kr = k * rate;
                d = d + ((smoothMean - c) * kr) * invAlphaUnit;
            }
        }
        else if (gBrush.mode == 4u)
        {
            precise float kr = k * rate;
            d = d - d * kr;
        }
    }
    if (d != startDelta)
    {
        // Erase は 0 方向の切り捨て(±0.5 の丸めだと ±1 が残り続ける)。
        precise float rounded = gBrush.mode == 4u ? d : d + (d >= 0.0 ? 0.5 : -0.5);
        precise float clamped = clamp(rounded, -32768.0, 32767.0);
        delta[dtid.xy] = int(clamped);
    }
}
