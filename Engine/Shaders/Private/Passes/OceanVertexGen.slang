// **海洋ノード頂点生成 CS**(TerrainVertexGen と同型。Docs/Design/Ocean.md §2)。
// 共有トポロジ(patchesPerSide² パッチ × 9×9 頂点。ノードは 8² = 65² 格子)の各頂点について、ワールド XZ を 4 カスケードの
// displacement(uv_c = world / L_c、mip_c = clamp(lod + mipBias_c, 0, maxMip_c))で合成サンプルし、
// ノードローカル位置 (x + ΣDx, Σh, z + ΣDz) を 16B パック頂点へ書く。毎フレーム全ノード実行。
//
// 法線/接線 = derivs テクスチャ(スペクトル厳密勾配)の合成から解析的に構築:
//   tx = (1+Σdxx, Σhx, Σdxz)、tz = (Σdxz, Σhz, 1+Σdzz)、n = cross(tz, tx)。
//
// **geomorph(連続 LOD)**: 読む mip を「頂点のカメラ距離 d だけの連続関数」にする:
//   m(d) = log2(d / (lod0Size·lodScale))、頂点の mip = max(lod + δ, m(d)) + mipBias_c
// ノード LOD は下限クランプにしか使わないので、同じワールド点を共有する 2 ノードは常に同じ mip を読む
// (= 共有辺で内容が一致・分割の瞬間も親と子が同じ mip = ポップなし)。証明:
//   - 距離分割で残った粗いノード B(lod l+1)は最近点距離 ≥ size_B·s なので全頂点で m(d) ≥ l+1
//     → B は m(d) を読む。細かい隣 A(lod l)の同じ点は max(l, m(d)) = m(d)。一致。
//   - B が分割される瞬間も最近点 = size_B·s なので子(lod l)は m(d) ≥ l+1 を読む = B と同じ。
//   - 予算切れで距離基準より粗いまま残った B(最近点 < size_B·s)だけは m(d) < l+1 があり得るが、
//     細かい側の境界頂点は δ(下記)で B の LOD を下限に持つので B のクランプ値と一致する。
// 距離はワールド座標から測る(ノードローカルのカメラ位置を CPU で引くと原点ごとに丸めが変わり、mip がずれる)。
// 旧実装(ノード基準の距離比 [1.15,1.85] を線形 morph)は粗い側の共有辺頂点が距離比 > 1.15 になる
// (AABB 最近点で割るため頂点距離は対角線ぶん大きい)= 既定 lodScale 1 で共有辺の 76% が不一致だった。
//
// **共有境界の一致**(隣接ノードの共有頂点を**ワールド位置でビット一致**させる。VS はノード原点の平行移動を足すだけ):
//   頂点を共有するノードのうち最も粗い LOD を lod + δ とする(δ = 辺 edgeLodDelta 0/1・角 cornerLodDelta 0..2。
//   restricted quadtree なので辺は ≤1、斜めにだけ接する角は ≤2)。境界頂点はどのノードでも δ 基準で同じ計算をする:
//   (1) mip の下限 = lod + δ(= 最も粗い共有ノード自身の下限。同じ uv・同じ mip = 同じ変位と法線)
//   (2) 位置は **lod + δ の量子化格子**へ、そのノード辺長のセル角を基準に丸めてから自ノードのローカルへ戻す
//       (OceanSharedPosition)。C++ は LOD0 辺長を root の量子化ステップ(2 冪)の倍数へ揃えている
//       (OceanFeature ComputeNodeUnitSize)ので、ノード原点は全 LOD のステップの倍数 = 格子はワールドで共通。
//       丸めた値は自ノードの(より細かい)格子上にもあるので量子化で誤差が出ず、VS の原点加算も同じ実数の丸めになる。
//       セル角基準の差分(|値| ≤ 辺長)で丸めるので、原点の大きさによる float 丸めがノード間で食い違わない。
//   (3) 1 段粗い辺の奇数頂点(粗い側に頂点が無い T 字)は両隣(上の規則で丸め済み)の中点
//       (粗い側の辺はその 2 点の線形補間そのもの。T 字の中点だけは格子に載らないことがある)
//
// **遠景の世代**(r.Ocean.Quality < 2。OceanFeature::AddPasses): LOD ≥ freezeLod のノードは世代フレームにだけ生成される。
//   それより細かいノードの「遠景ノードと共有する頂点」(lod + δ ≥ freezeLod)は世代外フレームでは**書かない**
//   (= 世代の値のまま凍結)。ping-pong バッファで今回書く側が最後に書いた側と違うときは frozenSourceSrv から写す。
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
    uint edgeLodDelta;     // 辺の LOD 差 nibble(0/1): -X @0 / +X @4 / -Z @8 / +Z @12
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
    float cameraWorldX;    // カメラのワールド XZ(geomorph の距離基準。全ノード共通 = 共有頂点で mip が一致)
    float cameraAboveSea;  // カメラ高度 − 海面
    float cameraWorldZ;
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
    uint cornerLodDelta;   // 角の LOD 差 nibble(0..2): (-X,-Z) @0 / (+X,-Z) @4 / (-X,+Z) @8 / (+X,+Z) @12
    float quantStepLod1;   // lod+1 / lod+2 の量子化ステップ(共有境界の丸め格子)
    float quantStepLod2;
    uint freezeLod;        // 0 = 凍結なし。> 0 = lod + δ ≥ freezeLod の頂点は書かない(遠景の世代外フレーム)
    uint frozenSourceSrv;  // 凍結頂点の写し元(ByteAddressBuffer)。0xFFFFFFFF = 書かずに残す
};
ConstantBuffer<OceanVertexGenConstants> gOceanVertexGen : register(b2);

