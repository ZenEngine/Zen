// **海洋ノード頂点生成 CS**(TerrainVertexGen と同型。Docs/Design/Ocean.md §2)。
// 共有トポロジ(32×32 パッチ × 9×9 頂点 = 257² 格子)の各頂点について、ワールド XZ を 3 カスケードの
// displacement(uv_c = world / L_c、mip_c = clamp(lod + mipBias_c, 0, maxMip_c))で合成サンプルし、
// ノードローカル位置 (x + ΣDx, Σh, z + ΣDz) を 16B パック頂点へ書く。毎フレーム全ノード実行。
//
// 法線/接線 = derivs テクスチャ(スペクトル厳密勾配)の合成から解析的に構築:
//   tx = (1+Σdxx, Σhx, Σdxz)、tz = (Σdxz, Σhz, 1+Σdzz)、n = cross(tz, tx)。
//
// **geomorph(連続 LOD)**: 読む mip を「頂点のカメラ距離 d だけの連続関数」にする:
//   m(d) = log2(d / (lod0Size·lodScale))、頂点の mip = max(lod + mipAdd, m(d)) + mipBias_c
// ノード LOD は下限クランプにしか使わないので、同じワールド点を共有する 2 ノードは常に同じ mip を読む
// (= 共有辺で内容が一致・分割の瞬間も親と子が同じ mip = ポップなし)。証明:
//   - 距離分割で残った粗いノード B(lod l+1)は最近点距離 ≥ size_B·s なので全頂点で m(d) ≥ l+1
//     → B は m(d) を読む。細かい隣 A(lod l)の同じ点は max(l, m(d)) = m(d)。一致。
//   - B が分割される瞬間も最近点 = size_B·s なので子(lod l)は m(d) ≥ l+1 を読む = B と同じ。
//   - 予算切れで距離基準より粗いまま残った B(最近点 < size_B·s)だけは m(d) < l+1 があり得るが、
//     細かい側の辺は edgeLodDelta で +1 段の下限(下記)を持つので B のクランプ値と一致する。
// 旧実装(ノード基準の距離比 [1.15,1.85] を線形 morph)は粗い側の共有辺頂点が距離比 > 1.15 になる
// (AABB 最近点で割るため頂点距離は対角線ぶん大きい)= 既定 lodScale 1 で共有辺の 76% が不一致だった。
//
// **亀裂対策**(隣が 1 段粗い辺 = edgeLodDelta): その辺上の頂点は位置と法線/接線の**両方**を粗い側と一致させる。
//   (1) 偶数頂点は下限を +1 段にして読む(粗い側 = max(l+1, m(d)) と同じ uv・同じ mip = ビット一致)
//   (2) 奇数頂点は両隣(+1 段下限)の平均(粗い側の辺はその 2 点の線形補間そのもの)
//   (3) 角は 2 辺のどちらも +1 段なので自動的に一致
// mipBias_c = log2(頂点間隔(lod0) / texel_c)。uv = ノードローカル [0,1]²(リゾルブが復元)。
import ZnShaders.Scene.MeshVertex;

struct OceanVertexGenConstants
{
    uint displacementSrv0; // Texture2D<float4>(mip 付き)×3
    uint displacementSrv1;
    uint displacementSrv2;
    uint derivsSrv0;       // Texture2D<float4>(mip 付き)×3
    uint derivsSrv1;
    uint derivsSrv2;
    uint foamSrv;          // 未使用(状態遷移の宣言用に feature が Read するだけ)
    uint dstUav;           // RWByteAddressBuffer(32B ヘッダ + patchesPerSide² × 81 × 16B)
    uint edgeLodDelta;     // bit0 = -X / bit4 = +X / bit8 = -Z / bit12 = +Z
    uint lod;              // ノード LOD
    float spacing;         // 頂点間隔(m)= ノード辺長 / (patchesPerSide × 8)
    float originX;         // ノード (-x,-z) 角のワールド XZ
    float originZ;
    float invPatch0;       // 1 / L_c ×3
    float invPatch1;
    float invPatch2;
    float mipBias0;        // lod0 での頂点間隔 / texel_c の log2 ×3
    float mipBias1;
    float mipBias2;
    float maxMip0;         // 各カスケードの最終 mip ×3(N 共通なら同値)
    float maxMip1;
    float maxMip2;
    float cameraLocalX;    // カメラ位置(ノードローカル空間。geomorph の距離基準)
    float cameraLocalY;
    float cameraLocalZ;
    float invMorphBase;    // 1 / (lod0Size × lodDistanceScale)(連続 LOD の距離基準。全ノード共通)。0 = 無効(スカート)
    float _pad0;           // float3 quantBias を 16B 境界へ(CB ミラーの静的検証が要求)
    float _pad1;
    float3 quantBias;      // ヘッダと同値
    float quantStep;
    uint displacementSrv3; // カスケード 3(うねり。L0×4.73)
    uint derivsSrv3;
    float invPatch3;
    float mipBias3;
    float maxMip3;
    uint patchesPerSide;   // 1 辺のパッチ数(格子分割 = patchesPerSide × 8 quad/辺)。スカートは粗い
    uint lastVertex;       // 1 辺の最終頂点 index(= patchesPerSide × 8)
    uint _pad2;
};
ConstantBuffer<OceanVertexGenConstants> gOceanVertexGen : register(b2);

