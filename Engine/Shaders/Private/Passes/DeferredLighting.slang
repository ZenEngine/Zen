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
import ZnShaders.Scene.ZenMaterial;        // gLinearClamp(s2 の静的サンプラの正典)
import ZnShaders.Shading.ForwardLighting; // ForwardSurfaceRadiance(テスト用 PS: 遅延との一致を RendererTests が固定する)
import ZnShaders.Shading.SceneLighting; // LightingPassConstants + CSM/雲影/クラスタ/ローカルライト評価(水面 forward と共有)

ConstantBuffer<LightingPassConstants> gLightingConstants : register(b2);

// GlobalRootSignature の静的サンプラ s6 = 比較サンプラ(LessEqual・境界=白)。シャドウ PCF 用。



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

    // 検査の自己検証(r.Debug.InjectNaN): 画面中央の 1 画素だけ NaN にする。数値検査(ViewMode 26 + RenderCheck の palette)が
    // 本番の経路(ライティング → 半透明・水 → シーンカラー)を通った 1 画素の NaN を拾えることを確かめる。
    if (gLightingConstants.debugInjectNaN != 0)
    {
        uint width;
        uint height;
        depthTex.GetDimensions(width, height);
        if (all(uint2(pixel) == uint2(width / 2, height / 2)))
        {
            const float nan = asfloat(0x7FC00000u);
            return float4(nan, nan, nan, 1.0);
        }
    }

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
    // クリアコートの量/粗さ。G-Buffer2 の b/a は肌画素ではプロファイルの枠番号と 1 − Scale なので、
    // 量も粗さも**印の内側**で読む(肌の b/a をコートとして読まない)。
    const float clearCoat = isClearCoat ? rm.z : 0.0;
    const float clearCoatRoughnessRaw = isClearCoat ? rm.w : 0.0;
    const float clearCoatRoughness = clamp(clearCoatRoughnessRaw, kClearCoatMinRoughness, 1.0);
    const float clearCoatAlpha = ClearCoatAlpha(clearCoatRoughnessRaw);

    // ---- 肌: その画素のプロファイル(SubsurfaceScattering.md §8.1 / §8.4)----
    // G-Buffer の枠番号で表から 1 要素を読み、値を光のループへ引数で渡す(直接光・ローカルライト・透過のどれも
    // SkinLightParams を受け取る = 画素ごとのプロファイルが全経路に届く)。表が無い(無効な SRV)ときは、パス定数に入っている
    // 既定のプロファイル。Subsurface Scale s は「肌らしさの強さ」: 二層鏡面と透過を s で弱め、s = 0 で既定の
    // シェーディングモデルと同じ結果になる(ぼかしの半径は SSS パス側)。
    SkinLightParams skin = DefaultSkinLightParams(gLightingConstants);
    float3 skinSpecularLobe = gLightingConstants.sssSpecularLobe;
    float skinThicknessScaleWs = gLightingConstants.sssThicknessScaleWs;
    bool skinAlbedoPrePost = false; // アルベドの掛け方(プロファイル。表なし = Post)
    if (isSubsurface)
    {
        const float subsurfaceScale = DecodeSubsurfaceScale(rm.w);
        if (gLightingConstants.sssProfileBufferIndex != kInvalidResourceIndex)
        {
            const SubsurfaceProfileGpu profile = LoadSubsurfaceProfile(
                gLightingConstants.sssProfileBufferIndex, DecodeSubsurfaceProfileSlot(rm.z));
            skin.diffusionDistanceWs = profile.diffusionDistance;
            skin.transmissionScale = profile.transmission;
            skin.shadowThicknessScale = profile.shadowThickness;
            skin.transmissionTint = profile.transmissionTint;
            skin.transmissionNormalScale = profile.transmissionNormalScale;
            skinAlbedoPrePost = profile.albedoMode == kSubsurfaceAlbedoModePrePost;
            skinSpecularLobe = float3(profile.roughness0, profile.roughness1, profile.lobeMix);
            skinThicknessScaleWs = profile.thicknessScale;
        }
        // 透過の d は触らない(厚み / d。d を 0 へ寄せると 0/0 になる)。強さだけを s で切る。
        skin.transmissionScale *= subsurfaceScale;
        skinSpecularLobe = float3(
            lerp(1.0, skinSpecularLobe.x, subsurfaceScale),
            lerp(1.0, skinSpecularLobe.y, subsurfaceScale),
            skinSpecularLobe.z * subsurfaceScale);
    }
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
    if (isSubsurface && skinSpecularLobe.z > 0.0)
    {
        const float roughness0 = clamp(roughness * skinSpecularLobe.x, 0.045, 1.0);
        const float roughness1 = clamp(roughness * skinSpecularLobe.y, 0.045, 1.0);
        lobeMix = saturate(skinSpecularLobe.z);
        alpha = roughness0 * roughness0;
        alpha1 = roughness1 * roughness1;
        roughnessIbl = lerp(roughness0, roughness1, lobeMix);
    }
    // マテリアルの追加厚み(G-Buffer 7bit。0 = 幾何厚みのみ)。
    const float pinThicknessWs = isSubsurface ? DecodeSubsurfaceThickness(baseColorSample.a) * skinThicknessScaleWs : 0.0;
    const float3 viewDir = normalize(gViewParams.cameraWorldPos - worldPos);
    const float nDotV = max(dot(N, viewDir), 1e-4);

    // ---- 環境光(GI ボリューム / 空 SH の拡散 + 空のプリフィルタ + 反射プローブ + SSR + split-sum の分割)。
    //      forward(半透明)と共有の SceneLighting.EvaluateAmbientLighting(LitTranslucency.md §2.1)。 ----
    const uint ambientClusterIndex = gLightingConstants.useClusters != 0
        ? ComputeClusterIndex(gLightingConstants, pixel, depth) : 0xFFFFFFFFu;
    float4 ssrReflection = float4(0.0, 0.0, 0.0, 0.0);
    if (gLightingConstants.ssrReflectionIndex != kInvalidResourceIndex)
    {
        Texture2D<float4> ssrTex = (DescriptorHandle<Texture2D<float4>>)gLightingConstants.ssrReflectionIndex;
        ssrReflection = ssrTex.Load(int3(pixel, 0));
    }
    const AmbientLighting ambientLighting = EvaluateAmbientLighting(gLightingConstants, gLinearClamp, worldPos, N, viewDir, nDotV,
        f0, roughnessIbl, ambientClusterIndex, ssrReflection);
    const float3 ambientIrradiance = ambientLighting.irradiance;
    const float3 specularIbl = ambientLighting.specularIbl;
    const float3 energyCompensation = ambientLighting.energyCompensation;
    const float3 ambientDiffuseWeight = ambientLighting.diffuseWeight;

    // クリアコートの環境光: コート粗さの mip で放射輝度を別に引き(空 + プローブ + SSR を下地と同じ層構造で)、
    // split-sum LUT を (N·V, コート粗さ)・F0 = 0.04 で評価する。下地の環境光(拡散 + 鏡面)は (1 - Fc(N·V)) で減衰。
    float3 coatSpecularIbl = float3(0.0, 0.0, 0.0);
    float coatBaseAttenuation = 1.0;
    if (clearCoat > 0.0 && gLightingConstants.envBrdfLutIndex != kInvalidResourceIndex)
    {
        const float3 reflectionDir = reflect(-viewDir, N);
        float3 coatIrradianceUnused;
        float3 coatSpecularRadiance;
        EvaluateAmbientIbl(gLightingConstants, gLinearClamp, worldPos, N, reflectionDir, clearCoatRoughness, ambientClusterIndex,
            ssrReflection, ambientLighting.baseDiffuseIrradiance,
            SampleSkySpecularRadiance(gLightingConstants, gLinearClamp, reflectionDir, clearCoatRoughness),
            ambientLighting.skyVisibility, ambientLighting.giVolumeWeight, coatIrradianceUnused, coatSpecularRadiance);
        Texture2D<float2> envBrdfLut = (DescriptorHandle<Texture2D<float2>>)gLightingConstants.envBrdfLutIndex;
        const float2 envBrdfCoat = envBrdfLut.SampleLevel(gLinearClamp, float2(nDotV, clearCoatRoughness), 0);
        coatSpecularIbl = coatSpecularRadiance * ClearCoatSpecularIbl(clearCoat, nDotV, envBrdfCoat, coatBaseAttenuation);
    }

    // 拡散に回る放射照度(= 鏡面が持ち去った残り)。肌の sssIrradiance も同じ量を見る。
    const float3 ambientDiffuseIrradiance = ambientIrradiance * ambientDiffuseWeight;
    const float3 diffuseIbl = diffuseColor * ambientDiffuseIrradiance;

    // AO はディフューズ/スペキュラ両方へ乗算(スペキュラ遮蔽の高品質化=SO 項は将来)。
    // Direct Only(32)は環境光の寄与をここで断つ(IBL / GI プローブ / SSR がまとめて落ちる)。
    const bool dropIndirect = debugLighting == kDebugLightingDirectOnly;
    const float3 ambient = dropIndirect ? float3(0.0, 0.0, 0.0)
        : ((diffuseIbl + specularIbl) * coatBaseAttenuation + coatSpecularIbl) * aoVisibility;
    float3 foliageAmbient = float3(0.0, 0.0, 0.0); // 葉の環境光の透過(下で求める。Direct Only では 0)
    if (!dropIndirect)
    {
        sssIrradiance += ambientDiffuseIrradiance * aoVisibility; // 肌: 環境拡散もぼかし対象(非肌では捨てる)
        // 環境光の透過(§8.3): 拡散の環境光(GI ボリューム → 空 SH)を裏側(−N)でもう 1 回引き、厚みの透過率を掛けて足す。
        // 厚みはピンの追加厚みだけ(環境光には深度差が無い)。ピン 0 は足さない(厚い胴体が一律に光らない)。
        // 空可視率(AO)は表側の値を流用する。裏側の遮蔽は分からないので、強さは定数で抑える。
        if (isSubsurface && pinThicknessWs > 0.0 && skin.transmissionScale > 0.0 && gLightingConstants.sssAmbientTransmission > 0.0)
        {
            float backSkyVisibility;
            float backGiVolumeWeight;
            const float3 backIrradiance = EvaluateAmbientDiffuseBase(gLightingConstants, worldPos, -N, viewDir,
                backSkyVisibility, backGiVolumeWeight);
            sssIrradiance += backIrradiance * BurleyTransmittance(pinThicknessWs, skin.diffusionDistanceWs) * skin.transmissionTint
                * (skin.transmissionScale * gLightingConstants.sssAmbientTransmission * aoVisibility);
        }
        // 葉の環境光の透過: 直接光(FoliageTransmission)と同じく裏から抜ける光を、拡散の環境光を裏側(−N)で引いて足す。
        // 葉は薄いので、引く点は面の裏側へ押し出す(視線も裏返す = −N と −V でバイアス)。AO は表側の値を流用する。
        if (isFoliage && foliageTranslucency > 0.0)
        {
            float backSkyVisibility;
            float backGiVolumeWeight;
            const float3 backIrradiance = EvaluateAmbientDiffuseBase(gLightingConstants, worldPos, -N, -viewDir,
                backSkyVisibility, backGiVolumeWeight);
            foliageAmbient = FoliageAmbientTransmission(foliageTranslucency, baseColor, backIrradiance) * aoVisibility;
        }
    }

    float3 lit = ambient + foliageAmbient;
    float2 sunThicknessDebug = float2(0.0, 0.0); // x = 厚み [m] / y = 情報あり

    // ---- 平行光源(太陽)。件数が少ないのでクラスタ化しない(従来どおり全件ブルート)。 ----
    // CSM は先頭ライト(=太陽)のみ。shadowCascadeCount==0 なら ComputeSunShadow が 1 を返し旧挙動。
    // viewDepth = ビュー距離(透視 = near/depth、正射影 = 線形)。カスケード選択に使う。
    const float shadowViewDepth = ShadowViewDistance(gLightingConstants, depth);
    // Indirect Only(33)は直接光を 1 灯も足さない(環境光/GI/SSR だけが残る)。
    const uint directionalCount = (debugLighting == kDebugLightingIndirectOnly)
        ? 0u : gLightingConstants.directionalLightCount;
    for (uint i = 0; i < directionalCount; ++i)
    {
        // 入射(方向・影付き放射輝度・太陽円盤の代表方向)は forward と共有(SceneLighting.EvaluateDirectionalLight)。
        float3 lightDir;
        float3 shadowedRadiance;
        float3 unshadowedRadiance;
        float geomThicknessWs;
        float3 sunSpecDir;
        float sunSpecWiden;
        EvaluateDirectionalLight(gLightingConstants, gLinearClamp, i, worldPos, N, viewDir, shadowViewDepth, input.position.xy,
            lightDir, shadowedRadiance, unshadowedRadiance, geomThicknessWs, sunSpecDir, sunSpecWiden,
            isSubsurface ? skin.thicknessTaps : 1u); // 肌だけ厚みを複数タップで平均する(§8.7)
        lit += AccumulateDirectLight(N, viewDir, lightDir, nDotV, diffuseColor, f0, alpha, alpha1, lobeMix,
            shadowedRadiance, sssIrradiance, sunSpecDir, sunSpecWiden, energyCompensation, clearCoat, clearCoatAlpha);
        // 葉の透過(背面光): 影は掛ける(太陽の CSM は葉単位の遮蔽を含む。透過は「日の当たる葉」だけが光る)。
        if (isFoliage)
        {
            lit += FoliageTransmission(N, viewDir, lightDir, foliageTranslucency, baseColor, shadowedRadiance);
        }
        // 肌の透過(背面光): シャドウマップ深度差 = 光が通った肉の厚み(+マテリアル追加厚み)で Burley 透過率。
        // 表面の影は掛けない(厚みが遮蔽の表現そのもの)。雲影は光源側の減光なので掛ける。
        if (isSubsurface && skin.transmissionScale > 0.0)
        {
            sssIrradiance += SkinTransmission(skin, N, viewDir, lightDir, geomThicknessWs, pinThicknessWs,
                unshadowedRadiance);
        }
        if (i == 0u && isSubsurface)
        {
            // viewmode SssThickness 用: 太陽の透過に使った厚み(SkinTransmission と同じ組み立て)。
            const bool hasGeometry = geomThicknessWs >= 0.0 && skin.shadowThicknessScale > 0.0;
            sunThicknessDebug = float2(pinThicknessWs + (hasGeometry ? geomThicknessWs * skin.shadowThicknessScale : 0.0),
                (hasGeometry || pinThicknessWs > 0.0) ? 1.0 : 0.0);
        }
    }

    // ---- ローカルライト(ポイント+スポット)。useClusters=1 で froxel のライトリストのみ、0 で全ライトブルート。
    //      forward と共有(SceneLighting.AccumulateLocalLights)。Indirect Only(33)は走査しない。 ----
    if (debugLighting != kDebugLightingIndirectOnly)
    {
        const uint lightClusterIndex = gLightingConstants.useClusters != 0
            ? ComputeClusterIndex(gLightingConstants, pixel, depth) : 0xFFFFFFFFu;
        lit += AccumulateLocalLights(gLightingConstants, gLinearClamp, lightClusterIndex, N, viewDir, worldPos, nDotV,
            diffuseColor, f0, alpha, alpha1, lobeMix, isSubsurface, skin, pinThicknessWs, sssIrradiance, foliageTranslucency, baseColor,
            energyCompensation, clearCoat, clearCoatAlpha);
    }

    // エミッシブ(照明とは独立に足す。単位はシーンカラーの空間 = 半透明の forward と同じ)。
    lit += emissiveAo.rgb;

    // ---- カスケード可視化(r.Shadow.Visualize): 受け持ちカスケードの色をティントする。 ----
    //      近景の分割レンジ外で遠景影(地形カスケード)が被覆する画素はマゼンタ(DistantShadows.md)。帯のディザ昇格は描かない。
    if (gLightingConstants.shadowDebugCascades != 0 && gLightingConstants.shadowCascadeCount != 0)
    {
        const uint cascade = SelectShadowCascadeAt(gLightingConstants, worldPos, shadowViewDepth);
        if (cascade != 0xFFFFFFFF)
        {
            lit = lerp(lit, CascadeTint(cascade) * max(LumaRec601(lit), 0.05), 0.5);
        }
        else if (UseFarShadow(gLightingConstants))
        {
            float farCoverage;
            const float farShadowUnused = SampleFarShadow(gLightingConstants, worldPos, N, farCoverage);
            if (farCoverage < 1.0 && farShadowUnused >= 0.0)
            {
                lit = lerp(lit, kFarShadowTint * max(LumaRec601(lit), 0.05), 0.5);
            }
        }
    }

    if (sssSplit)
    {
        // PrePost: √アルベドを掛けてから分離する(SSS パスがぼかしの後にもう一度 √アルベドを掛ける = 細部が少しにじむ)。
        const float3 preAlbedo = skinAlbedoPrePost ? sqrt(max(baseColor * (1.0 - metallic), 0.0)) : float3(1.0, 1.0, 1.0);
        if (debugLighting == kDebugLightingSssThickness)
        {
            WriteSubsurfaceDiffuse(pixel, isSubsurface ? float3(sunThicknessDebug, 1.0) : float3(0.0, 0.0, 0.0));
        }
        else
        {
            WriteSubsurfaceDiffuse(pixel, isSubsurface ? sssIrradiance * preAlbedo : float3(0.0, 0.0, 0.0));
        }
    }

    return float4(lit, 1.0);
}

