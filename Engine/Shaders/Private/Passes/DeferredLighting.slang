// Deferred のライティングパス。フルスクリーン三角形で G-Buffer + 深度を読み、ライトを累積して
// オフスクリーン color へ書く。深度からワールド座標を再構成する(invViewProj)。
// ポイントライトは useClusters=1 で froxel のライトリストのみ走査する(Clustered Deferred。
// リストは ClusteredLighting.slang の CsBuildClusters/CsCullLights が構築する)。0 で全ライトブルート。
import ZnShaders.Scene.PerView;
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.Core.Normal;   // OctDecode(G-Buffer 法線)
import ZnShaders.Core.View;     // ワールド座標復元
import ZnShaders.Core.Color;    // LumaRec601(カスケード可視化)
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

    // スカイライト(IBL。SkyLightFeature 所有の永続リソース。未キャプチャ=invalid はアンビエント無し=影は黒)
    uint skyIrradianceShIndex;  // 放射照度 SH9(float4×9 raw バッファ。cosine 畳み込み+1/π 込み)
    uint prefilteredEnvIndex;   // GGX プリフィルタ済みキューブ(TextureCube、ミップ=roughness)
    uint envBrdfLutIndex;       // split-sum 第 2 項 LUT(RG16F、UV=(NoV, roughness))
    uint prefilteredMipCount;

    // ローカル反射プローブ(GpuReflectionProbe 96B × count の raw バッファ。ready のみ・サイズ降順)。
    // 影響形状(Sphere/Box)内をペインターズ合成(後勝ち=小プローブ優先)、範囲外はスカイ IBL へフェード。
    uint reflectionProbeBufferIndex;
    uint reflectionProbeCount;
    // クラスタ割り当て(useClusters かつ有効時。無効 = 全プローブをブルート走査)。
    uint clusterProbeCountIndex;
    uint clusterProbeIndicesIndex;

    uint maxProbesPerCluster;
    // SSR term(RGBA16F: rgb=放射輝度, a=信頼度)。反射の**最上層**(プローブ/スカイの上)。無効 = Off。
    uint ssrReflectionIndex;
    uint _iblPad1;
    uint _iblPad2;

    // スポットライト(GpuSpotLight 配列 SRV=64B)。ポイントと同型でクラスタ/ブルート走査する。
    uint spotLightBufferIndex;
    uint spotLightCount;
    uint pad2; // 16B 境界合わせ(C++ ミラーの sizeof 一致条件)

    // ---- CSM(太陽=先頭 DirectionalLight のみ)。shadowCascadeCount==0 でシャドウ無効。 ----
    // 行列は world→シャドウ clip(ortho・標準 Z: 近=0)。カスケード選択は **ビュー深度 vs 分割距離**
    // (SelectShadowCascade が shadowSplits と比較)。カバレッジ方式は見下ろし視点で割当が崩れるため不採用。
    float4x4 shadowMatrices[4]; // 各カスケードの world→シャドウ clip
    float4 shadowTexelSizes;     // 各カスケードのワールドテクセルサイズ(法線オフセットバイアス用)
    float4 shadowSplits;         // 各カスケードの far 分割距離(ビュー深度)。選択はこれとの比較で行う
    uint4 shadowMapIndices;      // 各カスケードの深度マップ SRV(.x..w = cascade 0..3)
    uint shadowCascadeCount;
    float shadowNormalBiasScale; // 法線オフセット = texelWorldSize × これ
    float shadowDistance;        // 以遠はシャドウをフェードアウト
    float shadowInvResolution;   // 1/解像度(PCF のテクセル UV)

    // 真 SDSM(GPU フィット): カスケード行列/texel/分割を CPU 定数でなく GPU フィットバッファから読む
    // (同フレームの CsShadowCascadeFit が書く = CPU 側 shadowMatrices/TexelSizes/Splits は未充填)。
    // 0xFFFFFFFF = 無効(従来の定数)。レイアウトは ShadowCascadeFit.slang(256B/cascade)。
    uint shadowFitSrv;
    float shadowRangeNear;       // カスケード 0 の near 分割(CPU フィット時。GPU フィット時は fit +76 が真実)
    uint _shadowPad1;
    uint _shadowPad2;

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
    float spotShadowNormalOffset; // スポット PCF の受光点法線オフセット(ワールド)
    uint debugPad2;            // 16B 境界合わせ(C++ ミラーの sizeof 一致条件)

    // ---- ローカルライトシャドウ(スポット=バッファ先頭 4 灯 / ポイント=先頭 1 灯)。 ----
    // ライト index との対応は「GPU バッファ順の先頭 N」(C++ ShadowRenderer::AddLocalLightShadowPasses と同順)。
    float4x4 spotShadowMatrices[4]; // world→スポット clip(透視・標準 Z)
    uint4 spotShadowMapIndices;      // 各スロットの深度マップ SRV(.x..w = slot 0..3)
    uint spotShadowCount;            // 0 = スポットシャドウ無効
    float spotShadowInvResolution;   // 1/1024(PCF テクセル UV)
    uint pointShadowEnabled;         // 0/1(先頭ポイントライト)
    float pointShadowBias;           // 正規化距離単位の比較バイアス
    // 面順 +X,-X,+Y,-Y,+Z,-Z の距離マップ SRV。uint4×2(32B)= 6 面 + 末尾 2 要素は未使用パディング。
    uint4 pointShadowMapIndices[2];

    // ---- 適応プローブボリューム GI(gi.bakevolume・ブリック方式)。無効 index = 未ベイク。 ----
    // データ契約は DeferredCommon.SampleProbeVolumeAdaptive を参照(インデックス格子+ブリックメタ+プール)。
    float3 probeGridOriginWs;   // インデックス格子の原点
    uint probeIndexGridIndex;   // セル→ブリックのインデックス格子(raw SRV)。無効=未ベイク

    float probeCellSizeWs;      // インデックスセル寸(= 3 × 最小プローブ間隔)
    uint probeIndexGridOffset;  // 格子先頭バイトオフセット(トランジェント内)
    uint probeBrickMetaIndex;   // ブリックメタ(float4{origin,spacing} 配列 SRV)
    uint probeBrickMetaOffset;  // メタ先頭バイトオフセット

    uint probePoolIndex;        // プローブプール(160B/プローブ: SH9+validity)
    uint probeGridCountX;       // インデックス格子のセル数
    uint probeGridCountY;
    uint probeGridCountZ;

    float probeNormalBiasWs;    // 法線方向のサンプルオフセット(リーク抑制)
    uint probePad0;
    uint probePad1;
    uint probePad2;
};
ConstantBuffer<LightingPassConstants> gLightingConstants : register(b2);

