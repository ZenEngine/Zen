// シャドウ受光面の再投影 HZB(GDC2026 Anvil MicroPoly p48: シーン深度をシャドウ空間へ再投影)。
// 今フレームのシーン深度の各画素(=可視受光面)をカスケードのライト空間へ投影し、受光面の
// 最遠 z(標準 Z の max)を低解像度格子へ InterlockedMax で散布する。SPD(Max 縮小)でピラミッド化し、
// メッシュレットシャドウカリングが「キャスターの最近 z > footprint 内の受光面最遠 z = その影は
// どの可視画素にも届かない」で棄却する(既存 ortho HZB プローブ・Max 縮小と同一判定 = プローブ無改修)。
//
// - 未散布テクセル = 0(受光面なし)。Max 縮小では 0 は farthest を引き下げない = 散布の穴は無害。
//   footprint が全 0 のキャスターは「可視受光面ゼロ」で正しく棄却される(nearest>=0 のパンケーキング
//   クランプ分だけ保守的に残る)。
// - 前フレーム持ち越しなし(シーン深度は今フレーム = 単相で完結・disocclusion ラグなし)。
// - 深度に無い受光面(半透明・水面・粒・髪)は散布の前に同じ格子へ印す(Docs/Design/ShadowReceiverReprojectionGpuFit.md §7):
//   半透明・水面 = 主ビューで面をラスタして画素のワールド位置を印す(PsReceiverMark)/ 粒・髪 = 世界の境界箱の矩形を
//   箱の最遠 z で印す(CsReceiverMarkBounds。保守的)。体積霧は印さない(霧の届く範囲全部が受光面になりカリングが消える)。
import ZnShaders.Scene.PerView;            // gViewParams(主ビューの viewProj。受光面の印の VS)
import ZnShaders.Scene.MeshVertex;         // 頂点 pull(受光面の印の VS)
import ZnShaders.Scene.ShadowReceiverMark; // 受光面の印の VS → PS
import ZnShaders.Shading.MaterialInterpolants; // MeshVsOut(WPO マテリアルの cook 産 VS の出力。PsReceiverMarkMaterial)

struct ShadowReceiverConstants
{
    // 散布(CsReceiverScatter): CPU フィット = cascadeViewProj × invMainViewProj(メイン NDC+depth → カスケード clip)。
    //   GPU フィット SDSM(cascadeFitSrv 有効)= [0] に invMainViewProj だけ(カスケード行列はフィットバッファ)。
    // 受光面の印(PsReceiverMark / CsReceiverMarkBounds): CPU フィット = cascadeViewProj(ワールド → カスケード clip)。
    //   GPU フィットでは使わない(フィットバッファ)。
    float4x4 reprojMatrix[4];
    uint sceneDepthSrv;       // シーン深度(R32_Float・reverse-Z。0 = 空)
    uint sceneWidth;
    uint sceneHeight;
    uint receiverDim;         // 散布格子の一辺(2 冪・正方)
    uint4 receiverUavs;       // カスケード別 R32_Uint UAV(InterlockedMax 先。asuint(z) 単調)
    uint4 receiverFloatUavs;  // カスケード別 R32_Float UAV(SPD ソース用の変換先)
    uint cascadeCount;
    // GPU フィット SDSM のフィットバッファ(ShadowCascadeFit.slang。カスケードごと 256B・+0 に viewProj の列 4 本)。0xFFFFFFFF = CPU フィット。
    uint cascadeFitSrv;
    // 変換(CsReceiverConvert)で格子を広げる半径(格子のテクセル)。影の参照は受光点から法線オフセット(1.5 影テクセル)+ PCF の
    // タップ(半径 2)+ 比較の双線形(1)だけ横へ届くので、受光面の印をその分だけ広げないと、受光点の隣の影テクセルに落ちる
    // キャスターを「受光面の無い所」として消してしまう(Venice c02 で実測。ShadowReceiverReprojectionGpuFit.md §7)。
    uint receiverDilation;
    // 受光面を「その画素が引くカスケード」にだけ印す(r.Shadow.Meshlet.Occlusion.ReceiverSlices。MeshletCookQuality.md §78.4)。絶対値 = 主カメラの
    // near(ライティングと同じ viewDepth = near / depth)。> 0 = スライス k と k + 1、< 0 = スライス k だけ(検査用の負例 = 境目の帯の影が欠ける)。
    // 0 = 従来どおり、入る全カスケードへ。GPU フィットのときだけ(分割距離はフィットバッファ)。
    // ここは C++ ミラー(Matrix44f = alignas16)と sizeof を一致させる 16B 境界の 4 番目の欄(旧 pad2)。
    float sliceNearPlane;
    // 境界箱の印(CsReceiverMarkBounds): 箱 1 つ(ワールド。xyz だけ使う)。dispatch ごとに 1 箱。
    float4 markBoundsMin;
    float4 markBoundsMax;
};
ConstantBuffer<ShadowReceiverConstants> gShadowReceiver : register(b2);

