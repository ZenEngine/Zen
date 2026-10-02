// SingleLayerWater のエンジン側テンプレート(Docs/Design/Ocean.md §2)。
// 単層水の骨格(スロット表からの未変位 XZ 復元・3 カスケード解析法線・屈折・Beer-Lambert 吸収・
// forward lit(太陽 GGX + スカイ IBL)・SSS 近似・foam 合成)はここが持ち、マテリアル
// (IWaterMaterial = MaterialCooker の生成物 or 組み込み既定)は水の物性だけを返す。
// 水(海・川)の共有部 = 水 VS(WaterVertexStage)・ShadeWater・Water Info。海専用 = OceanWaterPixelStage(FFT を引く)。
// 消費者:
//  - MaterialCooker: OceanWaterPixelStage<GeneratedMaterial> を PS エントリに差し込んで cook
//  - エンジン組み込み(Passes/OceanForward.slang): ヘッダ既定値で ShadeWater を直接呼ぶ
//  - 川(Passes/RiverForward.slang + RiverWater): 川専用の表面評価を作って ShadeWater を呼ぶ(River.md)
module "ZnShaders.Shading.WaterMaterial";
import ZnShaders.Scene.PerView;
import ZnShaders.Scene.ZenMaterial;               // IWaterMaterial / SurfaceContext / MaterialSurface
__exported import ZnShaders.Shading.MaterialInterpolants; // MeshVsOut(共有メッシュ VS の署名)
__exported import ZnShaders.Shading.WaterShading; // 水の共有 params ヘッダ・表面サンプル・実効粗さ
__exported import ZnShaders.Shading.OceanShading; // 海の FFT 表面評価・スロット表(OceanWaterPixelStage)
import ZnShaders.Shading.DeferredCommon;          // LoadDirectionalLight
import ZnShaders.Shading.SceneLighting;           // CSM/雲影/クラスタ/ローカルライト(遅延ライティングと共有)
import ZnShaders.Scene.MeshVertex;                // 頂点 pull(水専用 VS)
import ZnShaders.Shading.Brdf;
import ZnShaders.Core.Sh;
import ZnShaders.Core.Sampling;                    // PcgHash(コースティクスの網目)
import ZnShaders.Core.View;                       // WorldPositionFromUv(SSR 交点のワールド復元)
import ZnShaders.Shading.SpecularAa;              // 幾何スペキュラ AA(画素内の法線の振れ → α²)

// b2: 水パスのライティング定数(遅延ライティングと同じ LightingPassConstants を WaterPass が充填。
// 名前を gLightingConstants に揃えることで C++ ミラー gLightingConstantsCB も共有される)。
ConstantBuffer<LightingPassConstants> gLightingConstants : register(b2);

// LinearClamp(s2)は ZenMaterial の gLinearClamp(単一宣言)を使う。

/** b0 の時刻(cbuffer メンバはモジュール外から不可視なので口を出す。川の表面評価 = RiverWater が読む)。 */
public float WaterTimeSeconds();

// b0: ルート 32bit 定数(Material.slang の MeshPushConstants と同一レイアウト。cbuffer メンバは
// モジュール外から不可視のため自前宣言。C++ は同じ gMeshPushConstantsCB ミラーで充填)。
cbuffer MeshPushConstants : register(b0)
{
    float4x4 gModel;
    uint gVertexBufferIndex;
    uint gVertexOffsetBytes;
    uint gMaterialBufferIndex;
    uint gMaterialParamOffset;
    float gTimeSeconds;
    uint gPrevVertexBufferIndex; // 前フレーム頂点(ping-pong VB)。0 = 無し
    uint _materialFlagsUnused;   // Material.slang の gMaterialFlags(水は片面固定で読まない)
    float gSpecularAaStrength;   // 幾何スペキュラ AA の強度(MeshFeature が全 packet に充填。0 = 無効)
};

public float WaterTimeSeconds()
{
    return gTimeSeconds;
}

/** 水パスの VS 出力 = MeshVsOut + velocity 用の clip 位置(現在は un-jitter 済み、前フレームは prevViewProj)。 */
public struct WaterVsOut
{
    public float4 position : SV_Position;
    public float3 normalWS : NORMAL0;
    public float2 uv0 : TEXCOORD0;
    public float3 positionWS : TEXCOORD1;
    public float4 tangentWS : TEXCOORD2;
    public float4 curClip : TEXCOORD3;
    public float4 prevClip : TEXCOORD4;
};

/** 水パスの PS 出力: HDR 色(RT0)+ TAA motion vector(RT1、MeshVelocity と同じ uv 差分規約)。 */
public struct WaterPsOut
{
    public float4 color : SV_Target0;
    public float2 velocity : SV_Target1;
};

/** 水の頂点変位の差し込み口(川の FBM 波 = River.md §8)。ワールド位置・uv・接線から足すワールド変位を返す。 */
public interface IWaterVertexDisplacement
{
    float3 Displace(float3 positionWS, float2 uv, float3 tangentWS);
}

/** 変位なし(海 = 変位は頂点生成 CS が済ませている)。 */
public struct NoWaterVertexDisplacement : IWaterVertexDisplacement
{
    public float3 Displace(float3 positionWS, float2 uv, float3 tangentWS) { return 0.0; }
}

/** 変位なしの水 VS(海 = 変位は頂点生成 CS が頂点バッファへ書き済み)。 */
public WaterVsOut WaterVertexStage(uint vertexId)
{
    return WaterVertexStage(vertexId, NoWaterVertexDisplacement());
}

/**
* 水の VS 本体(海・川で共有)。現在の頂点は gVertexBufferIndex、前フレームは gPrevVertexBufferIndex(ping-pong VB。
* 0 = 静止)から pull し、velocity 用の clip 位置を出す。ノードは世界固定なので prevModel = gModel。
* 変位 D は現在と前フレームの両方に同じ量を足す(時間で動く波の velocity は持たない = 波は数 cm〜十数 cm で
* TAA の履歴を壊さない。流れに乗る模様は PS の法線が担う)。
*/
public WaterVsOut WaterVertexStage<D : IWaterVertexDisplacement>(uint vertexId, D displacement)
{
    ByteAddressBuffer vertices = (DescriptorHandle<ByteAddressBuffer>)gVertexBufferIndex;
    const uint base = gVertexOffsetBytes + vertexId * kMeshVertexStrideBytes;
    const MeshVertex v = LoadMeshVertex(vertices, base);
    float3 prevLocal = v.position;
    if (gPrevVertexBufferIndex != 0)
    {
        ByteAddressBuffer prev = (DescriptorHandle<ByteAddressBuffer>)gPrevVertexBufferIndex;
        prevLocal = LoadMeshVertexPosition(prev, base);
    }
    const float3x3 model3 = (float3x3)gModel;
    float4 world = mul(gModel, float4(v.position, 1.0));
    float4 prevWorld = mul(gModel, float4(prevLocal, 1.0));
    const float3 offset = displacement.Displace(world.xyz, v.uv, mul(model3, v.tangent.xyz));
    world.xyz += offset;
    prevWorld.xyz += offset;

    WaterVsOut o;
    o.position = mul(gViewParams.viewProj, world);      // ジッタ込み(深度は不透明と同じ規約)
    o.curClip = o.position;
    o.curClip.xy -= gViewParams.jitter * o.curClip.w;   // velocity は un-jitter
    o.prevClip = mul(gViewParams.prevViewProj, prevWorld); // prevViewProj は unjittered 規約
    o.normalWS = mul(model3, v.normal);
    o.uv0 = v.uv;
    o.positionWS = world.xyz;
    o.tangentWS = float4(mul(model3, v.tangent.xyz), v.tangent.w);
    return o;
}

/** velocity(uv 差分 = cur − prev、y 反転。TAA は prevUv = uv − velocity)。 */
public float2 WaterVelocity(WaterVsOut input)
{
    if (input.prevClip.w <= 1e-6)
    {
        return float2(2.0, 2.0); // 画面外センチネル(履歴棄却)
    }
    const float2 curNdc = input.curClip.xy / input.curClip.w;
    const float2 prevNdc = input.prevClip.xy / input.prevClip.w;
    return (curNdc - prevNdc) * float2(0.5, -0.5);
}

