// HDR 環境マップ(cooked TextureCube)の背景パス。ジオメトリの無い画素(reverse-Z 深度 = 0)だけを
// 視線方向でキューブから直接サンプルし、HDR シーンカラー段へ書く。IBL(SkyLightFeature の
// CaptureFromCube)とソースを共有する=映り込みと背景が一致する。アセットプレビューが最初の乗り手。
import ZnShaders.Scene.PerView;
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.Core.View;

// 経度は wrap が正しい(SkyLightCapture と同じ s3 静的サンプラ)。
SamplerState gEnvBackgroundLinearWrap : register(s3);

// パス定数(b2)。C++ は生成ミラー(.g.h の gEnvBackgroundConstantsCB)を充填する。
struct EnvironmentBackgroundPassConstants
{
    uint equirectSrvIndex;  // キューブ SRV(欄名は歴史的。SRV 状態で安定な永続 TextureCube)
    uint depthTextureIndex; // シーン深度(D32_Float, reverse-Z)の SRV
    float intensity;        // 背景の輝度スケール
    float pad0;             // 16B 境界合わせ(生成ミラーの sizeof 一致条件)
};
ConstantBuffer<EnvironmentBackgroundPassConstants> gEnvBackground : register(b2);

[shader("vertex")]
FullscreenVsOut VsEnvironmentBackground(uint id : SV_VertexID)
{
    return MakeFullscreenTriangleVertex(id);
}


// cooked TextureCube を視線方向で直接サンプルする(IBL の CaptureFromCube とソース共有)。
[shader("pixel")]
float4 PsEnvironmentBackgroundCube(FullscreenVsOut input) : SV_Target0
{
    const int2 pixel = int2(input.position.xy);
    DescriptorHandle<Texture2D<float4>> depthHandle = (DescriptorHandle<Texture2D<float4>>)gEnvBackground.depthTextureIndex;
    Texture2D<float4> depthTex = depthHandle;
    if (depthTex.Load(int3(pixel, 0)).x > 0.0)
    {
        discard; // ジオメトリあり(reverse-Z: 0 より大きい = 手前に何か描かれている)
    }
    const float3 dir = CameraRayDirection(gViewParams.invViewProj, gViewParams.cameraWorldPos, input.uv);
    DescriptorHandle<TextureCube<float4>> cubeHandle = (DescriptorHandle<TextureCube<float4>>)gEnvBackground.equirectSrvIndex;
    TextureCube<float4> cube = cubeHandle;
    const float3 radiance = cube.SampleLevel(gEnvBackgroundLinearWrap, dir, 0).rgb;
    return float4(radiance * gEnvBackground.intensity, 1.0);
}

// ニュートラルな暗い縦グラデーション背景(スタジオのバックドロップ相当)。サムネイル/プレビュー用:
// 環境写真を背景に描くと被写体と輝度が競合してシルエットが立たないため、背景だけ無地にする。
// IBL(SH/プリフィルタ)は SkyLight 側でキューブから焼いたものがそのまま効く=質感表現は落ちない。
[shader("pixel")]
float4 PsEnvironmentBackgroundGradient(FullscreenVsOut input) : SV_Target0
{
    const int2 pixel = int2(input.position.xy);
    DescriptorHandle<Texture2D<float4>> depthHandle = (DescriptorHandle<Texture2D<float4>>)gEnvBackground.depthTextureIndex;
    Texture2D<float4> depthTex = depthHandle;
    if (depthTex.Load(int3(pixel, 0)).x > 0.0)
    {
        discard; // ジオメトリあり(reverse-Z)
    }
    // 上が明るく下へ沈む(固定露出 EV100 0 でダークグレーに写る HDR 値。被写体より常に暗い)。
    const float3 top = float3(0.10, 0.10, 0.11);
    const float3 bottom = float3(0.015, 0.015, 0.018);
    const float3 color = lerp(top, bottom, saturate(input.uv.y));
    return float4(color * gEnvBackground.intensity, 1.0);
}
