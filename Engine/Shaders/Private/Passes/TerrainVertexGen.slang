// **地形ノード頂点生成 CS**。ノードの R16 ハイトマップ(257²)から、共有トポロジ(32×32 パッチ × 9×9 頂点)
// と同じ順序で 16B パック頂点(MeshVertexPack.h / ZnShaders.Scene.MeshVertex と 1 バイト契約)を書く。
// 以降の全読みパス(カリング/VisBuffer/シャドウ/リゾルブ)は MeshInstance の頂点 SRV 差し替えだけで無改造。
//
// レイアウト契約:
//   ヘッダ 32B: float3 bias @0 / float step @12(CPU が確保時に書く。CS は触らない)
//   頂点 16B : int16 pos[3] + u16 tangentFrame @0 / oct-snorm16 normal @8 / half2 uv @12
// 位置はノードローカル(x,z ∈ [0, size]、y = 表示高さ m)。ノード transform が平行移動を担う。
//
// **ジオモーフ + 亀裂対策**(C++ 参照実装 = ZnRenderer/TerrainMorph.h。規則の説明はそちら):
//   頂点 (x,z) は LOD 段 k(0 = 自分、1 = 親…)の格子上の「奇数点」で、段 k+1 の隣接 2 点(x / z / 対角
//   (x-s,z-s)→(x+s,z+s))の**表示高さ**の平均へ、距離依存の m_k で寄る。段 k+1 の点も同じ規則で再帰的に
//   決まる(親も祖父へ寄っている)ので、子が m=1 で見せる形 = 親が今見せている形 → 分割/併合で飛ばない。
//   隣が 1 段粗い辺(edgeLodDelta)の段 0 の奇数点は m_0 = 1(親の辺へ吸着 = T 字接合の除去)。
//   規則は「位置とカメラだけの関数」なので、同 LOD / 1 段粗い隣ノードの共有点で同じ値になる(亀裂なし)。
//   法線も同じ木の重みで各段の中央差分法線を合成する(照明の段差も連続に)。
//
// **穴**(ProceduralLandscape.md §3.4。MaterialID 255 = 穴。物理は FLT_MAX で対応済み):
//   3 頂点とも ID 255 の三角形を退化させる。頂点は共有トポロジで共有されるので「三角形ごと」には潰せない。
//   代わりに穴頂点を**同じ主対角線(x−z = const)上の穴の連なりの先頭頂点**へ写す: 格子三角形は
//   (x,z),(x+1,z),(x+1,z+1) / (x,z),(x+1,z+1),(x,z+1) で、どちらも主対角線 d と d±1 の 2 本にしか乗らない。
//   3 頂点が穴なら像は高々 2 点 = 面積 0(描かれない)。穴の縁の三角形(穴頂点が 1〜2 個)は縁の頂点から
//   連なりの先頭へ伸びる細片になる(縁 1 リングぶんの見た目の乱れ。パッチ内で完結 = 共有点の整合は不要)。
//   連なりの走査はパッチ内(9×9)に限る(頂点集合がパッチ単位のため)。
// **表面変位バッファ**(§3.4。雪・草刈り・轍の共通口。書き手は本書の外):
//   カメラ追従の窓(中心 dispCenter・半幅 dispExtent。地形ローカル XZ)に R16F 高さ差分を置き、窓内の頂点は
//   バイリニアで読んだ差分を表示高さに足す。窓外は 0。フラグ R8 は種別用に束ねるだけ(頂点生成は読まない)。
import ZnShaders.Scene.MeshVertex;

