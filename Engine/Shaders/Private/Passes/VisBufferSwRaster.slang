// VisBuffer ソフトウェアラスタ(Nanite 型)。小さいメッシュレット(サブピクセル三角形)を **コンピュートで**
// ラスタし、ピクセルごとに **64bit アトミック**(`InterlockedMax(depth<<32 | payload)`)でカバレッジ判定する。
// HW(メッシュシェーダ)と同じ payload エンコード `((slot<<7)|triangleIndex)+1` を、スクリーンサイズの
// 64bit バッファへ書く。後段の materialize パスが payload を R32_UINT VisBuffer へ、depth を D32 へ展開する
// (= 既存リゾルブは無改修。凍結契約を維持)。
//
// depth の pack: reverse-Z(near=1,far=0)の depth ビットを上位 32bit、payload を下位 32bit。asuint(depth) は
// depth>=0 で単調なので、`InterlockedMax` で最近サーフェス(depth ビット最大)が勝ち、同深度は payload で
// 決定的タイブレーク(= HW の決定的スロットと同じ「絵の決定性」)。
//
// 出典: [Karis 2021] "A Deep Dive into Nanite Virtualized Geometry"(SIGGRAPH Advances)= コンピュート
// SW ラスタ+64bit アトミック(depth<<32|payload)の構成。REAC 2025 Capcom スライド 32 も同構成
// (visibility=64bit アトミック・シャドウ=32bit 深度のみ)で実測 2.4 倍。

// データ契約(インスタンスレコード/メッシュレットヘッダ/可視リスト)は共有モジュールに一元化。
import ZnShaders.Scene.MeshletGpuScene;
import ZnShaders.Scene.FoliageWind; // 植生の風(エンジン側頂点プログラム。Foliage.md M4)
import ZnShaders.Scene.FoliageFade; // 距離フェードのディザ
import ZnShaders.Scene.FoliageImpostor; // 八面体インポスタの頂点フック
// 純粋幾何関数(EdgeFixed/IsTopLeftEdge/ProjectClip/ClipTriangleNear/ProjectedVertex/kGuardBandPixels)は
// CPU 単体テスト可能にするため別モジュールへ分離(RendererTests が Slang CPU ターゲットで検証)。
import ZnShaders.Raster.VisBufferRasterMath;
import ZnShaders.Scene.MeshVertex;

struct VisBufferSwRasterConstants
{
    float4x4 viewProj;   // ジオメトリを clip へ(HW ラスタと同一)
    uint visibleListSrv; // raw: uint2 {instanceIndex, meshletIndex}(SW 用可視リスト)
    uint instancesSrv;   // MeshletInstanceGpu 配列(128B)raw SRV
    uint swVisBufferUav; // raw: width*height 個の uint64(depth<<32 | payload)
    uint outputWidth;

    uint outputHeight;
    uint slotClassSrv;      // ハイブリッド分類(uint/slot: 0=HW, 1=SW)。カリングが1回だけ判定して書いた結果
    uint useSlotClass;      // 1 = ハイブリッド(HW 担当スロットをスキップ)。0=全 SW
    uint visibleMeshletCapacity; // タイル化 dispatch の端数グループ判定(slot >= capacity = 空回り)

    float3 cameraPos;       // カメラ(インポスタのビルボード正対。Foliage.md M6)
    uint slotsSrv;          // スロットテーブル(8B {paramOffset, bucketWord})。masked スキップ用

    uint hasMaskedBuckets;  // 1 = masked バケットがある(masked スロットは SW では描かない = HW のマスク評価 PS が描く)
    uint hasTwoSidedBuckets; // 1 = TwoSided バケットがある(TwoSided スロットは背面三角形も巻き順を反転して描く)
    uint windSrv;           // 植生の風(FoliageWindGpu raw SRV。0xFFFFFFFF = 無し)
    uint impostorViewsPerAxis; // インポスタのアトラス分割(0 = 無し)
};
ConstantBuffer<VisBufferSwRasterConstants> gSwRaster : register(b2);

// 頂点の **clip 空間位置**(near クリップは透視除算前に行う必要があるので pre-divide を保持)。
// ProjectedVertex/EdgeFixed/IsTopLeftEdge/ProjectClip/ClipTriangleNear は VisBufferRasterMath へ分離済み。
groupshared float4 gClip[kMeshletMaxVertices];

// 64bit SW VisBuffer を 0 クリア(depth=far, payload=invalid)。SW ラスタ前に走らせる。
// 1 スレッド = 1 ピクセル(8 バイト)。gSwRaster.outputWidth/Height を使う。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsVisBufferSwClear(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    // 2D タイル化 dispatch(65535 上限対策)。4K はピクセル数/64 = 129,600 グループで 1D の上限を超える。
    const uint pixel = FlatTiledGroupIndex(groupId) * 64 + gtid.x;
    const uint total = gSwRaster.outputWidth * gSwRaster.outputHeight;
    if (pixel >= total)
    {
        return;
    }
    RWByteAddressBuffer swVisBuffer = (DescriptorHandle<RWByteAddressBuffer>)gSwRaster.swVisBufferUav;
    swVisBuffer.Store2(pixel * 8, uint2(0, 0));
}

