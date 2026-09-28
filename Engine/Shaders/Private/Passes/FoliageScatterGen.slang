// 植生散布の GPU 生成(Foliage.md M7 第 2 版)。1 スレッド = 1 セル = MeshletScene の 1 スロット(baseSlot + cell)。
// 決定性: (seed, ワールド格子セル) のハッシュだけの関数 = CPU 参照実装(RenderCore/FoliageScatterGen.cpp
// GenerateFoliageScatter)とビット一致する(RendererTests FoliageGpuScatterTest が固定)。
// 採用セルは 128B インスタンスレコード + 80B 前フレームレコードを直接書き、棄却セルは全ゼロ(= 空きスロット
// = カリングが最初にガード)を書く。毎フレーム全セルを書き直すので、GPU シーン配列の再確保/全量アップロードで
// 範囲がゼロに戻っても次フレームで復元される(CPU ミラーは常にゼロ = 正本は GPU 側の生成)。
//
// 供給モード:
//  - ハッシュ(sourceSrv 無効): セル格子 × ハッシュ + 散布円 + 生成円(カメラ追従格子)+ 高さ場 + 密度マップ。
//  - 元バッファ(sourceSrv 有効): ペイント植生 = セル index の {x,y,z,yaw,scale}(5 float)をそのまま置く。
// 共通: 距離フェード(bit 8..15)・風スケール(bit 16..31)をフラグへ載せる。
import ZnShaders.Scene.MeshletGpuScene;
import ZnShaders.Terrain.WorldData; // 接地 = 地形 WorldData(R16 高さノードを world XZ で直接引く)
import ZnShaders.Placement.Viability; // Runtime tier: viability 命令列(ProceduralLandscape.md §7)

struct FoliageScatterGenConstants
{
    uint instancesUav;   // MeshletInstanceGpu 配列(RWByteAddressBuffer)
    uint prevUav;        // MeshletInstancePrevGpu 配列(80B)
    uint baseSlot;       // 範囲の先頭スロット
    uint cellCount;      // = cellsPerSide²(範囲の要素数)/ 元バッファモードは要素数

    float3 center;       // 散布中心(ワールド)
    float radius;

    float cellSize;      // sqrt(100 / density)
    uint cellsPerSide;
    int firstCellX;      // ワールド格子セルの左下(セル座標)。カメラ追従格子は毎フレーム変わる
    int firstCellZ;

    uint seed;
    float minScale;
    float maxScale;
    uint randomYaw;

    float slopeCos;      // 法線 y がこれ未満なら棄却
    float sinkDepth;
    uint useHeight;      // 1 = 地形 WorldData で接地(0 = 中心の高さの平面)
    uint worldDataTableSrv; // ---- TerrainWorldDataParams(ZnShaders.Terrain.WorldData)を平坦に運ぶ ----

    uint worldDataSectorsX;
    uint worldDataSectorsZ;
    uint worldDataLodCount;
    uint worldDataNodeCount;

    float worldDataOriginX;   // entity 平行移動込み
    float worldDataOriginZ;
    float worldDataSectorSize;
    float worldDataSpacing;

    float worldDataHeightOffset; // entity の y 平行移動込み
    float worldDataHeightScale;
    float _padH0;
    float _padH1;

    // ---- 距離フェード(bit 8..15)・カメラ追従の生成円 ----
    float3 cameraPos;
    float cullDistance;  // 0 = 無し

    float fadeWidth;     // フェード帯の幅(m)
    float generationRadius; // 0 = 生成円なし(格子は散布円から)。>0 = カメラ中心の生成円の外は置かない
    uint flagsExtra;     // 風スケール等(bit 16..31)。baseFlags と OR
    uint sourceSrv;      // 元バッファ(ペイント植生。0xFFFFFFFF = ハッシュ生成)

    // ---- 密度マップ(散布正方 [center - radius, center + radius]² を [0,1]² に写す。R = 採用確率)----
    uint densitySrv;     // Texture2D<float4>(0xFFFFFFFF = 無し)
    uint densityWidth;
    uint densityHeight;
    uint _pad1;

    // ---- インポスタ(第 2 範囲 = unit quad)。useImpostor=0 なら無視 ----
    uint useImpostor;
    uint impostorBaseSlot;
    float impostorDistance;   // これより遠い個体はインポスタ(±fade/2 で補完ディザ)
    float impostorFadeWidth;