struct TerrainVertexGenConstants
{
    uint heightSrv;      // Texture2D<float>(R16_UNORM 257²)
    uint dstUav;         // RWByteAddressBuffer(32B ヘッダ + 82,944 × 16B)
    uint edgeLodDelta;   // bit0 = -X / bit4 = +X / bit8 = -Z / bit12 = +Z(1 = 隣が 1 段粗い)
    uint samplesPerNode; // 257
    float spacing;       // このノードのサンプル間隔(m)= 0.5 × 2^lod
    float heightOffset;  // h = heightOffset + tex * heightScale
    float heightScale;
    float _pad0;
    float3 quantBias;    // ヘッダと同値
    float quantStep;
    // 同 LOD の隣ノードの高さ SRV(-X, +X, -Z, +Z。無し = 0xFFFFFFFF)。法線の中央差分をノード境界でも
    // 両側差分にする(境界列は隣と共有: 自分の x=-1 は隣の x=last-1)。無ければ clamp(片側差分)。
    uint neighbourNegX;
    uint neighbourPosX;
    uint neighbourNegZ;
    uint neighbourPosZ;
    // 実データが存在する quad 数(通常 256。セクタ数が 2^lod で割り切れない端の粗ノードは
    // 子象限が欠けるので小さい)。範囲外の頂点は境界頂点へ畳んで退化三角形にする(幽霊地形を描かない)。
    uint validQuadsX;
    uint validQuadsZ;
    uint _pad1;
    uint _pad2;
    // ジオモーフ(TerrainMorph.h TerrainMorphParams と 1:1)。
    float3 cameraLocal;     // 地形ローカルのカメラ位置
    float splitDistance;    // 段 0 のノード辺長 × lodDistanceScale(併合距離 E_0 = 2 × これ)
    float3 origin;          // 地形原点(ローカル)
    float spacing0;         // LOD0 のサンプル間隔
    uint sampleBaseLod0X;   // ノード (0,0) サンプルの LOD0 グローバル index(= gridX × 256 × 2^lod)
    uint sampleBaseLod0Z;
    uint lod;
    uint morphLevels;       // K = 祖先の数(0 = ルート = モーフ無し。≤ 4)
    // 穴(ID 255)と表面変位バッファ(無し = 0xFFFFFFFF / dispEnabled 0)。
    uint materialIdSrv;     // Texture2D<float>(R8_UNORM 257²。無効 = 穴なし)
    uint dispHeightSrv;     // Texture2D<float>(R16F/R16_SNORM dispTexels²。高さ差分 m)
    uint dispFlagsSrv;      // Texture2D<float>(R8。予約)
    uint dispEnabled;
    float dispCenterX;      // 窓中心(地形ローカル XZ = origin 込みの座標系。cameraLocal と同じ)
    float dispCenterZ;
    float dispExtent;       // 窓の半幅 m
    float dispMetersPerTexel;
    uint dispTexels;        // 窓のテクセル数(一辺)
    uint _pad3;
    uint _pad4;
    uint _pad5;
};
ConstantBuffer<TerrainVertexGenConstants> gTerrainVertexGen : register(b2);

static const uint kPatchesPerSide = 32;
static const uint kPatchVerticesSide = 9;
static const uint kVerticesPerPatch = 81;
static const int kQuadsPerNode = 256;

static const uint kInvalidSrv = 0xFFFFFFFFu;
static const float kMorphStartFraction = 0.6; // TerrainMorph.h kTerrainMorphStartFraction
static const uint kMorphMaxEntries = 16;      // 2^4(段数 ≤ 4)

float FetchHeight(uint srv, int x, int z)
{
    // ノードの高さ = 層の Texture2DArray の 1 スライスビュー(slice 0 を Load。TerrainNodeRenderResource の注記)
    // 呼び出し側が境界で隣接ノードへ切り替える(スレッドごと)= nonuniform 必須。
    Texture2DArray<float> tex = nonuniform((DescriptorHandle<Texture2DArray<float>>)srv);
    return gTerrainVertexGen.heightOffset + tex.Load(int4(x, z, 0, 0)) * gTerrainVertexGen.heightScale;
}

// 高さの読み。有効範囲 [0, validX]×[0, validZ] の外は同 LOD の隣ノードから読む(境界列共有なので
// x=-s ↔ 隣の x=last-s、x=last+s ↔ 隣の x=s)。隣が無い辺は clamp(片側差分)。
// 隣ノードの有効範囲は同じ行/列なので同じ validX/validZ で clamp してよい。
float LoadHeight(int x, int z)
{
    const int last = int(gTerrainVertexGen.samplesPerNode) - 1;
    const int lastX = int(gTerrainVertexGen.validQuadsX);
    const int lastZ = int(gTerrainVertexGen.validQuadsZ);
    uint srv = gTerrainVertexGen.heightSrv;
    if (x < 0)
    {
        if (gTerrainVertexGen.neighbourNegX != kInvalidSrv) { srv = gTerrainVertexGen.neighbourNegX; x += last; }
        else { x = 0; }
    }
    else if (x > lastX)
    {
        if (lastX == last && gTerrainVertexGen.neighbourPosX != kInvalidSrv) { srv = gTerrainVertexGen.neighbourPosX; x -= last; }
        else { x = lastX; }
    }
    if (z < 0)
    {
        if (gTerrainVertexGen.neighbourNegZ != kInvalidSrv) { srv = gTerrainVertexGen.neighbourNegZ; z += last; }
        else { z = 0; }
    }
    else if (z > lastZ)
    {
        if (lastZ == last && gTerrainVertexGen.neighbourPosZ != kInvalidSrv) { srv = gTerrainVertexGen.neighbourPosZ; z -= last; }
        else { z = lastZ; }
    }
    return FetchHeight(srv, x, z);
}

