// Deferred のライティングパス。フルスクリーン三角形で G-Buffer + 深度を読み、ライトを累積して
// オフスクリーン color へ書く。深度からワールド座標を再構成する(invViewProj)。
// ポイントライトは useClusters=1 で froxel のライトリストのみ走査する(Clustered Deferred。
// リストは ClusteredLighting.slang の CsBuildClusters/CsCullLights が構築する)。0 で全ライトブルート。
import ZnShaders.Scene.PerView;
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.Shading.DeferredCommon;

// パス定数(b2)。C++ は生成ミラー(DeferredLighting.*.g.h の gLightingConstantsCB)を充填して
// SetPassConstants で供給する。ライトは種別ごとの専用バッファ(PointLightFeature / DirectionalLightFeature 所有)。
struct LightingPassConstants
{
    // SceneTextures(スクリーンスペース入力のインデックス束)
    uint baseColorIndex;              // G-Buffer0 SRV(RGBA8 albedo)
    uint normalIndex;                 // G-Buffer1 SRV(RG16F oct 法線)
    uint rmIndex;                     // G-Buffer2 SRV(RG8 roughness/metallic)
    uint depthIndex;                  // 深度 SRV(R32_Float, reverse-Z)
    uint ssaoIndex;                   // XeGTAO AO term SRV(R8_Uint、可視率 × 255)

    // ライト
    uint directionalLightBufferIndex; // GpuDirectionalLight 配列の SRV(ByteAddressBuffer)
    uint directionalLightCount;
    uint pointLightBufferIndex;       // GpuPointLight 配列の SRV(ByteAddressBuffer)
    uint pointLightCount;

    // スカイライト(IBL。SkyLightFeature 所有の永続リソース。未キャプチャは invalid = 定数環境光へフォールバック)
    uint skyIrradianceShIndex;  // 放射照度 SH9(float4×9 raw バッファ。cosine 畳み込み+1/π 込み)
    uint prefilteredEnvIndex;   // GGX プリフィルタ済みキューブ(TextureCube、ミップ=roughness)
    uint envBrdfLutIndex;       // split-sum 第 2 項 LUT(RG16F、UV=(NoV, roughness))
    uint prefilteredMipCount;

    // スポットライト(GpuSpotLight 配列 SRV=64B)。ポイントと同型でクラスタ/ブルート走査する。
    uint spotLightBufferIndex;
    uint spotLightCount;
    uint pad2; // 16B 境界合わせ(C++ ミラーの sizeof 一致条件)

    // ---- CSM(太陽=先頭 DirectionalLight のみ)。shadowCascadeCount==0 でシャドウ無効。 ----
    // 行列は world→シャドウ clip(ortho・標準 Z: 近=0)。カスケード選択はカバレッジ方式
    // (投影して |ndc|<1 の最初のカスケード)なのでビュー深度の split 配列は不要。
    float4x4 shadowMatrix0;
    float4x4 shadowMatrix1;
    float4x4 shadowMatrix2;
    float4x4 shadowMatrix3;
    float4 shadowTexelSizes;     // 各カスケードのワールドテクセルサイズ(法線オフセットバイアス用)
    float4 shadowSplits;         // 各カスケードの far 分割距離(ビュー深度)。選択はこれとの比較で行う
    uint shadowMapIndex0;        // 各カスケードの深度マップ SRV
    uint shadowMapIndex1;
    uint shadowMapIndex2;
    uint shadowMapIndex3;
    uint shadowCascadeCount;
    float shadowNormalBiasScale; // 法線オフセット = texelWorldSize × これ
    float shadowDistance;        // 以遠はシャドウをフェードアウト
    float shadowInvResolution;   // 1/解像度(PCF のテクセル UV)

    // ---- Clustered Deferred(useClusters=1 でポイントライトを froxel リスト走査。0=全ライトブルート) ----
    uint useClusters;
    uint clusterLightCountIndex;    // per-cluster ライト件数 SRV(ByteAddressBuffer、uint/cluster)
    uint clusterLightIndicesIndex;  // per-cluster ライトインデックス SRV(uint、cluster*maxLightsPerCluster ストライド)
    uint maxLightsPerCluster;