    float4 impostorBoundsCenterRadius; // 木の境界球(quad の代わりに木の球でカリング)

    uint impostorCullInfoOffsetBytes;
    uint impostorTotalMeshletCount;
    uint impostorVertexBufferSrv;
    uint impostorMeshletBufferSrv;

    uint impostorLodCount;
    uint impostorBaseFlags;   // hasMasked | kMeshletInstanceFlagImpostor
    uint impostorLodsOffsetBytes;
    uint impostorVerticesOffsetBytes;

    uint impostorTrianglesOffsetBytes;
    uint impostorSlotTableOffset;
    uint zeroImpostor;        // 1 = 第 2 範囲をゼロで埋める(アトラス焼き中 = まだ使わない)
    uint sourceMode;          // 0 = ハッシュ生成 / 1 = ペイント({x,y,z,yaw,scale})/ 2 = 焼き込み配置(16B PlacedInstanceProduct)

    // ---- 焼き込み配置(ProceduralLandscape.md §6.4/§6.6): 16B レコード + セクタ表 + レコード → セクタ index ----
    uint placedSectorSrv;     // FoliagePlacedSectorGpu[](32B: baseX, baseZ, minY, rangeY, ...)
    uint placedIndexSrv;      // uint[cell] = セクタ index
    float placedOriginX;      // 地形原点 + entity 平行移動
    float placedOriginY;

    float placedOriginZ;
    float placedSectorSize;   // 128
    uint _padP0;
    uint _padP1;

    // ---- 実行時生成(sourceMode 3): viability 命令列 × footprint 格子(ProceduralLandscape.md §7)----
    uint programSrv;          // PlacementInstrGpu[](24B)。0xFFFFFFFF = 無し
    uint programCount;
    uint curveSrv;            // int32[]
    uint curveCount;

    int heightOffsetFixed;    // Height u16 → m(Q16.16、地形原点基準。cook の offset/scale)
    int heightScaleFixed;
    float acceptProbability;  // density × セル面積 / 100
    float speciesLo;          // 種選択の hash 区間 [lo, hi)

    float speciesHi;
    float alignToNormal;      // 0..1
    float slopeLimitTan;      // 0 = 制限なし
    float sizeByViabilityMin;

    float sizeByViabilityMax;
    uint biomeId;             // 0xFF = どれでも
    uint useOccupancy;        // Occupancy 層 > 0 の場所には置かない
    float terrainOriginX;     // entity 平行移動込みの地形原点(viability の x,z = 地形原点基準 m)

    float terrainOriginZ;
    uint biomeSlot;           // バイオームを格納する WorldData 行(既定 14 = BiomeId。表が Id 属性を指せば 10..13)
    uint _padV1;
    uint _padV2;

    // ---- 範囲共通のレコード欄(メッシュ由来。CPU が MeshletScene::AcquireGpuInstanceRange で確定)----
    float4 boundsCenterRadius;

    uint cullInfoOffsetBytes;
    uint totalMeshletCount;
    uint vertexBufferSrv;
    uint meshletBufferSrv;

    uint lodCount;
    uint baseFlags;      // hasMasked / foliageWind(+moved)
    uint lodsOffsetBytes;
    uint verticesOffsetBytes;

    uint trianglesOffsetBytes;
    uint slotTableOffset;
    uint pickingId;
    uint _pad0;
};
ConstantBuffer<FoliageScatterGenConstants> gScatter : register(b2);

static const float TWO_PI_LOCAL = 6.28318530718;
static const uint kInstanceRecordBytes = 128;
static const uint kPrevRecordBytes = 80;

/** CB の平坦フィールド → WorldData 参照。 */
TerrainWorldDataParams ScatterWorldData()
{
    TerrainWorldDataParams p;
    p.tableSrv = gScatter.worldDataTableSrv;
    p.sectorsX = gScatter.worldDataSectorsX;
    p.sectorsZ = gScatter.worldDataSectorsZ;
    p.lodCount = gScatter.worldDataLodCount;
    p.originX = gScatter.worldDataOriginX;
    p.originZ = gScatter.worldDataOriginZ;
    p.sectorSizeMeters = gScatter.worldDataSectorSize;
    p.sampleSpacing = gScatter.worldDataSpacing;
    p.heightOffset = gScatter.worldDataHeightOffset;
    p.heightScale = gScatter.worldDataHeightScale;
    p.nodeCount = gScatter.worldDataNodeCount;
    p._pad = 0;
    return p;
}

