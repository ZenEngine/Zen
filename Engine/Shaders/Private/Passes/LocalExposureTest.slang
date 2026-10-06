// テスト専用: ローカル露出の適用の式(ZnShaders.PostProcess.LocalExposure の LocalExposureEvaluate = Tonemap が呼ぶもの)を、
// 画像の各画素について評価して結果を raw バッファへ書く。RendererTests の LocalExposureApplyTest が CPU 実装と比べる。
//   出力(1 画素 16B): { deltaEV, base, relative, valid(0 / 1) + 2 × clamped }

import ZnShaders.Core.Color;
import ZnShaders.PostProcess.LocalExposure;

struct LocalExposureTestConstants
{
    uint colorSrv;      // 評価する画像(出力解像度。グリッドを作った画像と寸法が違ってよい)
    uint resultUav;     // 結果(raw。width × height × 16B)
    uint width;
    uint height;

    float exposure;     // 表示に掛ける全体露出
    uint pad0;
    uint pad1;
    uint pad2;

    LocalExposureApplyParams apply;
};
ConstantBuffer<LocalExposureTestConstants> gLocalExposureTest : register(b2);

[numthreads(8, 8, 1)]
[shader("compute")]
void CsLocalExposureTestEvaluate(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    if (dispatchThreadId.x >= gLocalExposureTest.width || dispatchThreadId.y >= gLocalExposureTest.height)
    {
        return;
    }
    Texture2D<float4> color = (DescriptorHandle<Texture2D<float4>>)gLocalExposureTest.colorSrv;
    RWByteAddressBuffer result = (DescriptorHandle<RWByteAddressBuffer>)gLocalExposureTest.resultUav;
    const float2 uv = (float2(dispatchThreadId.xy) + 0.5) / float2(gLocalExposureTest.width, gLocalExposureTest.height);
    const float luminance = Luminance(color.Load(int3(dispatchThreadId.xy, 0)).rgb);
    const LocalExposureEvaluation evaluation = LocalExposureEvaluate(gLocalExposureTest.apply, uv, luminance, gLocalExposureTest.exposure);
    const float flags = (evaluation.valid ? 1.0 : 0.0) + (evaluation.clamped ? 2.0 : 0.0);
    const uint offset = (dispatchThreadId.y * gLocalExposureTest.width + dispatchThreadId.x) * 16;
    result.Store4(offset, asuint(float4(evaluation.deltaEV, evaluation.base, evaluation.relative, flags)));
}