    uint clusterGridX;
    uint clusterGridY;
    uint clusterGridZ;
    uint clusterTileSizePx;

    uint clusterScreenWidth;
    uint clusterScreenHeight;
    float clusterZNear;
    float clusterZFar;

    // ---- デバッグ / その他 ----
    uint shadowDebugCascades;  // 1 でカスケードを色分けティント表示(r.Shadow.Visualize)
    float shadowNearPlane;     // カメラ near(reverse-Z 深度 → ビュー深度の復元 viewZ = near/depth 用)
    uint debugPad1;            // 16B 境界合わせ(C++ ミラーの sizeof 一致条件)
    uint debugPad2;

    // ---- ローカルライトシャドウ(スポット=バッファ先頭 4 灯 / ポイント=先頭 1 灯)。 ----
    // ライト index との対応は「GPU バッファ順の先頭 N」(C++ ShadowRenderer::AddLocalLightShadowPasses と同順)。
    float4x4 spotShadowMatrix0; // world→スポット clip(透視・標準 Z)
    float4x4 spotShadowMatrix1;
    float4x4 spotShadowMatrix2;
    float4x4 spotShadowMatrix3;
    uint spotShadowMapIndex0;
    uint spotShadowMapIndex1;
    uint spotShadowMapIndex2;
    uint spotShadowMapIndex3;
    uint spotShadowCount;            // 0 = スポットシャドウ無効
    float spotShadowInvResolution;   // 1/1024(PCF テクセル UV)
    uint pointShadowEnabled;         // 0/1(先頭ポイントライト)
    float pointShadowBias;           // 正規化距離単位の比較バイアス
    uint pointShadowMapIndex0;       // 面順 +X,-X,+Y,-Y,+Z,-Z(正規化距離 R16F)
    uint pointShadowMapIndex1;
    uint pointShadowMapIndex2;
    uint pointShadowMapIndex3;
    uint pointShadowMapIndex4;
    uint pointShadowMapIndex5;
    uint localShadowPad0;
    uint localShadowPad1;

    // ---- プローブボリューム GI(gi.bakevolume)。無効 index = 未ベイク(空 SH のまま)。 ----
    float3 probeGridOriginWs;   // プローブ(0,0,0) のワールド位置
    uint probeVolumeShIndex;    // SH9 アトラス(raw SRV。プローブ数×144B)
    float3 probeGridSpacingWs;  // プローブ間隔(軸別)
    uint probeGridCountX;
    uint probeGridCountY;
    uint probeGridCountZ;
    uint probePad0;
    uint probePad1;
};
ConstantBuffer<LightingPassConstants> gLightingConstants : register(b2);

// GlobalRootSignature の静的サンプラ s6 = 比較サンプラ(LessEqual・境界=白)。シャドウ PCF 用。
SamplerComparisonState gShadowCmpSampler : register(s6);

static const uint kInvalidResourceIndex = 0xFFFFFFFF;

// GlobalRootSignature の静的サンプラ s2 = LinearClamp(プリフィルタ済みキューブ / EnvBRDF LUT 用)。
SamplerState gIblLinearClampSampler : register(s2);

// ===== CSM シャドウ評価 =====

float4x4 GetShadowMatrix(uint cascade)
{
    switch (cascade)
    {
    case 0: return gLightingConstants.shadowMatrix0;
    case 1: return gLightingConstants.shadowMatrix1;
    case 2: return gLightingConstants.shadowMatrix2;
    default: return gLightingConstants.shadowMatrix3;
    }
}

uint GetShadowMapIndex(uint cascade)
{
    switch (cascade)
    {
    case 0: return gLightingConstants.shadowMapIndex0;
    case 1: return gLightingConstants.shadowMapIndex1;
    case 2: return gLightingConstants.shadowMapIndex2;
    default: return gLightingConstants.shadowMapIndex3;
    }
}