/** スロット別パラメータブロック(32B。C++ WaterSlotParamsGpu と 1:1)。magic は誤バインド検出
* (水マテリアルを通常メッシュへ貼った場合等に、任意 index の bindless 参照へ踏み込まない)。 */
public struct WaterSlotParams
{
    public uint slot;
    public uint paramsSrv;
    public uint magic;       // kOceanSlotMagic('OCEA')。不一致 = 水面以外に貼られた
    public uint _pad1;
    public uint _pad2;
    public uint _pad3;
    public uint _pad4;
    public uint _pad5;
};

public static const uint kOceanSlotMagic = 0x4145434Fu; // 'OCEA'(リトルエンディアン)

/** b0 経由でスロットブロックを読む(組み込み PS / テンプレート共用)。 */
public WaterSlotParams LoadWaterSlotParamsFromPush()
{
    ByteAddressBuffer buffer = (DescriptorHandle<ByteAddressBuffer>)gMaterialBufferIndex;
    return buffer.Load<WaterSlotParams>(gMaterialParamOffset);
}

/** マテリアル本体のパラメータブロックを読む(offset = OceanParams ヘッダの materialParamOffset)。 */
public T LoadWaterMaterialParams<T>(uint offset)
{
    ByteAddressBuffer buffer = (DescriptorHandle<ByteAddressBuffer>)gMaterialBufferIndex;
    return buffer.Load<T>(offset);
}

/** 水シェーディングの物性入力(マテリアル評価の結果 or 組み込み既定)。 */
public struct WaterShadingInputs
{
    public float3 scatterColor;      // インスキャッタ/深部色
    public float roughness;
    public float3 normalWS;          // 最終法線(摂動込み)
    public float3 emissive;
    public float3 absorption;        // 1/m
    public float refractionStrength;
    public float sssStrength;
    public float3 foamColor;
    public float foamRoughness;
    public float foamMask;           // coverage の乗数
    public float specularScale;      // F0 の乗数
    public float scatterIntensity;   // 散乱色の乗数
};

/**
* グラフの **Water Info ノード**が読む per-pixel の水情報。OceanWaterPixelStage が evalSurface /
* evalWaterExtras を呼ぶ前に充填する(生成マテリアルは同じ翻訳単位でこのモジュールを import する)。
* 深さで色を変える・泡を削る・時刻(太陽高度/透過率)で調整する等のアート制御はグラフ側で組む。
*/
public struct WaterInfo
{
    public float depth;            // 水厚(m。視線深度差。シーンコピーなし = 1e4)
    public float foam;             // 蓄積 foam coverage(整形後 0..1)
    public float waveHeight;       // Σh(m。海面高度からの変位。正 = 波頭)
    public float cameraDistance;   // 受光点までの距離(m)
    public float sunElevation;     // 太陽方向の y(-1..1。0 = 地平線)
    public float3 sunTransmittance; // 太陽の大気透過率(夕日で赤く暗く)
    public float3 waveNormal;      // FFT 解析法線(摂動前)
    public float slopeVariance;    // 未解像傾き分散(遠景ほど大)
};

static WaterInfo gWaterInfo;

/** Water Info ノードの lower 先。 */
public WaterInfo GetWaterInfo()
{
    return gWaterInfo;
}

/** SV_Position ベースのスクリーン UV と reverse-Z 深度からのビュー深度。 */
float2 WaterScreenUv(WaterVsOut input)
{
    const float4 clip = mul(gViewParams.viewProj, float4(input.positionWS, 1.0));
    const float2 ndc = clip.xy / clip.w;
    return float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
}

/** reverse-Z 深度 → ビュー深度(透視 = near/depth、正射影 = orthoFar - depth·range)。 */
float WaterViewDepth(WaterShadingHeader header, float depth)
{
    if (header.orthoRange > 0.0)
    {
        return header.orthoFar - depth * header.orthoRange;
    }
    return header.cameraNear / max(depth, 1e-7);
}

/** 不透明深度コピーを**点サンプル**で読む(bilinear だと空(0)と物体のシルエットで中間深度が生まれ、
* near/depth の線形化が壊れる = 水厚/屈折棄却/SSR 交差がエッジで暴れる)。 */
float WaterLoadDepthCopy(Texture2D<float> depthCopy, float2 uv)
{
    uint width;
    uint height;
    depthCopy.GetDimensions(width, height);
    const int2 texel = clamp(int2(floor(uv * float2(width, height))), int2(0, 0), int2(int(width) - 1, int(height) - 1));
    return depthCopy.Load(int3(texel, 0));
}

/** 受光点の水厚(不透明深度コピーとの視線深度差。コピーなし = 1e4)。 */
float WaterThickness(WaterShadingHeader header, float2 screenUv, float viewZWater)
{
    if (header.sceneDepthCopySrv == 0xFFFFFFFFu)
    {
        return 1e4;
    }
    Texture2D<float> depthCopy = (DescriptorHandle<Texture2D<float>>)header.sceneDepthCopySrv;
    const float behindZ = WaterViewDepth(header, WaterLoadDepthCopy(depthCopy, screenUv));
    return max(behindZ - viewZWater, 0.0);
}

/**
* 画素の水厚(視線深度の差 = 水面から背後の不透明面まで。m)。水際で 0 へ近づく = 岸の泡の線(川 River.md §10)。
* 深度コピーが無ければ 1e4。
*/
public float WaterThicknessAtPixel(WaterShadingHeader header, WaterVsOut input)
{
    return WaterThickness(header, WaterScreenUv(input), WaterViewDepth(header, input.position.z));
}

/** 画素の不透明シーンの色(水パス前のコピー。岸の濡れ帯が暗くする元。コピーが無ければ 0)。 */
public float3 WaterSceneColorAtPixel(WaterShadingHeader header, WaterVsOut input)
{
    if (header.sceneColorCopySrv == 0xFFFFFFFFu)
    {
        return 0.0;
    }
    Texture2D<float4> colorCopy = (DescriptorHandle<Texture2D<float4>>)header.sceneColorCopySrv;
    return colorCopy.SampleLevel(gLinearClamp, WaterScreenUv(input), 0.0).rgb;
}

// スカイ放射照度 SH9 の評価(cosine 畳み込み+1/π 込み = そのまま放射輝度)。
public float3 EvaluateWaterSkyIrradiance(uint shSrv, float3 n)
{
    if (shSrv == 0xFFFFFFFFu)
    {
        return float3(0.03, 0.035, 0.04); // スカイ未キャプチャ時の定数環境光
    }
    ByteAddressBuffer sh = (DescriptorHandle<ByteAddressBuffer>)shSrv;
    float basis[9];
    ShBasis(n, basis);
    float3 result = 0.0;
    [unroll]
    for (uint i = 0; i < 9; ++i)
    {
        result += asfloat(sh.Load3(i * 16)) * basis[i];
    }
    return max(result, 0.0);
}

// ---- Hi-Z トレース(Passes/Ssr.slang の TraceHiZ と同じアルゴリズム。定数の出所が b2 の water 欄なので別実装)----
// 大気パースペクティブ LUT の定数(ZnShaders.SkyAtmosphere.Common と同値。同モジュールは s2 サンプラを
// 別名で宣言しており import すると gLinearClamp と register 衝突するため値を写す)。
static const float kWaterApSliceCount = 32.0;
static const float kWaterApKmPerSlice = 4.0;

// ---- 水面の大気パースペクティブ / Volumetric Fog の標本。水面自身への合成と、屈折背景からの除去で同じ式を使う ----
/** 大気パースペクティブ LUT(rgb = 加算輝度、a = 不透明度)。式は SkyRayMarching の kSkyFlagFastAerialPerspective と同一。無効 = 0。 */
float4 WaterSampleAerialPerspective(WaterShadingHeader header, float2 uv, float distanceMeters)
{
    if ((gLightingConstants.waterFlags & kWaterFlagAerialPerspective) == 0 || header.orthoRange > 0.0)
    {
        return 0.0;
    }
    float slice = distanceMeters * 0.001 * (1.0 / kWaterApKmPerSlice);
    float weight = 1.0;
    if (slice < 0.5)
    {
        weight = saturate(slice * 2.0);
        slice = 0.5;
    }
    const float wSlice = sqrt(slice / kWaterApSliceCount);
    Texture3D<float4> apLut = (DescriptorHandle<Texture3D<float4>>)gLightingConstants.waterApLutIndex;
    // LUT の alpha は **1 − 平均透過率(不透明度)**(SkyAerialPerspectiveLut.slang。スカイパスは
    // SrcBlend=One / DestBlend=InvSrcAlpha で合成)。透過率として掛けると近景が黒く潰れる(2026-09-05 実害)。
    return weight * apLut.SampleLevel(gLinearClamp, float3(uv, wSlice), 0.0);
}

