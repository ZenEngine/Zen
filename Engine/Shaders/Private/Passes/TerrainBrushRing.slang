// 地形ブラシの円(ProceduralLandscape.md §8.2 (f))。フルスクリーンで深度からワールド座標を復元し、
// ブラシ中心からの水平距離が外周(半径)/ 内周(半径 × 硬さ)に近い画素へ線を、内側へ重み(ブラシの減衰と同じ式)の
// 薄い塗りを乗せる。**地表の画素だけ**: 復元した高さが地形の WorldData 高さ(編集セッションが毎フレーム書き換える
// ノード高さ = 今フレームの地表)と一致する画素に限る = 木や岩の上には出ない・ドラッグ中も盛った面に沿う・読み戻し不要。
// tonemap 後の LDR へプリマルチプライドアルファで合成する(Grid.slang と同じ段・同じブレンド)。

import ZnShaders.Scene.PerView;
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.Core.View;
import ZnShaders.Terrain.WorldData;

struct TerrainBrushRingConstants
{
    uint depthTextureIndex; // シーン深度(reverse-Z)の SRV
    float centerX;          // ブラシ中心(ワールド XZ)
    float centerZ;
    float radius;           // 外周 = 重み 0

    float innerRadius;      // 内周 = 重み 1 の端(半径 × 硬さ)
    float lineWidthPx;      // 線幅(画素)
    float fillAlpha;        // 内側の塗りの最大強度(重み 1 のとき)
    float heightTolerance;  // 地表判定の許容(m)。画素の地上の広がりに比例して足す

    float4 color;           // 線と塗りの色(rgb)+ 線の強度(a)

    // ---- TerrainWorldDataParams(ZnShaders.Terrain.WorldData)を平坦に運ぶ(entity の平行移動込み)----
    uint worldDataTableSrv;
    uint worldDataSectorsX;
    uint worldDataSectorsZ;
    uint worldDataLodCount;

    float worldDataOriginX;
    float worldDataOriginZ;
    float worldDataSectorSize;
    float worldDataSpacing;

    float worldDataHeightOffset;
    float worldDataHeightScale;
    uint worldDataNodeCount;
    uint _pad0;
};
ConstantBuffer<TerrainBrushRingConstants> gRing : register(b2);

TerrainWorldDataParams RingWorldData()
{
    TerrainWorldDataParams p;
    p.tableSrv = gRing.worldDataTableSrv;
    p.sectorsX = gRing.worldDataSectorsX;
    p.sectorsZ = gRing.worldDataSectorsZ;
    p.lodCount = gRing.worldDataLodCount;
    p.originX = gRing.worldDataOriginX;
    p.originZ = gRing.worldDataOriginZ;
    p.sectorSizeMeters = gRing.worldDataSectorSize;
    p.sampleSpacing = gRing.worldDataSpacing;
    p.heightOffset = gRing.worldDataHeightOffset;
    p.heightScale = gRing.worldDataHeightScale;
    p.nodeCount = gRing.worldDataNodeCount;
    p._pad = 0;
    return p;
}

[shader("vertex")]
FullscreenVsOut VsTerrainBrushRing(uint id : SV_VertexID)
{
    return MakeFullscreenTriangleVertex(id);
}

// ブラシの重み(CPU TerrainBrushWeightSq と同じ形。表示用なので距離そのもので書く)。
float RingWeight(float d, float radius, float innerRadius)
{
    if (d >= radius) return 0.0;
    if (d <= innerRadius) return 1.0;
    const float t = saturate((d * d - innerRadius * innerRadius) / max(radius * radius - innerRadius * innerRadius, 1e-6));
    return 1.0 - t * t * (3.0 - 2.0 * t);
}

[shader("pixel")]
float4 PsTerrainBrushRing(FullscreenVsOut input) : SV_Target0
{
    const int2 pixel = int2(input.position.xy);
    Texture2D<float4> depthTex = (DescriptorHandle<Texture2D<float4>>)gRing.depthTextureIndex;
    const float depth = depthTex.Load(int3(pixel, 0)).x;
    if (depth <= 0.0)
    {
        discard; // 空(reverse-Z の遠方)
    }
    const float4 world4 = mul(gViewParams.invViewProj, float4(UvToNdc(input.uv), depth, 1.0));
    const float3 world = world4.xyz / world4.w;

    // 地表の画素だけ(木・岩・建物の上には描かない)。許容 = 固定分 + 画素の地上の広がり(遠いほど・斜めほど大きい)。
    float terrainY = 0.0;
    if (!SampleTerrainWorldDataHeight(RingWorldData(), world.xz, 0u, terrainY))
    {
        discard;
    }
    const float footprint = length(fwidth(world));
    if (abs(world.y - terrainY) > gRing.heightTolerance + footprint * 2.0)
    {
        discard;
    }

    const float d = length(world.xz - float2(gRing.centerX, gRing.centerZ));
    const float aa = max(fwidth(d), 1e-5);
    // 深度が不連続な画素(地形の輪郭・地平線)では距離の微分が巨大になり、線/点の判定が誤って真になる = 捨てる。
    if (aa > gRing.radius * 0.25)
    {
        discard;
    }
    const float width = gRing.lineWidthPx;
    const float outer = 1.0 - saturate(abs(d - gRing.radius) / (aa * width));
    const float inner = gRing.innerRadius > 0.01 && gRing.innerRadius < gRing.radius * 0.99
        ? (1.0 - saturate(abs(d - gRing.innerRadius) / (aa * width))) * 0.7
        : 0.0;
    const float dotMask = 1.0 - saturate((d - aa * 2.5) / aa); // 中心の点
    const float fill = RingWeight(d, gRing.radius, gRing.innerRadius) * gRing.fillAlpha;
    const float lineAlpha = max(max(outer, inner), dotMask) * gRing.color.a;
    const float alpha = saturate(max(lineAlpha, fill));
    if (alpha < 1.0 / 255.0)
    {
        discard;
    }
    return float4(gRing.color.rgb * alpha, alpha); // プリマルチプライド
}