SamplerState gOceanLinearWrap : register(s3); // GlobalRootSignature 静的サンプラ(LinearWrap)

static const uint kPatchVerticesSide = 9;
static const uint kVerticesPerPatch = 81;

struct OceanVertexSample
{
    float3 position;   // ノードローカル(変位込み)
    float3 normal;
    float3 tangentDir;
};

// 連続 LOD の mip(頂点距離だけの関数。ノードに依存しない)。
float OceanContinuousMip(int x, int z)
{
    if (gOceanVertexGen.invMorphBase <= 0.0)
    {
        return 0.0; // スカート: lod の下限クランプだけが効く
    }
    const float2 local = float2(float(x), float(z)) * gOceanVertexGen.spacing;
    const float3 rel = float3(local.x, 0.0, local.y)
        - float3(gOceanVertexGen.cameraLocalX, gOceanVertexGen.cameraLocalY, gOceanVertexGen.cameraLocalZ);
    return log2(max(length(rel) * gOceanVertexGen.invMorphBase, 1e-4));
}

// 格子 (x, z) の合成サンプル。mipAdd = 0(自 LOD)/ 1(粗い側と一致させる辺 = 下限を 1 段上げる)。
OceanVertexSample OceanSampleVertex(int x, int z, float mipAdd)
{
    Texture2D<float4> disp0 = (DescriptorHandle<Texture2D<float4>>)gOceanVertexGen.displacementSrv0;
    Texture2D<float4> disp1 = (DescriptorHandle<Texture2D<float4>>)gOceanVertexGen.displacementSrv1;
    Texture2D<float4> disp2 = (DescriptorHandle<Texture2D<float4>>)gOceanVertexGen.displacementSrv2;
    Texture2D<float4> disp3 = (DescriptorHandle<Texture2D<float4>>)gOceanVertexGen.displacementSrv3;
    Texture2D<float4> derivs0 = (DescriptorHandle<Texture2D<float4>>)gOceanVertexGen.derivsSrv0;
    Texture2D<float4> derivs1 = (DescriptorHandle<Texture2D<float4>>)gOceanVertexGen.derivsSrv1;
    Texture2D<float4> derivs2 = (DescriptorHandle<Texture2D<float4>>)gOceanVertexGen.derivsSrv2;
    Texture2D<float4> derivs3 = (DescriptorHandle<Texture2D<float4>>)gOceanVertexGen.derivsSrv3;

    const float2 local = float2(float(x), float(z)) * gOceanVertexGen.spacing;
    const float2 world = float2(gOceanVertexGen.originX, gOceanVertexGen.originZ) + local;
    const float lodF = max(float(gOceanVertexGen.lod) + mipAdd, OceanContinuousMip(x, z));
    const float mip0 = clamp(lodF + gOceanVertexGen.mipBias0, 0.0, gOceanVertexGen.maxMip0);
    const float mip1 = clamp(lodF + gOceanVertexGen.mipBias1, 0.0, gOceanVertexGen.maxMip1);
    const float mip2 = clamp(lodF + gOceanVertexGen.mipBias2, 0.0, gOceanVertexGen.maxMip2);
    const float mip3 = clamp(lodF + gOceanVertexGen.mipBias3, 0.0, gOceanVertexGen.maxMip3);
    const float2 uv0 = world * gOceanVertexGen.invPatch0;
    const float2 uv1 = world * gOceanVertexGen.invPatch1;
    const float2 uv2 = world * gOceanVertexGen.invPatch2;
    const float2 uv3 = world * gOceanVertexGen.invPatch3;

    // 最終 mip(2×2 平均。FFT 場は DC=0 なので ≈ 0)に達したカスケードはサンプルしない = 遠景ノードで細波
    // カスケードの 4 サンプルを省く(GPU 実測で OceanVertexGen が最大項。分岐はノード内でほぼ一様)。
    float4 dp = disp0.SampleLevel(gOceanLinearWrap, uv0, mip0);
    float4 dv = derivs0.SampleLevel(gOceanLinearWrap, uv0, mip0);
    if (mip1 < gOceanVertexGen.maxMip1)
    {
        dp += disp1.SampleLevel(gOceanLinearWrap, uv1, mip1);
        dv += derivs1.SampleLevel(gOceanLinearWrap, uv1, mip1);
    }
    if (mip2 < gOceanVertexGen.maxMip2)
    {
        dp += disp2.SampleLevel(gOceanLinearWrap, uv2, mip2);
        dv += derivs2.SampleLevel(gOceanLinearWrap, uv2, mip2);
    }
    if (mip3 < gOceanVertexGen.maxMip3)
    {
        dp += disp3.SampleLevel(gOceanLinearWrap, uv3, mip3);
        dv += derivs3.SampleLevel(gOceanLinearWrap, uv3, mip3);
    }

    OceanVertexSample s;
    s.position = float3(local.x + dp.x, dp.y, local.y + dp.z);
    // dv = (Σhx, Σhz, Σdxx, Σdzz)、dp.w = Σdxz。
    const float3 tx = float3(1.0 + dv.z, dv.x, dp.w);
    const float3 tz = float3(dp.w, dv.y, 1.0 + dv.w);
    float3 normal = cross(tz, tx);
    const float normalLen = length(normal);
    s.normal = normalLen > 1e-8 ? normal / normalLen : float3(0.0, 1.0, 0.0);
    s.tangentDir = normalize(tx);
    return s;
}