// CPU FoliageHashCell と同一(RenderCore/FoliageScatterGen.cpp)。uint の wrap 演算は両者で同一。
uint HashCell(uint seed, int cx, int cz, uint salt)
{
    uint h = seed * 0x9E3779B1u;
    h ^= uint(cx) * 0x85EBCA77u;
    h = (h ^ (h >> 15)) * 0xC2B2AE3Du;
    h ^= uint(cz) * 0x27D4EB2Fu;
    h = (h ^ (h >> 13)) * 0x165667B1u;
    h ^= salt * 0x2545F491u;
    h ^= h >> 16;
    return h;
}
float Unit(uint h) { return float(h >> 8) * (1.0 / 16777216.0); }


// 密度マップ(R 採用確率)。散布正方の外は 0。最近傍(密度は低周波が前提)。
float SampleDensity(float x, float z)
{
    Texture2D<float4> density = (DescriptorHandle<Texture2D<float4>>)gScatter.densitySrv;
    const float u = (x - (gScatter.center.x - gScatter.radius)) / (2.0 * gScatter.radius);
    const float v = (z - (gScatter.center.z - gScatter.radius)) / (2.0 * gScatter.radius);
    if (u < 0.0 || v < 0.0 || u > 1.0 || v > 1.0)
    {
        return 0.0;
    }
    const int px = min(int(u * float(gScatter.densityWidth)), int(gScatter.densityWidth) - 1);
    const int py = min(int(v * float(gScatter.densityHeight)), int(gScatter.densityHeight) - 1);
    return density.Load(int3(px, py, 0)).x;
}

// 棄却セル: メッシュ範囲(とインポスタ範囲)を空きにする。
void StoreZeroCell(RWByteAddressBuffer instances, RWByteAddressBuffer prev, uint cell);

void StoreZeroRecords(RWByteAddressBuffer instances, RWByteAddressBuffer prev, uint slot)
{
    const uint base = slot * kInstanceRecordBytes;
    [unroll]
    for (uint i = 0; i < kInstanceRecordBytes; i += 16)
    {
        instances.Store4(base + i, uint4(0, 0, 0, 0));
    }
    const uint prevBase = slot * kPrevRecordBytes;
    [unroll]
    for (uint j = 0; j < kPrevRecordBytes; j += 16)
    {
        prev.Store4(prevBase + j, uint4(0, 0, 0, 0));
    }
}

void StoreZeroCell(RWByteAddressBuffer instances, RWByteAddressBuffer prev, uint cell)
{
    StoreZeroRecords(instances, prev, gScatter.baseSlot + cell);
    if (gScatter.useImpostor != 0 || gScatter.zeroImpostor != 0)
    {
        StoreZeroRecords(instances, prev, gScatter.impostorBaseSlot + cell);
    }
}

// 距離フェード: 0 = 不透明 / 1..255 = ディザ閾値 / 0xFFFFFFFF = 範囲外(棄却)。
uint ComputeFadeByte(float3 position)
{
    if (gScatter.cullDistance <= 0.0)
    {
        return 0;
    }
    const float2 d = position.xz - gScatter.cameraPos.xz;
    const float dist = sqrt(dot(d, d));
    if (dist >= gScatter.cullDistance)
    {
        return 0xFFFFFFFFu;
    }
    const float t = saturate((gScatter.cullDistance - dist) / max(gScatter.fadeWidth, 0.01));
    if (t >= 1.0)
    {
        return 0;
    }
    return max(1u, uint(t * 254.0) + 1u);
}

void StoreRecordsColumns(RWByteAddressBuffer instances, RWByteAddressBuffer prev, uint slot,
    float3 position, float3 axisX, float3 axisY, float3 axisZ, float scale, uint fadeByte, bool impostor);

void StoreRecords(RWByteAddressBuffer instances, RWByteAddressBuffer prev, uint slot,
    float3 position, float yaw, float scale, uint fadeByte)
{
    StoreRecordsFor(instances, prev, slot, position, yaw, scale, fadeByte, false);
}

