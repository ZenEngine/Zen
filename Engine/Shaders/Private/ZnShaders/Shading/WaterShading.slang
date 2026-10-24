// 水(海・川)の共有定義(Docs/Design/Ocean.md §2・River.md §2-6)。params バッファ先頭のヘッダ(544B)・
// 表面評価の結果(WaterSurfaceSample = ShadeWater の入力)・未解像傾き分散を畳んだ実効粗さ。
// レイアウトは C++ ZnRenderer/WaterShading.h の WaterShadingHeaderGpu と 1:1。
// ヘッダには海専用の欄(FFT カスケードの SRV・foam クリップマップ・傾き分散表)も並ぶ = 川は無効値で埋める。
// 海専用の表面評価(FFT)とノードのスロット表は ZnShaders.Shading.OceanShading。
module "ZnShaders.Shading.WaterShading";

/** 設定ヘッダ(544B)。毎フレーム(グラフごとに)upload する水の params raw バッファ(海 OceanParams / 川 RiverParams)の先頭。 */
public struct WaterShadingHeader
{
    public uint derivsSrv0;         // (∂h/∂x·A, ∂h/∂z·A, ∂Dx/∂x·λ, ∂Dz/∂z·λ)×4 カスケード
    public uint derivsSrv1;
    public uint derivsSrv2;
    public uint foamSrv;            // R16F 移流蓄積 coverage(ワールド固定クリップマップ。トロイダル = uv は world/coverage)
    public uint displacementSrv0;   // (Dx·λ, h·A, Dz·λ, ∂Dx/∂z·λ)×3
    public uint displacementSrv1;
    public uint displacementSrv2;
    public uint debugView;          // 下位 16bit = 表示(0 通常 / 1 変位 / 2 foam / 3 roughness·SSR 重み·傾き分散)。
                                    // 上位 = 計測用の表面評価の無効化(kOceanSurfaceProfile*。r.Ocean.ProfileDisable >> 8)
    public float invPatch0;
    public float invPatch1;
    public float invPatch2;
    public float patch0;
    public float deepColorR;
    public float deepColorG;
    public float deepColorB;
    public float roughness;
    public float foamRoughness;
    public float simResolution;     // N(テクセル/パッチ。読んだ mip の復元に使う)
    public uint slotCount;
    public float oceanY;            // 海面高度(ワールド)
    // ---- forward(半透明)用。invalid(0xFFFFFFFF)は各機能をフォールバックさせる ----
    public uint sceneColorCopySrv;  // 不透明シーンカラーのコピー(屈折の背景 + SSR の色)
    public uint sceneDepthCopySrv;  // 不透明深度のコピー(reverse-Z。水厚の算出 + SSR の交差)
    public uint dirLightBufferSrv;  // GpuDirectionalLight 配列(先頭 = 太陽)
    public uint dirLightCount;
    public uint reserved0;          // 予約(旧 skyShSrv。環境光の拡散は b2 の LightingPassConstants から読む)
    public uint prefilteredEnvSrv;  // GGX プリフィルタ済みキューブ
    public uint envBrdfLutSrv;      // split-sum 第 2 項 LUT
    public uint prefilteredMipCount;
    public float cameraNear;        // reverse-Z 深度 → ビュー深度(viewZ = near/depth)
    public float refractionStrength;
    public float absorptionScale;
    public float sssStrength;
    public uint materialParamOffset; // SingleLayerWater マテリアルのパラメータブロック(0xFFFFFFFF = 組み込み既定)
    public float sunTransmittanceR;  // 太陽方向の大気透過率(CPU 積分。大気なし = 1)
    public float sunTransmittanceG;
    public float sunTransmittanceB;
    // ---- foam クリップマップ(ワールド固定窓。窓外は合成 Jacobian の瞬時値へフォールバック)----
    public float foamOriginX;       // 窓の (-x,-z) 角(ワールド。テクセル整列)
    public float foamOriginZ;
    public float foamCoverage;      // 窓の辺長(m)
    public float foamInvCoverage;
    public float foamThreshold;     // J < thr で発生(瞬時値フォールバック用。sim と同値)
    public float foamSoftness;
    public float foamInvHeightBound; // crest 重みの正規化(sim と同値)
    public uint foamValid;          // 0 = 履歴なし(窓外扱い = 瞬時値のみ)
    // ---- 正射影ビュー(エディタ軸ペイン)の線形 reverse-Z 復元: viewZ = orthoFar - depth·orthoRange。
    //      orthoRange ≤ 0 = 透視(viewZ = near/depth)。SSR は正射影では無効 ----
    public float orthoFar;
    public float orthoRange;
    public uint fogVolumeSrv;       // Volumetric Fog の積分済みボリューム(永続 3D。0xFFFFFFFF = なし)
    public float fogMaxDistance;
    // ---- カスケード 3(うねり。L0×4.73)+ 風向(異方性 roughness の接線枝)----
    public uint derivsSrv3;
    public uint displacementSrv3;
    public float invPatch3;
    public float windDirX;
    public float windDirZ;
    public float simResolution3;    // カスケード 3(うねり)の N(= N/4)
    public float foamSharpen;       // 泡の発生式の指数(蓄積 CS と同値。OceanSimulation::kFoamSharpen)
    public float foamCrestBias;     // 泡の crest 重みの下駄(蓄積 CS と同値。OceanSimulation::kFoamCrestBias)
    // ---- 未解像傾き分散表(カスケード c の mip m で失われる ∂h の分散。A² 込み)。index = c*10 + m。
    //      along = 風向の枝 / across = 直交 ----
    public float4 slopeResidualAlong[10];
    public float4 slopeResidualAcross[10];
};