// スクリーン座標駆動の擬似乱数(interleaved gradient noise)。カスケード境界のディザ選択用。
// TAA(既定 ON)が時間方向に均して滑らかなブレンドに収束する。
float ShadowDitherNoise(float2 pixel)
{
    return frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
}

// 回転拡張 9 タップ PCF。中心(重み 2)+ 軸から 22.5° 回した半径 2 テクセルの 8 方向(重み 1)。
// 各タップはハードウェアのバイリニア比較(SampleCmp)なので実効フットプリントは約 6×6 テクセル。
// 軸非整列の回転配置で格子状のバンディングを散らし、最後に二乗して半影の中間調を引き締める
// (完全 lit / 完全影は不変・境界だけ暗側へ寄る = 接触部が締まって見える)。
static const float2 kShadowPcfTaps[8] = {
    float2( 1.848,  0.765), float2( 0.765,  1.848), float2(-0.765,  1.848), float2(-1.848,  0.765),
    float2(-1.848, -0.765), float2(-0.765, -1.848), float2( 0.765, -1.848), float2( 1.848, -0.765),
};

float SampleShadowPcf(uint mapIndex, float2 uv, float receiverDepth, float texelUv)
{
    DescriptorHandle<Texture2D<float>> handle = (DescriptorHandle<Texture2D<float>>)mapIndex;
    Texture2D<float> shadowMap = handle;

    float sum = 2.0 * shadowMap.SampleCmpLevelZero(gShadowCmpSampler, uv, receiverDepth);
    [unroll]
    for (uint i = 0; i < 8; ++i)
    {
        sum += shadowMap.SampleCmpLevelZero(gShadowCmpSampler, uv + kShadowPcfTaps[i] * texelUv, receiverDepth);
    }
    const float visibility = sum / 10.0;
    return visibility * visibility;
}

// 指定カスケードでの遮蔽率(1=lit)。outCoverage = max(|ndc.xy|)(選択・ブレンド判定用)。
// 法線オフセットバイアス: 受光点をカスケードのテクセルサイズに比例して法線方向へ押し出し、
// 斜面のシャドウアクネを防ぐ(バイアスがテクセル密度へ自動追従)。
float SampleCascade(uint cascade, float3 worldPos, float3 N, out float coverage)
{
    const float texelWorld = gLightingConstants.shadowTexelSizes[cascade];
    const float3 biased = worldPos + N * (texelWorld * gLightingConstants.shadowNormalBiasScale);
    const float4 clip = mul(GetShadowMatrix(cascade), float4(biased, 1.0)); // ortho なので w=1
    coverage = max(abs(clip.x), abs(clip.y));
    if (coverage >= 1.0 || clip.z <= 0.0 || clip.z >= 1.0)
    {
        return 1.0; // このカスケードの範囲外
    }
    const float2 uv = clip.xy * float2(0.5, -0.5) + 0.5;
    return SampleShadowPcf(GetShadowMapIndex(cascade), uv, clip.z, gLightingConstants.shadowInvResolution);
}

// カスケード選択: **ビュー深度 vs 分割距離**(スライス定義と同じ軸)。カスケード球は自分のスライスを
// 構造的に全被覆する(スフィア・フィットの定義)ので、深度選択なら被覆漏れは原理的に起きない。
// ※カバレッジ方式(投影して入った最初のカスケード)は不採用: 球はビューレイ上に浮くため、見下ろし視点で
//   近距離カスケードの柱が遠くの床をスタンプし、カスケード割当が U 字/リング状に崩れる(実測)。
uint SelectShadowCascade(float viewDepth)
{
    const uint count = gLightingConstants.shadowCascadeCount;
    [unroll]
    for (uint cascade = 0; cascade < 4; ++cascade)
    {
        if (cascade < count && viewDepth <= gLightingConstants.shadowSplits[cascade])
        {
            return cascade;
        }
    }
    return 0xFFFFFFFF; // 分割レンジ外(SDSM の可視レンジ外=描画対象が無いはずの深度)
}

