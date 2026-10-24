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
import ZnShaders.Scene.MeshVertex; // Mesh Renderer の頂点 pull
import ZnShaders.Scene.ZenMaterial; // gLinearClamp(s2。単一宣言)
import ZnShaders.Shading.ForwardLighting; // 拡散の放射照度(半透明メッシュと共有)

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
    public float gSizeScale;       // Renderer ごとのサイズの倍率(表示属性 Size × これ)
    // ---- Mesh Renderer(Passes/EffectMesh.slang の VsEffectMesh だけが使う。gFacing = 向き 0 速度 / 1 ワールド / 2 カメラ)----
    public uint gMeshVertexBuffer;      // メッシュの頂点バッファ(bindless raw SRV。ヘッダ付き = LoadMeshVertex)
    public uint gMeshVertexOffsetBytes; // 頂点配列の先頭からの byte offset(サブメッシュの baseVertex 分)
    // ---- ライティング(Renderer.Lighting): 0 = unlit(表示基準)/ 1 = 粒ごと(色は照明済み = シーンの放射輝度をそのまま)/
    //      2 = 画素ごと(粒の色をアルベドとして太陽(CSM + 雲影)+ スカイ SH + ローカルライトで照らす)----
    public uint gLit;
    // ---- Ribbon Renderer(Passes/EffectRibbon.slang)----
    public uint gRibbonBuffer;   // リボンの並び(EffectRibbonSortMain が書く。ヘッダ 16B + 粒ごと 16B)
    public float gRibbonUvTiles; // 帯 1 本あたりのテクスチャの繰り返し数(u)
    // ---- 奥行きソート(EffectSortKeysMain ほか。uint2(鍵, 表示番号)。EFFECT_NO_OFFSET = 並べない = instance id が表示番号)----
    public uint gSortBuffer;
};

/** 描く順番 → 表示 SoA の番号(奥行きソート済みなら遠い順)。 */
public uint EffectDrawIndex(uint drawInstance)
{
    if (gSortBuffer == EFFECT_NO_OFFSET)
    {
        return drawInstance;
    }
    ByteAddressBuffer sort = (DescriptorHandle<ByteAddressBuffer>)gSortBuffer;
    return sort.Load(drawInstance * 8u + 4u);
}

// リボンの並びのレイアウト(EffectSimulation.slang の EffectRibbonSortMain と一致)。
public static const uint EFFECT_RIBBON_HEADER_BYTES = 16; // [0] = 区間の数(alive - 1)、[1] = 並べた数
public static const uint EFFECT_RIBBON_ENTRY_BYTES = 16;  // uint4(表示番号, 次が同じ帯か, 帯の中の番号, 帯の粒数)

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