SamplerState gOceanLinearWrap : register(s3); // GlobalRootSignature 静的サンプラ(LinearWrap)

static const uint kPatchVerticesSide = 9;
static const uint kVerticesPerPatch = 81;

struct OceanVertexSample
{
    float3 displacement; // Σ(Dx, h, Dz)
    float3 position;     // ノードローカル(変位込み)
    float3 normal;
    float3 tangentDir;
};

// 未変位の格子点のワールド XZ(原点 + 整数 × 間隔。どのノードから見ても同じ実数の丸め)。
float2 OceanVertexWorldXZ(int x, int z)
{
    return float2(gOceanVertexGen.originX, gOceanVertexGen.originZ) + float2(float(x), float(z)) * gOceanVertexGen.spacing;
}

// 連続 LOD の mip(頂点のワールド位置とカメラだけの関数。ノードに依存しない)。
float OceanContinuousMip(float2 world)
{
    if (gOceanVertexGen.invMorphBase <= 0.0)
    {
        return 0.0; // スカート: lod の下限クランプだけが効く
    }
    const float3 rel = float3(world.x - gOceanVertexGen.cameraWorldX, -gOceanVertexGen.cameraAboveSea,
        world.y - gOceanVertexGen.cameraWorldZ);
    return log2(max(length(rel) * gOceanVertexGen.invMorphBase, 1e-4));
}

// 格子 (x, z) の合成サンプル。lodDelta = 0(自 LOD)/ δ(最も粗い共有ノードの LOD を mip の下限にする境界頂点)。
OceanVertexSample OceanSampleVertex(int x, int z, uint lodDelta)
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
    const float2 world = OceanVertexWorldXZ(x, z);
    const float lodF = max(float(gOceanVertexGen.lod + lodDelta), OceanContinuousMip(world));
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
    s.displacement = dp.xyz;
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

bool OceanOnNodeBoundary(int x, int z)
{
    const int lastVertex = int(gOceanVertexGen.lastVertex);
    return x == 0 || z == 0 || x == lastVertex || z == lastVertex;
}

// 頂点を共有するノードのうち最も粗いものとの LOD 差 δ(内部 0 / 辺 edgeLodDelta / 角 cornerLodDelta)。
uint OceanVertexLodDelta(int x, int z)
{
    const int lastVertex = int(gOceanVertexGen.lastVertex);
    const bool minusX = x == 0;
    const bool plusX = x == lastVertex;
    const bool minusZ = z == 0;
    const bool plusZ = z == lastVertex;
    if ((minusX || plusX) && (minusZ || plusZ))
    {
        const uint corner = (plusX ? 1u : 0u) + (plusZ ? 2u : 0u);
        return (gOceanVertexGen.cornerLodDelta >> (corner * 4u)) & 0xFu;
    }
    if (minusX)
    {
        return gOceanVertexGen.edgeLodDelta & 0xFu;
    }
    if (plusX)
    {
        return (gOceanVertexGen.edgeLodDelta >> 4u) & 0xFu;
    }
    if (minusZ)
    {
        return (gOceanVertexGen.edgeLodDelta >> 8u) & 0xFu;
    }
    if (plusZ)
    {
        return (gOceanVertexGen.edgeLodDelta >> 12u) & 0xFu;
    }
    return 0u;
}

float OceanLodQuantStep(uint lodDelta)
{
    return lodDelta == 0u ? gOceanVertexGen.quantStep : (lodDelta == 1u ? gOceanVertexGen.quantStepLod1 : gOceanVertexGen.quantStepLod2);
}