// ---- テスト専用(RendererTests AnalyticLightingTest)。同じ G-Buffer を読んで半透明の forward(ForwardSurfaceRadiance)で照らす。
//      遅延ライティング(PsDeferredLighting)と画素ごとに一致すること = 二つの組み立てが同じ式であること(LitTranslucency.md §3)。
//      既定シェーディングモデルの画素だけを対象にする(肌・植生・クリアコート・Unlit・SSR・SSAO は遅延だけの分岐)。 ----
[shader("pixel")]
float4 PsForwardSurfaceFromGBufferTest(FullscreenVsOut input) : SV_Target0
{
    const int2 pixel = int2(input.position.xy);
    Texture2D<float4> baseColorTex = (DescriptorHandle<Texture2D<float4>>)gLightingConstants.baseColorIndex;
    Texture2D<float4> normalTex = (DescriptorHandle<Texture2D<float4>>)gLightingConstants.normalIndex;
    Texture2D<float4> depthTex = (DescriptorHandle<Texture2D<float4>>)gLightingConstants.depthIndex;
    Texture2D<float4> rmTex = (DescriptorHandle<Texture2D<float4>>)gLightingConstants.rmIndex;
    const float depth = depthTex.Load(int3(pixel, 0)).x;
    const float4 baseColor = baseColorTex.Load(int3(pixel, 0));
    if (depth <= 0.0)
    {
        return float4(baseColor.rgb, 1.0);
    }
    float4 emissiveAo = kGBufferEmissiveClear;
    if (gLightingConstants.gbufferEmissiveIndex != kInvalidResourceIndex)
    {
        Texture2D<float4> emissiveTex = (DescriptorHandle<Texture2D<float4>>)gLightingConstants.gbufferEmissiveIndex;
        emissiveAo = emissiveTex.Load(int3(pixel, 0));
    }
    const float4 rm = rmTex.Load(int3(pixel, 0));
    ForwardSurface s;
    s.worldPos = WorldPositionFromUv(gViewParams.invViewProj, input.uv, depth);
    s.normal = OctDecode(normalTex.Load(int3(pixel, 0)).xy);
    s.viewDir = normalize(gViewParams.cameraWorldPos - s.worldPos);
    s.baseColor = baseColor.rgb;
    s.metallic = rm.y;
    s.roughness = rm.x;
    s.ambientOcclusion = emissiveAo.a;
    return float4(ForwardSurfaceRadiance(gLightingConstants, gLinearClamp, s, depth, input.position.xy) + emissiveAo.rgb, 1.0);
}