// 1 グループ = 1 メッシュレット。先頭 64 スレッドが頂点を投影(groupshared へ)、その後 128 スレッドで
// 三角形を round-robin ラスタ。
[numthreads(128, 1, 1)]
[shader("compute")]
void CsVisBufferSwRaster(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    // 2D タイル化 dispatch(65535 上限対策)。端数グループ(slot >= capacity)は空回り。
    const uint slot = FlatTiledGroupIndex(groupId);
    const uint thread = groupThreadId.x;
    if (slot >= gSwRaster.visibleMeshletCapacity)
    {
        return;
    }

    const uint2 visible = LoadVisibleListEntry(gSwRaster.visibleListSrv, slot);
    if (visible.y == kEmptyMeshlet)
    {
        return; // メッシュレット単位でカリング済みのスロット
    }

    // ハイブリッド分類はカリング(CsMeshletCull)が1回だけ判定した結果を読む(HW 担当スロットをスキップ)。
    // ラスタ側での再計算は FMA 契約の差で HW と食い違う(穴/二重描画)ため禁止。
    if (gSwRaster.useSlotClass != 0 && !MeshletSlotIsSw(gSwRaster.slotClassSrv, slot))
    {
        return; // 大クラスタ(HW 担当)
    }

    const MeshletInstanceRecord instance = LoadMeshletInstance(gSwRaster.instancesSrv, visible.x);
    ByteAddressBuffer meshletData = (DescriptorHandle<ByteAddressBuffer>)instance.meshletBufferSrv;
    const uint4 header = LoadMeshletHeader(meshletData, visible.y);

    // Masked スロットは SW では描かない(マスク評価はラスタ PS の契約 = CS では discard 不可)。
    // 全 SW モードでも masked だけは HW のバケット毎 dispatch が描く(hybrid はカリングの分類が
    // 既に HW へ倒しているので二重には来ない)。
    if (MeshletSlotIsMasked(gSwRaster.slotsSrv, instance, header, gSwRaster.hasMaskedBuckets))
    {
        return;
    }
    // TwoSided(Foliage.md M1): 背面三角形も描く(HW 側は cull None の別 dispatch)。
    const bool twoSided = MeshletSlotIsTwoSided(gSwRaster.slotsSrv, instance, header, gSwRaster.hasTwoSidedBuckets);
    // 距離フェード(GPU 生成の植生): 画素ごとにディザで捨てる(HW の PS discard と同じ IGN 規則)。
    const uint fadeByte = FoliageFadeByte(instance.flags);
    const uint vertexCount = MeshletVertexCount(header);
    const uint triangleCount = MeshletTriangleCount(header);

    const float2 screenSize = float2(gSwRaster.outputWidth, gSwRaster.outputHeight);

    // ---- 頂点を **clip 空間**のまま groupshared へ(near クリップは透視除算前に行う)。 ----
    if (thread < vertexCount)
    {
        const uint globalVertex = LoadMeshletGlobalVertex(meshletData, instance.verticesOffsetBytes, header, thread);
        ByteAddressBuffer vertices = (DescriptorHandle<ByteAddressBuffer>)instance.vertexBufferSrv;
        float2 impostorUv = float2(0.0, 0.0);
        const float3 positionLocal = ApplyImpostorVertexInstance(instance, gSwRaster.cameraPos, gSwRaster.impostorViewsPerAxis,
            ApplyFoliageWind(instance, vertices, globalVertex,
                LoadMeshVertexPosition(vertices, globalVertex * kMeshVertexStrideBytes), gSwRaster.windSrv, true),
            impostorUv);
        gClip[thread] = mul(gSwRaster.viewProj, float4(TransformPoint(instance, positionLocal), 1.0));
    }

    GroupMemoryBarrierWithGroupSync();

    RWByteAddressBuffer swVisBuffer = (DescriptorHandle<RWByteAddressBuffer>)gSwRaster.swVisBufferUav;

    // ---- 三角形を round-robin でラスタ(128 スレッド)。 ----
    for (uint t = thread; t < triangleCount; t += 128)
    {
        // ミラー(負スケール)は巻き順が画面上で反転し面積符号の背面判定が逆になるため、
        // 頂点順を入れ替えて補正する(HW ラスタの巻き順反転と同じ扱い。入替はモジュール側)。
        const bool mirrored = (instance.flags & kMeshletInstanceFlagMirrored) != 0;
        const uint3 tri = LoadMeshletTriangle(meshletData, instance.trianglesOffsetBytes, header, t, mirrored);
        const uint i0 = tri.x;
        const uint i1 = tri.y;
        const uint i2 = tri.z;

        // **near 平面クリップ**(HW と違い SW は自前で切る)。またぐ三角形を捨てずに切ると穴が出ない。
        // 生き残る頂点は必ず near 以遠 = w に下限がつき、透視除算の巨大 ndc 爆発も同時に防ぐ。
        float4 poly[4];
        const int nv = ClipTriangleNear(gClip[i0], gClip[i1], gClip[i2], poly);

        const uint payload = ((slot << 7) | t) + 1;

        // クリップ結果(3〜4頂点)を扇状に三角形化: (0, f+1, f+2)。
        [loop]
        for (int f = 0; f + 2 < nv; ++f)
        {
            const ProjectedVertex v0 = ProjectClip(poly[0], screenSize);
            ProjectedVertex v1 = ProjectClip(poly[f + 1], screenSize);
            ProjectedVertex v2 = ProjectClip(poly[f + 2], screenSize);

            // 面の向き(HW は CullMode::Back)。スクリーンは Y 下向き + D3D 既定(前面 = 時計回り)なので、
            // **前面の符号付き面積は負**(実測で確定。HW が描く同じ三角形が SW でも残る符号)。退化(0)も捨てる。
            // 固定小数点の整数演算なので e0+e1+e2 == area2 が厳密に成り立つ(float の非対称誤差なし)。
            int64_t area2 = EdgeFixed(v0.fp, v1.fp, v2.fp);
            if (area2 > 0 && twoSided)
            {
                // TwoSided の背面: 頂点 1↔2 を入れ替えて前面と同じ符号にする(以降のエッジ規則は不変。
                // バリセントリックは頂点順に紐づくので v1/v2 の入替に追従する = 属性復元も正しい)。
                const ProjectedVertex swap = v1;
                v1 = v2;
                v2 = swap;
                area2 = -area2;
            }
            if (area2 >= 0)
            {
                continue; // 背面 or 退化(面積 0)
            }
            const float invArea = 1.0 / (float)area2; // 負

            // top-left 規則のバイアス: top/left エッジは e==0(エッジ上のピクセル中心)を含め、
            // right/bottom は除外(bias=1 で e<=-1 すなわち e<0 のみ)。共有エッジのピクセルが
            // 必ずちょうど一方の三角形に入る = watertight(HW と同じ規則)。
            const int64_t bias0 = IsTopLeftEdge(v1.fp, v2.fp) ? 0 : 1;
            const int64_t bias1 = IsTopLeftEdge(v2.fp, v0.fp) ? 0 : 1;
            const int64_t bias2 = IsTopLeftEdge(v0.fp, v1.fp) ? 0 : 1;

            // スクリーン bbox: ピクセル中心(x*256+128)が頂点範囲に入る整数ピクセル範囲(画面内へクランプ)。
            // 算術右シフトは負値も floor 除算になるので (a+255)>>8 = ceil(a/256) が全域で成立する。
            const int2 fpMin = min(min(v0.fp, v1.fp), v2.fp);
            const int2 fpMax = max(max(v0.fp, v1.fp), v2.fp);
            const int2 bbMin = max((fpMin - 128 + 255) >> 8, int2(0, 0));
            const int2 bbMax = min((fpMax - 128) >> 8, int2(screenSize) - 1);

            for (int y = bbMin.y; y <= bbMax.y; ++y)
            {
                for (int x = bbMin.x; x <= bbMax.x; ++x)
                {
                    const int2 p = int2(x, y) * 256 + 128; // ピクセル中心(24.8)
                    // エッジ関数(前面は area<0 なので内側 = 3 辺非正、top-left バイアス込み)。
                    const int64_t e0 = EdgeFixed(v1.fp, v2.fp, p);
                    const int64_t e1 = EdgeFixed(v2.fp, v0.fp, p);
                    const int64_t e2 = EdgeFixed(v0.fp, v1.fp, p);
                    if (e0 + bias0 > 0 || e1 + bias1 > 0 || e2 + bias2 > 0)
                    {
                        continue;
                    }
                    if (FoliageFadeDiscard(fadeByte, float2(x, y) + 0.5))
                    {
                        continue;
                    }
                    // スクリーン線形バリセントリックで深度補間(z_ndc は screen 空間で線形)。
                    // バイアス無しの e を使う(バイアスは被覆判定のみ)。負/負 = 正の重み・総和 1。
                    const float3 bary = float3((float)e0, (float)e1, (float)e2) * invArea;
                    const float depth = bary.x * v0.z + bary.y * v1.z + bary.z * v2.z;

                    const uint64_t packed = ((uint64_t)asuint(depth) << 32) | (uint64_t)payload;
                    const uint pixelIndex = (uint(y) * gSwRaster.outputWidth + uint(x)) * 8;
                    uint64_t original;
                    swVisBuffer.InterlockedMax64(pixelIndex, packed, original);
                }
            }
        }
    }
}