// 共有境界の位置(ノードローカル)。冒頭「共有境界の一致」(2)。演算は全て「同じ実数を同じ順で丸める」形に保つこと
// (world・anchor・変位はどのノードでも同値、丸め後の snapped と anchor − origin は 2 冪格子上で厳密)。
float3 OceanSharedPosition(int x, int z, float3 displacement, uint lodDelta)
{
    const float2 world = OceanVertexWorldXZ(x, z);
    const float cellSize = gOceanVertexGen.spacing * float(gOceanVertexGen.lastVertex) * float(1u << lodDelta);
    const float step = OceanLodQuantStep(lodDelta);
    const float2 anchor = floor(world / cellSize) * cellSize;
    const float3 rel = float3(world.x - anchor.x + displacement.x, displacement.y, world.y - anchor.y + displacement.z);
    const float3 snapped = round(rel / step) * step;
    return float3(snapped.x + (anchor.x - gOceanVertexGen.originX), snapped.y, snapped.z + (anchor.y - gOceanVertexGen.originZ));
}

OceanVertexSample OceanBoundaryVertex(int x, int z)
{
    const uint lodDelta = OceanVertexLodDelta(x, z);
    OceanVertexSample s = OceanSampleVertex(x, z, lodDelta);
    s.position = OceanSharedPosition(x, z, s.displacement, lodDelta);
    return s;
}

// 共有境界の規則込みの頂点。
OceanVertexSample OceanSnappedVertex(int x, int z)
{
    const int lastVertex = int(gOceanVertexGen.lastVertex);
    const bool onX = (x == 0) || (x == lastVertex);
    const bool onZ = (z == 0) || (z == lastVertex);
    if (!onX && !onZ)
    {
        return OceanSampleVertex(x, z, 0u);
    }
    // 1 段粗い辺の奇数頂点 = T 字(粗い側に頂点が無い)。冒頭 (3)。
    if (onX != onZ && OceanVertexLodDelta(x, z) != 0u && (onX ? (z & 1) : (x & 1)) != 0)
    {
        const int2 along = onX ? int2(0, 1) : int2(1, 0);
        const OceanVertexSample a = OceanBoundaryVertex(x - along.x, z - along.y);
        const OceanVertexSample b = OceanBoundaryVertex(x + along.x, z + along.y);
        OceanVertexSample s;
        s.displacement = 0.5 * (a.displacement + b.displacement);
        s.position = 0.5 * (a.position + b.position);
        s.normal = normalize(a.normal + b.normal);
        s.tangentDir = normalize(a.tangentDir + b.tangentDir);
        return s;
    }
    return OceanBoundaryVertex(x, z);
}

// 遠景の世代外フレームで書かない頂点か(冒頭「遠景の世代」)。
bool OceanVertexFrozen(int x, int z)
{
    const uint freezeLod = gOceanVertexGen.freezeLod;
    if (freezeLod == 0u || gOceanVertexGen.lod >= freezeLod || !OceanOnNodeBoundary(x, z))
    {
        return false;
    }
    return gOceanVertexGen.lod + OceanVertexLodDelta(x, z) >= freezeLod;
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
    const uint vertexIndex = patch * kVerticesPerPatch + local;

    if (OceanVertexFrozen(x, z))
    {
        if (gOceanVertexGen.frozenSourceSrv != 0xFFFFFFFFu)
        {
            ByteAddressBuffer source = (DescriptorHandle<ByteAddressBuffer>)gOceanVertexGen.frozenSourceSrv;
            StoreMeshVertexWords(dst, vertexIndex, source.Load4(kMeshVertexHeaderBytes + vertexIndex * kMeshVertexStrideBytes));
        }
        return;
    }

    const OceanVertexSample v = OceanSnappedVertex(x, z);
    // handedness = -1: uv0(ノードローカル [0,1]²)は u=+X, v=+Z で、B = w·cross(N,T) = w·cross(+Y,+X) = -w·Z。
    // dP/dv = +Z に合わせるには w = -1(+1 だと Normal ピンの法線マップの緑軸が他のメッシュと逆になる)。
    const float4 tangent = float4(v.tangentDir, -1.0);

    // 量子化 + 16B パック(MeshVertex の正典。範囲超過は clamp)。
    const int3 s = QuantizeMeshVertexPosition(v.position, gOceanVertexGen.quantBias, gOceanVertexGen.quantStep);
    const uint packedNormal = EncodeOctNormalSnorm16(v.normal);
    const uint tangentFrame = EncodeTangentFrame(packedNormal, tangent);
    const float2 uv = float2(float(x), float(z)) / float(gOceanVertexGen.lastVertex);

    StoreMeshVertexWords(dst, vertexIndex, PackMeshVertexWords(s, packedNormal, tangentFrame, PackMeshVertexUv(uv)));
}