// 太陽シャドウ(1=lit, 0=全遮蔽)。viewDepth = near/depth(reverse-Z の線形化)。
// 分割境界の末尾 20% はディザで確率的に次カスケードへ昇格させる(帯の中でブレンド率に応じた
// 割合のピクセルだけ次カスケードをサンプル)。1 ピクセル 1 カスケードで済み、TAA が均して
// 滑らかな遷移に収束する。shadowDistance 付近では距離フェードして「シャドウが突然切れる」のを隠す。
float ComputeSunShadow(float3 worldPos, float3 N, float viewDepth, float2 pixel)
{
    const uint count = gLightingConstants.shadowCascadeCount;
    if (count == 0)
    {
        return 1.0;
    }
    const float dist = length(worldPos - gViewParams.cameraWorldPos);
    const float fadeRange = max(gLightingConstants.shadowDistance * 0.1, 1e-3);
    const float distanceFade = saturate((gLightingConstants.shadowDistance - dist) / fadeRange);
    if (distanceFade <= 0.0)
    {
        return 1.0;
    }

    uint cascade = SelectShadowCascade(viewDepth);
    if (cascade == 0xFFFFFFFF)
    {
        return 1.0;
    }

    // 分割境界ディザ: スライス末尾 20% の帯で、ブレンド率を閾値に確率昇格。
    {
        const float splitFar = gLightingConstants.shadowSplits[cascade];
        const float splitNear = (cascade == 0) ? 0.0 : gLightingConstants.shadowSplits[cascade - 1];
        const float blendStart = lerp(splitNear, splitFar, 0.8);
        if (viewDepth > blendStart && cascade + 1 < count)
        {
            const float blend = saturate((viewDepth - blendStart) / max(splitFar - blendStart, 1e-4));
            if (ShadowDitherNoise(pixel) < blend)
            {
                ++cascade;
            }
        }
    }

    float coverage;
    float shadow = SampleCascade(cascade, worldPos, N, coverage);
    if (coverage >= 1.0)
    {
        // テクセルスナップ等でスライス境界ピクセルが球からわずかに外れた場合の安全フォールバック。
        if (cascade + 1 >= count)
        {
            return 1.0;
        }
        ++cascade;
        shadow = SampleCascade(cascade, worldPos, N, coverage);
        if (coverage >= 1.0)
        {
            return 1.0;
        }
    }

    return lerp(1.0, shadow, distanceFade);
}

// カスケードのティント色(0=赤 1=緑 2=青 3=黄)。
float3 CascadeTint(uint cascade)
{
    switch (cascade)
    {
    case 0: return float3(1.0, 0.2, 0.2);
    case 1: return float3(0.2, 1.0, 0.2);
    case 2: return float3(0.2, 0.4, 1.0);
    default: return float3(1.0, 1.0, 0.2);
    }
}

// ===== ローカルライトシャドウ(スポット/ポイント) =====

float4x4 GetSpotShadowMatrix(uint slot)
{
    switch (slot)
    {
    case 0: return gLightingConstants.spotShadowMatrix0;
    case 1: return gLightingConstants.spotShadowMatrix1;
    case 2: return gLightingConstants.spotShadowMatrix2;
    default: return gLightingConstants.spotShadowMatrix3;
    }
}

uint GetSpotShadowMapIndex(uint slot)
{
    switch (slot)
    {
    case 0: return gLightingConstants.spotShadowMapIndex0;
    case 1: return gLightingConstants.spotShadowMapIndex1;
    case 2: return gLightingConstants.spotShadowMapIndex2;
    default: return gLightingConstants.spotShadowMapIndex3;
    }
}

// スポットシャドウ(先頭 spotShadowCount 灯)。透視・標準 Z の 9 タップ PCF。
float ComputeSpotShadow(uint lightIndex, float3 worldPos, float3 N)
{
    if (lightIndex >= gLightingConstants.spotShadowCount)
    {
        return 1.0;
    }
    const float4 clip = mul(GetSpotShadowMatrix(lightIndex), float4(worldPos + N * 0.02, 1.0));
    if (clip.w <= 0.0)
    {
        return 1.0;
    }
    const float3 ndc = clip.xyz / clip.w;
    if (max(abs(ndc.x), abs(ndc.y)) >= 1.0 || ndc.z <= 0.0 || ndc.z >= 1.0)
    {
        return 1.0; // 円錐減衰が別途効くので範囲外は lit で問題ない
    }
    const float2 uv = ndc.xy * float2(0.5, -0.5) + 0.5;
    return SampleShadowPcf(GetSpotShadowMapIndex(lightIndex), uv, ndc.z, gLightingConstants.spotShadowInvResolution);
}