/** Volumetric Fog の積分ボリューム(rgb = in-scatter、a = 透過率)。式は PsFogComposite と同一。無効 = (0, 1)。 */
float4 WaterSampleFog(WaterShadingHeader header, float2 uv, float viewZ)
{
    if (header.fogVolumeSrv == 0xFFFFFFFFu || header.orthoRange > 0.0 || header.fogMaxDistance <= 0.0)
    {
        return float4(0.0, 0.0, 0.0, 1.0);
    }
    Texture3D<float4> fogVolume = (DescriptorHandle<Texture3D<float4>>)header.fogVolumeSrv;
    const float fogNear = 0.5; // VolumetricFogPass::kFogNearMeters
    const float slice01 = saturate(log(max(viewZ, fogNear) / fogNear) / log(header.fogMaxDistance / fogNear));
    return fogVolume.SampleLevel(gLinearClamp, float3(uv, slice01), 0.0);
}

/** 逆変換で割る透過率の下限(濃霧で in-scatter の誤差を増幅しない。下回るぶんは除去が不完全になるだけ)。 */
static const float kWaterAtmosphereMinTransmittance = 0.05;

/**
* 不透明シーンコピーの色(カメラ → 背景点 B の大気/霧が合成済み)を、「B から水面へ届くまでの経路長 keepLength
* ぶんの大気/霧だけを含む色」に直す。水面は最後にカメラ → 水面の大気/霧を掛けるので、コピーの色をそのまま
* 使うと屈折/反射の背景だけ二重に白く濁る。
*
* 前から積分した値は F(t2) = F(t1) + T(t1)·S(t1→t2)、T(t2) = T(t1)·T(t1→t2) なので
*   (c − F(t1)) / T(t1) = c0·T(t1→t2) + S(t1→t2)
* = カメラ側を t1 = t2 − keepLength で止めて外せば、**B で終わる keepLength 区間の大気/霧が残る**。
*   - 屈折: 水面 → 水底に空気は無い = keepLength 0(全部外す)
*   - 反射: 水面 P → 交点 H の経路 = keepLength |PH|。P→H の媒質を、同じ長さで H に終わるカメラ視線の末尾区間で
*     近似する(両者は H 側で一致。AP は km 規模で滑らかなので誤差は小さく、高さフォグは P 側が水面高度のぶん
*     やや薄く見積もる)。水面から離れた空間のボリュームを引ける経路(ワールド固定フォグ格子等)ができたら差し替える。
* 合成順(スカイ AP → Fog)の逆順で戻す。viewZ / rayLength = B のビュー深度 / カメラからの距離。
*/
float3 WaterSceneColorWithTrailingAtmosphere(WaterShadingHeader header, float3 color, float2 uv, float viewZ,
    float rayLength, float keepLength)
{
    const float removeRatio = rayLength > 1.0e-3 ? saturate(1.0 - keepLength / rayLength) : 0.0;
    const float4 fog = WaterSampleFog(header, uv, viewZ * removeRatio);
    color = max(color - fog.rgb, 0.0) / max(fog.a, kWaterAtmosphereMinTransmittance);
    const float4 ap = WaterSampleAerialPerspective(header, uv, rayLength * removeRatio);
    return max(color - ap.rgb, 0.0) / max(1.0 - ap.a, kWaterAtmosphereMinTransmittance);
}

float WaterLoadHzb(int2 cell, uint mip)
{
    Texture2D<float> hzb = (DescriptorHandle<Texture2D<float>>)gLightingConstants.waterHzbIndex;
    return hzb.Load(int3(cell, int(mip)));
}

float2 WaterHzbMipCellCount(uint mip)
{
    return float2(float(max(gLightingConstants.waterHzbWidth >> mip, 1u)), float(max(gLightingConstants.waterHzbHeight >> mip, 1u)));
}

// position が属するセルの境界を出る t(余白 = 越える軸のセル 1 個分の t の 1/1024)。
float WaterCellExitT(float3 origin, float3 direction, float2 crossOffset, float tMax, float2 position, float2 cellCount, float currentT)
{
    const float2 cell = floor(position * cellCount);
    const float2 edge = (cell + crossOffset) / cellCount;
    float exitT = tMax;
    float margin = 0.0;
    if (abs(direction.x) > 1.0e-7)
    {
        const float tx = (edge.x - origin.x) / direction.x;
        if (tx < exitT)
        {
            exitT = tx;
            margin = 1.0 / (cellCount.x * abs(direction.x)) * (1.0 / 1024.0);
        }
    }
    if (abs(direction.y) > 1.0e-7)
    {
        const float ty = (edge.y - origin.y) / direction.y;
        if (ty < exitT)
        {
            exitT = ty;
            margin = 1.0 / (cellCount.y * abs(direction.y)) * (1.0 / 1024.0);
        }
    }
    return max(exitT, currentT) + margin;
}

/**
* (uv, reverse-Z 深度)空間の Hi-Z 走査。レイがセルの最近面より手前なら mip を粗くしてスキップ、
* 潜在ヒットなら細分化、mip0 で実深度(深度コピー)と厚み判定。水面は深度コピーに含まれないので自己交差なし。
*/
bool WaterTraceHiZ(WaterShadingHeader header, float3 origin, float3 direction, float thicknessWs, out float2 outHitUv)
{
    outHitUv = 0.0;
    float tMax = 1.0;
    if (abs(direction.x) > 1.0e-7)
    {
        tMax = min(tMax, ((direction.x > 0.0 ? 1.0 : 0.0) - origin.x) / direction.x);
    }
    if (abs(direction.y) > 1.0e-7)
    {
        tMax = min(tMax, ((direction.y > 0.0 ? 1.0 : 0.0) - origin.y) / direction.y);
    }
    if (tMax <= 0.0)
    {
        return false;
    }
    Texture2D<float> depthCopy = (DescriptorHandle<Texture2D<float>>)header.sceneDepthCopySrv;
    const float2 hzbSize = float2(float(gLightingConstants.waterHzbWidth), float(gLightingConstants.waterHzbHeight));
    const float2 fineCellCount = float2(gLightingConstants.waterScreenWidth, gLightingConstants.waterScreenHeight);
    const float2 crossOffset = float2(direction.x >= 0.0 ? 1.0 : 0.0, direction.y >= 0.0 ? 1.0 : 0.0);
    uint mip = 0;
    float t = WaterCellExitT(origin, direction, crossOffset, tMax, origin.xy, hzbSize, 1.0e-4);
    const uint maxIterations = gLightingConstants.waterSsrHiZSteps;
    [loop]
    for (uint iteration = 0; iteration < maxIterations && t < tMax; ++iteration)
    {
        const float3 pos = origin + direction * t;
        const float2 cellCount = WaterHzbMipCellCount(mip);
        const int2 cell = clamp(int2(floor(pos.xy * cellCount)), int2(0, 0), int2(cellCount) - 1);
        const float tExit = WaterCellExitT(origin, direction, crossOffset, tMax, pos.xy, cellCount, t);
        const float cellClosest = WaterLoadHzb(cell, mip);
        const float zDeepest = min(pos.z, origin.z + direction.z * min(tExit, tMax));
        if (zDeepest > cellClosest)
        {
            t = tExit;
            mip = min(mip + 1, gLightingConstants.waterHzbMipCount - 1);
            continue;
        }
        if (mip > 0)
        {
            mip -= 1;
            continue;
        }
        const int2 pixel = clamp(int2(pos.xy * fineCellCount), int2(0, 0), int2(fineCellCount) - 1);
        const float tExitFine = WaterCellExitT(origin, direction, crossOffset, tMax, pos.xy, fineCellCount, t);
        const float surface = depthCopy.Load(int3(pixel, 0));
        const float zAtExitFine = origin.z + direction.z * min(tExitFine, tMax);
        const float surfaceLinear = header.cameraNear / max(surface, 1e-7);
        const float rayNearLinear = header.cameraNear / max(max(pos.z, zAtExitFine), 1e-7);
        const float rayFarLinear = header.cameraNear / max(min(pos.z, zAtExitFine), 1e-7);
        if (surface > 0.0 && rayFarLinear >= surfaceLinear - 1.0e-4 && rayNearLinear <= surfaceLinear + thicknessWs)
        {
            outHitUv = pos.xy;
            return true;
        }
        t = tExitFine;
    }
    return false;
}

