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
    uint heightSrv;      // Texture2D<float> 高さ場(0xFFFFFFFF = 無し → 中心の高さの平面)
    float heightOriginX; // 高さ場テクセル (0,0) の中心ワールド x

    float heightOriginZ;
    float heightTexelSize;
    uint heightSize;     // 正方(テクセル数)
    uint useHeight;      // 1 = 高さ場を使う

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
    uint _padI1;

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
static const float kHoleHeight = 3.0e38; // CPU 側の穴マーカー(FLT_MAX 近傍)。これ以上は「高さなし」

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

// 高さ場(R32F)の双一次サンプル。範囲外/穴は false。
bool SampleHeight(float x, float z, out float outY)
{
    outY = 0.0;
    Texture2D<float> heights = (DescriptorHandle<Texture2D<float>>)gScatter.heightSrv;
    const float fx = (x - gScatter.heightOriginX) / gScatter.heightTexelSize;
    const float fz = (z - gScatter.heightOriginZ) / gScatter.heightTexelSize;
    if (fx < 0.0 || fz < 0.0 || fx > float(gScatter.heightSize - 1) || fz > float(gScatter.heightSize - 1))
    {
        return false;
    }
    const uint i0 = min(uint(fx), gScatter.heightSize - 2);
    const uint j0 = min(uint(fz), gScatter.heightSize - 2);
    const float tx = saturate(fx - float(i0));
    const float tz = saturate(fz - float(j0));
    const float h00 = heights.Load(int3(i0, j0, 0));
    const float h10 = heights.Load(int3(i0 + 1, j0, 0));
    const float h01 = heights.Load(int3(i0, j0 + 1, 0));
    const float h11 = heights.Load(int3(i0 + 1, j0 + 1, 0));
    if (h00 > kHoleHeight || h10 > kHoleHeight || h01 > kHoleHeight || h11 > kHoleHeight)
    {
        return false;
    }
    outY = lerp(lerp(h00, h10, tx), lerp(h01, h11, tx), tz);
    return true;
}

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
    const float4 column0 = float4(c * scale, 0.0, -s * scale, 0.0);
    const float4 column1 = float4(0.0, scale, 0.0, 0.0);
    const float4 column2 = float4(s * scale, 0.0, c * scale, 0.0);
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
void StoreMeshOrImpostor(RWByteAddressBuffer instances, RWByteAddressBuffer prev, uint cell,
    float3 position, float yaw, float scale, uint cullFade)
{
    const uint meshSlot = gScatter.baseSlot + cell;
    if (gScatter.useImpostor == 0)
    {
        StoreRecordsFor(instances, prev, meshSlot, position, yaw, scale, cullFade, false);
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
        StoreRecordsFor(instances, prev, meshSlot, position, yaw, scale, cullFade, false);
        StoreZeroRecords(instances, prev, impostorSlot);
        return;
    }
    if (t <= 0.0)
    {
        StoreZeroRecords(instances, prev, meshSlot);
        StoreRecordsFor(instances, prev, impostorSlot, position, yaw, scale, cullFade, true);
        return;
    }
    const uint threshold = max(1u, uint(t * 254.0) + 1u);
    StoreRecordsFor(instances, prev, meshSlot, position, yaw, scale, threshold, false);           // IGN <  t を残す
    StoreRecordsFor(instances, prev, impostorSlot, position, yaw, scale, threshold | 0x100u, true); // IGN >= t を残す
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
        StoreMeshOrImpostor(instances, prev, cell, position, asfloat(a.w), scaleSrc, fade);
        return;
    }

    // ---- ハッシュ生成モード ----
    const int cx = gScatter.firstCellX + int(cell % gScatter.cellsPerSide);
    const int cz = gScatter.firstCellZ + int(cell / gScatter.cellsPerSide);
    const float jx = Unit(HashCell(gScatter.seed, cx, cz, 1));
    const float jz = Unit(HashCell(gScatter.seed, cx, cz, 2));
    const float x = (float(cx) + jx) * gScatter.cellSize;
    const float z = (float(cz) + jz) * gScatter.cellSize;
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
        if (!SampleHeight(x, z, y))
        {
            StoreZeroRecords(instances, prev, slot);
            return;
        }
        // 法線(中央差分・1 テクセル)。端は中心値で代用。
        const float d = gScatter.heightTexelSize;
        float hx0 = y, hx1 = y, hz0 = y, hz1 = y;
        SampleHeight(x - d, z, hx0);
        SampleHeight(x + d, z, hx1);
        SampleHeight(x, z - d, hz0);
        SampleHeight(x, z + d, hz1);
        const float nx = (hx0 - hx1) / (2.0 * d);
        const float nz = (hz0 - hz1) / (2.0 * d);
        const float ny = 1.0 / sqrt(nx * nx + 1.0 + nz * nz);
        if (ny < gScatter.slopeCos)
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
