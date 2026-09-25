module "ZnShaders.Effects.EffectSprite";

// エフェクトのスプライト描画の共通部(Docs/Design/EffectSystem.md §3-2)。b0 の push 定数・頂点展開・
// VS→PS の署名・ソフトフェードと露出の補助をここに置き、次の 2 つの PS が共有する:
//   - 組み込みの丸いスプライト(Passes/EffectSprite.slang の PsEffectSprite。Look に Material が無いとき)
//   - マテリアルの粒用 PS(ZnShaders.Effects.EffectParticleMaterial の EffectParticleMaterialPixelStage<M>。
//     マテリアル cook が Translucent / Additive ごとに焼く PsMaterialParticle)
// VS は 1 本(Passes/EffectSprite.slang の VsEffectSprite)で、どちらの PS ともこの署名でつながる。
import ZnShaders.Scene.PerView;
import ZnShaders.PostProcess.ExposureState; // ResolveExposure(Tonemap と同じ露出解決)
import ZnShaders.Scene.TranslucentPassConstants; // ソフトフェードのシーン深度(b2)
import ZnShaders.Core.View;

public static const uint EFFECT_NO_OFFSET = 0xFFFFFFFFu;

// push 定数(b0)。C++ 側は生成ミラー(Passes/EffectSprite.VsEffectSprite.g.h)。
public cbuffer EffectSpritePushConstants : register(b0)
{
    public uint gDisplayBuffer;   // 表示 SoA(RWByteAddressBuffer を SRV として読む)の bindless index
    public uint gPositionOffset;  // float3
    public uint gColorOffset;     // float4
    public uint gSizeOffset;      // float2
    public uint gRotationOffset;  // float(無ければ EFFECT_NO_OFFSET)
    public uint gVelocityOffset;  // float3(速度方向に伸ばすときだけ)
    public uint gFacing;          // 0 = カメラ正対 / 1 = 速度方向
    public float gVelocityStretch; // 速度方向の伸び(秒。長さ += 速さ × これ)
    public uint gExposureState;    // 自動露出の状態バッファ SRV(0xFFFFFFFF = 無効)
    public float gManualExposure;  // 自動露出が無効/Manual のときの線形露出
    public float gSoftFadeDistance; // ソフトフェードの距離(m)。粒と背後の不透明面の奥行き差がこれ以下で薄くする。0 = しない
    // ---- マテリアル(Look.Material があるとき。組み込みスプライトでは未使用)----
    public uint gMaterialBufferIndex; // 共有マテリアルパラメータバッファ(raw SRV)
    public uint gMaterialParamOffset; // このマテリアルのパラメータブロック先頭(bytes)
    public float gTimeSeconds;        // 経過時間 秒(SurfaceContext.time = Time ノード)
    // ---- SubUV フリップブック(Look.SubUV。1×1 = しない)----
    public uint gSubUVOffset;  // float(表示属性 SubUVIndex。無ければ EFFECT_NO_OFFSET = 0 コマ目)
    public uint gSubUVColumns;
    public uint gSubUVRows;
};

// VS → PS の署名。マテリアル用の欄(MeshVsOut と同じ意味: uv0 / positionWS / normalWS / tangentWS)と、
// 組み込みスプライト用の欄(角の座標 corner)を両方持つ。
public struct EffectParticleVsOut
{
    public float4 position : SV_Position;
    public float3 normalWS : NORMAL0;    // 板の表(カメラ側)
    public float2 uv0 : TEXCOORD0;       // 0..1(左上原点)。SubUV のときはそのコマの矩形へ写した値
    public float3 positionWS : TEXCOORD1;
    public float4 tangentWS : TEXCOORD2; // 板の右方向(w = +1)
    public float4 color : COLOR0;        // 粒の色(表示基準)
    public float2 corner : TEXCOORD3;    // -1..1(組み込みスプライトの丸い形)
    public float viewDepth : TEXCOORD4;  // 粒の奥行き(clip w = view 空間の前方距離)
};

float3 LoadFloat3(ByteAddressBuffer b, uint base, uint i) { return asfloat(b.Load3(base + i * 12u)); }