// GlobalRootSignature の静的サンプラ s6 = 比較サンプラ(LessEqual・境界=白)。シャドウ PCF 用。
SamplerComparisonState gShadowCmpSampler : register(s6);

static const uint kInvalidResourceIndex = 0xFFFFFFFF;

// GlobalRootSignature の静的サンプラ s2 = LinearClamp(プリフィルタ済みキューブ / EnvBRDF LUT 用)。
SamplerState gIblLinearClampSampler : register(s2);

// ===== CSM シャドウ評価 =====

// スクリーン座標駆動の擬似乱数(interleaved gradient noise)。カスケード境界のディザ選択用。
// TAA(既定 ON)が時間方向に均して滑らかなブレンドに収束する。
float ShadowDitherNoise(float2 pixel)
{
    return frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
}

// 回転拡張 9 タップ PCF。中心(重み 2)+ 軸から 22.5° 回した半径 2 テクセルの 8 方向(重み 1)。
// 各タップはハードウェアのバイリニア比較(SampleCmp)なので実効フットプリントは約 6×6 テクセル。
// 軸非整列の回転配置で格子状のバンディングを散らす。返り値は PCF 平均そのもの(= 可視率の
// 不偏推定)。二乗等の後処理で締めると AO/GI の暗化と重なって半影が沈むため行わない。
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
    return sum / 10.0;
}

// 指定カスケードでの遮蔽率(1=lit)。outCoverage = max(|ndc.xy|)(選択・ブレンド判定用)。
// 法線オフセットバイアス: 受光点をカスケードのテクセルサイズに比例して法線方向へ押し出し、
// 斜面のシャドウアクネを防ぐ(バイアスがテクセル密度へ自動追従)。
// 真 SDSM モードか(カスケード行列/texel/分割は GPU フィットバッファが真実)。
bool UseShadowFit()
{
    return gLightingConstants.shadowFitSrv != 0xFFFFFFFFu;
}