// impostor=true は第 2 範囲(unit quad)のレコード欄で書く。fadeByte の bit8 = 反転ディザ(フラグ bit7 へ)。
void StoreRecordsFor(RWByteAddressBuffer instances, RWByteAddressBuffer prev, uint slot,
    float3 position, float yaw, float scale, uint fadeByte, bool impostor)
{
    // Matrix44f::FromScaleRotationTranslation(scale, RotY(yaw), position) の列(カラムメジャー)。
    float s, c;
    sincos(yaw, s, c);
    const float3 axisX = float3(c, 0.0, -s);
    const float3 axisY = float3(0.0, 1.0, 0.0);
    const float3 axisZ = float3(s, 0.0, c);
    StoreRecordsColumns(instances, prev, slot, position, axisX, axisY, axisZ, scale, fadeByte, impostor);
}

// 任意回転(正規直交基底 axisX/Y/Z)。焼き込み配置の smallest-three 四元数はここへ来る。
void StoreRecordsColumns(RWByteAddressBuffer instances, RWByteAddressBuffer prev, uint slot,
    float3 position, float3 axisX, float3 axisY, float3 axisZ, float scale, uint fadeByte, bool impostor)
{
    const float4 column0 = float4(axisX * scale, 0.0);
    const float4 column1 = float4(axisY * scale, 0.0);
    const float4 column2 = float4(axisZ * scale, 0.0);
    const float4 column3 = float4(position, 1.0);
    const uint baseFlags = impostor ? gScatter.impostorBaseFlags : gScatter.baseFlags;
    const uint flags = baseFlags | gScatter.flagsExtra | ((fadeByte & 0xFFu) << 8) | (((fadeByte & 0x100u) != 0) ? 0x80u : 0u);
    const float4 bounds = impostor ? gScatter.impostorBoundsCenterRadius : gScatter.boundsCenterRadius;
    const uint4 misc0 = impostor
        ? uint4(asuint(scale), gScatter.impostorCullInfoOffsetBytes, gScatter.impostorTotalMeshletCount, gScatter.pickingId)
        : uint4(asuint(scale), gScatter.cullInfoOffsetBytes, gScatter.totalMeshletCount, gScatter.pickingId);
    const uint4 misc1 = impostor
        ? uint4(gScatter.impostorVertexBufferSrv, gScatter.impostorMeshletBufferSrv, gScatter.impostorLodCount, flags)
        : uint4(gScatter.vertexBufferSrv, gScatter.meshletBufferSrv, gScatter.lodCount, flags);
    const uint4 misc2 = impostor
        ? uint4(gScatter.impostorLodsOffsetBytes, gScatter.impostorVerticesOffsetBytes, gScatter.impostorTrianglesOffsetBytes, gScatter.impostorSlotTableOffset)
        : uint4(gScatter.lodsOffsetBytes, gScatter.verticesOffsetBytes, gScatter.trianglesOffsetBytes, gScatter.slotTableOffset);

    const uint base = slot * kInstanceRecordBytes;
    instances.Store4(base + 0, asuint(column0));
    instances.Store4(base + 16, asuint(column1));
    instances.Store4(base + 32, asuint(column2));
    instances.Store4(base + 48, asuint(column3));
    instances.Store4(base + 64, asuint(bounds));
    instances.Store4(base + 80, misc0);
    instances.Store4(base + 96, misc1);
    instances.Store4(base + 112, misc2);

    // 前フレーム = 同じ行列(静止。風は prevTime で同式評価)。prevVertexBufferSrv = 0。
    const uint prevBase = slot * kPrevRecordBytes;
    prev.Store4(prevBase + 0, asuint(column0));
    prev.Store4(prevBase + 16, asuint(column1));
    prev.Store4(prevBase + 32, asuint(column2));
    prev.Store4(prevBase + 48, asuint(column3));
    prev.Store4(prevBase + 64, uint4(asuint(scale), 0, 0, 0));
}

