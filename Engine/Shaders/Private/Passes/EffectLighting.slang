// エフェクトの粒ごとのライティング(Docs/Design/EffectSystem.md §3-2。Renderer.Lighting = PerParticle)。
// Evaluate の後に alive の粒ごとに 1 スレッドで、粒の中心の拡散の放射照度(太陽 CSM + 雲影 / スカイ SH / ローカルライト)を
// 計算し、表示属性 LitColor = Color.rgb × 放射照度(a はそのまま)に書く。描画は LitColor をシーンの放射輝度としてそのまま使う
// (画素ごとの照明と違い、重なりの多い煙でも粒数分のコストで済む。Frostbite の per-particle lighting と同じ考え)。
// 法線はカメラ向き(粒に向きは無い。wrap 付き Lambert で太陽の方向感だけ少し出す)。
import ZnShaders.Shading.ForwardLighting;
import ZnShaders.Scene.ZenMaterial; // gLinearClamp(s2)

struct EffectLightingConstants
{
    LightingPassConstants lighting; // 遅延 / 半透明パスと同じ照明資源

    float4x4 viewProj;
    float3 cameraWorldPos;
    uint displayBuffer;   // 表示 SoA(RW)
    uint listBuffer;      // alive の数(ヘッダの語 parity)
    uint parity;          // Finalize 後の alive 列(0/1)
    uint positionOffset;  // 表示属性 Position の先頭
    uint colorOffset;     // 表示属性 Color の先頭
    uint litColorOffset;  // 表示属性 LitColor の先頭(書き先)
    uint width;           // レンダー解像度(カスケード選択・クラスタ索引のスクリーン位置)
    uint height;
    uint pad0;
};

ConstantBuffer<EffectLightingConstants> gEffectLighting : register(b2);

[numthreads(64, 1, 1)]
[shader("compute")]
void CsEffectLightParticles(uint3 id : SV_DispatchThreadID)
{
    ByteAddressBuffer lists = (DescriptorHandle<ByteAddressBuffer>)gEffectLighting.listBuffer;
    const uint alive = lists.Load(gEffectLighting.parity * 4u);
    const uint i = id.x;
    if (i >= alive)
    {
        return;
    }
    RWByteAddressBuffer display = (DescriptorHandle<RWByteAddressBuffer>)gEffectLighting.displayBuffer;
    const float3 worldPos = asfloat(display.Load3(gEffectLighting.positionOffset + i * 12u));
    const float4 color = asfloat(display.Load4(gEffectLighting.colorOffset + i * 16u));

    // スクリーン位置(カスケードの選択・クラスタ索引)。画面外の粒はクラスタを引かず全灯を回す。
    const float4 clip = mul(gEffectLighting.viewProj, float4(worldPos, 1.0));
    const bool inFront = clip.w > 1e-4;
    const float2 ndc = inFront ? clip.xy / clip.w : float2(2.0, 2.0);
    const float2 pixel = float2((ndc.x * 0.5 + 0.5) * float(gEffectLighting.width), (0.5 - ndc.y * 0.5) * float(gEffectLighting.height));
    const bool onScreen = inFront && all(abs(ndc) <= 1.0);
    const float deviceDepth = inFront ? clip.z / clip.w : 0.0;

    const float3 toCamera = gEffectLighting.cameraWorldPos - worldPos;
    const float distance = length(toCamera);
    const float3 N = distance > 1e-6 ? toCamera / distance : float3(0.0, 1.0, 0.0);
    const float3 irradiance = ForwardDiffuseIrradiance(gEffectLighting.lighting, gLinearClamp, worldPos, N,
        deviceDepth, clamp(pixel, float2(0.0, 0.0), float2(float(gEffectLighting.width) - 1.0, float(gEffectLighting.height) - 1.0)), onScreen);
    display.Store4(gEffectLighting.litColorOffset + i * 16u, asuint(float4(color.rgb * irradiance, color.a)));
}
