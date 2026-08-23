// 雲の時間蓄積(資料の temporal upscaling の第一段階 = フル解像度 TAA 風蓄積)。
//   CsCloudTemporalResolve : 今フレームの散乱を、再投影した履歴とブレンドして履歴(cur)へ書く。
//                            雲は深度を持たないため、マーチが出力した代表距離(km)でワールド点を
//                            復元し、PerView の prevViewProj で前フレーム UV へ再投影する。
//   Vs/PsCloudComposite    : 蓄積結果を premultiplied alpha でシーンカラーへ合成する。
// マーチのジッタは常時アニメーション(フレームごとに違う位相)なので、蓄積がステップの
// 等高線(同心円の縞)とアンダーサンプリングノイズを数フレームで消す。
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.Core.View; // カメラレイ / 前フレーム再投影
import ZnShaders.Scene.PerView;

// パス定数(b2)。resolve と composite で共有する(1 ファイル 1 つの b2 が規約)。
struct CloudTemporalPassConstants
{
    uint currentIndex;     // 今フレームの散乱(RGBA16F)の SRV
    uint distanceIndex;    // 代表距離(R16F, km)の SRV
    uint historyIndex;     // 履歴(前フレーム)の SRV(historyValid==0 のとき読まない)
    uint outputUavIndex;   // 蓄積出力(履歴 cur)の UAV
    uint resolvedIndex;    // 合成パス用: 蓄積結果の SRV
    uint historyValid;     // 0 = 履歴なし(初回/リサイズ)→ パススルー
    float blendFactor;     // 履歴の混合率(0.9 = 90% 履歴)
    uint width;
    uint height;
    float kmPerWorldUnit;  // 距離(km)→ワールド単位の変換(1 unit = 1m なら 0.001)
    uint pad0;
    uint pad1;
};
ConstantBuffer<CloudTemporalPassConstants> gCloudTemporalConstants : register(b2);

// 静的サンプラ(s2 = linear clamp)。履歴の再投影サンプルに使う。
SamplerState gCloudHistoryLinearClampSampler : register(s2);

[numthreads(8, 8, 1)]
[shader("compute")]
void CsCloudTemporalResolve(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint2 pixel = dispatchThreadId.xy;
    if (pixel.x >= gCloudTemporalConstants.width || pixel.y >= gCloudTemporalConstants.height)
    {
        return; // 範囲外のみ早期 return(範囲内は必ず末尾で書く=履歴 cur は discard import)
    }

    DescriptorHandle<Texture2D<float4>> currentHandle =
        (DescriptorHandle<Texture2D<float4>>)gCloudTemporalConstants.currentIndex;
    Texture2D<float4> current = currentHandle;
    float4 resolved = current.Load(int3(pixel, 0));

    if (gCloudTemporalConstants.historyValid != 0)
    {
        // ワールド点の復元: ピクセルの視線方向 × マーチの代表距離。prevViewProj(unjittered 規約)へ
        // 再投影するので、レイも unjittered 行列で作る(ジッタ入りと混ぜると再投影誤差が毎フレーム振動)。
        const float2 uv = (float2(pixel) + 0.5)
            / float2(gCloudTemporalConstants.width, gCloudTemporalConstants.height);
        const float3 dirW = CameraRayDirection(gViewParams.invViewProjUnjittered, uv);

        DescriptorHandle<Texture2D<float4>> distanceHandle =
            (DescriptorHandle<Texture2D<float4>>)gCloudTemporalConstants.distanceIndex;
        Texture2D<float4> distanceTex = distanceHandle;
        const float distKm = distanceTex.Load(int3(pixel, 0)).x;
        const float distWorld = distKm / max(gCloudTemporalConstants.kmPerWorldUnit, 0.0000001);
        const float3 worldPos = gViewParams.cameraWorldPos + dirW * distWorld;

        // 前フレームへ再投影して履歴をサンプルする。画面外(disocclusion)は今フレームのみ。
        bool valid;
        const float2 prevUv = UvFromWorldPosition(gViewParams.prevViewProj, worldPos, valid);
        if (valid && all(prevUv >= 0.0) && all(prevUv <= 1.0))
        {
            DescriptorHandle<Texture2D<float4>> historyHandle =
                (DescriptorHandle<Texture2D<float4>>)gCloudTemporalConstants.historyIndex;
            Texture2D<float4> history = historyHandle;
            const float4 hist = history.SampleLevel(gCloudHistoryLinearClampSampler, prevUv, 0.0);

            // ---- ゴースト抑制: 近傍 min/max クランプ(履歴を今フレームの 3x3 値域へ収める)。 ----
            // 旧方式(alpha 差の binary 棄却)は、水平線すれすれの雲でマーチ 1 ステップが画面上の
            // 大きな帯になり、ジッタで帯全体が毎フレーム移動する領域で「差が常に大きい → 棄却 →
            // 蓄積無効 → 生の帯が走り続ける」となり破綻した(履歴/現在を平均同士で比べても同じ)。
            // クランプ方式は、ノイズ/帯で近傍の値域が広い場所ほど履歴がそのまま通る = 平滑が最大限
            // 効いて値域の平均へ収束する。一方、本当のシルエット変化では値域ごと新しい値へ移るので
            // 履歴が 1 フレームで収まる = ゴーストも防げる(値域が狭い安定領域では履歴とほぼ一致
            // するためクランプは実質バインドしない)。
            float4 minC = float4(1e9, 1e9, 1e9, 1e9);
            float4 maxC = float4(-1e9, -1e9, -1e9, -1e9);
            const int2 maxPixel = int2(int(gCloudTemporalConstants.width) - 1, int(gCloudTemporalConstants.height) - 1);
            [unroll] for (int dy = -1; dy <= 1; ++dy)
            {
                [unroll] for (int dx = -1; dx <= 1; ++dx)
                {
                    const int2 np = clamp(int2(pixel) + int2(dx, dy), int2(0, 0), maxPixel);
                    const float4 cur = current.Load(int3(np, 0));
                    minC = min(minC, cur);
                    maxC = max(maxC, cur);
                }
            }
            const float4 histClamped = clamp(hist, minC, maxC);
            resolved = lerp(resolved, histClamped, gCloudTemporalConstants.blendFactor);
        }
    }

    DescriptorHandle<RWTexture2D<float4>> outputHandle =
        (DescriptorHandle<RWTexture2D<float4>>)gCloudTemporalConstants.outputUavIndex;
    RWTexture2D<float4> output = outputHandle;
    output[pixel] = resolved; // 範囲内は全分岐でここへ到達する(discard 契約の履行)
}

[shader("vertex")]
FullscreenVsOut VsCloudComposite(uint id : SV_VertexID)
{
    return MakeFullscreenTriangleVertex(id);
}

[shader("pixel")]
float4 PsCloudComposite(FullscreenVsOut input) : SV_Target0
{
    DescriptorHandle<Texture2D<float4>> resolvedHandle =
        (DescriptorHandle<Texture2D<float4>>)gCloudTemporalConstants.resolvedIndex;
    Texture2D<float4> resolved = resolvedHandle;
    // premultiplied alpha のまま返す(SrcBlend=One, DestBlend=InvSrcAlpha は PSO 側)。
    return resolved.Load(int3(int2(input.position.xy), 0));
}