/**
* SSR 交点の色。コピーに合成済みのカメラ → 交点 H の大気/霧を、水面 P → H の区間ぶんへ置き換える
* (カメラ → P は水面の最後で掛かる)。空(depth 0)は交差判定で弾かれるので通常来ないが、来たらそのまま。
*/
float3 WaterLoadReflectionHit(WaterShadingHeader header, Texture2D<float4> colorCopy, Texture2D<float> depthCopy,
    float2 hitUv, float3 origin)
{
    const float3 color = colorCopy.SampleLevel(gLinearClamp, hitUv, 0.0).rgb;
    const float depth = WaterLoadDepthCopy(depthCopy, hitUv);
    if (depth <= 0.0)
    {
        return color;
    }
    const float3 hitWs = WorldPositionFromUv(gViewParams.invViewProj, hitUv, depth);
    return WaterSceneColorWithTrailingAtmosphere(header, color, hitUv, WaterViewDepth(header, depth),
        length(hitWs - gViewParams.cameraWorldPos), length(hitWs - origin));
}

/** 屈折の再投影オフセットの基準長(m)。法線のズレ 1 に対してワールドで何 m ずらすか。 */
static const float kWaterRefractionMeters = 5.0;

/**
* 不透明シーンの深度コピーに対するスクリーンスペース反射(SSR)。origin から R 方向を等比歩幅で
* waterSsrLinearSteps 歩前進し、深度コピーの手前→奥へ潜った区間を 4 回二分探索して交点 uv を返す。戻り値 = 信頼度
* (0 = 交差なし/画面外/粗い面。呼び側が IBL とブレンド)。深度コピーは水面を含まない(不透明のみ)
* ので自己交差は無く、海底を見る下向きの反射は物理的に無意味なので R.y ≤ 0 は打ち切る。
*/
float WaterTraceScreenSpaceReflection(WaterShadingHeader header, float3 origin, float3 R, float viewZWater,
    float roughness, out float3 color)
{
    color = 0.0;
    if (header.sceneColorCopySrv == 0xFFFFFFFFu || header.sceneDepthCopySrv == 0xFFFFFFFFu || R.y <= 0.02
        || header.orthoRange > 0.0) // 正射影は clip.w が深度にならない = 交差判定不能
    {
        return 0.0;
    }
    // 歩数予算 0(r.Ocean.Quality の最低段 / r.Ocean.Reflection 0)= トレースしない = IBL だけ。
    if (gLightingConstants.waterSsrHiZSteps == 0u && gLightingConstants.waterSsrLinearSteps == 0u)
    {
        return 0.0;
    }
    // 粗い面は鏡面 SSR が合わない(プリフィルタ済み IBL へ寄せる)。
    const float roughnessWeight = saturate(1.0 - roughness * 2.5);
    if (roughnessWeight <= 0.0)
    {
        return 0.0;
    }
    Texture2D<float> depthCopy = (DescriptorHandle<Texture2D<float>>)header.sceneDepthCopySrv;
    Texture2D<float4> colorCopy = (DescriptorHandle<Texture2D<float4>>)header.sceneColorCopySrv;

    // ---- Hi-Z(WaterNode が不透明深度の Hi-Z を積んだフレーム): 画面全域を走査できる = 遠い岸・船・雲底の
    //      反射が途切れない。粗い面の減衰と画面端フェードは線形版と同じ ----
    if ((gLightingConstants.waterFlags & kWaterFlagHiZ) != 0 && gLightingConstants.waterHzbMipCount > 0
        && gLightingConstants.waterSsrHiZSteps > 0u)
    {
        const float4 clip0 = mul(gViewParams.viewProj, float4(origin, 1.0));
        // 終点 = 画面を横切る十分な長さ(視距離の 8 倍・最低 200m)。カメラ背後へ回る場合は w が正の範囲へ短縮。
        float rayLength = max(viewZWater * 8.0, 200.0);
        float4 clip1 = mul(gViewParams.viewProj, float4(origin + R * rayLength, 1.0));
        if (clip1.w <= 1e-3)
        {
            const float tw = (clip0.w - 1e-2) / max(clip0.w - clip1.w, 1e-6);
            rayLength *= saturate(tw);
            clip1 = mul(gViewParams.viewProj, float4(origin + R * rayLength, 1.0));
        }
        if (clip0.w > 0.0 && clip1.w > 0.0)
        {
            const float3 p0 = float3(clip0.x / clip0.w * 0.5 + 0.5, 0.5 - clip0.y / clip0.w * 0.5, clip0.z / clip0.w);
            const float3 p1 = float3(clip1.x / clip1.w * 0.5 + 0.5, 0.5 - clip1.y / clip1.w * 0.5, clip1.z / clip1.w);
            float2 hitUv;
            const float thickness = 0.5 + viewZWater * 0.03; // m(遠いほど厚く = 遠景の薄い物体を貫通しない)
            if (WaterTraceHiZ(header, p0, p1 - p0, thickness, hitUv))
            {
                color = WaterLoadReflectionHit(header, colorCopy, depthCopy, hitUv, origin);
                const float2 edge = saturate(min(hitUv, 1.0 - hitUv) * 10.0);
                return edge.x * edge.y * roughnessWeight;
            }
        }
        return 0.0;
    }

    float3 pos = origin;
    float3 prevPos = origin;
    float step = max(viewZWater * 0.03, 0.3);
    bool hit = false;
    const int linearSteps = int(gLightingConstants.waterSsrLinearSteps);
    [loop]
    for (int i = 0; i < linearSteps; ++i)
    {
        pos += R * step;
        const float4 clip = mul(gViewParams.viewProj, float4(pos, 1.0));
        if (clip.w <= 0.0)
        {
            break;
        }
        const float2 uv = float2(clip.x / clip.w * 0.5 + 0.5, 0.5 - clip.y / clip.w * 0.5);
        if (any(uv < 0.0) || any(uv > 1.0))
        {
            break;
        }
        const float sceneZ = header.cameraNear / max(WaterLoadDepthCopy(depthCopy, uv), 1e-7);
        const float diff = clip.w - sceneZ;
        if (diff > 0.0)
        {
            // 薄い物体の裏へ抜けた(厚み超過 = 今の歩幅の 1.5 倍)場合は交差とみなさず打ち切る。
            if (diff < max(step * 1.5, sceneZ * 0.08))
            {
                hit = true;
            }
            break;
        }
        prevPos = pos;
        step *= 1.3;
    }
    if (!hit)
    {
        return 0.0;
    }
    // 二分探索で交点を詰める(prevPos = 手前、pos = 奥)。
    float2 hitUv = 0.0;
    [unroll]
    for (int b = 0; b < 4; ++b)
    {
        const float3 mid = 0.5 * (prevPos + pos);
        const float4 clip = mul(gViewParams.viewProj, float4(mid, 1.0));
        const float2 uv = float2(clip.x / clip.w * 0.5 + 0.5, 0.5 - clip.y / clip.w * 0.5);
        const float sceneZ = header.cameraNear / max(WaterLoadDepthCopy(depthCopy, uv), 1e-7);
        if (clip.w > sceneZ)
        {
            pos = mid;
        }
        else
        {
            prevPos = mid;
        }
        hitUv = uv;
    }
    color = WaterLoadReflectionHit(header, colorCopy, depthCopy, hitUv, origin);
    // 画面端のフェード(画面外へ抜ける反射の急な切れ目を隠す)。
    const float2 edge = saturate(min(hitUv, 1.0 - hitUv) * 10.0);
    return edge.x * edge.y * roughnessWeight;
}