// 段 k(stride s = 2^k)の中央差分法線。隣ノードがあれば常に両側 s、地形の端(隣無し)だけ片側。
float3 NormalAtLevel(int x, int z, int s)
{
    const float spacing = gTerrainVertexGen.spacing;
    const int last = int(gTerrainVertexGen.samplesPerNode) - 1;
    const int lastX = int(gTerrainVertexGen.validQuadsX);
    const int lastZ = int(gTerrainVertexGen.validQuadsZ);
    const bool hasNegX = x - s >= 0 || gTerrainVertexGen.neighbourNegX != kInvalidSrv;
    const bool hasPosX = x + s <= lastX || (lastX == last && gTerrainVertexGen.neighbourPosX != kInvalidSrv);
    const bool hasNegZ = z - s >= 0 || gTerrainVertexGen.neighbourNegZ != kInvalidSrv;
    const bool hasPosZ = z + s <= lastZ || (lastZ == last && gTerrainVertexGen.neighbourPosZ != kInvalidSrv);
    const float hx0 = hasNegX ? LoadHeight(x - s, z) : LoadHeight(x, z);
    const float hx1 = hasPosX ? LoadHeight(x + s, z) : LoadHeight(x, z);
    const float hz0 = hasNegZ ? LoadHeight(x, z - s) : LoadHeight(x, z);
    const float hz1 = hasPosZ ? LoadHeight(x, z + s) : LoadHeight(x, z);
    const float dxSpan = float((hasNegX ? s : 0) + (hasPosX ? s : 0)) * spacing;
    const float dzSpan = float((hasNegZ ? s : 0) + (hasPosZ ? s : 0)) * spacing;
    const float dhdx = (hx1 - hx0) / max(dxSpan, 1e-4);
    const float dhdz = (hz1 - hz0) / max(dzSpan, 1e-4);
    return normalize(float3(-dhdx, 1.0, -dhdz));
}

// 段 k の点 (x,z) のモーフ係数(TerrainMorph.h TerrainMorphFactor と同一)。
float MorphFactor(uint level, int x, int z, float rawHeight)
{
    if (level == 0)
    {
        const uint delta = gTerrainVertexGen.edgeLodDelta;
        const bool onEdge = (x == 0 && (delta & 0x1u) != 0) || (x == kQuadsPerNode && (delta & 0x10u) != 0)
            || (z == 0 && (delta & 0x100u) != 0) || (z == kQuadsPerNode && (delta & 0x1000u) != 0);
        if (onEdge)
        {
            return 1.0;
        }
    }
    const float px = gTerrainVertexGen.origin.x + float(gTerrainVertexGen.sampleBaseLod0X + (uint(x) << gTerrainVertexGen.lod)) * gTerrainVertexGen.spacing0;
    const float pz = gTerrainVertexGen.origin.z + float(gTerrainVertexGen.sampleBaseLod0Z + (uint(z) << gTerrainVertexGen.lod)) * gTerrainVertexGen.spacing0;
    const float py = gTerrainVertexGen.origin.y + rawHeight;
    const float3 d3 = float3(px, py, pz) - gTerrainVertexGen.cameraLocal;
    const float d = sqrt(dot(d3, d3));
    const float end = 2.0 * gTerrainVertexGen.splitDistance * float(1u << level);
    const float start = kMorphStartFraction * end;
    return saturate((d - start) / max(end - start, 1e-6));
}