// ポイントシャドウの面基底(C++ ShadowRenderer の kFaces と**完全一致**。+X,-X,+Y,-Y,+Z,-Z)。
static const float3 kPointFaceRight[6] = {
    float3(0, 0, -1), float3(0, 0, 1), float3(1, 0, 0), float3(1, 0, 0), float3(1, 0, 0), float3(-1, 0, 0) };
static const float3 kPointFaceUp[6] = {
    float3(0, 1, 0), float3(0, 1, 0), float3(0, 0, -1), float3(0, 0, 1), float3(0, 1, 0), float3(0, 1, 0) };
static const float3 kPointFaceForward[6] = {
    float3(1, 0, 0), float3(-1, 0, 0), float3(0, 1, 0), float3(0, -1, 0), float3(0, 0, 1), float3(0, 0, -1) };

uint GetPointShadowMapIndex(uint face)
{
    switch (face)
    {
    case 0: return gLightingConstants.pointShadowMapIndex0;
    case 1: return gLightingConstants.pointShadowMapIndex1;
    case 2: return gLightingConstants.pointShadowMapIndex2;
    case 3: return gLightingConstants.pointShadowMapIndex3;
    case 4: return gLightingConstants.pointShadowMapIndex4;
    default: return gLightingConstants.pointShadowMapIndex5;
    }
}

// ポイントシャドウ(先頭 1 灯)。方向の主軸で面を選び、正規化距離を手動比較する。
float ComputePointShadow(uint lightIndex, float3 worldPos, float3 lightPos, float range)
{
    if (lightIndex != 0 || gLightingConstants.pointShadowEnabled == 0)
    {
        return 1.0;
    }
    const float3 d = worldPos - lightPos;
    const float3 ad = abs(d);
    uint face;
    if (ad.x >= ad.y && ad.x >= ad.z) { face = (d.x >= 0.0) ? 0 : 1; }
    else if (ad.y >= ad.z)            { face = (d.y >= 0.0) ? 2 : 3; }
    else                              { face = (d.z >= 0.0) ? 4 : 5; }

    // 90° 透視(cot=1): ndc = (right·d, up·d) / (forward·d)。レンダ側の面ビューと同じ式。
    const float f = max(dot(kPointFaceForward[face], d), 1e-6);
    const float2 ndc = float2(dot(kPointFaceRight[face], d), dot(kPointFaceUp[face], d)) / f;
    const float2 uv = ndc * float2(0.5, -0.5) + 0.5;

    DescriptorHandle<Texture2D<float>> handle = (DescriptorHandle<Texture2D<float>>)GetPointShadowMapIndex(face);
    Texture2D<float> distanceMap = handle;
    const float stored = distanceMap.SampleLevel(gIblLinearClampSampler, uv, 0); // 正規化距離(クリア=1=遮蔽なし)
    const float current = length(d) / max(range, 1e-4);
    return (current - gLightingConstants.pointShadowBias > stored) ? 0.0 : 1.0;
}

// ポイントライト1個ぶんの寄与(ブルート/クラスタ両経路で共有)。
float3 ShadePointLight(uint lightIndex, float3 N, float3 viewDir, float3 worldPos,
    float nDotV, float3 diffuseColor, float3 f0, float alpha)
{
    const GpuPointLight light = LoadPointLight(gLightingConstants.pointLightBufferIndex, lightIndex);
    const float3 toLight = light.position - worldPos;
    const float dist = length(toLight);
    const float3 lightDir = toLight / max(dist, 1e-4);
    const float attenuation = PointAttenuation(dist, light.radius);
    const float shadow = ComputePointShadow(lightIndex, worldPos, light.position, light.radius);
    return EvaluateDirectBrdf(N, viewDir, lightDir, nDotV, diffuseColor, f0, alpha)
        * light.color * (light.intensity * attenuation * shadow);
}