/**
* 単層水のシェーディング本体。屈折(不透明シーンコピー)+吸収/インスキャッタ+Fresnel×
* (SSR/スカイ IBL+太陽 GGX)+SSS+foam を合成した premultiplied HDR(alpha=1)を返す。
* surface = 3 カスケードの表面評価(foam/未解像傾き分散を使う。法線は w.normalWS が最終)。
* 太陽は大気透過率(ヘッダ。CPU 積分)を掛ける = 夕日で太陽項が赤く暗くなる。
*/
public float4 ShadeWater(WaterShadingHeader header, WaterVsOut input,
    WaterSurfaceSample surface, WaterShadingInputs w)
{
    return ShadeWater(header, input, surface, w, float2(header.windDirX, header.windDirZ));
}

/**
* anisoDirXZ = 太陽の異方性 GGX の接線方向(XZ)。海 = 風向(ヘッダ)、川 = 流向(頂点。River.md §2-4)。
*/
public float4 ShadeWater(WaterShadingHeader header, WaterVsOut input,
    WaterSurfaceSample surface, WaterShadingInputs w, float2 anisoDirXZ)
{
    return ShadeWater(header, input, surface, w, anisoDirXZ, 0.0);
}

// ---- 水底のコースティクス(River.md §13)----

/** 動くボロノイの縁(F2 − F1。縁で 0)。点は時間で揺れる = 光の網目がうねる。 */
float WaterCausticCells(float2 p, float t)
{
    const float2 cell = floor(p);
    const float2 f = p - cell;
    float d1 = 8.0;
    float d2 = 8.0;
    for (int y = -1; y <= 1; ++y)
    {
        for (int x = -1; x <= 1; ++x)
        {
            const float2 g = float2(float(x), float(y));
            const int2 c = int2(cell + g);
            const uint h = PcgHash(uint(c.x) * 1973u + uint(c.y) * 9277u + 26699u);
            const float2 r = float2(float(h & 0xFFFFu), float(h >> 16u)) * (1.0 / 65535.0);
            const float2 o = 0.5 + 0.38 * sin(t * (0.7 + 0.4 * r.yx) + 6.2831853 * r);
            const float d = length(g + o - f);
            if (d < d1)
            {
                d2 = d1;
                d1 = d;
            }
            else if (d < d2)
            {
                d2 = d;
            }
        }
    }
    return d2 - d1;
}

/**
* 水底のコースティクスの模様(0..1: 明るい網目)。p = 水底の点を太陽方向へ水面まで戻した XZ(m)。網目 2 枚(0.4 m / 0.25 m)を
* ゆがめてから重ねる(1 枚・ゆがみなしだと割れたガラスの格子に見える = 実機で踏んだ)。footprint = 画素の足跡(m):
* 網目より粗い所(遠景)は平均へ寄せる(モアレにしない)。平均はおよそ 0.2。
*/
public float WaterCausticPattern(float2 p, float t, float footprint)
{
    const float2 warp = p + 0.35 * float2(sin(p.y * 1.7 + t * 0.6), sin(p.x * 1.3 - t * 0.5));
    // 線の太さを場所と時間で揺らす(一定幅だと割れたガラス)。縁はガウスで柔らかく、2 枚が重なる所が最も明るい(集光の交点)。
    const float width = 0.05 + 0.035 * sin(p.x * 0.9 + p.y * 1.3 + t * 0.4);
    const float ea = WaterCausticCells(warp * 2.5, t) / width;
    const float eb = WaterCausticCells(warp * 4.1 + float2(3.1, 7.7), t * 1.3) / (width * 1.3);
    const float a = exp(-ea * ea);
    const float b = exp(-eb * eb);
    const float c = saturate(a * b * 1.2 + (a + b) * 0.3);
    return lerp(c, 0.2, saturate(footprint * 8.0 - 0.3));
}

/**
* 濡れた面の薄い水膜の鏡面(岸の濡れ帯。River.md §13): 空の反射(プリフィルタ環境 or スカイ SH)× Fresnel +
* 太陽の GGX(CSM・雲影込み)。N = 面の法線、roughness = 水膜の粗さ。拡散(面の色を暗くする分)は呼び出し側。
*/
public float3 WaterWetFilmSpecular(WaterShadingHeader header, WaterVsOut input, float3 N, float roughness)
{
    const float3 V = normalize(gViewParams.cameraWorldPos - input.positionWS);
    const float NoV = saturate(dot(N, V));
    const float f0 = 0.02;
    const float3 R = reflect(-V, N);
    float3 env = EvaluateWaterSkyIrradiance(header.skyShSrv, R);
    if (header.prefilteredEnvSrv != 0xFFFFFFFFu)
    {
        TextureCube<float4> prefiltered = (DescriptorHandle<TextureCube<float4>>)header.prefilteredEnvSrv;
        env = prefiltered.SampleLevel(gLinearClamp, R, roughness * float(max(header.prefilteredMipCount, 1u) - 1u)).rgb;
    }
    float fresnel = f0 + (1.0 - f0) * pow(1.0 - NoV, 5.0);
    if (header.envBrdfLutSrv != 0xFFFFFFFFu)
    {
        Texture2D<float2> lut = (DescriptorHandle<Texture2D<float2>>)header.envBrdfLutSrv;
        const float2 envBrdf = lut.SampleLevel(gLinearClamp, float2(NoV, roughness), 0.0);
        fresnel = saturate(f0 * envBrdf.x + envBrdf.y);
    }
    float3 color = env * fresnel;
    if (header.dirLightBufferSrv != 0xFFFFFFFFu && header.dirLightCount > 0)
    {
        const GpuDirectionalLight sun = LoadDirectionalLight(header.dirLightBufferSrv, 0);
        const float3 L = -normalize(sun.direction);
        const float NoL = saturate(dot(N, L));
        if (NoL > 0.0)
        {
            float shadow = 1.0;
            if (gLightingConstants.shadowCascadeCount != 0)
            {
                float geomThicknessWs;
                shadow = ComputeSunShadow(gLightingConstants, gLinearClamp, input.positionWS, N,
                    ShadowViewDistance(gLightingConstants, input.position.z), input.position.xy, geomThicknessWs);
            }
            shadow *= SampleCloudShadow(gLightingConstants, gLinearClamp, input.positionWS);
            const float3 H = normalize(V + L);
            const float alpha = max(roughness * roughness, 2e-3);
            const float3 F = SpecularF(float3(f0, f0, f0), saturate(dot(L, H)));
            const float3 sunRadiance = sun.color * sun.intensity
                * float3(header.sunTransmittanceR, header.sunTransmittanceG, header.sunTransmittanceB);
            color += sunRadiance * shadow * NoL * SpecularD(alpha, saturate(dot(N, H))) * SpecularV(alpha, NoV, NoL) * F;
        }
    }
    return color;
}

