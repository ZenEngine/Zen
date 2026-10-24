// アップスケーラ SDK(XeSS/FSR 等)向けの**密な**モーションベクタ(compute)。
// エンジンの velocity(RG16F・UV 空間・cur - prev・動的メッシュのみ、静的画素は 0)を、SDK の規約
// 「全画素・内部解像度ピクセル単位・現在 → 前フレームの向き(prev = cur + mv)」へ変換する:
//  - velocity ≠ 0 の画素: mv = -velocity * size(UV 差分 → ピクセル、向きを反転)
//  - velocity = 0 の画素: depth + prevViewProj のカメラ再投影で prevUv を求め mv = (prevUv - uv) * size
//    (TAA resolve の静的経路と同じ式。空(depth==0)は無限遠として視線方向だけ再投影)
// 出力は RG16F(内部解像度)。SDK 側で closest-depth dilation されるのでここでは膨張しない(低解像度 MV 規約)。
import ZnShaders.Scene.PerView;
import ZnShaders.Core.View;

struct UpscalerVelocityConstants
{
    uint velocityIndex;  // エンジン velocity(RG16F、UV 空間)の SRV
    uint depthIndex;     // シーン深度(reverse-Z)の SRV
    uint outputUavIndex; // 出力(RG16F、ピクセル単位)の UAV
    uint width;

    uint height;
    uint pad0;
    uint pad1;
    uint pad2;
};
ConstantBuffer<UpscalerVelocityConstants> gUpscalerVelocity : register(b2);

[numthreads(8, 8, 1)]
[shader("compute")]
void CsUpscalerVelocity(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    if (dispatchThreadId.x >= gUpscalerVelocity.width || dispatchThreadId.y >= gUpscalerVelocity.height)
    {
        return;
    }
    const int2 pixel = int2(dispatchThreadId.xy);
    const float2 size = float2(gUpscalerVelocity.width, gUpscalerVelocity.height);
    const float2 uv = (float2(pixel) + 0.5) / size;

    DescriptorHandle<Texture2D<float2>> velocityHandle = (DescriptorHandle<Texture2D<float2>>)gUpscalerVelocity.velocityIndex;
    Texture2D<float2> velocityTex = velocityHandle;
    DescriptorHandle<Texture2D<float4>> depthHandle = (DescriptorHandle<Texture2D<float4>>)gUpscalerVelocity.depthIndex;
    Texture2D<float4> depthTex = depthHandle;
    DescriptorHandle<RWTexture2D<float2>> outHandle = (DescriptorHandle<RWTexture2D<float2>>)gUpscalerVelocity.outputUavIndex;
    RWTexture2D<float2> output = outHandle;

    const float2 velocity = velocityTex.Load(int3(pixel, 0));
    float2 prevUv = uv;
    if (any(velocity != 0.0))
    {
        prevUv = uv - velocity; // エンジン規約: prevUv = uv - velocity
    }
    else
    {
        const float depth = depthTex.Load(int3(pixel, 0)).x;
        if (depth > 0.0)
        {
            // 復元・再投影とも unjittered 行列の組で行う(velocity 経路と同じ規約)。
            const float3 worldPos = WorldPositionFromUv(gViewParams.invViewProjUnjittered, uv, depth);
            bool valid;
            const float2 reproj = UvFromWorldPosition(gViewParams.prevViewProj, worldPos, valid);
            if (valid)
            {
                prevUv = reproj;
            }
        }
        else
        {
            // 空/雲(depth==0)は無限遠: 視線方向だけを前フレーム行列で再投影する(w=0 で平行移動が消える)。
            const float3 dirW = CameraRayDirection(gViewParams.invViewProjUnjittered, uv);
            const float4 prevClip = mul(gViewParams.prevViewProj, float4(dirW, 0.0));
            if (prevClip.w > 0.0)
            {
                prevUv = NdcToUv(prevClip.xy / prevClip.w);
            }
        }
    }
    // SDK 規約: 現在 → 前フレーム(prev = cur + mv)、ピクセル単位(x 右・y 下 = テクスチャ空間)。
    output[pixel] = (prevUv - uv) * size;
}