// フィットバッファのカスケード far 分割距離(+68。ShadowCascadeFit.slang のレイアウト)。
float ShadowCascadeSplit(uint cascade)
{
    if (UseShadowFit())
    {
        ByteAddressBuffer fit = (DescriptorHandle<ByteAddressBuffer>)gLightingConstants.shadowFitSrv;
        return asfloat(fit.Load(cascade * 256 + 68));
    }
    return gLightingConstants.shadowSplits[cascade];
}

// カスケードの near 分割距離(スライス下端。+76 / CPU は cascade 0 = shadowRangeNear、他は前段の far)。
// SDSM ではカスケード 0 の下端がカメラ near ではなく可視レンジ下端(rangeNear)になる。0 を使うと
// 帯域(スライス末尾 20%)がスライス実長ではなく [0, far] 基準に広がり、カスケード 0 の大部分が
// ディザ帯になっていた。
float ShadowCascadeSplitNear(uint cascade)
{
    if (UseShadowFit())
    {
        ByteAddressBuffer fit = (DescriptorHandle<ByteAddressBuffer>)gLightingConstants.shadowFitSrv;
        return asfloat(fit.Load(cascade * 256 + 76));
    }
    return (cascade == 0) ? gLightingConstants.shadowRangeNear : gLightingConstants.shadowSplits[cascade - 1];
}