// 表示高さと法線(TerrainMorph.h EvaluateTerrainDisplayed と同じ木の走査)。
// 高さの重み wH: 偶数点は段 k+1 へそのまま委ねる。法線の重み wN: 偶数点も m_k で自段と段 k+1 を混ぜる
// (m=0 の近景で偶数点だけ粗い法線になる縞を防ぐ。m=1 では親の法線 = 併合後と一致)。
void EvaluateDisplayed(int x, int z, out float outHeight, out float3 outNormal)
{
    int2 curPos[kMorphMaxEntries];
    float curWH[kMorphMaxEntries];
    float curWN[kMorphMaxEntries];
    int2 nextPos[kMorphMaxEntries];
    float nextWH[kMorphMaxEntries];
    float nextWN[kMorphMaxEntries];
    uint count = 1;
    curPos[0] = int2(x, z);
    curWH[0] = 1.0;
    curWN[0] = 1.0;
    float height = 0.0;
    float3 normal = 0.0;
    const uint levels = min(gTerrainVertexGen.morphLevels, 4u);
    for (uint k = 0; k < levels; ++k)
    {
        const int s = 1 << k;
        uint nextCount = 0;
        for (uint i = 0; i < count; ++i)
        {
            const int2 p = curPos[i];
            const float wH = curWH[i];
            const float wN = curWN[i];
            const bool oddX = ((p.x >> k) & 1) != 0;
            const bool oddZ = ((p.y >> k) & 1) != 0;
            const float h = LoadHeight(p.x, p.y);
            const float m = MorphFactor(k, p.x, p.y, h);
            normal += wN * (1.0 - m) * NormalAtLevel(p.x, p.y, s);
            if (!oddX && !oddZ)
            {
                nextPos[nextCount] = p; // 段 k+1 の格子点 = 高さは委ねる
                nextWH[nextCount] = wH;
                nextWN[nextCount] = wN * m;
                ++nextCount;
                continue;
            }
            height += wH * (1.0 - m) * h;
            if (m > 0.0)
            {
                const float hwH = 0.5 * wH * m;
                const float hwN = 0.5 * wN * m;
                int2 a, b;
                if (oddX && oddZ) { a = int2(p.x - s, p.y - s); b = int2(p.x + s, p.y + s); }
                else if (oddX) { a = int2(p.x - s, p.y); b = int2(p.x + s, p.y); }
                else { a = int2(p.x, p.y - s); b = int2(p.x, p.y + s); }
                nextPos[nextCount] = a; nextWH[nextCount] = hwH; nextWN[nextCount] = hwN; ++nextCount;
                nextPos[nextCount] = b; nextWH[nextCount] = hwH; nextWN[nextCount] = hwN; ++nextCount;
            }
        }
        for (uint i = 0; i < nextCount; ++i)
        {
            curPos[i] = nextPos[i];
            curWH[i] = nextWH[i];
            curWN[i] = nextWN[i];
        }
        count = nextCount;
    }
    const int sTop = 1 << levels;
    for (uint i = 0; i < count; ++i)
    {
        height += curWH[i] * LoadHeight(curPos[i].x, curPos[i].y);
        normal += curWN[i] * NormalAtLevel(curPos[i].x, curPos[i].y, sTop);
    }
    outHeight = height;
    outNormal = normalize(normal);
}

static const uint kHoleMaterialId = 255;

// 頂点 (x,z) が穴(ID 255)か。範囲外は clamp(境界列は隣ノードと共有 = 同じ ID)。
bool IsHoleVertex(int x, int z)
{
    if (gTerrainVertexGen.materialIdSrv == kInvalidSrv)
    {
        return false;
    }
    const int last = int(gTerrainVertexGen.samplesPerNode) - 1;
    Texture2DArray<float> tex = (DescriptorHandle<Texture2DArray<float>>)gTerrainVertexGen.materialIdSrv;
    const float v = tex.Load(int4(clamp(x, 0, last), clamp(z, 0, last), 0, 0));
    return uint(v * 255.0 + 0.5) == kHoleMaterialId;
}

