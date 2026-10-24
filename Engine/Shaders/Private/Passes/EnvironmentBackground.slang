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
    float intensity;        // 背景の輝度スケール(= SkyLight の外部キューブ強度。IBL と一致)
    float rotationYaw;      // キューブの Y 軸回転(rad。SkyLightCapture の RotateSourceDirection と同じ式)
    float blurMip;          // 背景のぼかし(サンプルする mip。0 = 鮮明。cooked キューブの mip チェーンを使う)
    float3 pad1;            // 16B 境界合わせ(生成ミラーの sizeof 一致条件)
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
    const float3 view = CameraRayDirection(gViewParams.invViewProj, input.uv);
    const float s = sin(gEnvBackground.rotationYaw);
    const float c = cos(gEnvBackground.rotationYaw);
    const float3 dir = float3(c * view.x + s * view.z, view.y, -s * view.x + c * view.z);
    DescriptorHandle<TextureCube<float4>> cubeHandle = (DescriptorHandle<TextureCube<float4>>)gEnvBackground.equirectSrvIndex;
    TextureCube<float4> cube = cubeHandle;
    const float3 radiance = cube.SampleLevel(gEnvBackgroundLinearWrap, dir, gEnvBackground.blurMip).rgb;
    return float4(radiance * gEnvBackground.intensity, 1.0);
}

// 落ち着いたグレー2色のチェッカーボード背景。サムネイル/プレビュー用:
// 環境写真を背景に描くと被写体と輝度が競合してシルエットが立たないため、背景だけ無地パターンにする。
// IBL(SH/プリフィルタ)は SkyLight 側でキューブから焼いたものがそのまま効く=質感表現は落ちない。
[shader("pixel")]
float4 PsEnvironmentBackgroundChecker(FullscreenVsOut input) : SV_Target0
{
    const int2 pixel = int2(input.position.xy);
    DescriptorHandle<Texture2D<float4>> depthHandle = (DescriptorHandle<Texture2D<float4>>)gEnvBackground.depthTextureIndex;
    Texture2D<float4> depthTex = depthHandle;
    if (depthTex.Load(int3(pixel, 0)).x > 0.0)
    {
        discard; // ジオメトリあり(reverse-Z)
    }
    // セルは短辺の 1/16(解像度非依存)。ビューポートサイズ定数は無いので pixel/uv から復元する。
    const float2 viewportSize = input.position.xy / max(input.uv, 1e-5);
    const float cellSize = max(min(viewportSize.x, viewportSize.y) / 16.0, 1.0);
    const int2 cell = int2(input.position.xy / cellSize);
    // 固定露出 EV100 0 でダークグレー2色に写る HDR 値(低コントラスト。被写体より常に暗い)。
    const float3 light = float3(0.085, 0.085, 0.092);
    const float3 dark = float3(0.055, 0.055, 0.060);
    const float3 color = ((cell.x + cell.y) & 1) == 0 ? light : dark;
    return float4(color * gEnvBackground.intensity, 1.0);
}