// メッシュ範囲とインポスタ範囲へ書き分ける(useImpostor=0 はメッシュのみ)。補完ディザ: t = メッシュ側の残存率。
void StoreMeshOrImpostorColumns(RWByteAddressBuffer instances, RWByteAddressBuffer prev, uint cell,
    float3 position, float3 axisX, float3 axisY, float3 axisZ, float scale, uint cullFade)
{
    const uint meshSlot = gScatter.baseSlot + cell;
    if (gScatter.useImpostor == 0)
    {
        StoreRecordsColumns(instances, prev, meshSlot, position, axisX, axisY, axisZ, scale, cullFade, false);
        if (gScatter.zeroImpostor != 0)
        {
            StoreZeroRecords(instances, prev, gScatter.impostorBaseSlot + cell);
        }
        return;
    }
    const uint impostorSlot = gScatter.impostorBaseSlot + cell;
    const float2 d = position.xz - gScatter.cameraPos.xz;
    const float dist = sqrt(dot(d, d));
    const float w = max(gScatter.impostorFadeWidth, 0.01);
    const float t = saturate((gScatter.impostorDistance + 0.5 * w - dist) / w); // 1 = メッシュ / 0 = インポスタ
    if (t >= 1.0)
    {
        StoreRecordsColumns(instances, prev, meshSlot, position, axisX, axisY, axisZ, scale, cullFade, false);
        StoreZeroRecords(instances, prev, impostorSlot);
        return;
    }
    if (t <= 0.0)
    {
        StoreZeroRecords(instances, prev, meshSlot);
        StoreRecordsColumns(instances, prev, impostorSlot, position, axisX, axisY, axisZ, scale, cullFade, true);
        return;
    }
    const uint threshold = max(1u, uint(t * 254.0) + 1u);
    StoreRecordsColumns(instances, prev, meshSlot, position, axisX, axisY, axisZ, scale, threshold, false);           // IGN <  t を残す
    StoreRecordsColumns(instances, prev, impostorSlot, position, axisX, axisY, axisZ, scale, threshold | 0x100u, true); // IGN >= t を残す
}

void StoreMeshOrImpostor(RWByteAddressBuffer instances, RWByteAddressBuffer prev, uint cell,
    float3 position, float yaw, float scale, uint cullFade)
{
    float s, c;
    sincos(yaw, s, c);
    StoreMeshOrImpostorColumns(instances, prev, cell, position, float3(c, 0.0, -s), float3(0.0, 1.0, 0.0), float3(s, 0.0, c), scale, cullFade);
}

// ---- 焼き込み配置(PlacementCook/PlacementGeometry.h PackSmallestThree と同じ規約)----
// bit 30..31 = 省略成分 index、残り 3 成分を 10bit 符号付き(±1/√2 = ±511)で下位から。
float4 UnpackSmallestThreeQuat(uint packed)
{
    const uint largest = packed >> 30;
    float comps[4] = { 0.0, 0.0, 0.0, 0.0 };
    uint shift = 0;
    float sumSq = 0.0;
    [unroll]
    for (uint i = 0; i < 4; ++i)
    {
        if (i == largest)
        {
            continue;
        }
        int v = int((packed >> shift) & 0x3FFu);
        if ((v & 0x200) != 0)
        {
            v -= 0x400;
        }
        comps[i] = float(v) * (0.70710678 / 511.0);
        sumSq += comps[i] * comps[i];
        shift += 10;
    }
    comps[largest] = sqrt(max(1.0 - sumSq, 0.0));
    return float4(comps[0], comps[1], comps[2], comps[3]);
}

void QuatToAxes(float4 q, out float3 axisX, out float3 axisY, out float3 axisZ)
{
    const float x = q.x, y = q.y, z = q.z, w = q.w;
    axisX = float3(1.0 - 2.0 * (y * y + z * z), 2.0 * (x * y + w * z), 2.0 * (x * z - w * y));
    axisY = float3(2.0 * (x * y - w * z), 1.0 - 2.0 * (x * x + z * z), 2.0 * (y * z + w * x));
    axisZ = float3(2.0 * (x * z + w * y), 2.0 * (y * z - w * x), 1.0 - 2.0 * (x * x + y * y));
}

/** +Y を法線へ向ける最短回転を alignToNormal で nlerp した基底(PlacementGeometry.h の規則と同形)。 */
void AlignedAxes(float3 normal, float yaw, float t, out float3 axisX, out float3 axisY, out float3 axisZ)
{
    float s, c;
    sincos(yaw, s, c);
    // q = nlerp(identity, fromUpTo(normal), t) × yaw
    float4 q = float4(normal.z, 0.0, -normal.x, 1.0 + normal.y);
    if (dot(q, q) < 1.0e-8)
    {
        q = float4(1.0, 0.0, 0.0, 0.0);
    }
    q = normalize(q);
    q = normalize(lerp(float4(0.0, 0.0, 0.0, 1.0), q, t));
    const float4 yawQ = float4(0.0, sin(yaw * 0.5), 0.0, cos(yaw * 0.5));
    // q * yawQ
    const float4 r = float4(
        q.w * yawQ.x + q.x * yawQ.w + q.y * yawQ.z - q.z * yawQ.y,
        q.w * yawQ.y - q.x * yawQ.z + q.y * yawQ.w + q.z * yawQ.x,
        q.w * yawQ.z + q.x * yawQ.y - q.y * yawQ.x + q.z * yawQ.w,
        q.w * yawQ.w - q.x * yawQ.x - q.y * yawQ.y - q.z * yawQ.z);
    QuatToAxes(normalize(r), axisX, axisY, axisZ);
}