// 表面変位バッファ(窓内なら高さ差分をバイリニアで返す。窓外/無効は 0)。
float SampleSurfaceDisplacement(int x, int z)
{
    if (gTerrainVertexGen.dispEnabled == 0u || gTerrainVertexGen.dispHeightSrv == kInvalidSrv || gTerrainVertexGen.dispTexels < 2u)
    {
        return 0.0;
    }
    const float wx = gTerrainVertexGen.origin.x + float(gTerrainVertexGen.sampleBaseLod0X + (uint(x) << gTerrainVertexGen.lod)) * gTerrainVertexGen.spacing0;
    const float wz = gTerrainVertexGen.origin.z + float(gTerrainVertexGen.sampleBaseLod0Z + (uint(z) << gTerrainVertexGen.lod)) * gTerrainVertexGen.spacing0;
    const float extent = gTerrainVertexGen.dispExtent;
    if (extent <= 0.0)
    {
        return 0.0;
    }
    const float2 uv = (float2(wx, wz) - float2(gTerrainVertexGen.dispCenterX, gTerrainVertexGen.dispCenterZ) + extent) / (2.0 * extent);
    if (any(uv < 0.0) || any(uv > 1.0))
    {
        return 0.0;
    }
    Texture2D<float> tex = (DescriptorHandle<Texture2D<float>>)gTerrainVertexGen.dispHeightSrv;
    const int last = int(gTerrainVertexGen.dispTexels) - 1;
    const float2 t = uv * float(last);
    const int2 t0 = clamp(int2(floor(t)), int2(0, 0), int2(last, last));
    const int2 t1 = min(t0 + 1, int2(last, last));
    const float2 f = saturate(t - float2(t0));
    const float d00 = tex.Load(int3(t0.x, t0.y, 0));
    const float d10 = tex.Load(int3(t1.x, t0.y, 0));
    const float d01 = tex.Load(int3(t0.x, t1.y, 0));
    const float d11 = tex.Load(int3(t1.x, t1.y, 0));
    return lerp(lerp(d00, d10, f.x), lerp(d01, d11, f.x), f.y);
}

[numthreads(81, 1, 1)]
[shader("compute")]
void CsTerrainVertexGen(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint patch = groupId.x;
    const uint local = gtid.x; // 0..80
    if (patch >= kPatchesPerSide * kPatchesPerSide || local >= kVerticesPerPatch)
    {
        return;
    }
    const uint px = patch % kPatchesPerSide;
    const uint pz = patch / kPatchesPerSide;
    // 有効範囲外の頂点は境界頂点へ畳む(位置・高さ・法線が境界頂点と完全一致 = 退化三角形 = 描かれない)。
    int x = min(int(px * 8 + local % kPatchVerticesSide), int(gTerrainVertexGen.validQuadsX));
    int z = min(int(pz * 8 + local / kPatchVerticesSide), int(gTerrainVertexGen.validQuadsZ));

    // 穴: 同じ主対角線上の穴の連なりの先頭(パッチ内)へ写す(ヘッダの説明)。3 頂点とも穴の三角形は面積 0。
    if (IsHoleVertex(x, z))
    {
        const int lx = int(local % kPatchVerticesSide), lz = int(local / kPatchVerticesSide);
        const int steps = min(lx, lz);
        [loop]
        for (int i = 0; i < steps; ++i)
        {
            if (!IsHoleVertex(x - 1, z - 1)) break;
            --x; --z;
        }
    }

    RWByteAddressBuffer dst = (DescriptorHandle<RWByteAddressBuffer>)gTerrainVertexGen.dstUav;

    const float spacing = gTerrainVertexGen.spacing;
    float h;
    float3 normal;
    EvaluateDisplayed(x, z, h, normal);
    h += SampleSurfaceDisplacement(x, z);
    const float3 position = float3(float(x) * spacing, h, float(z) * spacing);

    // 接線 = +X 方向を法線に射影(uv0 = (x,z)/256 なので u は +X、v は +Z。bitangent = w · cross(N,T) が
    // +Z を向くよう handedness は -1)。
    float3 tangentDir = float3(1.0, 0.0, 0.0) - normal * normal.x;
    tangentDir = dot(tangentDir, tangentDir) > 1e-12 ? normalize(tangentDir) : float3(1.0, 0.0, 0.0);
    const float4 tangent = float4(tangentDir, -1.0);

    // 量子化 + 16B パック(MeshVertex の正典。範囲超過は clamp)。
    const int3 s = QuantizeMeshVertexPosition(position, gTerrainVertexGen.quantBias, gTerrainVertexGen.quantStep);
    const uint packedNormal = EncodeOctNormalSnorm16(normal);
    const uint tangentFrame = EncodeTangentFrame(packedNormal, tangent);
    const int last = int(gTerrainVertexGen.samplesPerNode) - 1;
    const float2 uv = float2(float(x), float(z)) / float(last);

    const uint vertexIndex = patch * kVerticesPerPatch + local;
    StoreMeshVertexWords(dst, vertexIndex, PackMeshVertexWords(s, packedNormal, tangentFrame, PackMeshVertexUv(uv)));
}