// b0: 受光面の印のメッシュ VS が読む push 定数(MeshGBuffer の MeshPushConstants と先頭が同一レイアウト。
// packet の push 定数バイト列をそのまま使う = ShadowDepth.slang と同じ規約)。
cbuffer MeshPushConstants : register(b0)
{
    float4x4 gModel;
    uint gVertexBufferIndex;   // bindless 頂点バッファ(raw SRV)
    uint gVertexOffsetBytes;
    uint gMaterialBufferIndex; // 未使用(レイアウト一致のため保持)
    uint gMaterialParamOffset; // 未使用(同上)
};

// GPU フィット: フィットバッファのカスケード c の行列(列 4 本)でワールド位置を投影する
// (影のラスタ MeshletShadowRaster.slang の TransformToLightClip と同じ読み方)。
float4 FitCascadeClip(uint c, float3 positionWorld)
{
    ByteAddressBuffer fit = (DescriptorHandle<ByteAddressBuffer>)gShadowReceiver.cascadeFitSrv;
    const uint base = c * 256; // ShadowCascadeFit.slang の kCascadeBlockBytes
    return asfloat(fit.Load4(base + 0)) * positionWorld.x + asfloat(fit.Load4(base + 16)) * positionWorld.y
        + asfloat(fit.Load4(base + 32)) * positionWorld.z + asfloat(fit.Load4(base + 48));
}

// 受光面の印: ワールド位置 → カスケード c の clip(GPU フィット = フィットバッファ / CPU フィット = reprojMatrix[c] = cascadeViewProj)。
float4 MarkCascadeClip(uint c, float3 positionWorld)
{
    if (gShadowReceiver.cascadeFitSrv != 0xFFFFFFFFu)
    {
        return FitCascadeClip(c, positionWorld);
    }
    return mul(gShadowReceiver.reprojMatrix[c], float4(positionWorld, 1.0));
}

// clip 位置 → 散布格子のテクセルと格子へ書く値(最遠 z)。カスケードの外は false。
bool ReceiverTexel(float4 clip, out uint2 texel, out uint value)
{
    texel = uint2(0, 0);
    value = 0;
    if (clip.w <= 0.0)
    {
        return false; // メイン射影の同次除算前係数が合成されている(透視メインビューでは w = 元の視深度)
    }
    const float3 s = clip.xyz / clip.w;
    const float2 shadowUv = float2(s.x * 0.5 + 0.5, 0.5 - s.y * 0.5);
    if (any(shadowUv < 0.0) || any(shadowUv >= 1.0))
    {
        return false; // このカスケードの外
    }
    texel = min(uint2(shadowUv * gShadowReceiver.receiverDim), gShadowReceiver.receiverDim - 1);
    value = asuint(saturate(s.z)); // 標準 Z: 非負 float は asuint が単調
    return true;
}