public static const uint kWaterHeaderBytes = 544;

/** スロット別パラメータブロック(32B。C++ WaterSlotParamsGpu と 1:1)。magic は誤バインド検出
* (水マテリアルを通常メッシュへ貼った場合等に、任意 index の bindless 参照へ踏み込まない)。
* 海の forward PS・SingleLayerWater テンプレート・VisBuffer リゾルブ・川が共有する(写しを持たない)。 */
public struct WaterSlotParams
{
    public uint slot;
    public uint paramsSrv;   // ByteAddressBuffer(WaterShadingHeaderGpu + スロット表)
    public uint magic;       // 種類(海 kOceanSlotMagic / 川 kRiverSlotMagic)。不一致 = 水面以外に貼られた
    public uint _pad1;
    public uint _pad2;
    public uint _pad3;
    public uint _pad4;
    public uint _pad5;
};

public static const uint kOceanSlotMagic = 0x4145434Fu; // 'OCEA'(リトルエンディアン)

// paramsSrv とヘッダ内の SRV は、VisBuffer リゾルブでは画素ごとに読んだスロットブロックの値 = wave 内で一様とは
// 限らない。なので水の参照を解決する関数は常に nonuniform を付ける(forward の描画単位の値に付けても結果は同じ)。
public WaterShadingHeader LoadWaterHeader(uint paramsSrv)
{
    ByteAddressBuffer buffer = nonuniform((DescriptorHandle<ByteAddressBuffer>)paramsSrv);
    return buffer.Load<WaterShadingHeader>(0);
}

/** 表面評価の結果。 */
public struct WaterSurfaceSample
{
    public float3 normalWS;    // 4 カスケード合成の解析法線(choppiness 込み)
    public float coverage;     // 整形済み foam(輪郭侵食 + pow)
    public float rawFoam;      // 蓄積テクスチャ or 瞬時値の生値(デバッグ表示用)
    public float bubble;       // 微細カスケードの圧縮パターン(泡ディテール)
    public float submerged;    // 水面直下の気泡層(泡の縁・消えかけの筋。散乱色を白く濁らせる 0..1)
    public float slopeVariance; // 読んだ mip で失われた ∂h の分散(全カスケード・両軸合算)。IBL の roughness へ畳む
    public float2 slopeVarianceAniso; // (風向の枝 along, 直交 across)。太陽鏡面の異方性 GGX へ
    public float3 displacementSum; // デバッグ表示用(Σ Dx, Σ h, Σ Dz)
};

/** GGX roughness に未解像傾き分散を畳む。slopeVariance は ∂h/∂x と ∂h/∂z の分散の**和**(2 軸合計)。
* Beckmann の α² = 2σ²_axis で、等方近似 σ²_axis = 合計/2 なので α² += 合計。 */
public float WaterEffectiveRoughness(float roughness, float slopeVariance)
{
    const float alpha2 = roughness * roughness * roughness * roughness + slopeVariance;
    return saturate(sqrt(sqrt(max(alpha2, 1e-8))));
}

/** 異方性版: 軸ごとの GGX α(風向の枝 along / 直交 across)。α_axis² = α² + 2σ²_axis。
* 遠景で風向に沿う細波の傾き分散が大きい = 太陽の道が風向に細長く伸びる(実海面の Cox-Munk 異方性)。 */
public float2 WaterEffectiveAlphaAniso(float roughness, float2 slopeVarianceAniso)
{
    const float alpha2 = roughness * roughness * roughness * roughness;
    return sqrt(max(float2(alpha2, alpha2) + 2.0 * slopeVarianceAniso, 1e-6));
}