/**
* Runtime tier の 1 セル(ProceduralLandscape.md §7 Density → Generate → Place)。
* 位置 = footprint 格子のジッタ点。採用 = hash5 < acceptProbability × viability(命令列)。種 = hash6 が [speciesLo, speciesHi)。
* 接地 = WorldData Height、傾斜制限 = 法線、Occupancy 層 > 0 は焼き個体の場所 = 置かない。
*/
void RuntimeTierCell(RWByteAddressBuffer instances, RWByteAddressBuffer prev, uint cell, int cx, int cz, float x, float z)
{
    const uint slot = gScatter.baseSlot + cell;
    if (gScatter.generationRadius > 0.0)
    {
        const float gx = x - gScatter.cameraPos.x;
        const float gz = z - gScatter.cameraPos.z;
        if (gx * gx + gz * gz > gScatter.generationRadius * gScatter.generationRadius)
        {
            StoreZeroCell(instances, prev, cell);
            return;
        }
    }
    // 種選択(1 範囲 = 1 種)
    const float speciesPick = Unit(HashCell(gScatter.seed, cx, cz, 6));
    if (speciesPick < gScatter.speciesLo || speciesPick >= gScatter.speciesHi)
    {
        StoreZeroCell(instances, prev, cell);
        return;
    }
    const TerrainWorldDataParams wd = ScatterWorldData();
    // viability(命令列。x, z は地形原点基準 m の Q16.16)
    float viability = 1.0;
    if (gScatter.programSrv != 0xFFFFFFFFu && gScatter.programCount > 0)
    {
        PlacementViabilityInputs inputs;
        inputs.worldData = wd;
        inputs.x = int((x - gScatter.terrainOriginX) * 65536.0);
        inputs.z = int((z - gScatter.terrainOriginZ) * 65536.0);
        inputs.parentDistance = 0;
        inputs.biomeWeight = kPlacementFixedOne;
        inputs.noiseSeed = gScatter.seed;
        inputs.heightOffsetFixed = gScatter.heightOffsetFixed;
        inputs.heightScaleFixed = gScatter.heightScaleFixed;
        ByteAddressBuffer program = (DescriptorHandle<ByteAddressBuffer>)gScatter.programSrv;
        ByteAddressBuffer curves = (DescriptorHandle<ByteAddressBuffer>)(gScatter.curveSrv != 0xFFFFFFFFu ? gScatter.curveSrv : gScatter.programSrv);
        viability = float(EvaluatePlacementViability(program, gScatter.programCount, curves, gScatter.curveCount, inputs)) / 65535.0;
    }
    if (viability <= 0.0 || Unit(HashCell(gScatter.seed, cx, cz, 5)) >= gScatter.acceptProbability * viability)
    {
        StoreZeroCell(instances, prev, cell);
        return;
    }
    // バイオーム(u8 層の ID 一致。焼きと同じく、指定があるのに層が無い = どのバイオームでもない = 置かない)/ 占有(無い層 = 制約なし)
    if (gScatter.biomeId != 0xFFu)
    {
        float id;
        if (!SampleTerrainWorldDataUnorm(wd, gScatter.biomeSlot, float2(x, z), 0u, id) || uint(id * 255.0 + 0.5) != gScatter.biomeId)
        {
            StoreZeroCell(instances, prev, cell);
            return;
        }
    }
    if (gScatter.useOccupancy != 0)
    {
        float occupancy;
        if (SampleTerrainWorldDataUnorm(wd, kTerrainWorldDataSlotOccupancy, float2(x, z), 0u, occupancy) && occupancy > 0.001)
        {
            StoreZeroCell(instances, prev, cell);
            return;
        }
    }
    // 接地 + 傾斜制限
    float y = gScatter.center.y;
    float3 normal = float3(0.0, 1.0, 0.0);
    if (gScatter.useHeight != 0)
    {
        if (!SampleTerrainWorldDataHeightNormal(wd, float2(x, z), 0u, y, normal))
        {
            StoreZeroCell(instances, prev, cell);
            return;
        }
        if (gScatter.slopeLimitTan > 0.0)
        {
            const float horizontal = sqrt(max(1.0 - normal.y * normal.y, 0.0));
            if (normal.y <= 0.0 || horizontal / normal.y > gScatter.slopeLimitTan)
            {
                StoreZeroCell(instances, prev, cell);
                return;
            }
        }
    }
    const float yaw = gScatter.randomYaw != 0 ? Unit(HashCell(gScatter.seed, cx, cz, 3)) * TWO_PI_LOCAL : 0.0;
    const float t = Unit(HashCell(gScatter.seed, cx, cz, 4));
    const float scale = (gScatter.minScale + (gScatter.maxScale - gScatter.minScale) * t)
        * lerp(gScatter.sizeByViabilityMin, gScatter.sizeByViabilityMax, viability);
    const float3 position = float3(x, y - gScatter.sinkDepth, z);
    const uint fade = ComputeFadeByte(position);
    if (fade == 0xFFFFFFFFu)
    {
        StoreZeroCell(instances, prev, cell);
        return;
    }
    float3 axisX, axisY, axisZ;
    AlignedAxes(normal, yaw, saturate(gScatter.alignToNormal), axisX, axisY, axisZ);
    StoreMeshOrImpostorColumns(instances, prev, cell, position, axisX, axisY, axisZ, scale, fade);
}

