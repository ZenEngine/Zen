// 遠景影(Docs/Design/DistantShadows.md): 地形の高さ場を太陽方向の正射影で描く depth-only パス。
// 近景 CSM(ShadowDepth.slang)の外側 = r.Shadow.Distance 以遠を 1 枚で受ける。
//
// - meshlet インスタンス・頂点 VB・ジオモーフを経由しない。ノードの R16 高さテクスチャ(全ノード常駐)を VS が直接読み、
//   粗い格子(quadsPerSide² quad × 6 頂点、index buffer なし)をノードごとに Draw する。影のキャスタなので表示形状との
//   数 m のずれは許容(キャスタ=粗 LOD / 受光面=表示 LOD の形状差は基準画像で固定)。
// - 存在しない面を作らない: 有効 quad 数の外と穴(MaterialID 255)は ZnShaders.Terrain.NodeMask の規則で退化させる
//   (表示用の TerrainVertexGen と同じ関数)。穴は quad の 4 隅のどれかが穴なら quad 全体を 1 点に潰す。
// - 深度は標準 Z(近=0)。パンケーキングは PSO 側 depthClipEnable=false。
import ZnShaders.Scene.PerView;
import ZnShaders.Terrain.NodeMask;

// b0: ノードごとの push 定数(FarTerrainShadowRenderer が Draw ごとに SetPushConstants)。
cbuffer FarTerrainShadowConstants : register(b0)
{
    uint gHeightSrv;        // R16_Unorm 257²(Texture2DArray の 1 スライスビュー)
    uint gMaterialIdSrv;    // R8_Unorm 257²(無効 = 穴なし)
    uint gValidQuadsX;      // 実データのある quad 数(ノード本来の 256 quad 単位。TerrainFeature と同じ式)
    uint gValidQuadsZ;
    float gOriginX;         // ノード (-x,-z) 角のワールド XZ
    float gOriginZ;
    float gSampleSpacing;   // このノードのサンプル間隔(m。LOD に応じて 0.5 << lod)
    float gHeightOffset;    // h = heightOffset + u16/65535 × heightScale(ワールド Y はこれに原点 Y を足した値)
    float gHeightScale;
    uint gQuadsPerSide;     // 描く格子の quad 数(例 128 = 2 サンプル置き)
    uint gSampleStep;       // 格子 1 quad が何サンプル分か(256 / quadsPerSide)
    uint gSamplesPerNode;   // 257
};

struct FarShadowVsOut
{
    float4 position : SV_Position;
};

[shader("vertex")]
FarShadowVsOut VsFarTerrainShadow(uint vertexId : SV_VertexID)
{
    const uint quad = vertexId / 6u;
    const uint corner = vertexId - quad * 6u;
    const uint qx = quad % gQuadsPerSide;
    const uint qz = quad / gQuadsPerSide;

    // quad の 2 三角形: (0,0)(1,0)(0,1) / (1,0)(1,1)(0,1)。ワインディングは PSO が両面なので気にしない。
    const uint2 cornerOffsets[6] = { uint2(0, 0), uint2(1, 0), uint2(0, 1), uint2(1, 0), uint2(1, 1), uint2(0, 1) };
    uint2 v = uint2(qx, qz) + cornerOffsets[corner];

    // 穴: quad の 4 隅(サンプル座標)のどれかが穴なら quad 全体を (qx,qz) の 1 点へ潰す(面積 0 = 描かれない)。
    const int sx0 = int(qx * gSampleStep), sz0 = int(qz * gSampleStep);
    const int sx1 = int((qx + 1u) * gSampleStep), sz1 = int((qz + 1u) * gSampleStep);
    const int samples = int(gSamplesPerNode);
    const bool hole = TerrainIsHoleVertex(gMaterialIdSrv, sx0, sz0, samples) || TerrainIsHoleVertex(gMaterialIdSrv, sx1, sz0, samples)
        || TerrainIsHoleVertex(gMaterialIdSrv, sx0, sz1, samples) || TerrainIsHoleVertex(gMaterialIdSrv, sx1, sz1, samples);
    if (hole)
    {
        v = uint2(qx, qz);
    }

    // 有効範囲外はサンプル座標で境界へ畳む(TerrainVertexGen と同じ規則)。
    const int x = TerrainClampToValidQuads(int(v.x * gSampleStep), gValidQuadsX);
    const int z = TerrainClampToValidQuads(int(v.y * gSampleStep), gValidQuadsZ);

    Texture2DArray<float> heights = (DescriptorHandle<Texture2DArray<float>>)gHeightSrv;
    const float h = gHeightOffset + heights.Load(int4(x, z, 0, 0)) * gHeightScale;
    const float3 world = float3(gOriginX + float(x) * gSampleSpacing, h, gOriginZ + float(z) * gSampleSpacing);

    FarShadowVsOut output;
    output.position = mul(gViewParams.viewProj, float4(world, 1.0)); // b1 = 遠景カスケードのライト viewProj
    return output;
}

[shader("pixel")]
void PsFarTerrainShadow(FarShadowVsOut input)
{
    // depth-only。
}
