// 履歴バッファ基盤(HistoryTexture + PerView の前フレーム行列)の検証用デバッグパス。
// r.HistoryDebug で有効化し、LDR カラーへテンポラル蓄積を適用して結果を出力(cur)へ書く。
//   mode 1 (Accumulate)           : out = lerp(scene, prev[pixel], blend)。カメラを動かすと残像が
//                                   流れる=prev が本当に「前フレームの内容」であることの証明。
//   mode 2 (ReprojectedAccumulate): depth + invViewProj でワールド復元 → prevViewProj で前フレームへ
//                                   再投影して prev をサンプル。静的シーンをカメラ旋回しても蓄積が
//                                   ジオメトリに固定される=prevViewProj/invViewProj の正しさの証明。
// 契約: cur は discard import のため、範囲内スレッドは**全分岐で必ず** output[pixel] へ書き込む
// (範囲外スレッドのみ早期 return)。
import ZnShaders.Scene.PerView;

static const uint kHistoryDebugModeAccumulate = 1;
static const uint kHistoryDebugModeReproject = 2;

// パス定数(b2)。
struct HistoryDebugPassConstants
{
    uint sceneColorIndex; // 入力 LDR カラーの SRV
    uint prevIndex;       // 履歴(前フレーム)の SRV(historyValid==0 のとき読まない)
    uint depthIndex;      // シーン深度(R32_Float, reverse-Z)の SRV(mode 2 のみ)
    uint outputUavIndex;  // 出力(cur)の UAV
    float blendFactor;    // 履歴の混合率(0.9 = 90% 履歴)
    uint mode;            // kHistoryDebugMode*
    uint historyValid;    // 0 = 履歴なし(初回/リサイズ直後)→ パススルー
    uint width;           // 出力寸法
    uint height;
    uint pad0;
    uint pad1;
    uint pad2;
};
ConstantBuffer<HistoryDebugPassConstants> gHistoryDebugConstants : register(b2);

// 静的サンプラ(s2 = linear clamp。SkyAtmosphere/DeferredLighting と同じ規約)。
SamplerState gHistoryLinearClampSampler : register(s2);

[numthreads(8, 8, 1)]
[shader("compute")]
void CsHistoryDebug(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint2 pixel = dispatchThreadId.xy;
    if (pixel.x >= gHistoryDebugConstants.width || pixel.y >= gHistoryDebugConstants.height)
    {
        return; // 範囲外スレッドのみ早期 return(範囲内は必ず末尾で書き込む)
    }

    DescriptorHandle<Texture2D<float4>> sceneHandle =
        (DescriptorHandle<Texture2D<float4>>)gHistoryDebugConstants.sceneColorIndex;
    Texture2D<float4> sceneColor = sceneHandle;
    const float4 scene = sceneColor.Load(int3(pixel, 0));

    // 既定はパススルー(historyValid==0 / 深度なし / 再投影が画面外のフォールバック)。
    float4 result = scene;

    if (gHistoryDebugConstants.historyValid != 0)
    {
        DescriptorHandle<Texture2D<float4>> prevHandle =
            (DescriptorHandle<Texture2D<float4>>)gHistoryDebugConstants.prevIndex;
        Texture2D<float4> prev = prevHandle;

        if (gHistoryDebugConstants.mode == kHistoryDebugModeAccumulate)
        {
            // 同一ピクセルの単純蓄積。カメラ移動で残像になる(=prev が前フレームである証明)。
            result = lerp(scene, prev.Load(int3(pixel, 0)), gHistoryDebugConstants.blendFactor);
        }
        else if (gHistoryDebugConstants.mode == kHistoryDebugModeReproject)
        {
            DescriptorHandle<Texture2D<float4>> depthHandle =
                (DescriptorHandle<Texture2D<float4>>)gHistoryDebugConstants.depthIndex;
            Texture2D<float4> depthTex = depthHandle;
            const float depth = depthTex.Load(int3(pixel, 0)).x;

            // reverse-Z: 深度 0 = 遠平面 = ジオメトリ無し → パススルー。
            if (depth > 0.0)
            {
                // 深度 + invViewProj でワールド座標を再構成する(DeferredLighting と同じ規約)。
                const float2 uv = (float2(pixel) + 0.5)
                    / float2(gHistoryDebugConstants.width, gHistoryDebugConstants.height);
                const float2 ndc = uv * float2(2, -2) + float2(-1, 1);
                const float4 worldH = mul(gViewParams.invViewProj, float4(ndc, depth, 1.0));
                const float3 worldPos = worldH.xyz / worldH.w;

                // 前フレームのクリップ空間へ再投影し、履歴をサンプルする。
                const float4 prevClip = mul(gViewParams.prevViewProj, float4(worldPos, 1.0));
                if (prevClip.w > 0.0)
                {
                    const float2 prevNdc = prevClip.xy / prevClip.w;
                    const float2 prevUv = prevNdc * float2(0.5, -0.5) + 0.5;
                    if (all(prevUv >= 0.0) && all(prevUv <= 1.0))
                    {
                        const float4 history = prev.SampleLevel(gHistoryLinearClampSampler, prevUv, 0);
                        result = lerp(scene, history, gHistoryDebugConstants.blendFactor);
                    }
                }
            }
        }
    }

    DescriptorHandle<RWTexture2D<float4>> outputHandle =
        (DescriptorHandle<RWTexture2D<float4>>)gHistoryDebugConstants.outputUavIndex;
    RWTexture2D<float4> output = outputHandle;
    output[pixel] = result; // 範囲内は全分岐でここへ到達する(cur=discard 契約の履行)
}