// カスケード c の clip 位置の受光面を格子へ印す(最遠 z の InterlockedMax。カスケードの外は捨てる)。c が wave 内で一様な呼び手用
// (dispatch / 描画単位でカスケードを回す: 印のパス)。
void ScatterReceiverClip(uint c, float4 clip)
{
    uint2 texel;
    uint value;
    if (!ReceiverTexel(clip, texel, value))
    {
        return;
    }
    RWTexture2D<uint> output = (DescriptorHandle<RWTexture2D<uint>>)gShadowReceiver.receiverUavs[c];
    InterlockedMax(output[texel], value);
}

// 同上、c が画素ごとに違う呼び手用(CsReceiverScatter: 受光面のスライスで画素ごとに印すカスケードの範囲が変わる = AGENTS.md §4 の nonuniform)。
void ScatterReceiverClipPerPixelCascade(uint c, float4 clip)
{
    uint2 texel;
    uint value;
    if (!ReceiverTexel(clip, texel, value))
    {
        return;
    }
    RWTexture2D<uint> output = nonuniform((DescriptorHandle<RWTexture2D<uint>>)gShadowReceiver.receiverUavs[c]);
    InterlockedMax(output[texel], value);
}

// 散布格子のクリア(0 = 受光面なし)。dispatch z = カスケード。
[numthreads(8, 8, 1)]
[shader("compute")]
void CsReceiverClear(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= gShadowReceiver.receiverDim || tid.y >= gShadowReceiver.receiverDim)
    {
        return;
    }
    DescriptorHandle<RWTexture2D<uint>> handle =
        (DescriptorHandle<RWTexture2D<uint>>)gShadowReceiver.receiverUavs[tid.z];
    RWTexture2D<uint> output = handle;
    output[tid.xy] = 0;
}

// シーン深度 → 全カスケードへ散布(1 dispatch で全カスケード分)。
[numthreads(8, 8, 1)]
[shader("compute")]
void CsReceiverScatter(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= gShadowReceiver.sceneWidth || tid.y >= gShadowReceiver.sceneHeight)
    {
        return;
    }
    DescriptorHandle<Texture2D<float>> depthHandle = (DescriptorHandle<Texture2D<float>>)gShadowReceiver.sceneDepthSrv;
    Texture2D<float> depthTex = depthHandle;
    const float depth = depthTex.Load(int3(tid.xy, 0));
    if (depth <= 0.0)
    {
        return; // reverse-Z: 0 = 空(受光面なし)
    }
    const float2 uv = (float2(tid.xy) + 0.5) / float2(gShadowReceiver.sceneWidth, gShadowReceiver.sceneHeight);
    const float4 ndcPos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0);
    const bool fitMode = gShadowReceiver.cascadeFitSrv != 0xFFFFFFFFu;
    float3 positionWorld = float3(0.0, 0.0, 0.0);
    if (fitMode)
    {
        // GPU フィット: ワールドへ戻してから、フィットバッファのカスケード行列(列 4 本)で投影する。
        const float4 world = mul(gShadowReceiver.reprojMatrix[0], ndcPos);
        if (world.w <= 0.0)
        {
            return;
        }
        positionWorld = world.xyz / world.w;
    }
    // 受光面のスライス(ライティングの SelectShadowCascade と同じ: viewDepth <= そのカスケードの far 分割距離の最初の段)。画素が引くのは
    // スライス k と、境目の帯のディザ昇格・被覆漏れの逃がし先の k + 1 だけ(SceneLighting.slang の ComputeSunShadow)= それ以外へは印さない。
    // 分割の外(SDSM の可視レンジ外)は従来どおり全カスケードへ(保守側)。
    uint firstCascade = 0;
    uint lastCascade = gShadowReceiver.cascadeCount;
    if (fitMode && gShadowReceiver.sliceNearPlane != 0.0)
    {
        const float viewDepth = abs(gShadowReceiver.sliceNearPlane) / depth;
        const uint sliceSpan = gShadowReceiver.sliceNearPlane > 0.0 ? 2u : 1u; // k と k + 1 / k だけ(負例)
        ByteAddressBuffer fit = (DescriptorHandle<ByteAddressBuffer>)gShadowReceiver.cascadeFitSrv;
        for (uint k = 0; k < gShadowReceiver.cascadeCount; ++k)
        {
            if (viewDepth <= asfloat(fit.Load(k * 256 + 68))) // ShadowCascadeFit.slang の far 分割距離(+68)
            {
                firstCascade = k;
                lastCascade = min(k + sliceSpan, gShadowReceiver.cascadeCount);
                break;
            }
        }
    }
    for (uint c = firstCascade; c < lastCascade; ++c)
    {
        const float4 clip = fitMode ? FitCascadeClip(c, positionWorld) : mul(gShadowReceiver.reprojMatrix[c], ndcPos);
        ScatterReceiverClipPerPixelCascade(c, clip); // スライスでは c が画素ごとに違う(GBV の ERROR 1451 = 2026-11-03 に既定化で見つかった)
    }
}