/** 粒 instanceId の板の頂点 vertexId(0..5)。 */
public EffectParticleVsOut EffectSpriteVertex(uint vertexId, uint instanceId)
{
    ByteAddressBuffer display = (DescriptorHandle<ByteAddressBuffer>)gDisplayBuffer;
    const float3 center = LoadFloat3(display, gPositionOffset, instanceId);
    const float4 color = asfloat(display.Load4(gColorOffset + instanceId * 16u));
    const float2 size = asfloat(display.Load2(gSizeOffset + instanceId * 8u));
    const float rotation = gRotationOffset != EFFECT_NO_OFFSET ? asfloat(display.Load(gRotationOffset + instanceId * 4u)) : 0.0;

    // 2 三角形の角(-1..1)。
    static const float2 kCorners[6] = { float2(-1, -1), float2(1, -1), float2(1, 1), float2(-1, -1), float2(1, 1), float2(-1, 1) };
    const float2 corner = kCorners[vertexId % 6u];

    const float3 toCamera = gViewParams.cameraWorldPos - center;
    const float distance = length(toCamera);
    const float3 forward = distance > 1e-6 ? toCamera / distance : float3(0.0, 0.0, 1.0);

    float3 right;
    float3 up;
    float2 halfSize = 0.5 * size;
    if (gFacing == 1u && gVelocityOffset != EFFECT_NO_OFFSET)
    {
        // 速度方向に伸ばす(火花)。軸 = 速度、幅方向 = 軸とカメラ方向に直交。
        const float3 velocity = LoadFloat3(display, gVelocityOffset, instanceId);
        const float speed = length(velocity);
        const float3 axis = speed > 1e-5 ? velocity / speed : float3(0.0, 1.0, 0.0);
        const float3 side = cross(axis, forward);
        const float sideLength = length(side);
        right = sideLength > 1e-5 ? side / sideLength : float3(1.0, 0.0, 0.0);
        up = axis;
        halfSize.y += 0.5 * speed * gVelocityStretch;
    }
    else
    {
        const float3 worldUp = abs(forward.y) < 0.999 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
        right = normalize(cross(worldUp, forward));
        up = cross(forward, right);
        const float s = sin(rotation);
        const float c = cos(rotation);
        const float3 r = right * c + up * s;
        up = up * c - right * s;
        right = r;
    }

    // UV(左上原点)。SubUV はコマ番号の小数を切り捨てたコマの矩形へ写す(コマ間のブレンドは後続)。
    float2 uv = float2(corner.x * 0.5 + 0.5, 0.5 - corner.y * 0.5);
    const uint columns = max(gSubUVColumns, 1u);
    const uint rows = max(gSubUVRows, 1u);
    if (columns * rows > 1u)
    {
        const float index = gSubUVOffset != EFFECT_NO_OFFSET ? asfloat(display.Load(gSubUVOffset + instanceId * 4u)) : 0.0;
        const uint frame = uint(max(floor(index), 0.0)) % (columns * rows);
        uv = (float2(float(frame % columns), float(frame / columns)) + uv) / float2(float(columns), float(rows));
    }

    const float3 world = center + right * (corner.x * halfSize.x) + up * (corner.y * halfSize.y);
    EffectParticleVsOut output;
    output.position = mul(gViewParams.viewProj, float4(world, 1.0));
    output.viewDepth = output.position.w;
    output.normalWS = forward;
    output.uv0 = uv;
    output.positionWS = world;
    output.tangentWS = float4(right, 1.0);
    output.color = color;
    output.corner = corner;
    return output;
}

/** ソフトフェード: 背後の不透明面との奥行き差で薄くする係数(板が面に刺さった切り口を消す)。 */
public float EffectSoftFade(EffectParticleVsOut input)
{
    if (gSoftFadeDistance <= 0.0 || gTranslucentPass.sceneDepthSrv == 0xFFFFFFFFu)
    {
        return 1.0;
    }
    Texture2D<float> depthTex = (DescriptorHandle<Texture2D<float>>)gTranslucentPass.sceneDepthSrv;
    const float deviceDepth = depthTex.Load(int3(int2(input.position.xy), 0));
    if (deviceDepth <= 0.0)
    {
        return 1.0; // 空(遠平面)は面が無い = フェードしない
    }
    const float2 uv = input.position.xy / float2(gTranslucentPass.width, gTranslucentPass.height);
    const float3 surface = WorldPositionFromUv(gViewParams.invViewProj, uv, deviceDepth);
    const float surfaceDepth = mul(gViewParams.viewProj, float4(surface, 1.0)).w;
    return saturate((surfaceDepth - input.viewDepth) / gSoftFadeDistance);
}

/**
* 粒の色(表示基準)を HDR シーンの値へ: 露出で割り戻す(色 0.5 はシーンの明るさに依らず 0.5 に見える)。
* HDR 段にそのまま書くと exposure×トーンマップで飽和する(Grid.slang の注記と同じ)。
*/
public float3 EffectDisplayToScene(float3 displayColor)
{
    const float exposure = ResolveExposure(gExposureState, gManualExposure);
    return displayColor / max(exposure, 1.0e-8);
}