// 辺吸着込みの頂点。
OceanVertexSample OceanSnappedVertex(int x, int z)
{
    const uint delta = gOceanVertexGen.edgeLodDelta;
    const int lastVertex = int(gOceanVertexGen.lastVertex);
    const bool onMinusX = (x == 0) && (delta & 0x1u) != 0;
    const bool onPlusX = (x == lastVertex) && (delta & 0x10u) != 0;
    const bool onMinusZ = (z == 0) && (delta & 0x100u) != 0;
    const bool onPlusZ = (z == lastVertex) && (delta & 0x1000u) != 0;
    if (onMinusX || onPlusX)
    {
        if ((z & 1) != 0)
        {
            const OceanVertexSample a = OceanSampleVertex(x, z - 1, 1.0);
            const OceanVertexSample b = OceanSampleVertex(x, z + 1, 1.0);
            OceanVertexSample s;
            s.position = 0.5 * (a.position + b.position);
            s.normal = normalize(a.normal + b.normal);
            s.tangentDir = normalize(a.tangentDir + b.tangentDir);
            return s;
        }
        return OceanSampleVertex(x, z, 1.0);
    }
    if (onMinusZ || onPlusZ)
    {
        if ((x & 1) != 0)
        {
            const OceanVertexSample a = OceanSampleVertex(x - 1, z, 1.0);
            const OceanVertexSample b = OceanSampleVertex(x + 1, z, 1.0);
            OceanVertexSample s;
            s.position = 0.5 * (a.position + b.position);
            s.normal = normalize(a.normal + b.normal);
            s.tangentDir = normalize(a.tangentDir + b.tangentDir);
            return s;
        }
        return OceanSampleVertex(x, z, 1.0);
    }
    return OceanSampleVertex(x, z, 0.0);
}

[numthreads(81, 1, 1)]
[shader("compute")]
void CsOceanVertexGen(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint patch = groupId.x;
    const uint local = gtid.x;
    const uint patchesPerSide = gOceanVertexGen.patchesPerSide;
    if (patch >= patchesPerSide * patchesPerSide || local >= kVerticesPerPatch)
    {
        return;
    }
    const uint px = patch % patchesPerSide;
    const uint pz = patch / patchesPerSide;
    const int x = int(px * 8 + local % kPatchVerticesSide);
    const int z = int(pz * 8 + local / kPatchVerticesSide);

    RWByteAddressBuffer dst = (DescriptorHandle<RWByteAddressBuffer>)gOceanVertexGen.dstUav;

    const OceanVertexSample v = OceanSnappedVertex(x, z);
    // handedness = -1: uv0(ノードローカル [0,1]²)は u=+X, v=+Z で、B = w·cross(N,T) = w·cross(+Y,+X) = -w·Z。
    // dP/dv = +Z に合わせるには w = -1(+1 だと Normal ピンの法線マップの緑軸が他のメッシュと逆になる)。
    const float4 tangent = float4(v.tangentDir, -1.0);

    // 量子化 + 16B パック(MeshVertex の正典。範囲超過は clamp)。
    const int3 s = QuantizeMeshVertexPosition(v.position, gOceanVertexGen.quantBias, gOceanVertexGen.quantStep);
    const uint packedNormal = EncodeOctNormalSnorm16(v.normal);
    const uint tangentFrame = EncodeTangentFrame(packedNormal, tangent);
    const float2 uv = float2(float(x), float(z)) / float(gOceanVertexGen.lastVertex);

    const uint vertexIndex = patch * kVerticesPerPatch + local;
    StoreMeshVertexWords(dst, vertexIndex, PackMeshVertexWords(s, packedNormal, tangentFrame, PackMeshVertexUv(uv)));
}