// スポットライト1個ぶんの寄与(距離減衰 × 円錐減衰)。
float3 ShadeSpotLight(uint lightIndex, float3 N, float3 viewDir, float3 worldPos,
    float nDotV, float3 diffuseColor, float3 f0, float alpha)
{
    const GpuSpotLight light = LoadSpotLight(gLightingConstants.spotLightBufferIndex, lightIndex);
    const float3 toLight = light.position - worldPos;
    const float dist = length(toLight);
    const float3 lightDir = toLight / max(dist, 1e-4);
    const float attenuation = PointAttenuation(dist, light.radius)
        * SpotConeAttenuation(light.direction, lightDir, light.cosInner, light.cosOuter);
    if (attenuation <= 0.0)
    {
        return 0.0;
    }
    const float shadow = ComputeSpotShadow(lightIndex, worldPos, N);
    return EvaluateDirectBrdf(N, viewDir, lightDir, nDotV, diffuseColor, f0, alpha)
        * light.color * (light.intensity * attenuation * shadow);
}

// ピクセルが属する froxel の線形インデックスを返す(reverse-Z 無限遠 → 線形 view 距離 = near/depth)。
uint ComputeClusterIndex(int2 pixel, float depth)
{
    const float viewZ = gLightingConstants.clusterZNear / depth;
    const float logRatio = log2(gLightingConstants.clusterZFar / gLightingConstants.clusterZNear);
    const float zScale = float(gLightingConstants.clusterGridZ) / logRatio;
    const float zBias = -float(gLightingConstants.clusterGridZ) * log2(gLightingConstants.clusterZNear) / logRatio;
    uint slice = uint(max(log2(viewZ) * zScale + zBias, 0.0));
    slice = min(slice, gLightingConstants.clusterGridZ - 1);
    const uint tileX = min(uint(pixel.x) / gLightingConstants.clusterTileSizePx, gLightingConstants.clusterGridX - 1);
    const uint tileY = min(uint(pixel.y) / gLightingConstants.clusterTileSizePx, gLightingConstants.clusterGridY - 1);
    return tileX + gLightingConstants.clusterGridX * (tileY + gLightingConstants.clusterGridY * slice);
}

[shader("vertex")]
FullscreenVsOut VsDeferredLighting(uint id : SV_VertexID)
{
    return MakeFullscreenTriangleVertex(id);
}

