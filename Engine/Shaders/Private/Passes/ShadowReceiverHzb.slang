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
// - 制限: 深度バッファに無い受光面(フォワード半透明)への影は落とせない(モード選択の注意点)。

struct ShadowReceiverConstants
{
    // CPU フィット: cascadeViewProj × invMainViewProj(メイン NDC+depth → カスケード clip)。
    // GPU フィット SDSM(cascadeFitSrv 有効): [0] = invMainViewProj だけ(カスケード行列はフィットバッファ)。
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
    // C++ ミラー(Matrix44f = alignas16)と sizeof を一致させる 16B 境界パディング。
    uint pad1;
    uint pad2;
};
ConstantBuffer<ShadowReceiverConstants> gShadowReceiver : register(b2);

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
    for (uint c = 0; c < gShadowReceiver.cascadeCount; ++c)
    {
        float4 clip;
        if (fitMode)
        {
            ByteAddressBuffer fit = (DescriptorHandle<ByteAddressBuffer>)gShadowReceiver.cascadeFitSrv;
            const uint base = c * 256; // ShadowCascadeFit.slang の kCascadeBlockBytes
            clip = asfloat(fit.Load4(base + 0)) * positionWorld.x + asfloat(fit.Load4(base + 16)) * positionWorld.y
                + asfloat(fit.Load4(base + 32)) * positionWorld.z + asfloat(fit.Load4(base + 48));
        }
        else
        {
            clip = mul(gShadowReceiver.reprojMatrix[c], ndcPos);
        }
        if (clip.w <= 0.0)
        {
            continue; // メイン射影の同次除算前係数が合成されている(透視メインビューでは w = 元の視深度)
        }
        const float3 s = clip.xyz / clip.w;
        const float2 shadowUv = float2(s.x * 0.5 + 0.5, 0.5 - s.y * 0.5);
        if (any(shadowUv < 0.0) || any(shadowUv >= 1.0))
        {
            continue; // このカスケードの外
        }
        const uint2 texel = min(uint2(shadowUv * gShadowReceiver.receiverDim),
            gShadowReceiver.receiverDim - 1);
        DescriptorHandle<RWTexture2D<uint>> handle =
            (DescriptorHandle<RWTexture2D<uint>>)gShadowReceiver.receiverUavs[c];
        RWTexture2D<uint> output = handle;
        InterlockedMax(output[texel], asuint(saturate(s.z))); // 標準 Z: 非負 float は asuint が単調
    }
}

// uint(ビットパターン)→ float 変換(SPD ソースは float SRV 前提)。dispatch z = カスケード。
[numthreads(8, 8, 1)]
[shader("compute")]
void CsReceiverConvert(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= gShadowReceiver.receiverDim || tid.y >= gShadowReceiver.receiverDim)
    {
        return;
    }
    DescriptorHandle<RWTexture2D<uint>> srcHandle =
        (DescriptorHandle<RWTexture2D<uint>>)gShadowReceiver.receiverUavs[tid.z];
    RWTexture2D<uint> source = srcHandle;
    DescriptorHandle<RWTexture2D<float>> dstHandle =
        (DescriptorHandle<RWTexture2D<float>>)gShadowReceiver.receiverFloatUavs[tid.z];
    RWTexture2D<float> output = dstHandle;
    output[tid.xy] = asfloat(source[tid.xy]);
}