// uint(ビットパターン)→ float 変換(SPD ソースは float SRV 前提)。dispatch z = カスケード。
// 同時に receiverDilation の半径の近傍の最大を取る(影の参照が受光点から横へ届く分だけ受光面を広げる。保守側 = カリングが減るだけ)。
[numthreads(8, 8, 1)]
[shader("compute")]
void CsReceiverConvert(uint3 tid : SV_DispatchThreadID)
{
    const uint dim = gShadowReceiver.receiverDim;
    if (tid.x >= dim || tid.y >= dim)
    {
        return;
    }
    DescriptorHandle<RWTexture2D<uint>> srcHandle =
        (DescriptorHandle<RWTexture2D<uint>>)gShadowReceiver.receiverUavs[tid.z];
    RWTexture2D<uint> source = srcHandle;
    DescriptorHandle<RWTexture2D<float>> dstHandle =
        (DescriptorHandle<RWTexture2D<float>>)gShadowReceiver.receiverFloatUavs[tid.z];
    RWTexture2D<float> output = dstHandle;
    const int radius = int(gShadowReceiver.receiverDilation);
    const int2 lo = max(int2(tid.xy) - radius, int2(0, 0));
    const int2 hi = min(int2(tid.xy) + radius, int2(int(dim) - 1, int(dim) - 1));
    uint farthest = 0u; // 非負 float の asuint は単調 = uint の max が最遠 z
    for (int y = lo.y; y <= hi.y; ++y)
    {
        for (int x = lo.x; x <= hi.x; ++x)
        {
            farthest = max(farthest, source[uint2(x, y)]);
        }
    }
    output[tid.xy] = asfloat(farthest);
}

// ---- 深度に無い受光面の印(Docs/Design/ShadowReceiverReprojectionGpuFit.md §7) ----

// 半透明・水面(海・水のマテリアル)の面: packet(DrawListTags::ShadowReceiver)の頂点を主ビューへ置く。
// 川(水の VS が頂点を変位させる)は Passes.RiverForward の VsRiverReceiverMark。
[shader("vertex")]
ShadowReceiverMarkVsOut VsReceiverMarkMesh(uint vertexId : SV_VertexID)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)gVertexBufferIndex;
    ByteAddressBuffer vertices = handle;
    const uint base = gVertexOffsetBytes + vertexId * kMeshVertexStrideBytes;
    const float3 localPosition = LoadMeshVertexPosition(vertices, base);
    const float4 world = mul(gModel, float4(localPosition, 1.0));
    ShadowReceiverMarkVsOut output;
    output.position = mul(gViewParams.viewProj, world); // ジッタ込み(シーン深度と同じ規約 = 深度テストが揃う)
    output.positionWS = world.xyz;
    return output;
}