/**
* causticsStrength = 水底のコースティクスの強さ(0 = なし。海は 0。川 = River.md §13): 屈折で見える水底を、太陽が水面の
* 波で集まった光の網目で明るくする(浅い所ほど強く、深いと散って消える。影・太陽高度で弱める)。
*/
public float4 ShadeWater(WaterShadingHeader header, WaterVsOut input,
    WaterSurfaceSample surface, WaterShadingInputs w, float2 anisoDirXZ, float causticsStrength)
{
    const float coverage = saturate(surface.coverage * w.foamMask);
    const float3 scatterColor = w.scatterColor * w.scatterIntensity;
    // foam は水面に乗る拡散層なので法線を平らへ寄せる(不透明フォールバック OceanResolve と同じ)。
    // 平らへ寄せる先 = 面の幾何法線(海 = 上。川の段差・滝 = 傾いた面。上へ寄せると急斜面を下から見たとき裏返る)。
    float3 N = normalize(lerp(w.normalWS, normalize(input.normalWS), 0.6 * coverage));
    // 幾何スペキュラ AA(SpecularAa.slang。Tokuyoshi & Kaplanyan 2019): 1 画素の中でシェーディング法線が振れる量を α² へ。
    // 残差表(surface.slopeVariance)は「読んだ mip より細かい波で失われた分散」、こちらは「mip で解像した法線場が
    // 画素内で振れる量」(テクセル間補間・カスケードの重なり・浅い角度で詰まる波)= 帯域が違うので両方を足す。
    // α = roughness² の規約は両者で同じ。裏面反転より前に取る(符号反転の不連続を微分に入れない)。
    const float specularAaAlpha2 = GeometricSpecularAaKernelAlpha2(ddx(N), ddy(N),
        (gLightingConstants.waterFlags & kWaterFlagProfileNoSpecularAa) != 0 ? 0.0 : gSpecularAaStrength);
    const float3 V = normalize(gViewParams.cameraWorldPos - input.positionWS);
    if (dot(N, V) < 0.0)
    {
        N = -N; // 水面下から見た裏面(暫定: 法線を反転して同じシェーディング)
    }
    const float NoV = saturate(dot(N, V));

    // ---- スクリーン UV(投影で復元)と水厚 ----
    const float4 clip = mul(gViewParams.viewProj, float4(input.positionWS, 1.0));
    const float2 ndc = clip.xy / clip.w;
    const float2 screenUv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    const float viewZWater = WaterViewDepth(header, input.position.z); // reverse-Z(透視/正射影)

    const bool hasCopy = header.sceneColorCopySrv != 0xFFFFFFFFu && header.sceneDepthCopySrv != 0xFFFFFFFFu;
    float thickness = 1e4; // コピーなし = 無限厚(吸収色へ収束)
    float3 refracted = 0.0;
    float bedViewZ = -1.0; // 屈折で見える水底のビュー深度(コースティクス用。無し = 負)
    if (hasCopy && (gLightingConstants.waterFlags & kWaterFlagProfileNoRefraction) == 0)
    {
        Texture2D<float> depthCopy = (DescriptorHandle<Texture2D<float>>)header.sceneDepthCopySrv;
        Texture2D<float4> colorCopy = (DescriptorHandle<Texture2D<float4>>)header.sceneColorCopySrv;
        const float behindDepth0 = WaterLoadDepthCopy(depthCopy, screenUv);
        const float behindZ0 = WaterViewDepth(header, behindDepth0);
        thickness = max(behindZ0 - viewZWater, 0.0);
        // 屈折オフセット: 波の法線のズレを **ワールドで** 与えて再投影し、その画面差分を UV オフセットに
        // 使う。ワールド XZ を直接 UV に足すと、画面の左右/上下との対応がカメラの向きで変わるため、
        // カメラを回したときに水中の景色がずれる向きが追従しない。距離による減衰は投影の 1/w が担う。
        // 浅いほど小さく(岸で背景がズレない)。
        const float3 perturbWs = float3(N.x, 0.0, N.z)
            * (header.refractionStrength * w.refractionStrength * kWaterRefractionMeters);
        const float4 clipRefr = mul(gViewParams.viewProj, float4(input.positionWS + perturbWs, 1.0));
        float2 refrOffset = 0.0;
        if (clipRefr.w > 1.0e-4)
        {
            const float2 ndcRefr = clipRefr.xy / clipRefr.w;
            refrOffset = (float2(ndcRefr.x * 0.5 + 0.5, 0.5 - ndcRefr.y * 0.5) - screenUv)
                * saturate(thickness * 0.5);
        }
        float2 refrUv = screenUv + refrOffset;
        // オフセット先が水面より手前の物体なら棄却(手前のオブジェクトが水中に映り込む偽像を防ぐ)。
        const float behindDepthR = WaterLoadDepthCopy(depthCopy, refrUv);
        const float behindZr = WaterViewDepth(header, behindDepthR);
        float backgroundDepth = behindDepthR;
        float backgroundZ = behindZr;
        if (behindZr < viewZWater)
        {
            refrUv = screenUv;
            backgroundDepth = behindDepth0;
            backgroundZ = behindZ0;
        }
        else
        {
            thickness = max(behindZr - viewZWater, 0.0);
        }
        refracted = colorCopy.SampleLevel(gLinearClamp, refrUv, 0.0).rgb;
        bedViewZ = backgroundDepth > 0.0 ? backgroundZ : -1.0;
        // コピーは不透明合成後(スカイ AP + Fog 済み)。水面の最後で掛け直すぶんを先に外す。空(depth 0。
        // 正射影は深度 0 も有効面なので対象外 = 大気/霧も掛けない)は外さない = 無限遠の逆変換で発散させない。
        if (backgroundDepth > 0.0)
        {
            const float rayScale = length(gViewParams.cameraWorldPos - input.positionWS) / max(viewZWater, 1.0e-3);
            refracted = WaterSceneColorWithTrailingAtmosphere(header, refracted, refrUv, backgroundZ,
                backgroundZ * rayScale, 0.0);
        }
    }

    // 吸収に使うのは **視線に沿った距離**。深度コピーとの差はビュー前方軸に沿った長さなので、画面の
    // 中心から外れるほど短い(画角の隅で 1 割強)。同じ視線上の 2 点なので、割線は水面の視線距離 ÷
    // ビュー深度でそのまま得られる。
    const float viewRayLength = length(gViewParams.cameraWorldPos - input.positionWS);
    thickness *= viewRayLength / max(viewZWater, 1.0e-3);

    // ---- 太陽(大気透過率込み)----
    const float3 sunTransmittance = float3(header.sunTransmittanceR, header.sunTransmittanceG, header.sunTransmittanceB);
    float3 sunRadiance = 0.0;
    float3 L = float3(0.0, 1.0, 0.0);
    float sunAngularRadius = 0.0;
    float sunVisibility = 0.0; // 影 × 雲影(コースティクスの強さ)
    if (header.dirLightBufferSrv != 0xFFFFFFFFu && header.dirLightCount > 0)
    {
        const GpuDirectionalLight sun = LoadDirectionalLight(header.dirLightBufferSrv, 0);
        sunRadiance = sun.color * sun.intensity * sunTransmittance;
        L = -normalize(sun.direction);
        sunAngularRadius = sun.angularRadius;
        // ---- 太陽の影: CSM(遅延ライティングと同じ ComputeSunShadow)× 雲影。正射影は ShadowViewDistance が線形復元 ----
        float sunShadow = 1.0;
        if ((gLightingConstants.waterFlags & kWaterFlagProfileNoSunShadow) == 0)
        {
            if (gLightingConstants.shadowCascadeCount != 0)
            {
                float geomThicknessWs;
                sunShadow = ComputeSunShadow(gLightingConstants, gLinearClamp, input.positionWS, N,
                    ShadowViewDistance(gLightingConstants, input.position.z), input.position.xy, geomThicknessWs);
            }
            sunShadow *= SampleCloudShadow(gLightingConstants, gLinearClamp, input.positionWS);
        }
        sunRadiance *= sunShadow;
        sunVisibility = sunShadow;
    }

    // ---- 水底のコースティクス(川。River.md §13)----
    const float causticFootprint = max(length(ddx(input.positionWS.xz)), length(ddy(input.positionWS.xz))); // 分岐の外で微分
    if (causticsStrength > 0.0 && bedViewZ > 0.0 && L.y > 0.05)
    {
        const float3 viewDir = normalize(input.positionWS - gViewParams.cameraWorldPos);
        const float3 bedWS = gViewParams.cameraWorldPos + viewDir * (bedViewZ * viewRayLength / max(viewZWater, 1.0e-3));
        const float waterDepth = input.positionWS.y - bedWS.y;
        if (waterDepth > 0.0)
        {
            // 水底の点から太陽方向へ水面まで戻った XZ で模様を引く(太陽が傾くと網目が流れる向きにずれる)。
            const float2 p = bedWS.xz + L.xz / max(L.y, 0.2) * waterDepth;
            const float fade = saturate(waterDepth * 4.0) * exp(-waterDepth * 0.5) * saturate(L.y * 3.0);
            const float c = WaterCausticPattern(p, WaterTimeSeconds(), causticFootprint);
            refracted *= 1.0 + causticsStrength * fade * sunVisibility * (c - 0.2) * 1.1; // 平均の明るさは変えない
        }
    }

    // ---- 吸収 + インスキャッタ(Beer-Lambert)。水体へ入る放射照度 = 面法線での空 SH + 太陽 ----
    // 波頭(Σh > 0)は水体が薄く太陽光が透けるので散乱が明るく、谷は暗い(高さで散乱を変調。
    // 0.5 = 平均海面。振幅上限で正規化した高さで ±1.5 倍程度に振る)。
    const float crest = saturate(0.5 + surface.displacementSum.y * header.foamInvHeightBound * 1.5);
    const float3 transmit = exp(-w.absorption * header.absorptionScale * thickness);
    float3 skyIrradiance = float3(0.03, 0.035, 0.04);
    if ((gLightingConstants.waterFlags & kWaterFlagProfileNoSkySh) == 0)
    {
        skyIrradiance = EvaluateWaterSkyIrradiance(header.skyShSrv, N);
    }
    const float3 scatterRadiance = scatterColor * (skyIrradiance * (0.7 + 0.6 * crest)
        + sunRadiance * saturate(dot(N, L)) * 0.318 * (0.5 + 1.0 * crest));
    const float3 bodyColor = refracted * transmit + scatterRadiance * (1.0 - transmit);

    // ---- roughness: foam で粗く + 未解像波の傾き分散(遠景の平坦化補償 = スペキュラ AA)----
    // (WaterEffectiveRoughness は第 2 引数を α² へそのまま足す = 幾何スペキュラ AA の α² も同じ口で合流する)
    const float roughness = WaterEffectiveRoughness(lerp(w.roughness, w.foamRoughness, coverage),
        surface.slopeVariance + specularAaAlpha2);

    // ---- 反射(split-sum: 方向アルベド Fenv = F0·A + B は Fresnel を**含む**ので、別途 Schlick は掛けない。
    //      LUT が無いときだけ Schlick で代用)----
    const float f0 = 0.02 * w.specularScale;
    const float fresnelSchlick = f0 + (1.0 - f0) * pow(1.0 - NoV, 5.0);
    const float3 R = reflect(-V, N);
    const bool profileNoIbl = (gLightingConstants.waterFlags & kWaterFlagProfileNoIbl) != 0;
    float3 envRadiance = skyIrradiance;
    if (header.prefilteredEnvSrv != 0xFFFFFFFFu && !profileNoIbl)
    {
        TextureCube<float4> prefiltered = (DescriptorHandle<TextureCube<float4>>)header.prefilteredEnvSrv;
        const float mip = roughness * float(max(header.prefilteredMipCount, 1u) - 1u);
        envRadiance = prefiltered.SampleLevel(gLinearClamp, R, mip).rgb;
    }
    float3 ssrColor = 0.0;
    const float ssrWeight = WaterTraceScreenSpaceReflection(header, input.positionWS, R, viewZWater, roughness, ssrColor);
    // ローカル反射プローブ(遅延と同じペインターズ合成。港/洞窟/岸壁で SSR ミスがスカイへ落ちない)+ SSR 最上層。
    const uint clusterIndex = gLightingConstants.useClusters != 0
        ? ComputeClusterIndex(gLightingConstants, int2(input.position.xy), input.position.z) : 0xFFFFFFFFu;
    if (profileNoIbl)
    {
        envRadiance = lerp(envRadiance, ssrColor, ssrWeight); // 計測用: プローブ合成なし(SSR だけ最上層に残す)
    }
    else
    {
        float3 skyIrradianceProbes;
        EvaluateAmbientIbl(gLightingConstants, gLinearClamp, input.positionWS, N, R, roughness, clusterIndex,
            float4(ssrColor, ssrWeight), skyIrradiance, envRadiance, 1.0, 0.0, skyIrradianceProbes, envRadiance);
        skyIrradiance = skyIrradianceProbes;
    }
    float fresnel = fresnelSchlick;
    if (header.envBrdfLutSrv != 0xFFFFFFFFu)
    {
        Texture2D<float2> lut = (DescriptorHandle<Texture2D<float2>>)header.envBrdfLutSrv;
        const float2 envBrdf = lut.SampleLevel(gLinearClamp, float2(NoV, roughness), 0.0);
        fresnel = saturate(f0 * envBrdf.x + envBrdf.y);
    }
    const float3 reflection = envRadiance * fresnel;

    // 太陽スペキュラ(**異方性 GGX**。未解像傾き分散を風向の枝 / 直交で別に畳む = 遠景の太陽の道が風向に
    // 細長く伸びる。接線 T = 風向を接平面へ射影、B = N × T。foam 部は等方に寄せる)。
    // 太陽は角半径を持つ円盤(DirectionalLightSpecularDir = 鏡面だけ代表方向 + 軸ごとのエネルギー正規化)。凪の水面は
    // α ≈ 0.0025 と太陽の広がり sinθ/2 ≈ 0.0023 が同程度 = 円盤の大きさが光点の大きさと明るさを決める。
    float3 sunSpec = 0.0;
    if ((gLightingConstants.waterFlags & kWaterFlagProfileNoSunSpecular) == 0)
    {
        float sunWiden;
        const float3 Ls = DirectionalLightSpecularDir(N, V, L, sunAngularRadius, sunWiden);
        const float3 H = normalize(V + Ls);
        const float NoL = saturate(dot(N, Ls));
        const float NoH = saturate(dot(N, H));
        const float LoH = saturate(dot(Ls, H));
        const float foamRoughnessLerp = lerp(w.roughness, w.foamRoughness, coverage);
        // 幾何スペキュラ AA の α² は両軸へ(WaterEffectiveAlphaAniso は軸ごとに 2σ² を足すので半分を渡す)。
        float2 alphaAniso = WaterEffectiveAlphaAniso(foamRoughnessLerp, surface.slopeVarianceAniso + 0.5 * specularAaAlpha2);
        alphaAniso = max(alphaAniso, 1e-3);
        float3 windT = float3(anisoDirXZ.x, 0.0, anisoDirXZ.y);
        windT -= N * dot(N, windT);
        const float windLen = length(windT);
        const float3 T = windLen > 1e-4 ? windT / windLen : normalize(cross(N, float3(0.0, 0.0, 1.0)));
        const float3 B = cross(N, T);
        const float3 F = SpecularF(float3(f0, f0, f0), LoH);
        const float D = SpecularDAniso(alphaAniso, dot(T, H), dot(B, H), NoH);
        const float Vis = SpecularVAniso(alphaAniso, dot(T, V), dot(B, V), NoV, dot(T, Ls), dot(B, Ls), NoL);
        // 面光源のエネルギー正規化(SphereLightEnergy (α/α')² の異方性版 = 軸ごとの α/α' の積。widen 0 で 1)。
        const float2 alphaWide = saturate(alphaAniso + sunWiden);
        const float sunEnergy = (alphaAniso.x / max(alphaWide.x, 1e-4)) * (alphaAniso.y / max(alphaWide.y, 1e-4));
        sunSpec = sunRadiance * NoL * D * Vis * F * sunEnergy;
    }

    // ---- SSS 近似(逆光の波頭透過)----
    const float sssView = pow(saturate(dot(-V, L) * 0.5 + 0.5), 3.0);
    const float sssCrest = saturate(1.2 - N.y);
    const float3 sss = sunRadiance * scatterColor * 6.0 * sssView * sssCrest * (0.4 + 1.2 * crest)
        * (header.sssStrength * w.sssStrength) * (1.0 - coverage);

    // ---- ローカルライト(ポイント/スポット。遅延と同じクラスタリスト or ブルート。影込み)----
    // 水体は散乱色を拡散反射率として扱い、鏡面は水の F0(0.02×scale)+ 有効 roughness で評価する。
    float3 localLit = 0.0;
    float3 localIrradiance = 0.0; // ローカルライトの拡散放射照度(泡の照明に使う。AccumulateDirectLight が累積)
    if ((gLightingConstants.waterFlags & kWaterFlagProfileNoLocalLights) == 0)
    {
        const float3 f0v = float3(f0, f0, f0);
        const float alphaL = max(roughness * roughness, 1e-3);
        float3 sssUnused = 0.0;
        if (gLightingConstants.useClusters != 0)
        {
            ByteAddressBuffer clusterCounts = (DescriptorHandle<ByteAddressBuffer>)gLightingConstants.clusterLightCountIndex;
            ByteAddressBuffer clusterIndices = (DescriptorHandle<ByteAddressBuffer>)gLightingConstants.clusterLightIndicesIndex;
            const uint count = clusterCounts.Load(clusterIndex * 4);
            const uint listBase = clusterIndex * gLightingConstants.maxLightsPerCluster;
            for (uint k = 0; k < count; ++k)
            {
                const uint entry = clusterIndices.Load((listBase + k) * 4);
                if ((entry & 0x80000000u) != 0)
                {
                    localLit += ShadeSpotLight(gLightingConstants, gLinearClamp, entry & 0x7FFFFFFFu, N, V, input.positionWS, NoV,
                        scatterColor, f0v, alphaL, alphaL, 0.0, false, 0.0, localIrradiance);
                }
                else
                {
                    localLit += ShadePointLight(gLightingConstants, gLinearClamp, entry, N, V, input.positionWS, NoV,
                        scatterColor, f0v, alphaL, alphaL, 0.0, false, 0.0, localIrradiance);
                }
            }
        }
        else
        {
            for (uint j = 0; j < gLightingConstants.pointLightCount; ++j)
            {
                localLit += ShadePointLight(gLightingConstants, gLinearClamp, j, N, V, input.positionWS, NoV,
                    scatterColor, f0v, alphaL, alphaL, 0.0, false, 0.0, localIrradiance);
            }
            for (uint sIdx = 0; sIdx < gLightingConstants.spotLightCount; ++sIdx)
            {
                localLit += ShadeSpotLight(gLightingConstants, gLinearClamp, sIdx, N, V, input.positionWS, NoV,
                    scatterColor, f0v, alphaL, alphaL, 0.0, false, 0.0, localIrradiance);
            }
        }
    }

    // ---- 合成(foam は拡散面として上書き)----
    float3 color = bodyColor * (1.0 - fresnel) + reflection + sunSpec + sss + localLit + w.emissive;
    // 泡 = 気泡の拡散層。谷では空の見込み角が狭く暗い(0.75+0.5·crest)。foamColor は既定 0.86〜0.92 だが
    // 実測の白波アルベドは 0.6〜0.8 なので 0.8 倍に落とす(真っ白な紙片に見えない)。
    const float3 foamLit = w.foamColor * 0.8 * (skyIrradiance * (0.75 + 0.5 * crest)
        + sunRadiance * saturate(dot(N, L)) * 0.318 + localIrradiance);
    // 水面直下の気泡層(泡の周囲・泡跡)は水を白く濁らせる(拡散層を 25% まで混ぜる。反射は残る)。
    color = lerp(color, foamLit * 0.6 + color * 0.4, 0.25 * surface.submerged * saturate(w.foamMask));
    color = lerp(color, foamLit, coverage);

    // ---- 大気パースペクティブ(スカイパスが不透明に掛けたのと同じ 3D LUT。水面はスカイパスの後に描かれるので
    //      自分で掛ける = 水平線で水と空が同じ大気に溶ける)。屈折背景からは同じ標本で除去済み ----
    if ((gLightingConstants.waterFlags & kWaterFlagProfileNoAtmosphere) == 0)
    {
        const float4 ap = WaterSampleAerialPerspective(header, screenUv, length(input.positionWS - gViewParams.cameraWorldPos));
        color = color * (1.0 - ap.a) + ap.rgb;

        // ---- Volumetric Fog(水面は不透明の合成より後に描かれるので自分の深度で掛ける)----
        const float4 fog = WaterSampleFog(header, screenUv, viewZWater);
        color = color * fog.a + fog.rgb;
    }

    const uint debugMode = OceanDebugMode(header);
    if (debugMode == 1)
    {
        color = saturate(surface.displacementSum * 0.25 + 0.5);
    }
    else if (debugMode == 2)
    {
        color = float3(saturate(surface.rawFoam), coverage, surface.bubble);
    }
    else if (debugMode == 3)
    {
        color = float3(roughness, ssrWeight, saturate(surface.slopeVariance * 20.0));
    }
    return float4(color, 1.0); // premultiplied・alpha=1 = 実質不透明書き
}

