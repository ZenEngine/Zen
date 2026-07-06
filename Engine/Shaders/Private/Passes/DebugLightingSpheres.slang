// ライティング参照スフィア(デバッグ)。カメラ前に Diffuse / Specular の球を並べ、IBL の応答を
// 可視化する(r.DebugLightingSpheres で切り替え)。球は 1 個ずつ描画し、HDR シーンカラーへ上書き合成する
// (HUD 用途なのでシーン深度テストはせず常に手前)。球の外側ピクセルは discard。
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.Scene.PerView;

// パス定数(b2)。C++ は生成ミラー(.g.h の gDebugLightingSpheresCB)を充填し SetPassConstants で供給する。
// 球 1 個ぶんの記述(位置・シェーディング種別)。C++ が球ごとに UploadPassConstants + Draw する。
struct DebugLightingSpheresPassConstants
{
    uint irradianceShIndex;   // Diffuse: SH9 放射照度(float4×9 raw バッファ。cosine 畳み込み+1/π 込み)
    uint prefilteredEnvIndex; // Specular: GGX プリフィルタ済みキューブ(TextureCube、ミップ=roughness)
    uint envBrdfLutIndex;     // Specular: split-sum 第 2 項 LUT(RG16F、UV=(NoV, roughness))
    uint prefilteredMipCount;

    uint mode;                // 0 = Diffuse, 1 = Specular
    float roughness;          // Specular の mip 選択 + LUT
    float metallic;           // f0 の金属度(0 = 誘電体 f0=0.04, 1 = 金属 f0=baseColor)
    uint pad0;                // 16B 境界合わせ(C++ ミラーの sizeof 一致条件)

    float4 sphereCenterRadius; // xyz = 中心(ワールド)、w = 半径
};
ConstantBuffer<DebugLightingSpheresPassConstants> gDebugLightingSpheres : register(b2);

// GlobalRootSignature の静的サンプラ s2 = LinearClamp(プリフィルタ済みキューブ / EnvBRDF LUT 用)。
SamplerState gIblLinearClampSampler : register(s2);

// DeferredLighting.slang と同一基底の SH9 放射照度評価(係数に cosine 畳み込みと 1/π を焼き込み済み)。
float3 EvaluateIrradianceSh(uint bufferIndex, float3 n)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)bufferIndex;
    ByteAddressBuffer sh = handle;

    float y[9];
    y[0] = 0.282095;
    y[1] = 0.488603 * n.y;
    y[2] = 0.488603 * n.z;
    y[3] = 0.488603 * n.x;
    y[4] = 1.092548 * n.x * n.y;
    y[5] = 1.092548 * n.y * n.z;
    y[6] = 0.315392 * (3.0 * n.z * n.z - 1.0);
    y[7] = 1.092548 * n.x * n.z;
    y[8] = 0.546274 * (n.x * n.x - n.y * n.y);

    float3 irradiance = 0.0;
    for (uint i = 0; i < 9; ++i)
    {
        irradiance += asfloat(sh.Load4(i * 16).xyz) * y[i];
    }
    return max(irradiance, 0.0); // L2 近似のリンギングで負になり得る
}

[shader("vertex")]
FullscreenVsOut VsDebugLightingSpheres(uint id : SV_VertexID)
{
    return MakeFullscreenTriangleVertex(id);
}

[shader("pixel")]
float4 PsDebugLightingSpheres(FullscreenVsOut input) : SV_Target0
{
    // カメラレイ復元(Grid.slang と同じ: reverse-Z の近平面 depth=1 を逆投影して NaN を回避)。
    const float2 ndc = input.uv * float2(2, -2) + float2(-1, 1);
    const float4 nearH = mul(gViewParams.invViewProj, float4(ndc, 1.0, 1.0));
    const float3 nearWorld = nearH.xyz / nearH.w;
    const float3 camPos = gViewParams.cameraWorldPos;
    const float3 rayDir = normalize(nearWorld - camPos);

    // レイと球の交差(手前側の解)。
    const float3 center = gDebugLightingSpheres.sphereCenterRadius.xyz;
    const float radius = gDebugLightingSpheres.sphereCenterRadius.w;
    const float3 oc = camPos - center;
    const float b = dot(oc, rayDir);
    const float c = dot(oc, oc) - radius * radius;
    const float disc = b * b - c;
    if (disc < 0.0)
    {
        discard; // 球に当たらない
    }
    const float t = -b - sqrt(disc);
    if (t <= 0.0)
    {
        discard; // 球の内側 or 背後
    }
    const float3 hit = camPos + rayDir * t;

    const float3 N = normalize(hit - center);
    const float3 V = -rayDir;
    const float nDotV = max(dot(N, V), 1e-4);

    float3 color;
    if (gDebugLightingSpheres.mode == 0)
    {
        // Diffuse: 中性グレー(0.5)× SH9 放射照度。低周波なので凹凸は出ず、環境光の色/明るさを見る用。
        const float3 albedo = float3(0.5, 0.5, 0.5);
        const float3 diffuseColor = albedo * (1.0 - gDebugLightingSpheres.metallic);
        color = diffuseColor * EvaluateIrradianceSh(gDebugLightingSpheres.irradianceShIndex, N);
    }
    else
    {
        // Specular: プリフィルタ済み env(mip=roughness)× EnvBRDF(split-sum)。反射で法線・粗さの応答を見る用。
        const float3 r = reflect(rayDir, N);
        const float mip = gDebugLightingSpheres.roughness * float(gDebugLightingSpheres.prefilteredMipCount - 1);
        DescriptorHandle<TextureCube<float4>> envHandle = (DescriptorHandle<TextureCube<float4>>)gDebugLightingSpheres.prefilteredEnvIndex;
        TextureCube<float4> prefilteredEnv = envHandle;
        DescriptorHandle<Texture2D<float2>> lutHandle = (DescriptorHandle<Texture2D<float2>>)gDebugLightingSpheres.envBrdfLutIndex;
        Texture2D<float2> envBrdfLut = lutHandle;

        const float3 prefiltered = prefilteredEnv.SampleLevel(gIblLinearClampSampler, r, mip).rgb;
        const float3 baseColor = float3(1.0, 1.0, 1.0); // 参照球は白ベース
        const float3 f0 = lerp(float3(0.04, 0.04, 0.04), baseColor, gDebugLightingSpheres.metallic);
        const float2 envBrdf = envBrdfLut.SampleLevel(gIblLinearClampSampler, float2(nDotV, gDebugLightingSpheres.roughness), 0);
        color = prefiltered * (f0 * envBrdf.x + envBrdf.y);
    }
    return float4(color, 1.0);
}