// 主ビューの深度テスト(read-only・GreaterEqual = 不透明に隠れた面の画素は来ない)を通った画素のワールド位置を、
// シーン深度の散布と同じ規約で全カスケードの格子へ印す。色は書かない(UAV だけ)。
[earlydepthstencil]
[shader("pixel")]
void PsReceiverMark(ShadowReceiverMarkVsOut input)
{
    for (uint c = 0; c < gShadowReceiver.cascadeCount; ++c)
    {
        ScatterReceiverClip(c, MarkCascadeClip(c, input.positionWS));
    }
}

// WPO(cook 産の頂点ステージ)を持つ半透明・水のマテリアル: VS は cook 産の VsMaterial(MeshMaterialVertexStage = 頂点オフセット込み。
// 出力 MeshVsOut)をそのまま使い、この PS と組んだマテリアルごとの PSO(MaterialVertexPath::ShadowReceiverMark)で描く
// = 印も本番と同じ変位後の面になる。処理は PsReceiverMark と同じ。
[earlydepthstencil]
[shader("pixel")]
void PsReceiverMarkMaterial(MeshVsOut input)
{
    for (uint c = 0; c < gShadowReceiver.cascadeCount; ++c)
    {
        ScatterReceiverClip(c, MarkCascadeClip(c, input.positionWS));
    }
}

// 粒・髪(面を CPU が持たない受光面): 世界の境界箱 1 つ(定数の markBounds)を全カスケードへ保守的に印す。
// 8 隅を投影した矩形の全テクセルへ箱の最遠 z を InterlockedMax(平行投影 = 箱の中の点は矩形の中に落ち、z は 8 隅の最大以下)。
// dispatch x = カスケード、1 グループ 64 スレッドで矩形を分担する。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsReceiverMarkBounds(uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    const uint c = groupId.x;
    if (c >= gShadowReceiver.cascadeCount)
    {
        return;
    }
    const float3 boxMin = gShadowReceiver.markBoundsMin.xyz;
    const float3 boxMax = gShadowReceiver.markBoundsMax.xyz;
    float2 uvMin = float2(1.0e30, 1.0e30);
    float2 uvMax = float2(-1.0e30, -1.0e30);
    float zMax = 0.0;
    for (uint corner = 0; corner < 8; ++corner)
    {
        const float3 p = float3((corner & 1u) != 0u ? boxMax.x : boxMin.x, (corner & 2u) != 0u ? boxMax.y : boxMin.y,
            (corner & 4u) != 0u ? boxMax.z : boxMin.z);
        const float4 clip = MarkCascadeClip(c, p);
        const float3 s = clip.xyz / clip.w; // 平行投影(w = 1)
        const float2 uv = float2(s.x * 0.5 + 0.5, 0.5 - s.y * 0.5);
        uvMin = min(uvMin, uv);
        uvMax = max(uvMax, uv);
        zMax = max(zMax, s.z);
    }
    if (any(uvMax < 0.0) || any(uvMin >= 1.0))
    {
        return; // このカスケードの外
    }
    const float dim = float(gShadowReceiver.receiverDim);
    const uint2 lo = uint2(clamp(floor(uvMin * dim), 0.0, dim - 1.0));
    const uint2 hi = uint2(clamp(floor(uvMax * dim), 0.0, dim - 1.0));
    const uint2 size = hi - lo + 1u;
    const uint texelCount = size.x * size.y;
    const uint value = asuint(saturate(zMax));
    DescriptorHandle<RWTexture2D<uint>> handle = (DescriptorHandle<RWTexture2D<uint>>)gShadowReceiver.receiverUavs[c];
    RWTexture2D<uint> output = handle;
    for (uint t = groupIndex; t < texelCount; t += 64u)
    {
        InterlockedMax(output[lo + uint2(t % size.x, t / size.x)], value);
    }
}