/**
* SingleLayerWater マテリアルの PS テンプレート(MaterialCooker が
* `OceanWaterPixelStage<GeneratedMaterial>` を PS エントリへ差し込む)。
* エンジンが幾何(未変位 XZ・解析法線・foam)を用意し、M.evalSurface(baseColor=散乱色/roughness/
* normal 摂動/emissive)と M.evalWaterExtras(吸収/屈折/SSS/foam 色)を評価して ShadeWater へ渡す。
* magic 不一致(水面以外に貼られた)は診断マゼンタ(bindless の誤参照へ踏み込まない)。
*/
public WaterPsOut OceanWaterPixelStage<M : IWaterMaterial>(WaterVsOut input)
{
    WaterPsOut result;
    result.velocity = WaterVelocity(input);
    const WaterSlotParams slotParams = LoadWaterSlotParamsFromPush();
    if (slotParams.magic != kOceanSlotMagic)
    {
        result.color = float4(0.5, 0.0, 0.5, 1.0); // 水面(OceanComponent)専用マテリアル
        return result;
    }
    const WaterShadingHeader header = LoadWaterHeader(slotParams.paramsSrv);
    const uint slot = min(slotParams.slot, max(header.slotCount, 1u) - 1u);
    const OceanSlotInfo node = LoadOceanSlot(slotParams.paramsSrv, slot);

    const float2 undisplaced = float2(node.originX, node.originZ) + input.uv0 * node.size;
    const float2 ddxM = ddx(input.uv0) * node.size;
    const float2 ddyM = ddy(input.uv0) * node.size;
    const WaterSurfaceSample surface = SampleOceanSurface(header, slotParams.paramsSrv, undisplaced, ddxM, ddyM, header.simResolution);

    // ---- Water Info(グラフが読む per-pixel 情報)を先に充填 ----
    {
        const float viewZWater = WaterViewDepth(header, input.position.z);
        float3 L = float3(0.0, 1.0, 0.0);
        if (header.dirLightBufferSrv != 0xFFFFFFFFu && header.dirLightCount > 0)
        {
            L = -normalize(LoadDirectionalLight(header.dirLightBufferSrv, 0).direction);
        }
        gWaterInfo.depth = WaterThickness(header, WaterScreenUv(input), viewZWater);
        gWaterInfo.foam = surface.coverage;
        gWaterInfo.waveHeight = surface.displacementSum.y;
        gWaterInfo.cameraDistance = length(gViewParams.cameraWorldPos - input.positionWS);
        gWaterInfo.sunElevation = L.y;
        gWaterInfo.sunTransmittance = float3(header.sunTransmittanceR, header.sunTransmittanceG, header.sunTransmittanceB);
        gWaterInfo.waveNormal = surface.normalWS;
        gWaterInfo.slopeVariance = surface.slopeVariance;
    }

    // マテリアル評価用のコンテキスト。uv0 = カスケード 0 の周期 UV(シームレス。TextureSample が
    // パッチ周期でタイルする)。normalWS = FFT の解析法線(Normal ピンはこの上に摂動)。
    SurfaceContext ctx;
    ctx.positionWS = input.positionWS;
    ctx.normalWS = surface.normalWS;
    ctx.uv0 = undisplaced * header.invPatch0;
    ctx.viewDirWS = normalize(gViewParams.cameraWorldPos - input.positionWS);
    ctx.uv0Ddx = ddxM * header.invPatch0;
    ctx.uv0Ddy = ddyM * header.invPatch0;
    ctx.positionDdxWS = ddx(input.positionWS);
    ctx.positionDdyWS = ddy(input.positionWS);
    ctx.time = gTimeSeconds;
    ctx.tangentWS = input.tangentWS;
    SetDefaultVertexAttributes(ctx); // 水は頂点カラー / UV1 を持たない(VertexColorUv1.md §3.2)

    M material;
    M.ParameterType params = LoadWaterMaterialParams<M.ParameterType>(header.materialParamOffset);
    const MaterialSurface s = material.evalSurface(ctx, params);
    const WaterMaterialExtras extras = material.evalWaterExtras(ctx, params);

    WaterShadingInputs w;
    w.scatterColor = s.baseColor;
    w.roughness = s.roughness;
    w.normalWS = s.normalWS;
    w.emissive = s.emissive;
    w.absorption = extras.absorption;
    w.refractionStrength = extras.refractionStrength;
    w.sssStrength = extras.sssStrength;
    w.foamColor = extras.foamColor;
    w.foamRoughness = extras.foamRoughness;
    w.foamMask = extras.foamMask;
    w.specularScale = extras.specularScale;
    w.scatterIntensity = extras.scatterIntensity;
    result.color = ShadeWater(header, input, surface, w);
    return result;
}
