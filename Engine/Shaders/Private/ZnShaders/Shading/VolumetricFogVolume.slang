// Volumetric Fog の積分済みボリューム(froxel)の読み方の正典(Docs/Design/VolumetricFog.md)。
// 書き手 = Passes/VolumetricFog.slang CsFogIntegrate。読み手 = 不透明の合成(PsFogComposite)・水(WaterMaterial)・
// デバッグ表示(DebugView)。読み手はすべてこのモジュールを通す(写像を各所で書き直さない)。
//
// 写像: 視線距離 viewZ ∈ [fogNear, fogFar] ↔ 境界座標 b ∈ [0, N](指数分布。N = スライス数 = ボリュームの奥行き)。
// integrated[s] = 「境界 s+1(スライス s の終端)まで」の累積(rgb = in-scatter、a = 透過率)。テクセル s の中心
// (s + 0.5) / N は境界 s+1 に当たるので、境界 b を読む位置は (b − 0.5) / N。境界 0〜1 の間はスライス 0 の途中 =
// 霧なし(0, 1)と integrated[0] の線形補間。
module "ZnShaders.Shading.VolumetricFogVolume";

/** スライス 0 の視線距離(C++ VolumetricFogPass::kFogNearMeters と一致)。 */
public static const float kFogNearMeters = 0.5;

/** 視線距離 → 境界座標 b ∈ [0, sliceCount]。 */
public float FogViewZToBoundary(float viewZ, float fogFar, uint sliceCount)
{
    const float b = float(sliceCount) * log(max(viewZ, kFogNearMeters) / kFogNearMeters) / log(fogFar / kFogNearMeters);
    return clamp(b, 0.0, float(sliceCount));
}

/** 境界座標 b までの霧(rgb = in-scatter、a = 透過率)。 */
public float4 SampleIntegratedFogAtBoundary(Texture3D<float4> volume, SamplerState linearClamp, float2 uv, float boundary,
    uint sliceCount)
{
    const float w = (max(boundary, 1.0) - 0.5) / float(sliceCount);
    const float4 fog = volume.SampleLevel(linearClamp, float3(uv, w), 0.0);
    return boundary < 1.0 ? lerp(float4(0.0, 0.0, 0.0, 1.0), fog, boundary) : fog;
}

/** 視線距離 viewZ までの霧。スライス数はボリュームの奥行きから引く。 */
public float4 SampleIntegratedFog(Texture3D<float4> volume, SamplerState linearClamp, float2 uv, float viewZ, float fogFar)
{
    uint width;
    uint height;
    uint depth;
    volume.GetDimensions(width, height, depth);
    return SampleIntegratedFogAtBoundary(volume, linearClamp, uv, FogViewZToBoundary(viewZ, fogFar, depth), depth);
}