[shader("pixel")]
float4 PsDeferredLighting(FullscreenVsOut input) : SV_Target0
{
    const int2 pixel = int2(input.position.xy);

    DescriptorHandle<Texture2D<float4>> baseHandle = (DescriptorHandle<Texture2D<float4>>)gLightingConstants.baseColorIndex;
    DescriptorHandle<Texture2D<float4>> normalHandle = (DescriptorHandle<Texture2D<float4>>)gLightingConstants.normalIndex;
    DescriptorHandle<Texture2D<float4>> depthHandle = (DescriptorHandle<Texture2D<float4>>)gLightingConstants.depthIndex;
    Texture2D<float4> baseColorTex = baseHandle;
    Texture2D<float4> normalTex = normalHandle;
    Texture2D<float4> depthTex = depthHandle;

    const float depth = depthTex.Load(int3(pixel, 0)).x;
    const float3 baseColor = baseColorTex.Load(int3(pixel, 0)).rgb;

    // reverse-Z: 深度 0 = 遠平面 = ジオメトリ無し。背景はそのまま(クリア色)。
    if (depth <= 0.0)
    {
        return float4(baseColor, 1.0);
    }

    const float3 N = OctDecode(normalTex.Load(int3(pixel, 0)).xy);

    // 深度 + invViewProj でワールド座標を再構成する。
    const float2 ndc = input.uv * float2(2, -2) + float2(-1, 1);
    const float4 clip = float4(ndc, depth, 1.0);
    const float4 worldH = mul(gViewParams.invViewProj, clip);
    const float3 worldPos = worldH.xyz / worldH.w;

    // SSAO(XeGTAO)の可視率。環境光(間接光)にのみ乗算する(直接光は遮蔽計算済みのため対象外)。
    // ssaoIndex 無効(ReflectionProbe キャプチャ等の SSAO 省略パス)は遮蔽なし扱い。
    float aoVisibility = 1.0;
    if (gLightingConstants.ssaoIndex != kInvalidResourceIndex)
    {
        DescriptorHandle<Texture2D<uint>> ssaoHandle = (DescriptorHandle<Texture2D<uint>>)gLightingConstants.ssaoIndex;
        Texture2D<uint> ssaoTex = ssaoHandle;
        aoVisibility = saturate(float(ssaoTex.Load(int3(pixel, 0)).x) / 255.0);
    }

    // ---- 環境光(スカイライト IBL: SH diffuse + split-sum specular)。 ----
    DescriptorHandle<Texture2D<float4>> rmHandle = (DescriptorHandle<Texture2D<float4>>)gLightingConstants.rmIndex;
    Texture2D<float4> rmTex = rmHandle;
    const float2 rm = rmTex.Load(int3(pixel, 0)).xy;
    const float roughness = rm.x;
    const float metallic = rm.y;

    const float3 diffuseColor = baseColor * (1.0 - metallic);
    const float3 f0 = lerp(float3(0.04, 0.04, 0.04), baseColor, metallic);
    const float alpha = roughness * roughness;
    const float3 viewDir = normalize(gViewParams.cameraWorldPos - worldPos);
    const float nDotV = max(dot(N, viewDir), 1e-4);

    float3 ambient;
    if (gLightingConstants.skyIrradianceShIndex != kInvalidResourceIndex)
    {

        // ディフューズ: SH9 放射照度(cosine 畳み込み+1/π 込み)× ディフューズ色。
        // プローブボリューム(gi.bakevolume)がベイク済みなら、ボリューム内は 8 プローブ三線形の
        // 空間変化する放射照度を使う(境界の半セルで空 SH へフェード=継ぎ目なし)。
        float3 irradiance = EvaluateIrradianceSh(gLightingConstants.skyIrradianceShIndex, N);
        if (gLightingConstants.probeVolumeShIndex != kInvalidResourceIndex)
        {
            float volumeWeight;
            const float3 volumeIrradiance = SampleProbeVolume(
                gLightingConstants.probeVolumeShIndex,
                gLightingConstants.probeGridOriginWs, gLightingConstants.probeGridSpacingWs,
                uint3(gLightingConstants.probeGridCountX, gLightingConstants.probeGridCountY, gLightingConstants.probeGridCountZ),
                worldPos, N, volumeWeight);
            irradiance = lerp(irradiance, volumeIrradiance, volumeWeight);
        }
        const float3 diffuseIbl = diffuseColor * irradiance;

        // スペキュラ: プリフィルタ済みキューブ(ミップ=roughness)× EnvBRDF LUT(split-sum)。
        DescriptorHandle<TextureCube<float4>> envHandle = (DescriptorHandle<TextureCube<float4>>)gLightingConstants.prefilteredEnvIndex;
        TextureCube<float4> prefilteredEnv = envHandle;
        DescriptorHandle<Texture2D<float2>> lutHandle = (DescriptorHandle<Texture2D<float2>>)gLightingConstants.envBrdfLutIndex;
        Texture2D<float2> envBrdfLut = lutHandle;

        const float3 r = reflect(-viewDir, N);
        const float mip = roughness * float(gLightingConstants.prefilteredMipCount - 1);
        const float3 prefiltered = prefilteredEnv.SampleLevel(gIblLinearClampSampler, r, mip).rgb;
        const float2 envBrdf = envBrdfLut.SampleLevel(gIblLinearClampSampler, float2(nDotV, roughness), 0);
        const float3 specularIbl = prefiltered * (f0 * envBrdf.x + envBrdf.y);

        // AO はディフューズ/スペキュラ両方へ乗算(スペキュラ遮蔽の高品質化=SO 項は将来)。
        ambient = (diffuseIbl + specularIbl) * aoVisibility;
    }
    else
    {
        // スカイライト未キャプチャ時のフォールバック(従来の定数環境光)。
        ambient = baseColor * (0.03 * aoVisibility);
    }

    float3 lit = ambient;

    // ---- 平行光源(太陽)。件数が少ないのでクラスタ化しない(従来どおり全件ブルート)。 ----
    // CSM は先頭ライト(=太陽)のみ。shadowCascadeCount==0 なら ComputeSunShadow が 1 を返し旧挙動。
    // viewDepth = ビュー深度(reverse-Z 無限遠の線形化 near/depth)。カスケード選択に使う。
    const float shadowViewDepth = gLightingConstants.shadowNearPlane / depth;
    for (uint i = 0; i < gLightingConstants.directionalLightCount; ++i)
    {
        const GpuDirectionalLight light = LoadDirectionalLight(gLightingConstants.directionalLightBufferIndex, i);
        const float3 lightDir = normalize(-light.direction);
        const float shadow = (i == 0) ? ComputeSunShadow(worldPos, N, shadowViewDepth, input.position.xy) : 1.0;
        lit += EvaluateDirectBrdf(N, viewDir, lightDir, nDotV, diffuseColor, f0, alpha)
            * light.color * (light.intensity * shadow);
    }

    // ---- ローカルライト(ポイント+スポット)。useClusters=1 で froxel のライトリストのみ、0 で全ライトブルート。
    //      クラスタリストは bit31 で種別を区別する(立=スポット、無=ポイント)。 ----
    if (gLightingConstants.useClusters != 0)
    {
        const uint clusterIndex = ComputeClusterIndex(pixel, depth);
        DescriptorHandle<ByteAddressBuffer> cntHandle = (DescriptorHandle<ByteAddressBuffer>)gLightingConstants.clusterLightCountIndex;
        ByteAddressBuffer clusterCounts = cntHandle;
        DescriptorHandle<ByteAddressBuffer> idxHandle = (DescriptorHandle<ByteAddressBuffer>)gLightingConstants.clusterLightIndicesIndex;
        ByteAddressBuffer clusterIndices = idxHandle;

        const uint count = clusterCounts.Load(clusterIndex * 4);
        const uint listBase = clusterIndex * gLightingConstants.maxLightsPerCluster;
        for (uint k = 0; k < count; ++k)
        {
            const uint entry = clusterIndices.Load((listBase + k) * 4);
            if ((entry & 0x80000000u) != 0)
            {
                lit += ShadeSpotLight(entry & 0x7FFFFFFFu, N, viewDir, worldPos, nDotV, diffuseColor, f0, alpha);
            }
            else
            {
                lit += ShadePointLight(entry, N, viewDir, worldPos, nDotV, diffuseColor, f0, alpha);
            }
        }
    }
    else
    {
        for (uint j = 0; j < gLightingConstants.pointLightCount; ++j)
        {
            lit += ShadePointLight(j, N, viewDir, worldPos, nDotV, diffuseColor, f0, alpha);
        }
        for (uint s = 0; s < gLightingConstants.spotLightCount; ++s)
        {
            lit += ShadeSpotLight(s, N, viewDir, worldPos, nDotV, diffuseColor, f0, alpha);
        }
    }

    // ---- カスケード可視化(r.Shadow.Visualize): 受け持ちカスケードの色をティントする。 ----
    if (gLightingConstants.shadowDebugCascades != 0 && gLightingConstants.shadowCascadeCount != 0)
    {
        const uint cascade = SelectShadowCascade(shadowViewDepth);
        if (cascade != 0xFFFFFFFF)
        {
            lit = lerp(lit, CascadeTint(cascade) * max(dot(lit, float3(0.299, 0.587, 0.114)), 0.05), 0.5);
        }
    }

    return float4(lit, 1.0);
}
