// Deferred のライティングパス。フルスクリーン三角形で G-Buffer + 深度を読み、ライトを累積して
// オフスクリーン color へ書く。深度からワールド座標を再構成する(invViewProj)。
// ポイントライトは useClusters=1 で froxel のライトリストのみ走査する(Clustered Deferred。
// リストは ClusteredLighting.slang の CsBuildClusters/CsCullLights が構築する)。0 で全ライトブルート。
import ZnShaders.Scene.PerView;
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.Core.Normal;   // OctDecode(G-Buffer 法線)
import ZnShaders.Core.View;     // ワールド座標復元
import ZnShaders.Core.Color;    // LumaRec601(カスケード可視化)
import ZnShaders.Shading.Brdf;  // SpecularEnergyCompensation(GGX 多重散乱の補償乗数)
import ZnShaders.Shading.DeferredCommon;
import ZnShaders.Shading.Subsurface; // 肌: G-Buffer0 alpha 復号 / Burley 透過
import ZnShaders.Shading.Foliage;    // 植生: G-Buffer0 alpha 復号 / 葉の透過
import ZnShaders.Shading.ClearCoat;  // クリアコート: G-Buffer0 alpha の印 / G-Buffer2 b,a / 2 つ目の鏡面ローブ
import ZnShaders.Shading.GBufferEmissive; // G-Buffer3(エミッシブ + マテリアル AO)/ Unlit の印
import ZnShaders.Shading.SceneLighting; // LightingPassConstants + CSM/雲影/クラスタ/ローカルライト評価(水面 forward と共有)

ConstantBuffer<LightingPassConstants> gLightingConstants : register(b2);

// GlobalRootSignature の静的サンプラ s6 = 比較サンプラ(LessEqual・境界=白)。シャドウ PCF 用。


// GlobalRootSignature の静的サンプラ s2 = LinearClamp(プリフィルタ済みキューブ / EnvBRDF LUT 用)。
SamplerState gIblLinearClampSampler : register(s2);

// ===== CSM シャドウ評価 =====