[numthreads(64, 1, 1)]
[shader("compute")]
void CsFoliageScatterGen(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint cell = dispatchThreadId.x;
    if (cell >= gScatter.cellCount)
    {
        return;
    }
    RWByteAddressBuffer instances = (DescriptorHandle<RWByteAddressBuffer>)gScatter.instancesUav;
    RWByteAddressBuffer prev = (DescriptorHandle<RWByteAddressBuffer>)gScatter.prevUav;
    const uint slot = gScatter.baseSlot + cell;

    // ---- 焼き込み配置モード(16B PlacedInstanceProduct)----
    if (gScatter.sourceMode == 2)
    {
        ByteAddressBuffer source = (DescriptorHandle<ByteAddressBuffer>)gScatter.sourceSrv;
        ByteAddressBuffer sectors = (DescriptorHandle<ByteAddressBuffer>)gScatter.placedSectorSrv;
        ByteAddressBuffer sectorIndex = (DescriptorHandle<ByteAddressBuffer>)gScatter.placedIndexSrv;
        const uint4 rec = source.Load4(cell * 16);
        // rec.x = type u8 | flags u8 | px u16, rec.y = py u16 | pz u16, rec.z = scaleHalf u16 | seed u16, rec.w = rotation
        const uint px = rec.x >> 16;
        const uint py = rec.y & 0xFFFFu;
        const uint pz = rec.y >> 16;
        const float scaleSrc = f16tof32(rec.z & 0xFFFFu);
        const uint sectorSlot = sectorIndex.Load(cell * 4);
        const uint4 sec0 = sectors.Load4(sectorSlot * 32);
        const float baseX = asfloat(sec0.x);
        const float baseZ = asfloat(sec0.y);
        const float minY = asfloat(sec0.z);
        const float rangeY = asfloat(sec0.w);
        const float inv = 1.0 / 65535.0;
        const float3 position = float3(
            gScatter.placedOriginX + baseX + float(px) * inv * gScatter.placedSectorSize,
            gScatter.placedOriginY + minY + float(py) * inv * rangeY,
            gScatter.placedOriginZ + baseZ + float(pz) * inv * gScatter.placedSectorSize);
        const uint fade = ComputeFadeByte(position);
        if (fade == 0xFFFFFFFFu || scaleSrc <= 0.0)
        {
            StoreZeroRecords(instances, prev, slot);
            if (gScatter.useImpostor != 0 || gScatter.zeroImpostor != 0)
            {
                StoreZeroRecords(instances, prev, gScatter.impostorBaseSlot + cell);
            }
            return;
        }
        float3 axisX, axisY, axisZ;
        QuatToAxes(UnpackSmallestThreeQuat(rec.w), axisX, axisY, axisZ);
        StoreMeshOrImpostorColumns(instances, prev, cell, position, axisX, axisY, axisZ, scaleSrc, fade);
        return;
    }

    // ---- 元バッファ(ペイント植生)モード ----
    if (gScatter.sourceSrv != 0xFFFFFFFFu)
    {
        ByteAddressBuffer source = (DescriptorHandle<ByteAddressBuffer>)gScatter.sourceSrv;
        const uint4 a = source.Load4(cell * 20);
        const float scaleSrc = asfloat(source.Load(cell * 20 + 16));
        const float3 position = asfloat(a.xyz);
        const uint fade = ComputeFadeByte(position);
        if (fade == 0xFFFFFFFFu || scaleSrc <= 0.0)
        {
            StoreZeroRecords(instances, prev, slot);
            if (gScatter.useImpostor != 0)
            {
                StoreZeroRecords(instances, prev, gScatter.impostorBaseSlot + cell);
            }
            return;
        }
        // 傾斜に沿う向き(ProceduralLandscape.md §13.9): 地形の法線へ alignToNormal で寄せる(位置は保存値のまま)。
        if (gScatter.alignToNormal > 0.0 && gScatter.useHeight != 0)
        {
            const TerrainWorldDataParams wdPainted = ScatterWorldData();
            float terrainY;
            float3 normal;
            if (SampleTerrainWorldDataHeightNormal(wdPainted, position.xz, 0u, terrainY, normal))
            {
                float3 axisX, axisY, axisZ;
                AlignedAxes(normal, asfloat(a.w), saturate(gScatter.alignToNormal), axisX, axisY, axisZ);
                StoreMeshOrImpostorColumns(instances, prev, cell, position, axisX, axisY, axisZ, scaleSrc, fade);
                return;
            }
        }
        StoreMeshOrImpostor(instances, prev, cell, position, asfloat(a.w), scaleSrc, fade);
        return;
    }

    // ---- ハッシュ生成モード(sourceMode 0)/ 実行時生成(sourceMode 3 = footprint 格子 × viability)----
    const int cx = gScatter.firstCellX + int(cell % gScatter.cellsPerSide);
    const int cz = gScatter.firstCellZ + int(cell / gScatter.cellsPerSide);
    const float jx = Unit(HashCell(gScatter.seed, cx, cz, 1));
    const float jz = Unit(HashCell(gScatter.seed, cx, cz, 2));
    const float x = (float(cx) + jx) * gScatter.cellSize;
    const float z = (float(cz) + jz) * gScatter.cellSize;
    if (gScatter.sourceMode == 3)
    {
        RuntimeTierCell(instances, prev, cell, cx, cz, x, z);
        return;
    }
    const float dx = x - gScatter.center.x;
    const float dz = z - gScatter.center.z;
    if (dx * dx + dz * dz > gScatter.radius * gScatter.radius)
    {
        StoreZeroCell(instances, prev, cell);
        return;
    }
    if (gScatter.generationRadius > 0.0)
    {
        const float gx = x - gScatter.cameraPos.x;
        const float gz = z - gScatter.cameraPos.z;
        if (gx * gx + gz * gz > gScatter.generationRadius * gScatter.generationRadius)
        {
            StoreZeroRecords(instances, prev, slot);
            return;
        }
    }
    if (gScatter.densitySrv != 0xFFFFFFFFu)
    {
        const float probability = SampleDensity(x, z);
        if (Unit(HashCell(gScatter.seed, cx, cz, 5)) >= probability)
        {
            StoreZeroRecords(instances, prev, slot);
            return;
        }
    }
    float y = gScatter.center.y;
    if (gScatter.useHeight != 0)
    {
        // 地形 WorldData(LOD0 の R16 ノード)。範囲外 = 置かない。法線は中央差分(LOD0 サンプル間隔)。
        float3 normal;
        if (!SampleTerrainWorldDataHeightNormal(ScatterWorldData(), float2(x, z), 0u, y, normal))
        {
            StoreZeroRecords(instances, prev, slot);
            return;
        }
        if (normal.y < gScatter.slopeCos)
        {
            StoreZeroRecords(instances, prev, slot);
            return;
        }
    }
    const float yaw = gScatter.randomYaw != 0 ? Unit(HashCell(gScatter.seed, cx, cz, 3)) * TWO_PI_LOCAL : 0.0;
    const float t = Unit(HashCell(gScatter.seed, cx, cz, 4));
    const float scale = gScatter.minScale + (gScatter.maxScale - gScatter.minScale) * t;
    const float3 position = float3(x, y - gScatter.sinkDepth, z);
    const uint fade = ComputeFadeByte(position);
    if (fade == 0xFFFFFFFFu)
    {
        StoreZeroCell(instances, prev, cell);
        return;
    }
    StoreMeshOrImpostor(instances, prev, cell, position, yaw, scale, fade);
}