float SampleCascade(uint cascade, float3 worldPos, float3 N, out float coverage)
{
    float texelWorld = gLightingConstants.shadowTexelSizes[cascade];
    float4 clip;
    if (UseShadowFit())
    {
        ByteAddressBuffer fit = (DescriptorHandle<ByteAddressBuffer>)gLightingConstants.shadowFitSrv;
        const uint base = cascade * 256;
        texelWorld = asfloat(fit.Load(base + 64));
        const float3 biasedFit = worldPos + N * (texelWorld * gLightingConstants.shadowNormalBiasScale);
        const float4 col0 = asfloat(fit.Load4(base + 0));
        const float4 col1 = asfloat(fit.Load4(base + 16));
        const float4 col2 = asfloat(fit.Load4(base + 32));
        const float4 col3 = asfloat(fit.Load4(base + 48));
        clip = col0 * biasedFit.x + col1 * biasedFit.y + col2 * biasedFit.z + col3;
    }
    else
    {
        const float3 biased = worldPos + N * (texelWorld * gLightingConstants.shadowNormalBiasScale);
        clip = mul(gLightingConstants.shadowMatrices[cascade], float4(biased, 1.0)); // ortho なので w=1
    }
    coverage = max(abs(clip.x), abs(clip.y));
    if (coverage >= 1.0 || clip.z <= 0.0 || clip.z >= 1.0)
    {
        return 1.0; // このカスケードの範囲外
    }
    const float2 uv = clip.xy * float2(0.5, -0.5) + 0.5;
    return SampleShadowPcf(gLightingConstants.shadowMapIndices[cascade], uv, clip.z, gLightingConstants.shadowInvResolution);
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
        if (cascade < count && viewDepth <= ShadowCascadeSplit(cascade))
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
    // 昇格先(次カスケード)の球は自スライスを構造的に被覆する保証が無い(隣接スライスの球は大きめだが
    // フラスタム縁では外れ得る)ので、昇格先が被覆しなければ **選択カスケードへ戻す**(そちらは構造的に
    // 被覆)。昇格先→さらに次、へ落とすと確実に範囲外 = 光漏れ画素になる。
    const uint selectedCascade = cascade;
    {
        const float splitFar = ShadowCascadeSplit(cascade);
        const float splitNear = ShadowCascadeSplitNear(cascade);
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
        if (cascade != selectedCascade)
        {
            // 昇格先が被覆しない → 選択カスケード(構造的に被覆)で評価し直す。
            cascade = selectedCascade;
        }
        else
        {
            // テクセルスナップ等でスライス境界ピクセルが球からわずかに外れた場合の安全フォールバック。
            if (cascade + 1 >= count)
            {
                return 1.0;
            }
            ++cascade;
        }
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

// スポットシャドウ(先頭 spotShadowCount 灯)。透視・標準 Z の 9 タップ PCF。
float ComputeSpotShadow(uint lightIndex, float3 worldPos, float3 N)
{
    if (lightIndex >= gLightingConstants.spotShadowCount)
    {
        return 1.0;
    }
    const float4 clip = mul(gLightingConstants.spotShadowMatrices[lightIndex], float4(worldPos + N * gLightingConstants.spotShadowNormalOffset, 1.0));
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
    return SampleShadowPcf(gLightingConstants.spotShadowMapIndices[lightIndex], uv, ndc.z, gLightingConstants.spotShadowInvResolution);
}

// ポイントシャドウの面基底(C++ ShadowRenderer の kFaces と**完全一致**。+X,-X,+Y,-Y,+Z,-Z)。
static const float3 kPointFaceRight[6] = {
    float3(0, 0, -1), float3(0, 0, 1), float3(1, 0, 0), float3(1, 0, 0), float3(1, 0, 0), float3(-1, 0, 0) };
static const float3 kPointFaceUp[6] = {
    float3(0, 1, 0), float3(0, 1, 0), float3(0, 0, -1), float3(0, 0, 1), float3(0, 1, 0), float3(0, 1, 0) };
static const float3 kPointFaceForward[6] = {
    float3(1, 0, 0), float3(-1, 0, 0), float3(0, 1, 0), float3(0, -1, 0), float3(0, 0, 1), float3(0, 0, -1) };

// ポイント面(0..5)の距離マップ SRV。uint4×2 パッキング(face>>2 = 配列, face&3 = 成分)。
uint GetPointShadowMapIndex(uint face)
{
    return gLightingConstants.pointShadowMapIndices[face >> 2][face & 3];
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
    // キャスタ側(LocalShadowRenderer)は range = max(radius, 0.25) で正規化して格納している。
    // 同じ下限クランプを掛けないと radius < 0.25 のライトで分母がずれ、全面誤シャドウになる。
    const float current = length(d) / max(range, 0.25);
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

//----------------------------------------------------------------------
// ローカル反射プローブ(Sphere/Box 影響形状・ネスト対応)
//
// CPU が**影響サイズ降順**に詰めた配列を順に走査し、lerp のペインターズ合成(後勝ち)で累積する。
// 大→小の順なので「大きい部屋プローブの内側に置いた小プローブが勝つ」ネストが自然に成立する。
// 重みは境界の内側 transitionDistance 幅で 1→0 のフェード(境界の継ぎ目なし)。
//----------------------------------------------------------------------

struct ReflectionProbeRecord // GpuReflectionProbe(96B)のミラー。レイアウトは C++ と一致必須
{
    float3 position;
    float invTransition;
    float3 boxHalfExtents;
    uint shape;          // 0=Sphere 1=Box(shapeAndMips 下位 8bit)
    uint mipCount;       // per-probe prefiltered mip 数(解像度可変。shapeAndMips bit8-15)
    float3 basisRight;
    float influenceRadius;
    float3 basisUp;
    uint prefilteredCubeSrv;
    float3 basisForward;
    uint shSrv;
    float3 captureOffsetWorld; // キャプチャ点 - position(パララックスの視点)
    float brightness;
};

ReflectionProbeRecord LoadReflectionProbe(uint bufferIndex, uint probeIndex)
{
    ByteAddressBuffer buffer = (DescriptorHandle<ByteAddressBuffer>)bufferIndex;
    const uint base = probeIndex * 96;
    ReflectionProbeRecord record;
    record.position = asfloat(buffer.Load3(base + 0));
    record.invTransition = asfloat(buffer.Load(base + 12));
    record.boxHalfExtents = asfloat(buffer.Load3(base + 16));
    const uint shapeAndMips = buffer.Load(base + 28);
    record.shape = shapeAndMips & 0xFF;
    record.mipCount = (shapeAndMips >> 8) & 0xFF;
    record.basisRight = asfloat(buffer.Load3(base + 32));
    record.influenceRadius = asfloat(buffer.Load(base + 44));
    record.basisUp = asfloat(buffer.Load3(base + 48));
    record.prefilteredCubeSrv = buffer.Load(base + 60);
    record.basisForward = asfloat(buffer.Load3(base + 64));
    record.shSrv = buffer.Load(base + 76);
    record.captureOffsetWorld = asfloat(buffer.Load3(base + 80));
    record.brightness = asfloat(buffer.Load(base + 92));
    return record;
}

// 影響重み(0=範囲外 〜 1=完全内側)。境界から transitionDistance 内側でフェードする。
float ComputeReflectionProbeWeight(ReflectionProbeRecord probe, float3 worldPos)
{
    if (probe.shape == 0)
    {
        // Sphere: 半径境界からのフェード。
        const float distance = length(worldPos - probe.position);
        return saturate((probe.influenceRadius - distance) * probe.invTransition);
    }
    // Box: プローブローカル(basis = 回転の転置)での各軸残距離の最小 = 最も境界に近い軸でフェード。
    const float3 offset = worldPos - probe.position;
    const float3 local = abs(float3(
        dot(probe.basisRight, offset), dot(probe.basisUp, offset), dot(probe.basisForward, offset)));
    const float3 remain = probe.boxHalfExtents - local;
    return saturate(min(remain.x, min(remain.y, remain.z)) * probe.invTransition);
}

/**
* パララックス補正: キューブマップは**キャプチャ点から見た方向**の記録なので、そのまま反射方向で引くと
* 映り込みが受光面の位置に追従しない(壁に寄っても映り込みが動かない)。影響形状(Sphere/Box)を
* プロキシジオメトリとして反射レイ(worldPos + t·R)を内側から交差させ、キャプチャ点(= プローブ位置)
* から交点への方向でキューブを引く。重み > 0(= 形状の内側)でのみ呼ばれる前提(交差 t は常に正)。
*/
float3 ParallaxCorrectReflection(ReflectionProbeRecord probe, float3 worldPos, float3 reflectionDir)
{
    if (probe.shape == 0)
    {
        // Sphere: |o + t·d| = r の正根(o = キャプチャ点相対の始点、d = 単位方向)。
        const float3 origin = worldPos - probe.position;
        const float b = dot(origin, reflectionDir);
        const float c = dot(origin, origin) - probe.influenceRadius * probe.influenceRadius;
        const float t = -b + sqrt(max(b * b - c, 0.0));
        // 方向 = 交点 - キャプチャ点(captureOffset で撮影位置がずれていても視点が一致する)。
        return origin + reflectionDir * t - probe.captureOffsetWorld; // 正規化不要(キューブ引きは方向のみ)
    }
    // Box: プローブローカルへ回し、AABB [-h, +h] からの脱出 t(slab 法の遠側)を取る。
    // 方向成分 0 は ±inf に発散するが max/min が自然に無視する(IEEE)。
    const float3 offset = worldPos - probe.position;
    const float3 localPos = float3(
        dot(probe.basisRight, offset), dot(probe.basisUp, offset), dot(probe.basisForward, offset));
    const float3 localDir = float3(
        dot(probe.basisRight, reflectionDir), dot(probe.basisUp, reflectionDir), dot(probe.basisForward, reflectionDir));
    const float3 planeA = (probe.boxHalfExtents - localPos) / localDir;
    const float3 planeB = (-probe.boxHalfExtents - localPos) / localDir;
    const float3 furthest = max(planeA, planeB);
    const float t = min(furthest.x, min(furthest.y, furthest.z));
    const float3 hitLocal = localPos + localDir * t;
    // ローカル交点をワールドへ戻し、キャプチャ点からの方向にする。
    return probe.basisRight * hitLocal.x + probe.basisUp * hitLocal.y + probe.basisForward * hitLocal.z
        - probe.captureOffsetWorld;
}

/**
* ローカルプローブ込みのアンビエント(拡散放射照度 + 鏡面プリフィルタ)。スカイを基底レイヤーに、
* サイズ降順のプローブを重み lerp で上へ重ねる。skySpecularVisibility はスカイ項のみに掛ける
* (プローブはシーンを焼いているので空可視率で減衰させない)。
*/
void EvaluateAmbientIbl(float3 worldPos, float3 N, float3 reflectionDir, float roughness, uint clusterIndex,
    float4 ssr, float3 skyIrradiance, float3 skySpecular, float skySpecularVisibility,
    out float3 outIrradiance, out float3 outSpecular)
{
    outIrradiance = skyIrradiance;
    outSpecular = skySpecular * skySpecularVisibility;
    if (gLightingConstants.reflectionProbeBufferIndex == kInvalidResourceIndex)
    {
        // プローブ無しでも SSR は最上層として効く(信頼度 lerp)。
        outSpecular = lerp(outSpecular, ssr.rgb, ssr.a);
        return;
    }

    // クラスタリスト(useClusters 時)か全プローブブルートか。どちらもリスト順 = サイズ降順が保存
    // されている(カリング CS が配列順 append)ので、ペインターズ合成(後勝ち)がそのまま成立する。
    const bool clustered = clusterIndex != 0xFFFFFFFFu
        && gLightingConstants.clusterProbeCountIndex != kInvalidResourceIndex;
    uint loopCount = gLightingConstants.reflectionProbeCount;
    if (clustered)
    {
        DescriptorHandle<ByteAddressBuffer> cntHandle = (DescriptorHandle<ByteAddressBuffer>)gLightingConstants.clusterProbeCountIndex;
        ByteAddressBuffer probeCounts = cntHandle;
        loopCount = min(probeCounts.Load(clusterIndex * 4), gLightingConstants.maxProbesPerCluster);
    }

    // クラスタリストのハンドルはループ外で 1 回(clustered=false のときは未使用のまま)。
    ByteAddressBuffer probeIndices = (DescriptorHandle<ByteAddressBuffer>)
        (clustered ? gLightingConstants.clusterProbeIndicesIndex : gLightingConstants.reflectionProbeBufferIndex);
    for (uint i = 0; i < loopCount; ++i)
    {
        uint probeIndex = i;
        if (clustered)
        {
            probeIndex = probeIndices.Load((clusterIndex * gLightingConstants.maxProbesPerCluster + i) * 4);
        }
        const ReflectionProbeRecord probe = LoadReflectionProbe(gLightingConstants.reflectionProbeBufferIndex, probeIndex);
        const float weight = ComputeReflectionProbeWeight(probe, worldPos);
        if (weight <= 0.0)
        {
            continue;
        }
        DescriptorHandle<TextureCube<float4>> cubeHandle = (DescriptorHandle<TextureCube<float4>>)probe.prefilteredCubeSrv;
        TextureCube<float4> prefiltered = cubeHandle;
        // パララックス補正した方向 + per-probe の mip 数(解像度可変)で引く。
        const float3 correctedDir = ParallaxCorrectReflection(probe, worldPos, reflectionDir);
        const float probeMip = roughness * float(max(probe.mipCount, 1) - 1);
        const float3 probeSpecular = prefiltered.SampleLevel(gIblLinearClampSampler, correctedDir, probeMip).rgb
            * probe.brightness;
        const float3 probeIrradiance = EvaluateIrradianceSh(probe.shSrv, N) * probe.brightness;
        outSpecular = lerp(outSpecular, probeSpecular, weight);
        outIrradiance = lerp(outIrradiance, probeIrradiance, weight);
    }

    // SSR = 反射の最上層(信頼度 lerp)。外れた画素は上で合成したプローブ/スカイが残る = 層構造。
    outSpecular = lerp(outSpecular, ssr.rgb, ssr.a);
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
    const float3 worldPos = WorldPositionFromUv(gViewParams.invViewProj, input.uv, depth);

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

    // ---- 拡散アンビエント(放射照度)。プローブボリューム(gi.bakevolume)はスカイライトと独立に効く。
    // 優先順: ボリューム内 = プローブ(空間変化) → ボリューム外/未ベイク = 空 SH → どちらも無ければ 0(影は黒)。
    // 定数環境光フォールバックは持たない(物理的に不正。環境光が要ればスカイライト or gi.bakevolume)。
    float3 diffuseIrradiance = float3(0.0, 0.0, 0.0);
    float skyVisibility = 1.0; // スペキュラ IBL(空キューブ)の遮蔽率(プローブが焼いた空可視率)
    const bool hasSkySh = gLightingConstants.skyIrradianceShIndex != kInvalidResourceIndex;
    if (gLightingConstants.probeIndexGridIndex != kInvalidResourceIndex)
    {
        float volumeWeight;
        float volumeSkyVisibility;
        const float3 volumeIrradiance = SampleProbeVolumeAdaptive(
            gLightingConstants.probeIndexGridIndex, gLightingConstants.probeIndexGridOffset,
            gLightingConstants.probeBrickMetaIndex, gLightingConstants.probeBrickMetaOffset,
            gLightingConstants.probePoolIndex,
            gLightingConstants.probeGridOriginWs, gLightingConstants.probeCellSizeWs,
            uint3(gLightingConstants.probeGridCountX, gLightingConstants.probeGridCountY, gLightingConstants.probeGridCountZ),
            worldPos, N, viewDir, gLightingConstants.probeNormalBiasWs, volumeWeight, volumeSkyVisibility);
        // 境界の半セル/無効プローブでは、空 SH があれば空へ、無ければ 0 へフェード(継ぎ目なし)。
        const float3 outside = hasSkySh ? EvaluateIrradianceSh(gLightingConstants.skyIrradianceShIndex, N) : float3(0.0, 0.0, 0.0);
        diffuseIrradiance = lerp(outside, volumeIrradiance, volumeWeight);
        // 空可視率はそのまま使わず √ で緩める(モンテカルロの半球平均は鏡面ローブより過大に遮蔽するため)。
        skyVisibility = lerp(1.0, sqrt(saturate(volumeSkyVisibility * 2.0)), volumeWeight);
    }
    else if (hasSkySh)
    {
        diffuseIrradiance = EvaluateIrradianceSh(gLightingConstants.skyIrradianceShIndex, N);
    }
    // ---- スペキュラのスカイ基底(プリフィルタ済みキューブ)。ローカルプローブが上へ重なる。 ----
    const float3 reflectionDir = reflect(-viewDir, N);
    const float specularMip = roughness * float(gLightingConstants.prefilteredMipCount - 1);
    float3 skySpecularRadiance = float3(0.0, 0.0, 0.0);
    if (gLightingConstants.prefilteredEnvIndex != kInvalidResourceIndex)
    {
        DescriptorHandle<TextureCube<float4>> envHandle = (DescriptorHandle<TextureCube<float4>>)gLightingConstants.prefilteredEnvIndex;
        TextureCube<float4> prefilteredEnv = envHandle;
        skySpecularRadiance = prefilteredEnv.SampleLevel(gIblLinearClampSampler, reflectionDir, specularMip).rgb;
    }

    // ---- ローカル反射プローブ合成(サイズ降順のペインターズ = ネスト対応)。拡散はボリューム/スカイの
    //      結果を基底に、鏡面はスカイ放射輝度を基底に、影響内のプローブが lerp で上書きする。
    //      空可視率はスカイ項のみに掛ける(プローブはシーンを焼いている=空遮蔽の概念が既に入っている)。 ----
    float3 ambientIrradiance;
    float3 ambientSpecularRadiance;
    const uint ambientClusterIndex = gLightingConstants.useClusters != 0
        ? ComputeClusterIndex(pixel, depth) : 0xFFFFFFFFu;
    float4 ssrReflection = float4(0.0, 0.0, 0.0, 0.0);
    if (gLightingConstants.ssrReflectionIndex != kInvalidResourceIndex)
    {
        Texture2D<float4> ssrTex = (DescriptorHandle<Texture2D<float4>>)gLightingConstants.ssrReflectionIndex;
        ssrReflection = ssrTex.Load(int3(pixel, 0));
    }
    EvaluateAmbientIbl(worldPos, N, reflectionDir, roughness, ambientClusterIndex,
        ssrReflection, diffuseIrradiance, skySpecularRadiance, skyVisibility,
        ambientIrradiance, ambientSpecularRadiance);
    const float3 diffuseIbl = diffuseColor * ambientIrradiance;

    // ---- スペキュラ IBL(合成済み放射輝度 × EnvBRDF LUT・split-sum)。LUT が無ければ 0。 ----
    // 屋内のシーン映り込みの残り(プローブ範囲外)は SSR 導入で解く方針(スカイ項は空可視率で減衰済み)。
    float3 specularIbl = float3(0.0, 0.0, 0.0);
    if (gLightingConstants.envBrdfLutIndex != kInvalidResourceIndex)
    {
        DescriptorHandle<Texture2D<float2>> lutHandle = (DescriptorHandle<Texture2D<float2>>)gLightingConstants.envBrdfLutIndex;
        Texture2D<float2> envBrdfLut = lutHandle;
        const float2 envBrdf = envBrdfLut.SampleLevel(gIblLinearClampSampler, float2(nDotV, roughness), 0);
        specularIbl = ambientSpecularRadiance * (f0 * envBrdf.x + envBrdf.y);
    }

    // AO はディフューズ/スペキュラ両方へ乗算(スペキュラ遮蔽の高品質化=SO 項は将来)。
    const float3 ambient = (diffuseIbl + specularIbl) * aoVisibility;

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
            lit = lerp(lit, CascadeTint(cascade) * max(LumaRec601(lit), 0.05), 0.5);
        }
    }

    return float4(lit, 1.0);
}