/** 描く順番 drawInstance の粒の板の頂点 vertexId(0..5)。 */
public EffectParticleVsOut EffectSpriteVertex(uint vertexId, uint drawInstance)
{
    const uint instanceId = EffectDrawIndex(drawInstance);
    ByteAddressBuffer display = (DescriptorHandle<ByteAddressBuffer>)gDisplayBuffer;
    const float3 center = LoadFloat3(display, gPositionOffset, instanceId);
    const float4 color = asfloat(display.Load4(gColorOffset + instanceId * 16u));
    const float2 size = asfloat(display.Load2(gSizeOffset + instanceId * 8u)) * gSizeScale;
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

/**
* Mesh Renderer の頂点(EffectSystem.md §3-2)。粒 instanceId の位置・向き・大きさでメッシュの頂点 vertexId(indexed draw の
* SV_VertexID = 頂点番号)を変換する。大きさ = 表示属性 Size.x × gSizeScale(一様)。向き(gFacing):
*   0 = 速度: メッシュの +Y を速度方向へ(速度が無ければワールド +Y)、回転(SpriteRotation)はその軸まわりのロール
*   1 = ワールド: 軸のまま。回転はワールド +Y まわり
*   2 = カメラ: メッシュの +Z をカメラへ(板状のメッシュをビルボードに)。回転は視線まわり
*/
public EffectParticleVsOut EffectMeshVertex(uint vertexId, uint drawInstance)
{
    const uint instanceId = EffectDrawIndex(drawInstance);
    ByteAddressBuffer display = (DescriptorHandle<ByteAddressBuffer>)gDisplayBuffer;
    const float3 center = LoadFloat3(display, gPositionOffset, instanceId);
    const float4 color = asfloat(display.Load4(gColorOffset + instanceId * 16u));
    const float scale = asfloat(display.Load(gSizeOffset + instanceId * 8u)) * gSizeScale;
    const float rotation = gRotationOffset != EFFECT_NO_OFFSET ? asfloat(display.Load(gRotationOffset + instanceId * 4u)) : 0.0;

    ByteAddressBuffer vertices = (DescriptorHandle<ByteAddressBuffer>)gMeshVertexBuffer;
    const MeshVertex v = LoadMeshVertex(vertices, gMeshVertexOffsetBytes + vertexId * kMeshVertexStrideBytes);

    // 向きの基底(列 = メッシュの X / Y / Z 軸のワールド方向)。
    float3 axisX = float3(1.0, 0.0, 0.0);
    float3 axisY = float3(0.0, 1.0, 0.0);
    float3 axisZ = float3(0.0, 0.0, 1.0);
    const float s = sin(rotation);
    const float c = cos(rotation);
    if (gFacing == 0u)
    {
        float3 up = float3(0.0, 1.0, 0.0);
        if (gVelocityOffset != EFFECT_NO_OFFSET)
        {
            const float3 velocity = LoadFloat3(display, gVelocityOffset, instanceId);
            const float speed = length(velocity);
            up = speed > 1e-5 ? velocity / speed : up;
        }
        const float3 helper = abs(up.y) < 0.999 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
        float3 right = normalize(cross(helper, up));
        float3 forward = cross(up, right);
        // ロール(up まわり)
        axisX = right * c + forward * s;
        axisZ = forward * c - right * s;
        axisY = up;
    }
    else if (gFacing == 2u)
    {
        const float3 toCamera = gViewParams.cameraWorldPos - center;
        const float distance = length(toCamera);
        const float3 forward = distance > 1e-6 ? toCamera / distance : float3(0.0, 0.0, 1.0);
        const float3 worldUp = abs(forward.y) < 0.999 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
        float3 right = normalize(cross(worldUp, forward));
        float3 up = cross(forward, right);
        axisX = right * c + up * s;
        axisY = up * c - right * s;
        axisZ = forward;
    }
    else
    {
        axisX = float3(c, 0.0, -s);
        axisZ = float3(s, 0.0, c);
    }

    const float3 local = v.position * scale;
    const float3 world = center + axisX * local.x + axisY * local.y + axisZ * local.z;
    const float3 normal = axisX * v.normal.x + axisY * v.normal.y + axisZ * v.normal.z;
    const float3 tangent = axisX * v.tangent.x + axisY * v.tangent.y + axisZ * v.tangent.z;

    EffectParticleVsOut output;
    output.position = mul(gViewParams.viewProj, float4(world, 1.0));
    output.viewDepth = output.position.w;
    output.normalWS = normal;
    output.uv0 = v.uv;
    output.positionWS = world;
    output.tangentWS = float4(tangent, v.tangent.w);
    output.color = color;
    output.corner = float2(0.0, 0.0);
    return output;
}

/**
* Ribbon Renderer の頂点(EffectSystem.md §3-2)。区間 segment = 並び k と k+1 の粒を結ぶ板(6 頂点)。
* 隣が別の帯なら退化(面積 0)。幅 = 表示属性 Size.x × gSizeScale。板はカメラを向く(側方向 = 進行方向 × 視線)。
* つなぎ目は前後の区間の方向を平均して折れを減らす。u = 帯の中の番号 / (帯の粒数 - 1) × gRibbonUvTiles、v = 0..1。
*/
public EffectParticleVsOut EffectRibbonVertex(uint vertexId, uint segment)
{
    ByteAddressBuffer ribbon = (DescriptorHandle<ByteAddressBuffer>)gRibbonBuffer;
    ByteAddressBuffer display = (DescriptorHandle<ByteAddressBuffer>)gDisplayBuffer;
    const uint4 e0 = ribbon.Load4(EFFECT_RIBBON_HEADER_BYTES + segment * EFFECT_RIBBON_ENTRY_BYTES);
    EffectParticleVsOut output;
    if (e0.y == 0u)
    {
        // 帯の終わり = 次の粒は別の帯(区間なし)。
        output.position = float4(0.0, 0.0, 0.0, 1.0);
        output.viewDepth = 1.0;
        output.normalWS = float3(0.0, 0.0, 1.0);
        output.uv0 = float2(0.0, 0.0);
        output.positionWS = float3(0.0, 0.0, 0.0);
        output.tangentWS = float4(1.0, 0.0, 0.0, 1.0);
        output.color = float4(0.0, 0.0, 0.0, 0.0);
        output.corner = float2(0.0, 0.0);
        return output;
    }
    const uint4 e1 = ribbon.Load4(EFFECT_RIBBON_HEADER_BYTES + (segment + 1u) * EFFECT_RIBBON_ENTRY_BYTES);
    static const float2 kCorners[6] = { float2(-1, -1), float2(1, -1), float2(1, 1), float2(-1, -1), float2(1, 1), float2(-1, 1) };
    const float2 corner = kCorners[vertexId % 6u];
    const bool end = corner.x > 0.0;

    const float3 p0 = LoadFloat3(display, gPositionOffset, e0.x);
    const float3 p1 = LoadFloat3(display, gPositionOffset, e1.x);
    const float3 delta = p1 - p0;
    const float len = length(delta);
    const float3 dir = len > 1e-6 ? delta / len : float3(0.0, 1.0, 0.0);
    // つなぎ目の方向(前の区間 / 次の区間との平均)。
    float3 d0 = dir;
    float3 d1 = dir;
    if (e0.z > 0u)
    {
        const uint4 ep = ribbon.Load4(EFFECT_RIBBON_HEADER_BYTES + (segment - 1u) * EFFECT_RIBBON_ENTRY_BYTES);
        const float3 pp = LoadFloat3(display, gPositionOffset, ep.x);
        const float3 prev = p0 - pp;
        const float prevLen = length(prev);
        d0 = normalize(dir + (prevLen > 1e-6 ? prev / prevLen : dir));
    }
    if (e1.y != 0u)
    {
        const uint4 en = ribbon.Load4(EFFECT_RIBBON_HEADER_BYTES + (segment + 2u) * EFFECT_RIBBON_ENTRY_BYTES);
        const float3 pn = LoadFloat3(display, gPositionOffset, en.x);
        const float3 next = pn - p1;
        const float nextLen = length(next);
        d1 = normalize(dir + (nextLen > 1e-6 ? next / nextLen : dir));
    }

    const uint index = end ? e1.x : e0.x;
    const uint4 e = end ? e1 : e0;
    const float3 p = end ? p1 : p0;
    const float3 d = end ? d1 : d0;
    const float width = asfloat(display.Load(gSizeOffset + index * 8u)) * gSizeScale;
    const float4 color = asfloat(display.Load4(gColorOffset + index * 16u));
    const float3 toCamera = gViewParams.cameraWorldPos - p;
    const float distance = length(toCamera);
    const float3 forward = distance > 1e-6 ? toCamera / distance : float3(0.0, 0.0, 1.0);
    float3 side = cross(d, forward);
    const float sideLen = length(side);
    side = sideLen > 1e-5 ? side / sideLen : float3(1.0, 0.0, 0.0);

    const float3 world = p + side * (corner.y * 0.5 * width);
    output.position = mul(gViewParams.viewProj, float4(world, 1.0));
    output.viewDepth = output.position.w;
    output.normalWS = forward;
    output.uv0 = float2(float(e.z) / float(max(e.w, 2u) - 1u) * gRibbonUvTiles, 0.5 - corner.y * 0.5);
    output.positionWS = world;
    output.tangentWS = float4(d, 1.0);
    output.color = color;
    output.corner = float2(0.0, corner.y);
    return output;
}

/**
* ライティングを受ける粒(Renderer.Lighting = PerPixel。EffectSystem.md §3-2): albedo(粒の色 = 反射率。0..1)に、遅延ライティングと
* 同じ資源(半透明パス定数の lighting)で 太陽(CSM + 雲影)+ スカイ SH + ローカルライト(クラスタ。影なし)の拡散を掛けて
* シーンの放射輝度で返す。鏡面は持たない(粒は拡散体として扱う)。
*/
public float3 EffectLitRadiance(EffectParticleVsOut input, float3 N, float3 albedo)
{
    return albedo * ForwardDiffuseIrradiance(gTranslucentPass.lighting, gLinearClamp, input.positionWS, N,
        input.position.z, input.position.xy, true);
}

/**
* 粒の色 → シーンの放射輝度(Lighting の 3 通り)。unlit = 表示基準(露出で割り戻す)、粒ごと = 照明済みの色そのまま
* (EffectLighting.slang の CsEffectLightParticles が LitColor に書いた値。gColorOffset がそれを指す)、画素ごと = ここで照らす。
*/
public float3 EffectParticleRadiance(EffectParticleVsOut input, float3 N)
{
    if (gLit == 2u)
    {
        return EffectLitRadiance(input, N, input.color.rgb);
    }
    return gLit == 1u ? input.color.rgb : EffectDisplayToScene(input.color.rgb);
}

/** スプライトの「球の法線」(板の中心が手前へ膨らむ。ライティングで丸みが出る)。corner = -1..1。 */
public float3 EffectSpriteSphereNormal(EffectParticleVsOut input)
{
    const float3 forward = normalize(input.normalWS);
    const float3 right = normalize(input.tangentWS.xyz);
    const float3 up = cross(forward, right);
    const float r2 = saturate(dot(input.corner, input.corner));
    return normalize(right * input.corner.x + up * input.corner.y + forward * sqrt(1.0 - r2));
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