// 肌の拡散放射照度を SSS パス用 UAV へ書く(sssDiffuseUavIndex 有効時のみ呼ぶ。非肌/背景は 0 を書く =
// トランジェントテクスチャは未初期化のため全画素書き込みが必須)。
void WriteSubsurfaceDiffuse(int2 pixel, float3 irradiance)
{
    DescriptorHandle<RWTexture2D<float4>> uavHandle = (DescriptorHandle<RWTexture2D<float4>>)gLightingConstants.sssDiffuseUavIndex;
    RWTexture2D<float4> uav = uavHandle;
    uav[pixel] = float4(irradiance, 0.0);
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
    const float4 baseColorSample = baseColorTex.Load(int3(pixel, 0));
    // ライティング内訳ビュー(30/31)はアルベドを中間グレーへ潰す。**背景(depth<=0)の早期 return より後**で
    // 潰すと空まで灰色になるので、ここでは潰さず下のジオメトリ分岐に入ってから差し替える。
    const uint debugLighting = gLightingConstants.debugLightingMode;
    const bool neutralAlbedo = DebugLightingNeutralAlbedo(debugLighting);
    float3 baseColor = baseColorSample.rgb;

    // サブサーフェス(肌): alpha ≤ 0.75 が肌画素(Subsurface.slang)。分離は UAV が供給されたときだけ
    // (プローブキャプチャ/r.SSS 0 は肌も通常ライティング = ぼかし無しの Lambert)。
    // ニュートラルアルベドのビューでは肌/植生の特殊項も落とす(一様な面として光だけを見るため)。
    const bool sssSplit = gLightingConstants.sssDiffuseUavIndex != kInvalidResourceIndex;
    const bool isSubsurface = sssSplit && !neutralAlbedo && IsSubsurfacePixel(baseColorSample.a);
    // 植生(Foliage.slang): alpha ∈ [0.5, 0.75] = 葉。透過量を復号し、各光源で背面光の透過項を足す。
    const bool isFoliage = !neutralAlbedo && IsFoliagePixel(baseColorSample.a);
    const float foliageTranslucency = isFoliage ? DecodeFoliageTranslucency(baseColorSample.a) : 0.0;
    // クリアコート(ClearCoat.slang): alpha = 192/255 の印。量/粗さは G-Buffer2 の b/a(下で読む)。
    // Lighting Only(完全拡散)ではコートも落とす(鏡面ローブそのものなので)。
    const bool isClearCoat = !neutralAlbedo && debugLighting != kDebugLightingOnly && IsClearCoatPixel(baseColorSample.a);

    // reverse-Z: 深度 0 = 遠平面 = ジオメトリ無し。背景はそのまま(クリア色)。
    if (depth <= 0.0)
    {
        if (sssSplit)
        {
            WriteSubsurfaceDiffuse(pixel, float3(0.0, 0.0, 0.0));
        }
        return float4(baseColor, 1.0);
    }

    // ここから先はジオメトリのある画素のみ。ニュートラルアルベド(30/31)を適用する。
    if (neutralAlbedo)
    {
        baseColor = float3(0.18, 0.18, 0.18); // 18% 中間グレー(露出の基準面)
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

    // G-Buffer3(GBufferEmissiveAoUnlit.md): rgb = エミッシブ(シーンカラーの空間)/ a = マテリアル AO。無効 = エミッシブ 0・AO 1。
    float4 emissiveAo = kGBufferEmissiveClear;
    if (gLightingConstants.gbufferEmissiveIndex != kInvalidResourceIndex)
    {
        DescriptorHandle<Texture2D<float4>> emissiveHandle = (DescriptorHandle<Texture2D<float4>>)gLightingConstants.gbufferEmissiveIndex;
        Texture2D<float4> emissiveTex = emissiveHandle;
        emissiveAo = emissiveTex.Load(int3(pixel, 0));
    }
    // Unlit: ライティングを全部飛ばして Unlit の色(= Emissive ピン)だけを出す(肌の分離も無し)。
    if (IsUnlitPixel(baseColorSample.a))
    {
        if (sssSplit)
        {
            WriteSubsurfaceDiffuse(pixel, float3(0.0, 0.0, 0.0));
        }
        return float4(emissiveAo.rgb, 1.0);
    }
    // マテリアル AO は SSAO と **min** で合成する(同じ凹みを両方が拾うと掛け算では二重に暗くなる。AO = 1 なら従来と同じ値)。
    // 掛かる範囲は SSAO と同じ(環境光・肌の環境拡散。直接光には掛けない)。
    aoVisibility = min(aoVisibility, saturate(emissiveAo.a));

    // ---- 環境光(スカイライト IBL: SH diffuse + split-sum specular)。 ----
    DescriptorHandle<Texture2D<float4>> rmHandle = (DescriptorHandle<Texture2D<float4>>)gLightingConstants.rmIndex;
    Texture2D<float4> rmTex = rmHandle;
    const float4 rm = rmTex.Load(int3(pixel, 0));
    // ラフネスの下限(perceptual 0.045 ≈ alpha 0.002)。alpha=0 は D_GGX の上限クランプ値だけが残る
    // サブピクセルのスパイク(点光源で TAA が拾う火花)になるので、G-Buffer の値をここで丸める
    // (書き込み側は cook 産マテリアル DXIL なので読み側で統一する)。
    // Lighting Only(30)は鏡面ハイライトを消して完全拡散にする(光と影の分布だけが残る)。
    // Detail Lighting(31)は粗さ/金属度を保つ = ニュートラル面に法線マップと鏡面が出る。
    const float baseRoughness = (debugLighting == kDebugLightingOnly) ? 1.0 : max(rm.x, 0.045);
    const float metallic = (debugLighting == kDebugLightingOnly) ? 0.0 : rm.y;
    // クリアコートの量/粗さ(非コート画素は G-Buffer2 の b/a が 0 でも印で 0 に固定する)。
    const float clearCoat = isClearCoat ? rm.z : 0.0;
    const float clearCoatRoughness = clamp(rm.w, kClearCoatMinRoughness, 1.0);
    const float clearCoatAlpha = ClearCoatAlpha(rm.w);
    // 下地はコート層の散乱ぶん粗くなる(コート無しなら baseRoughness のまま)。
    const float roughness = ClearCoatBaseRoughness(baseRoughness, clearCoatRoughness, clearCoat);

    // 肌画素は拡散を lit から抜く(diffuseColor=0)。拡散放射照度は sssIrradiance に集めて UAV へ出し、
    // SSS パスがぼかしてからアルベド(baseColor×(1-metallic))を掛けて加算する。
    const float3 diffuseColor = isSubsurface ? float3(0.0, 0.0, 0.0) : baseColor * (1.0 - metallic);
    // 下地の F0。コートの下では「コート→下地」の界面になるので誘電体の F0 は下がる(金属はほぼ不変)。
    const float3 f0 = ClearCoatBaseF0(lerp(float3(0.04, 0.04, 0.04), baseColor, metallic), clearCoat);
    float3 sssIrradiance = float3(0.0, 0.0, 0.0);
    // 肌の二層鏡面(sssSpecularLobe = 粗さ倍率 0 / 1 / ローブ 1 の重み)。非肌は単層(lobeMix=0)。
    // IBL は 2 回評価せず、混合比で補間した実効粗さ 1 本で引く(プローブ合成を 2 度回さないための近似)。
    float alpha = roughness * roughness;
    float alpha1 = alpha;
    float lobeMix = 0.0;
    float roughnessIbl = roughness;
    if (isSubsurface && gLightingConstants.sssSpecularLobe.z > 0.0)
    {
        const float roughness0 = clamp(roughness * gLightingConstants.sssSpecularLobe.x, 0.045, 1.0);
        const float roughness1 = clamp(roughness * gLightingConstants.sssSpecularLobe.y, 0.045, 1.0);
        lobeMix = saturate(gLightingConstants.sssSpecularLobe.z);
        alpha = roughness0 * roughness0;
        alpha1 = roughness1 * roughness1;
        roughnessIbl = lerp(roughness0, roughness1, lobeMix);
    }
    // マテリアルの追加厚み(G-Buffer 7bit。0 = 幾何厚みのみ)。
    const float pinThicknessWs = isSubsurface ? DecodeSubsurfaceThickness(baseColorSample.a) * gLightingConstants.sssThicknessScaleWs : 0.0;
    const float3 viewDir = normalize(gViewParams.cameraWorldPos - worldPos);
    const float nDotV = max(dot(N, viewDir), 1e-4);

    // ---- 拡散アンビエント(放射照度)。プローブボリューム(gi.bakevolume)はスカイライトと独立に効く。
    // 優先順: ボリューム内 = プローブ(空間変化) → ボリューム外/未ベイク = 空 SH → どちらも無ければ 0(影は黒)。
    // 定数環境光フォールバックは持たない(物理的に不正。環境光が要ればスカイライト or gi.bakevolume)。
    float3 diffuseIrradiance = float3(0.0, 0.0, 0.0);
    float skyVisibility = 1.0; // スペキュラ IBL(空キューブ)の遮蔽率(プローブが焼いた空可視率)
    float giVolumeWeight = 0.0; // 拡散にボリュームが効いている割合(反射プローブの SH 上書きを抑える)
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
        giVolumeWeight = volumeWeight;
        // 空可視率はそのまま使わず √ で緩める(モンテカルロの半球平均は鏡面ローブより過大に遮蔽するため)。
        skyVisibility = lerp(1.0, sqrt(saturate(volumeSkyVisibility * 2.0)), volumeWeight);
    }
    else if (hasSkySh)
    {
        diffuseIrradiance = EvaluateIrradianceSh(gLightingConstants.skyIrradianceShIndex, N);
    }
    // ---- スペキュラのスカイ基底(プリフィルタ済みキューブ)。ローカルプローブが上へ重なる。 ----
    const float3 reflectionDir = reflect(-viewDir, N);
    const float specularMip = roughnessIbl * float(gLightingConstants.prefilteredMipCount - 1);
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
        ? ComputeClusterIndex(gLightingConstants, pixel, depth) : 0xFFFFFFFFu;
    float4 ssrReflection = float4(0.0, 0.0, 0.0, 0.0);
    if (gLightingConstants.ssrReflectionIndex != kInvalidResourceIndex)
    {
        Texture2D<float4> ssrTex = (DescriptorHandle<Texture2D<float4>>)gLightingConstants.ssrReflectionIndex;
        ssrReflection = ssrTex.Load(int3(pixel, 0));
    }
    EvaluateAmbientIbl(gLightingConstants, gIblLinearClampSampler, worldPos, N, reflectionDir, roughnessIbl, ambientClusterIndex,
        ssrReflection, diffuseIrradiance, skySpecularRadiance, skyVisibility, giVolumeWeight,
        ambientIrradiance, ambientSpecularRadiance);

    // ---- 環境光のエネルギー分割(Fdez-Agüera 2019。Brdf.slang ComputeIblEnergySplit)。 ----
    // split-sum LUT 1 枚から、鏡面の単一散乱 FssEss・多重散乱 FmsEms・拡散へ渡す残り kD を
    // 一つの式で得る。鏡面が持ち去った分だけ拡散が減るので、合計が入射を超えない
    // (従来は grazing で Fresnel が 1 へ近づいても拡散が満額残り、輪郭が白く浮いていた)。
    // 屋内のシーン映り込みの残り(プローブ範囲外)は SSR で解く方針(スカイ項は空可視率で減衰済み)。
    // LUT が無ければ鏡面 0・拡散素通し(分割なし)で従来どおり。
    //
    // 直接光は放射輝度と放射照度を分けて持てないのでこの分割が成立しない。そちらは
    // 解析光源向けの補償乗数(SpecularEnergyCompensation)を 1 画素 1 回求めて全灯へ渡す。
    // E は F = 1 としたときの方向アルベドで、Schlick 分解の scale + bias がそのままそれに当たる。
    // なお LUT の G は IBL 向けの k = a/2 近似で、直接光の SpecularV とは別物。厳密には E が一致しないが、
    // LUT を 1 枚で兼用するのは実時間実装の通例で、補償乗数としての誤差は roughness 全域で小さい。
    float3 specularIbl = float3(0.0, 0.0, 0.0);
    float3 energyCompensation = float3(1.0, 1.0, 1.0);
    float3 ambientDiffuseWeight = float3(1.0, 1.0, 1.0);
    // クリアコートの環境光: コート粗さの mip で放射輝度を別に引き(空 + プローブ + SSR を下地と同じ層構造で)、
    // split-sum LUT を (N·V, コート粗さ)・F0 = 0.04 で評価する。下地の環境光(拡散 + 鏡面)は (1 - Fc(N·V)) で減衰。
    float3 coatSpecularIbl = float3(0.0, 0.0, 0.0);
    float coatBaseAttenuation = 1.0;
    if (gLightingConstants.envBrdfLutIndex != kInvalidResourceIndex)
    {
        DescriptorHandle<Texture2D<float2>> lutHandle = (DescriptorHandle<Texture2D<float2>>)gLightingConstants.envBrdfLutIndex;
        Texture2D<float2> envBrdfLut = lutHandle;
        const float2 envBrdf = envBrdfLut.SampleLevel(gIblLinearClampSampler, float2(nDotV, roughnessIbl), 0);
        const IblEnergySplit split = ComputeIblEnergySplit(f0, roughnessIbl, nDotV, envBrdf);
        // 多重散乱分はローブが広がっているので、プリフィルタ放射輝度ではなく放射照度で拾う。
        specularIbl = ambientSpecularRadiance * split.singleScatterSpecular
            + ambientIrradiance * split.multiScatterSpecular;
        ambientDiffuseWeight = split.diffuseWeight;
        energyCompensation = SpecularEnergyCompensation(f0, envBrdf.x + envBrdf.y);

        if (clearCoat > 0.0)
        {
            float3 skyCoatRadiance = float3(0.0, 0.0, 0.0);
            if (gLightingConstants.prefilteredEnvIndex != kInvalidResourceIndex)
            {
                DescriptorHandle<TextureCube<float4>> envHandle = (DescriptorHandle<TextureCube<float4>>)gLightingConstants.prefilteredEnvIndex;
                TextureCube<float4> prefilteredEnv = envHandle;
                const float coatMip = clearCoatRoughness * float(gLightingConstants.prefilteredMipCount - 1);
                skyCoatRadiance = prefilteredEnv.SampleLevel(gIblLinearClampSampler, reflectionDir, coatMip).rgb;
            }
            float3 coatIrradianceUnused;
            float3 coatSpecularRadiance;
            EvaluateAmbientIbl(gLightingConstants, gIblLinearClampSampler, worldPos, N, reflectionDir, clearCoatRoughness, ambientClusterIndex,
                ssrReflection, diffuseIrradiance, skyCoatRadiance, skyVisibility, giVolumeWeight,
                coatIrradianceUnused, coatSpecularRadiance);
            const float2 envBrdfCoat = envBrdfLut.SampleLevel(gIblLinearClampSampler, float2(nDotV, clearCoatRoughness), 0);
            coatSpecularIbl = coatSpecularRadiance * ClearCoatSpecularIbl(clearCoat, nDotV, envBrdfCoat, coatBaseAttenuation);
        }
    }

    // 拡散に回る放射照度(= 鏡面が持ち去った残り)。肌の sssIrradiance も同じ量を見る。
    const float3 ambientDiffuseIrradiance = ambientIrradiance * ambientDiffuseWeight;
    const float3 diffuseIbl = diffuseColor * ambientDiffuseIrradiance;

    // AO はディフューズ/スペキュラ両方へ乗算(スペキュラ遮蔽の高品質化=SO 項は将来)。
    // Direct Only(32)は環境光の寄与をここで断つ(IBL / GI プローブ / SSR がまとめて落ちる)。
    const bool dropIndirect = debugLighting == kDebugLightingDirectOnly;
    const float3 ambient = dropIndirect ? float3(0.0, 0.0, 0.0)
        : ((diffuseIbl + specularIbl) * coatBaseAttenuation + coatSpecularIbl) * aoVisibility;
    if (!dropIndirect)
    {
        sssIrradiance += ambientDiffuseIrradiance * aoVisibility; // 肌: 環境拡散もぼかし対象(非肌では捨てる)
    }

    float3 lit = ambient;

    // ---- 平行光源(太陽)。件数が少ないのでクラスタ化しない(従来どおり全件ブルート)。 ----
    // CSM は先頭ライト(=太陽)のみ。shadowCascadeCount==0 なら ComputeSunShadow が 1 を返し旧挙動。
    // viewDepth = ビュー距離(透視 = near/depth、正射影 = 線形)。カスケード選択に使う。
    const float shadowViewDepth = ShadowViewDistance(gLightingConstants, depth);
    // Indirect Only(33)は直接光を 1 灯も足さない(環境光/GI/SSR だけが残る)。
    const uint directionalCount = (debugLighting == kDebugLightingIndirectOnly)
        ? 0u : gLightingConstants.directionalLightCount;
    for (uint i = 0; i < directionalCount; ++i)
    {
        const GpuDirectionalLight light = LoadDirectionalLight(gLightingConstants.directionalLightBufferIndex, i);
        const float3 lightDir = normalize(-light.direction);
        float geomThicknessWs = -1.0;
        float shadow = 1.0;
        float cloudShadow = 1.0;
        if (i == 0)
        {
            shadow = ComputeSunShadow(gLightingConstants, gIblLinearClampSampler, worldPos, N, shadowViewDepth, input.position.xy, geomThicknessWs);
            cloudShadow = SampleCloudShadow(gLightingConstants, gIblLinearClampSampler, worldPos);
        }
        // 先頭ライト = 太陽は大気透過率を掛ける(2 灯目以降は補助光扱いでそのまま)。
        const float3 lightColor = (i == 0) ? light.color * gLightingConstants.sunTransmittance : light.color;
        // 太陽円盤(角半径): 鏡面だけ代表方向 + エネルギー正規化(拡散/影は中心方向のまま。点/スポットの球面光源と同じ扱い)。
        float sunSpecWiden;
        const float3 sunSpecDir = DirectionalLightSpecularDir(N, viewDir, lightDir, light.angularRadius, sunSpecWiden);
        lit += AccumulateDirectLight(N, viewDir, lightDir, nDotV, diffuseColor, f0, alpha, alpha1, lobeMix,
            lightColor * (light.intensity * shadow * cloudShadow), sssIrradiance,
            sunSpecDir, sunSpecWiden, energyCompensation, clearCoat, clearCoatAlpha);
        // 葉の透過(背面光): 影は掛ける(太陽の CSM は葉単位の遮蔽を含む。透過は「日の当たる葉」だけが光る)。
        if (isFoliage)
        {
            lit += FoliageTransmission(N, viewDir, lightDir, foliageTranslucency, baseColor,
                lightColor * (light.intensity * shadow * cloudShadow));
        }
        // 肌の透過(背面光): シャドウマップ深度差 = 光が通った肉の厚み(+マテリアル追加厚み)で Burley 透過率。
        // 表面の影は掛けない(厚みが遮蔽の表現そのもの)。雲影は光源側の減光なので掛ける。
        if (isSubsurface && gLightingConstants.sssTransmissionScale > 0.0)
        {
            sssIrradiance += SkinTransmission(gLightingConstants, N, viewDir, lightDir, geomThicknessWs, pinThicknessWs,
                lightColor * (light.intensity * cloudShadow));
        }
    }

    // ---- ローカルライト(ポイント+スポット)。useClusters=1 で froxel のライトリストのみ、0 で全ライトブルート。
    //      クラスタリストは bit31 で種別を区別する(立=スポット、無=ポイント)。 ----
    if (debugLighting == kDebugLightingIndirectOnly)
    {
        // 直接光なし(間接光のみ)。ローカルライトの走査も行わない。
    }
    else if (gLightingConstants.useClusters != 0)
    {
        const uint clusterIndex = ComputeClusterIndex(gLightingConstants, pixel, depth);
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
                lit += ShadeSpotLight(gLightingConstants, gIblLinearClampSampler, entry & 0x7FFFFFFFu, N, viewDir, worldPos, nDotV, diffuseColor, f0, alpha, alpha1, lobeMix, isSubsurface, pinThicknessWs, sssIrradiance, foliageTranslucency, baseColor, energyCompensation, clearCoat, clearCoatAlpha);
            }
            else
            {
                lit += ShadePointLight(gLightingConstants, gIblLinearClampSampler, entry, N, viewDir, worldPos, nDotV, diffuseColor, f0, alpha, alpha1, lobeMix, isSubsurface, pinThicknessWs, sssIrradiance, foliageTranslucency, baseColor, energyCompensation, clearCoat, clearCoatAlpha);
            }
        }
    }
    else
    {
        for (uint j = 0; j < gLightingConstants.pointLightCount; ++j)
        {
            lit += ShadePointLight(gLightingConstants, gIblLinearClampSampler, j, N, viewDir, worldPos, nDotV, diffuseColor, f0, alpha, alpha1, lobeMix, isSubsurface, pinThicknessWs, sssIrradiance, foliageTranslucency, baseColor, energyCompensation, clearCoat, clearCoatAlpha);
        }
        for (uint s = 0; s < gLightingConstants.spotLightCount; ++s)
        {
            lit += ShadeSpotLight(gLightingConstants, gIblLinearClampSampler, s, N, viewDir, worldPos, nDotV, diffuseColor, f0, alpha, alpha1, lobeMix, isSubsurface, pinThicknessWs, sssIrradiance, foliageTranslucency, baseColor, energyCompensation, clearCoat, clearCoatAlpha);
        }
    }

    // エミッシブ(照明とは独立に足す。単位はシーンカラーの空間 = 半透明の forward と同じ)。
    lit += emissiveAo.rgb;

    // ---- カスケード可視化(r.Shadow.Visualize): 受け持ちカスケードの色をティントする。 ----
    if (gLightingConstants.shadowDebugCascades != 0 && gLightingConstants.shadowCascadeCount != 0)
    {
        const uint cascade = SelectShadowCascade(gLightingConstants, shadowViewDepth);
        if (cascade != 0xFFFFFFFF)
        {
            lit = lerp(lit, CascadeTint(cascade) * max(LumaRec601(lit), 0.05), 0.5);
        }
    }

    if (sssSplit)
    {
        WriteSubsurfaceDiffuse(pixel, isSubsurface ? sssIrradiance : float3(0.0, 0.0, 0.0));
    }

    return float4(lit, 1.0);
}
