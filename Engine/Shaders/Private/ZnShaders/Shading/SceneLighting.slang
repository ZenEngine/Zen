// シーンライティングの共有モジュール(2026-09-04)。遅延ライティング(Passes/DeferredLighting.slang)から
// 「定数 + CSM/ローカルライト/雲影/クラスタ索引/ポイント・スポット評価」を切り出したもの。
// 遅延パスと**水面 forward(ZnShaders.Shading.WaterMaterial)**が同じコードで影とローカルライトを評価する
// (AAA の forward+ と同じ形 = 水だけ影が無い/ライトが当たらない、を無くす)。
// 定数は各パスが `ConstantBuffer<LightingPassConstants> gLightingConstants : register(b2)` を宣言して
// 関数の第 1 引数で渡す(モジュールは cbuffer を持たない = 消費側で b2 の名前を揃えると C++ ミラーも共有)。
module "ZnShaders.Shading.SceneLighting";
import ZnShaders.Scene.PerView;
import ZnShaders.Shading.DeferredCommon;
import ZnShaders.Shading.HairShadow; // 髪の太陽の影(HairSunShadow)
import ZnShaders.Shading.Subsurface;
import ZnShaders.Shading.Foliage; // 葉の透過(ポイント/スポット)
import ZnShaders.Shading.ClearCoat; // クリアコートの 2 つ目の鏡面ローブ + 下地の減衰
import ZnShaders.Core.Sampling; // InterleavedGradientNoise(正典)
import ZnShaders.Core.Math;     // INV_PI(透過の正規化)
import ZnShaders.Shading.Brdf;  // ComputeIblEnergySplit / SpecularEnergyCompensation(環境光の分割)

// パス定数(b2)。C++ は生成ミラー(DeferredLighting.*.g.h の gLightingConstantsCB)を充填して
// SetPassConstants で供給する。ライトは種別ごとの専用バッファ(PointLightFeature / DirectionalLightFeature 所有)。
public struct LightingPassConstants
{
    // SceneTextures(スクリーンスペース入力のインデックス束)
    public uint baseColorIndex;              // G-Buffer0 SRV(RGBA8 albedo)
    public uint normalIndex;                 // G-Buffer1 SRV(RG16F oct 法線)
    public uint rmIndex;                     // G-Buffer2 SRV(RGBA8 roughness/metallic/clearCoat/clearCoatRoughness)
    public uint depthIndex;                  // 深度 SRV(R32_Float, reverse-Z)
    public uint ssaoIndex;                   // XeGTAO AO term SRV(R8_Uint、可視率 × 255)
    public uint gbufferEmissiveIndex;        // G-Buffer3 SRV(RGBA16F: エミッシブ + マテリアル AO)。無効 = エミッシブ 0・AO 1
                                             // (GBufferEmissiveAoUnlit.md。定数を構築する箇所で必ず設定する = ゼロ初期化は有効 index 0)

    // ライト
    public uint directionalLightBufferIndex; // GpuDirectionalLight 配列の SRV(ByteAddressBuffer)
    public uint directionalLightCount;
    public uint pointLightBufferIndex;       // GpuPointLight 配列の SRV(ByteAddressBuffer)
    public uint pointLightCount;

    // スカイライト(IBL。SkyLightFeature 所有の永続リソース。未キャプチャ=invalid はアンビエント無し=影は黒)
    public uint skyIrradianceShIndex;  // 放射照度 SH9(float4×9 raw バッファ。cosine 畳み込み+1/π 込み)
    public uint prefilteredEnvIndex;   // GGX プリフィルタ済みキューブ(TextureCube、ミップ=roughness)
    public uint envBrdfLutIndex;       // split-sum 第 2 項 LUT(RG16F、UV=(NoV, roughness))
    public uint prefilteredMipCount;

    // ローカル反射プローブ(GpuReflectionProbe 96B × count の raw バッファ。ready のみ・サイズ降順)。
    // 影響形状(Sphere/Box)内をペインターズ合成(後勝ち=小プローブ優先)、範囲外はスカイ IBL へフェード。
    public uint reflectionProbeBufferIndex;
    public uint reflectionProbeCount;
    // クラスタ割り当て(useClusters かつ有効時。無効 = 全プローブをブルート走査)。
    public uint clusterProbeCountIndex;
    public uint clusterProbeIndicesIndex;

    public uint maxProbesPerCluster;
    // SSR term(RGBA16F: rgb=放射輝度, a=信頼度)。反射の**最上層**(プローブ/スカイの上)。無効 = Off。
    public uint ssrReflectionIndex;
    public uint _iblPad1;
    public uint _iblPad2;

    // スポットライト(GpuSpotLight 配列 SRV=64B)。ポイントと同型でクラスタ/ブルート走査する。
    public uint spotLightBufferIndex;
    public uint spotLightCount;
    // 1 = 太陽の影は世界固定のクリップマップ(Docs/Design/ShadowCache.md。r.Shadow.Cache 1 / 2): 段は「点を含む最も細かい段」で選び
    // (shadowSplits[k] = 段 k の選択の範囲 = clip の max(|x|, |y|) の上限)、shadowSplits を距離として使わない。0 = カスケード(SDSM)。
    public uint shadowClipmap;

    // ---- CSM(太陽=先頭 DirectionalLight のみ)。shadowCascadeCount==0 でシャドウ無効。 ----
    // 行列は world→シャドウ clip(ortho・標準 Z: 近=0)。カスケード選択は **ビュー深度 vs 分割距離**
    // (SelectShadowCascade が shadowSplits と比較)。カバレッジ方式は見下ろし視点で割当が崩れるため不採用。
    public float4x4 shadowMatrices[4]; // 各カスケードの world→シャドウ clip
    public float4 shadowTexelSizes;     // 各カスケードのワールドテクセルサイズ(法線オフセットバイアス用)
    public float4 shadowSplits;         // 各カスケードの far 分割距離(ビュー深度)。選択はこれとの比較で行う
    public uint4 shadowMapIndices;      // 各カスケードの深度マップ SRV(.x..w = cascade 0..3)
    public uint shadowCascadeCount;
    public float shadowNormalBiasScale; // 法線オフセット = texelWorldSize × これ
    public float shadowDistance;        // 以遠はシャドウをフェードアウト
    public float shadowInvResolution;   // 1/解像度(PCF のテクセル UV)

    // 真 SDSM(GPU フィット): カスケード行列/texel/分割を CPU 定数でなく GPU フィットバッファから読む
    // (同フレームの CsShadowCascadeFit が書く = CPU 側 shadowMatrices/TexelSizes/Splits は未充填)。
    // 0xFFFFFFFF = 無効(従来の定数)。レイアウトは ShadowCascadeFit.slang(256B/cascade)。
    public uint shadowFitSrv;
    public float shadowRangeNear;       // カスケード 0 の near 分割(CPU フィット時。GPU フィット時は fit +76 が真実)
    // 正射影ビュー(OrthographicReverseRh: depth = (z_view + far) / (far - near))の線形化。
    // shadowOrthoRange > 0 で正射影: ビュー距離 = orthoFar - depth × orthoRange。0 = 透視(near/depth)。
    public float shadowOrthoFar;
    public float shadowOrthoRange;

    // ---- Clustered Deferred(useClusters=1 でポイントライトを froxel リスト走査。0=全ライトブルート) ----
    public uint useClusters;
    public uint clusterLightCountIndex;    // per-cluster ライト件数 SRV(ByteAddressBuffer、uint/cluster)
    public uint clusterLightIndicesIndex;  // per-cluster ライトインデックス SRV(uint、cluster*maxLightsPerCluster ストライド)
    public uint maxLightsPerCluster;

    public uint clusterGridX;
    public uint clusterGridY;
    public uint clusterGridZ;
    public uint clusterTileSizePx;

    public uint clusterScreenWidth;
    public uint clusterScreenHeight;
    public float clusterZNear;
    public float clusterZFar;

    // ---- デバッグ / その他 ----
    public uint shadowDebugCascades;  // 1 でカスケードを色分けティント表示(r.Shadow.Visualize)
    public float shadowNearPlane;     // カメラ near(reverse-Z 深度 → ビュー深度の復元 viewZ = near/depth 用)
    public float spotShadowNormalOffset; // スポット PCF の受光点法線オフセット(ワールド)
    public float spotShadowNearZ;     // スポット透視の near(格納深度の線形化 = 肌の透過厚み用)

    // ---- ローカルライトシャドウ(スポット=バッファ先頭 4 灯 / ポイント=先頭 1 灯)。 ----
    // ライト index との対応は「GPU バッファ順の先頭 N」(C++ ShadowRenderer::AddLocalLightShadowPasses と同順)。
    public float4x4 spotShadowMatrices[4]; // world→スポット clip(透視・標準 Z)
    public uint4 spotShadowMapIndices;      // 各スロットの深度マップ SRV(.x..w = slot 0..3)
    public uint spotShadowCount;            // 0 = スポットシャドウ無効
    public float spotShadowInvResolution;   // 1/1024(PCF テクセル UV)
    public uint pointShadowEnabled;         // 0/1(先頭ポイントライト)
    public float pointShadowBias;           // 正規化距離単位の比較バイアス
    // 面順 +X,-X,+Y,-Y,+Z,-Z の距離マップ SRV。uint4×2(32B)= 6 面 + 末尾 2 要素は未使用パディング。
    public uint4 pointShadowMapIndices[2];

    // ---- 適応プローブボリューム GI(gi.bakevolume・ブリック方式)。無効 index = 未ベイク。 ----
    // データ契約は DeferredCommon.SampleProbeVolumeAdaptive を参照(インデックス格子+ブリックメタ+プール)。
    public float3 probeGridOriginWs;   // インデックス格子の原点
    public uint probeIndexGridIndex;   // セル→ブリックのインデックス格子(raw SRV)。無効=未ベイク

    public float probeCellSizeWs;      // インデックスセル寸(= 3 × 最小プローブ間隔)
    public uint probeIndexGridOffset;  // 格子先頭バイトオフセット(トランジェント内)
    public uint probeBrickMetaIndex;   // ブリックメタ(float4{origin,spacing} 配列 SRV)
    public uint probeBrickMetaOffset;  // メタ先頭バイトオフセット

    public uint probePoolIndex;        // プローブプール(416B/プローブ。レイアウトは ProbeBake.slang 冒頭)
    public uint probeGridCountX;       // インデックス格子のセル数
    public uint probeGridCountY;
    public uint probeGridCountZ;

    public float probeNormalBiasWs;    // 法線方向のサンプルオフセット(リーク抑制)
    public uint debugInjectNaN;        // 検査の自己検証: 1 = 遅延ライティングが画面中央の 1 画素に NaN を書く(r.Debug.InjectNaN)
    public uint probePad1;
    public uint probePad2;

    // ---- 雲影(VolumetricCloudsPass::AddShadowMapPass。太陽方向の正射影透過率マップ)。無効 index = 雲影なし。 ----
    // 受光点の (worldPos - center) を U/V へ射影した座標 × 1/範囲 + 0.5 が UV(平面は太陽に直交)。
    public float3 cloudShadowCenterWs;
    public uint cloudShadowMapIndex;
    public float3 cloudShadowAxisU;
    public float cloudShadowInvExtentWs;
    public float3 cloudShadowAxisV;
    public float cloudShadowPad0;

    // ---- 太陽の大気透過率(CPU 積分。スカイ/海洋と同じ大気 = 夕日で太陽が赤く暗くなる。大気なし = 1)----
    public float3 sunTransmittance;
    public float _sunTransmittancePad;

    // ---- サブサーフェス(肌。Subsurface.slang / SubsurfaceScatteringPass)。sssDiffuseUavIndex が無効 =
    //      分離なし(肌画素も通常ライティング。プローブキャプチャ・r.SSS 0)。有効なら肌画素の**拡散放射照度
    //      (アルベド乗算前・透過込み)**を UAV へ、鏡面+非肌の全項を SV_Target0 へ書く。非肌画素は UAV に 0。 ----
    public uint sssDiffuseUavIndex;
    public float sssTransmissionScale;   // 背面光の透過強度(0 = 透過なし)
    public float sssThicknessScaleWs;    // G-Buffer の厚み 1.0 に対応するワールド距離
    // プロファイルの表の SRV(Subsurface.slang の SubsurfaceProfileGpu × 256。無効 = 表なし)。遅延ライティングは肌画素ごとに
    // G-Buffer の枠番号で 1 要素を読み、その値を光のループへ**引数で**渡す(SkinLightParams)。この構造体の sss* は
    // 「表が無いとき」の既定のプロファイル。光のループの中で c.sss* を直接読まない(画素ごとのプロファイルが届かなくなる)。
    public uint sssProfileBufferIndex;
    public float3 sssDiffusionDistanceWs; // 色別の拡散距離 d(Burley。透過率の減衰に使う)
    // 透過の厚み(シャドウ深度差)を平均するタップ数(1 / 4 / 9。0 は 1 と同じ。品質段が決める。SubsurfaceScattering.md §8.7)。
    public uint sssThicknessTaps;
    public float3 sssSpecularLobe;        // 肌の二層鏡面: (粗さ倍率 0, 粗さ倍率 1, ローブ 1 の重み)。重み 0 = 単層
    public float sssShadowThicknessScale; // シャドウマップ深度差 → 透過厚みの倍率(0 = 幾何厚みを使わない)
    // 環境光の透過の強さ(r.SSS.AmbientTransmission。0 = 無し)。肌の裏側の遮蔽は分からないので 1 未満で抑える(§8.3)。
    public float sssAmbientTransmission;
    public float _sssPad2;
    public float _sssPad3;
    public float _sssPad4;

    // ---- 水パス専用(WaterNode が充填。他パスは 0 = 無効。transient のグラフ資源は BuildGraph でしか index が
    //      確定しないので、PrepareView で upload する海ヘッダではなくここに載せる)----
    public uint waterFlags;            // bit0 = 大気パースペクティブ LUT 有効 / bit1 = Hi-Z 有効
    public uint waterApLutIndex;       // 大気パースペクティブ 3D LUT(SkyLuts。スカイパスと同じ 32³・4km/slice)
    public uint waterHzbIndex;         // 不透明深度の Hi-Z(Max 縮小 = タイル最近面。2 冪の半解像度)
    public uint waterHzbWidth;
    public uint waterHzbHeight;
    public uint waterHzbMipCount;
    public float waterScreenWidth;     // フル解像度(Hi-Z mip0 判定用の実深度アドレス)
    public float waterScreenHeight;
    // 水面 SSR の歩数予算(r.Ocean.Quality から。**0 = 反射トレース無効** = IBL だけになる)。
    // 品質を下げても反射が軽くならない問題への対処: FFT 解像度だけでなくピクセル側も段階を持つ。
    public uint waterSsrHiZSteps;      // Hi-Z 走査の反復上限
    public uint waterSsrLinearSteps;   // 線形フォールバック(r.Ocean.HiZ 0)の歩数
    public uint waterPad0;
    public uint waterPad1;

    // ---- ライティング内訳のデバッグビュー(ViewMode 30-33。LightingNode が view から充填。0 = 通常描画)----
    // バッファ可視化(DebugViewPass)と違い、**通常のライティングを走らせたまま**入出力を差し替える:
    // アルベドを潰す(30/31)か、直接光/間接光の一方を落とす(32/33)。トーンマップ以降は通常どおり。
    public uint debugLightingMode;
    public uint debugLightingPad0;
    public uint debugLightingPad1;
    public uint debugLightingPad2;

    // ---- 遠景影(FarTerrainShadowRenderer。Docs/Design/DistantShadows.md)。近景 CSM の外側を受ける地形だけの正射影深度。 ----
    // farShadowMapIndices.x = 深度マップ SRV(無効 = 遠景影なし = 従来どおり)。.y = 予備(M2 の 2 枚目)。.z = 枚数。
    // farShadowParams = { 受光箱の半径(m), フェード開始距離(m), 法線オフセット(ワールド m), 1/解像度 }。
    // 有効なとき、近景の shadowDistance 末尾の直線距離フェードは行わない(遠景へつなぐ。末端フェードは遠景側で行う)。
    public float4x4 farShadowMatrices[2];
    public uint4 farShadowMapIndices;
    public float4 farShadowParams;

    // ---- 髪の太陽の影(StrandHair.md §6.4。HairShadow ノードの成果。タイル数 0 = 無し。無い経路は 0 と無効 index を明示する)----
    public uint hairShadowTileCount;
    public uint hairShadowTilesIndex;   // raw: HairShadowTileGpu[tileCount]
    public uint hairShadowDepthIndex;   // Texture2D<float>(アトラス。最前面の深度)
    public uint hairShadowLayersIndex;  // Texture2D<float4>(アトラス。4 層の不透明度)
    public uint hairShadowTilesOffset;  // 表のチャンク先頭からのオフセット(バイト)
    public uint hairShadowPad0;
    public uint hairShadowPad1;
    public uint hairShadowPad2;
};

// debugLightingMode の値(C++ PipelineCommon.h の DebugLightingMode と一致させること)。
public static const uint kDebugLightingOff = 0;
public static const uint kDebugLightingOnly = 1;       // アルベド = 中間グレー + 完全拡散(光と影の分布)
public static const uint kDebugLightingDetail = 2;     // アルベドだけ潰す(粗さ/金属度は保つ = 法線マップ)
public static const uint kDebugLightingDirectOnly = 3; // 環境光/IBL/GI/SSR を落とす
public static const uint kDebugLightingIndirectOnly = 4; // 直接光の全灯を落とす
// 肌の分離バッファへ厚みを書く(r = 太陽の透過に使った厚み [m] / g = 1: 厚みの情報あり・0: なし(透過しない)/ b = 1: 肌)。
public static const uint kDebugLightingSssThickness = 5;

/** デバッグビューが「ニュートラルアルベド」を要求するか(30/31)。中間グレー 0.18 = 18% リフレクタ。 */
public bool DebugLightingNeutralAlbedo(uint mode)
{
    return mode == kDebugLightingOnly || mode == kDebugLightingDetail;
}

public static const uint kWaterFlagAerialPerspective = 1u << 0;
public static const uint kWaterFlagHiZ = 1u << 1;
// 計測用(r.Ocean.ProfileDisable のビット << 8)。水面シェーディングの要素ごとのコストを差分で読むために個別に止める。
public static const uint kWaterFlagProfileNoRefraction = 1u << 8;   // 屈折(シーンコピーの深度 2 回 + 色 + 大気除去)
public static const uint kWaterFlagProfileNoSunShadow = 1u << 9;    // 太陽の CSM + 雲影
public static const uint kWaterFlagProfileNoIbl = 1u << 10;         // プリフィルタ環境 + ローカル反射プローブ合成
public static const uint kWaterFlagProfileNoLocalLights = 1u << 11; // ポイント/スポット
public static const uint kWaterFlagProfileNoAtmosphere = 1u << 12;  // 大気パースペクティブ + Volumetric Fog
public static const uint kWaterFlagProfileNoSkySh = 1u << 13;       // 空 SH9 の評価(9 回の Load3)
public static const uint kWaterFlagProfileNoSunSpecular = 1u << 14; // 太陽の異方性 GGX + 円盤の代表方向
public static const uint kWaterFlagProfileNoSpecularAa = 1u << 15;  // 幾何スペキュラ AA(ddx/ddy(N))

// GlobalRootSignature の静的サンプラ s6 = 比較サンプラ(LessEqual・境界=白)。シャドウ PCF 用。
SamplerComparisonState gShadowCmpSampler : register(s6);

public static const uint kInvalidResourceIndex = 0xFFFFFFFF;

// LinearClamp サンプラは呼び側が渡す(パスごとに register(s2) の宣言を 1 つに保つ = 同一レジスタの二重定義を避ける)。

// reverse-Z 深度 → ビュー距離(前方が正)。透視(無限遠 reverse-Z)は near/depth、正射影は線形。
// カスケード選択・ディザ帯域は全部この距離軸で行う(フィット側 ShadowCascadeFit と同じ定義)。
public float ShadowViewDistance(LightingPassConstants c, float depth)
{
    if (c.shadowOrthoRange > 0.0)
    {
        return c.shadowOrthoFar - depth * c.shadowOrthoRange;
    }
    return c.shadowNearPlane / depth;
}

// スクリーン座標駆動の擬似乱数(interleaved gradient noise)。カスケード境界のディザ選択用。
// TAA(既定 ON)が時間方向に均して滑らかなブレンドに収束する。
public float ShadowDitherNoise(float2 pixel)
{
    return InterleavedGradientNoise(pixel);
}

// 回転拡張 9 タップ PCF。中心(重み 2)+ 軸から 22.5° 回した半径 2 テクセルの 8 方向(重み 1)。
// 各タップはハードウェアのバイリニア比較(SampleCmp)なので実効フットプリントは約 6×6 テクセル。
// 軸非整列の回転配置で格子状のバンディングを散らす。返り値は PCF 平均そのもの(= 可視率の
// 不偏推定)。二乗等の後処理で締めると AO/GI の暗化と重なって半影が沈むため行わない。
static const float2 kShadowPcfTaps[8] = {
    float2( 1.848,  0.765), float2( 0.765,  1.848), float2(-0.765,  1.848), float2(-1.848,  0.765),
    float2(-1.848, -0.765), float2(-0.765, -1.848), float2( 0.765, -1.848), float2( 1.848, -0.765),
};

// mapIndex は画素ごとに変わる(カスケード選択・クラスタのライトリストのスポット)ので nonuniform で引く。
public float SampleShadowPcf(uint mapIndex, float2 uv, float receiverDepth, float texelUv)
{
    Texture2D<float> shadowMap = nonuniform((DescriptorHandle<Texture2D<float>>)mapIndex);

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
public bool UseShadowFit(LightingPassConstants c)
{
    return c.shadowFitSrv != 0xFFFFFFFFu;
}

// フィットバッファのカスケード far 分割距離(+68。ShadowCascadeFit.slang のレイアウト)。
public float ShadowCascadeSplit(LightingPassConstants c, uint cascade)
{
    if (UseShadowFit(c))
    {
        ByteAddressBuffer fit = (DescriptorHandle<ByteAddressBuffer>)c.shadowFitSrv;
        return asfloat(fit.Load(cascade * 256 + 68));
    }
    return c.shadowSplits[cascade];
}

// カスケードの near 分割距離(スライス下端。+76 / CPU は cascade 0 = shadowRangeNear、他は前段の far)。
// SDSM ではカスケード 0 の下端がカメラ near ではなく可視レンジ下端(rangeNear)になる。0 を使うと
// 帯域(スライス末尾 20%)がスライス実長ではなく [0, far] 基準に広がり、カスケード 0 の大部分が
// ディザ帯になっていた。
public float ShadowCascadeSplitNear(LightingPassConstants c, uint cascade)
{
    if (UseShadowFit(c))
    {
        ByteAddressBuffer fit = (DescriptorHandle<ByteAddressBuffer>)c.shadowFitSrv;
        return asfloat(fit.Load(cascade * 256 + 76));
    }
    return (cascade == 0) ? c.shadowRangeNear : c.shadowSplits[cascade - 1];
}

// 透過の厚み用にシャドウマップの深度を**補間せずに**読む(SubsurfaceScattering.md §8.12)。
// 線形補間すると輪郭で物体と背景の深度が混ざり、存在しない中間の深度 = 実際より薄い厚みを作る。
public float LoadShadowDepthForThickness(Texture2D<float> shadowMap, float2 uv, float invResolution)
{
    const int32_t resolution = int32_t(round(1.0 / max(invResolution, 1e-6)));
    const int2 texel = clamp(int2(floor(uv * float(resolution))), int2(0, 0), int2(resolution - 1, resolution - 1));
    return shadowMap.Load(int3(texel, 0));
}

// 透過の厚みを平均するタップの位置(テクセル単位。SubsurfaceScattering.md §8.7)。
//  1 タップ = 中心 / 4 タップ = 2×2(±0.75)/ 9 タップ = 3×3(−1.5, 0, +1.5)。
// 影の縁で厚みが 0 と「キャスタまでの距離」の間を 1 テクセルで飛ぶのを、数テクセルの勾配に変える。
public uint ShadowThicknessTapCount(uint taps)
{
    return taps >= 9u ? 9u : (taps >= 4u ? 4u : 1u);
}
public float2 ShadowThicknessTapOffset(uint index, uint count)
{
    if (count == 4u)
    {
        return float2((index & 1u) != 0u ? 0.75 : -0.75, (index & 2u) != 0u ? 0.75 : -0.75);
    }
    if (count == 9u)
    {
        return float2(float(index % 3u) - 1.0, float(index / 3u) - 1.0) * 1.5;
    }
    return float2(0.0, 0.0);
}
// タップが中心から届く最大距離(テクセル。対角)。厚みを読む位置はこの分も内側へ縮める(輪郭の外 = 背景を読まない。§8.12)。
public float ShadowThicknessTapReach(uint count)
{
    return count == 9u ? 1.5 * 1.41421356 : (count == 4u ? 0.75 * 1.41421356 : 0.0);
}

// thicknessWs = 受光点と光源側の最前面キャスタとの距離(ワールド。lit = 0、範囲外 = -1 = 情報なし)。
// 肌の透過(SkinTransmission)が「光が肉を通った厚み」として使う。格納深度は点サンプルで読み、
// ortho の clip.z 勾配 |g| で ndc → ワールド距離へ戻す(1/|g| = ndc.z 1 あたりの距離)。
// thicknessTaps = 厚みを平均するタップ数(肌画素だけ 1 より多くする。lit のタップは厚み 0 として平均に入る)。
public float SampleCascade(LightingPassConstants c, SamplerState linearClamp, uint cascade, float3 worldPos, float3 N, out float coverage, out float thicknessWs,
    uint thicknessTaps = 1)
{
    thicknessWs = -1.0;
    float texelWorld = c.shadowTexelSizes[cascade];
    const uint tapCount = ShadowThicknessTapCount(thicknessTaps);
    float4 clip;
    float4 clipSurface;   // バイアス無しの受光点(透過厚みの受光側の深度)
    float4 clipShrunk;    // 透過厚みを読む位置 = 受光点を法線の内側へ縮めた点(§8.12)
    float3 depthGradient; // clip.z のワールド勾配(ortho = 光線方向)
    if (UseShadowFit(c))
    {
        ByteAddressBuffer fit = (DescriptorHandle<ByteAddressBuffer>)c.shadowFitSrv;
        const uint base = cascade * 256;
        texelWorld = asfloat(fit.Load(base + 64));
        const float3 offset = N * (texelWorld * c.shadowNormalBiasScale);
        const float3 biasedFit = worldPos + offset;
        const float3 shrunkFit = worldPos - N * (texelWorld * (c.shadowNormalBiasScale + ShadowThicknessTapReach(tapCount)));
        const float4 col0 = asfloat(fit.Load4(base + 0));
        const float4 col1 = asfloat(fit.Load4(base + 16));
        const float4 col2 = asfloat(fit.Load4(base + 32));
        const float4 col3 = asfloat(fit.Load4(base + 48));
        clip = col0 * biasedFit.x + col1 * biasedFit.y + col2 * biasedFit.z + col3;
        clipSurface = col0 * worldPos.x + col1 * worldPos.y + col2 * worldPos.z + col3;
        clipShrunk = col0 * shrunkFit.x + col1 * shrunkFit.y + col2 * shrunkFit.z + col3;
        depthGradient = float3(col0.z, col1.z, col2.z);
    }
    else
    {
        const float4x4 m = c.shadowMatrices[cascade];
        clip = mul(m, float4(worldPos + N * (texelWorld * c.shadowNormalBiasScale), 1.0)); // ortho なので w=1
        clipSurface = mul(m, float4(worldPos, 1.0));
        clipShrunk = mul(m, float4(worldPos - N * (texelWorld * (c.shadowNormalBiasScale + ShadowThicknessTapReach(tapCount))), 1.0));
        depthGradient = float3(m[2][0], m[2][1], m[2][2]);
    }
    coverage = max(abs(clip.x), abs(clip.y));
    if (coverage >= 1.0 || clip.z <= 0.0 || clip.z >= 1.0)
    {
        return 1.0; // このカスケードの範囲外
    }
    const float2 uv = clip.xy * float2(0.5, -0.5) + 0.5;
    {
        // cascade は画素ごと(深度による選択・境界のディザ)。
        Texture2D<float> shadowMap = nonuniform((DescriptorHandle<Texture2D<float>>)c.shadowMapIndices[cascade]);
        // 厚みは影の比較(外側へ押した点)と別の位置で読む: 外側へ押した点の光線は輪郭で物体を外れて背景の深度を読み、
        // 厚み 0(= 透過率最大)と誤判定する。内側へ縮めた点の光線は物体を通る(Jimenez et al. 2010)。
        // 受光側の深度は縮める前の点のまま(縮めた深度を使うと、光に正対する薄い所 = 耳で縮めた量だけ薄く測る)。
        // 輪郭の近くでは縮めた横ずれ × 表面の深度の傾きだけ厚めに測る(透過が減る側 = 光る帯は作らない)。
        // 縮める量 = 影の法線オフセット + タップの届く範囲(ShadowThicknessTapReach)。
        const float2 uvShrunk = clipShrunk.xy * float2(0.5, -0.5) + 0.5;
        float depthDifference = 0.0;
        for (uint tap = 0; tap < tapCount; ++tap)
        {
            const float stored = LoadShadowDepthForThickness(shadowMap,
                uvShrunk + ShadowThicknessTapOffset(tap, tapCount) * c.shadowInvResolution, c.shadowInvResolution);
            depthDifference += max(clipSurface.z - stored, 0.0);
        }
        thicknessWs = depthDifference / (float(tapCount) * max(length(depthGradient), 1e-6));
    }
    return SampleShadowPcf(c.shadowMapIndices[cascade], uv, clip.z, c.shadowInvResolution);
}

// カスケード選択: **ビュー深度 vs 分割距離**(スライス定義と同じ軸)。カスケード球は自分のスライスを
// 構造的に全被覆する(スフィア・フィットの定義)ので、深度選択なら被覆漏れは原理的に起きない。
// ※カバレッジ方式(投影して入った最初のカスケード)は不採用: 球はビューレイ上に浮くため、見下ろし視点で
//   近距離カスケードの柱が遠くの床をスタンプし、カスケード割当が U 字/リング状に崩れる(実測)。
public uint SelectShadowCascade(LightingPassConstants c, float viewDepth)
{
    const uint count = c.shadowCascadeCount;
    [unroll]
    for (uint cascade = 0; cascade < 4; ++cascade)
    {
        if (cascade < count && viewDepth <= ShadowCascadeSplit(c, cascade))
        {
            return cascade;
        }
    }
    return 0xFFFFFFFF; // 分割レンジ外(SDSM の可視レンジ外=描画対象が無いはずの深度)
}

// ---- 世界固定のクリップマップ(Docs/Design/ShadowCache.md §4.5)。段はどれもカメラを含む入れ子の正方形なので、
//      「点を含む最も細かい段」で選んでも見下ろしで割当が崩れない(SDSM の球がカメラを含まないのとは違う)。 ----
// 段 cascade の被覆(バイアス無しの点の clip の max(|x|, |y|))。光の軸の深度の範囲外は 2(被覆なし)。
public float ShadowClipmapCoverage(LightingPassConstants c, uint cascade, float3 worldPos)
{
    const float4 clip = mul(c.shadowMatrices[cascade], float4(worldPos, 1.0)); // ortho なので w=1
    if (clip.z <= 0.0 || clip.z >= 1.0)
    {
        return 2.0;
    }
    return max(abs(clip.x), abs(clip.y));
}

// 点を選択の範囲(shadowSplits[k])に含む最も細かい段。無ければ 0xFFFFFFFF。coverage = 選んだ段の被覆。
public uint SelectShadowClipmapLevel(LightingPassConstants c, float3 worldPos, out float coverage)
{
    coverage = 2.0;
    [unroll]
    for (uint cascade = 0; cascade < 4; ++cascade)
    {
        if (cascade < c.shadowCascadeCount)
        {
            const float levelCoverage = ShadowClipmapCoverage(c, cascade, worldPos);
            if (levelCoverage <= c.shadowSplits[cascade])
            {
                coverage = levelCoverage;
                return cascade;
            }
        }
    }
    return 0xFFFFFFFF;
}

// カスケードの可視化(r.Shadow.Visualize)などが使う選択(クリップマップ = 被覆 / カスケード = ビュー深度)。帯のディザ昇格は含まない。
public uint SelectShadowCascadeAt(LightingPassConstants c, float3 worldPos, float viewDepth)
{
    if (c.shadowClipmap != 0)
    {
        float coverage;
        return SelectShadowClipmapLevel(c, worldPos, coverage);
    }
    return SelectShadowCascade(c, viewDepth);
}

// 遠景影が有効か(farShadowMapIndices.x が有効 index かつ枚数 > 0)。
public bool UseFarShadow(LightingPassConstants c)
{
    return c.farShadowMapIndices.z != 0u && c.farShadowMapIndices.x != kInvalidResourceIndex;
}

// 遠景影(地形カスケード)の遮蔽率(1=lit)。受光箱の外・深度範囲外は coverage>=1 で「被覆なし」(呼び手が 1.0 にする)。
// 末端フェード: カメラからの水平距離が受光箱の半径の 90% から 100% で 1.0 へ線形に戻す(箱の内側に収まる円)。
// 法線オフセットは定数(ワールド m。= テクセルサイズ × r.Shadow.Far.NormalBias)。
public float SampleFarShadow(LightingPassConstants c, float3 worldPos, float3 N, out float coverage)
{
    const float3 biased = worldPos + N * c.farShadowParams.z;
    const float4 clip = mul(c.farShadowMatrices[0], float4(biased, 1.0)); // ortho なので w=1
    coverage = max(abs(clip.x), abs(clip.y));
    if (clip.z <= 0.0 || clip.z >= 1.0)
    {
        // 深度範囲外(地形 max + ReceiverHeight より上 / 地形 min より下)= 遠景マップはこの点に答えられない。XY が箱の
        // 内側でも「被覆なし」にして呼び手を近景へ戻す(帯のディザ昇格で近景の影が消えないように。Codex 指摘)。
        coverage = 1.0;
    }
    if (coverage >= 1.0)
    {
        return 1.0;
    }
    const float2 uv = clip.xy * float2(0.5, -0.5) + 0.5;
    const float shadow = SampleShadowPcf(c.farShadowMapIndices.x, uv, clip.z, c.farShadowParams.w);
    // 末端フェード(水平距離。受光箱 = カメラ中心の正方形なので、その内接円で切る)。
    const float2 dxz = worldPos.xz - gViewParams.cameraWorldPos.xz;
    const float dist = length(dxz);
    const float fade = saturate((c.farShadowParams.x - dist) / max(c.farShadowParams.x - c.farShadowParams.y, 1e-3));
    return lerp(1.0, shadow, fade);
}

// クリップマップの太陽の影(ComputeSunShadow の shadowClipmap 経路)。帯のディザは選択の範囲の末尾 20%(中心基準)で次の段へ昇格する
// (段 k+1 は段 k の選択の範囲を必ず含む = 最終段以外の昇格先は被覆する。§4.5)。最終段からの昇格先は遠景影。
float ComputeSunShadowClipmap(LightingPassConstants c, SamplerState linearClamp, float3 worldPos, float3 N, float2 pixel, bool useFar,
    float distanceFade, out float thicknessWs, uint thicknessTaps)
{
    thicknessWs = -1.0;
    const uint count = c.shadowCascadeCount;
    float coverage;
    uint cascade = SelectShadowClipmapLevel(c, worldPos, coverage);
    if (cascade == 0xFFFFFFFF)
    {
        if (useFar)
        {
            float farCoverage;
            const float farShadow = SampleFarShadow(c, worldPos, N, farCoverage);
            return farCoverage >= 1.0 ? 1.0 : farShadow;
        }
        return 1.0;
    }
    const uint selectedCascade = cascade;
    {
        const float limit = c.shadowSplits[cascade];
        const float blendStart = 0.8 * limit;
        const bool canPromote = (cascade + 1 < count) || useFar;
        if (coverage > blendStart && canPromote)
        {
            const float blend = saturate((coverage - blendStart) / max(limit - blendStart, 1e-4));
            if (ShadowDitherNoise(pixel) < blend)
            {
                ++cascade;
            }
        }
    }
    if (cascade >= count)
    {
        float farCoverage;
        const float farShadow = SampleFarShadow(c, worldPos, N, farCoverage);
        if (farCoverage < 1.0)
        {
            return farShadow;
        }
        cascade = selectedCascade;
    }
    float sampleCoverage;
    float shadow = SampleCascade(c, linearClamp, cascade, worldPos, N, sampleCoverage, thicknessWs, thicknessTaps);
    if (sampleCoverage >= 1.0 && cascade != selectedCascade)
    {
        cascade = selectedCascade;
        shadow = SampleCascade(c, linearClamp, cascade, worldPos, N, sampleCoverage, thicknessWs, thicknessTaps);
    }
    if (sampleCoverage >= 1.0)
    {
        thicknessWs = -1.0;
        return 1.0;
    }
    return lerp(1.0, shadow, distanceFade);
}

// 太陽シャドウ(1=lit, 0=全遮蔽)。viewDepth = near/depth(reverse-Z の線形化)。
// 分割境界の末尾 20% はディザで確率的に次カスケードへ昇格させる(帯の中でブレンド率に応じた
// 割合のピクセルだけ次カスケードをサンプル)。1 ピクセル 1 カスケードで済み、TAA が均して
// 滑らかな遷移に収束する。shadowDistance 付近では距離フェードして「シャドウが突然切れる」のを隠す。
// 雲影: 太陽方向の正射影透過率マップ(バイリニア)。範囲の縁 10% でフェードアウト(マップ外 = 影なし)。
public float SampleCloudShadow(LightingPassConstants c, SamplerState linearClamp, float3 worldPos)
{
    if (c.cloudShadowMapIndex == kInvalidResourceIndex)
    {
        return 1.0;
    }
    const float3 d = worldPos - c.cloudShadowCenterWs;
    const float2 uv = float2(dot(d, c.cloudShadowAxisU), dot(d, c.cloudShadowAxisV))
        * c.cloudShadowInvExtentWs + 0.5;
    const float2 edge = abs(uv - 0.5) * 2.0;
    const float fade = 1.0 - smoothstep(0.9, 1.0, max(edge.x, edge.y));
    if (fade <= 0.0)
    {
        return 1.0;
    }
    Texture2D<float4> map = (DescriptorHandle<Texture2D<float4>>)c.cloudShadowMapIndex;
    return lerp(1.0, map.SampleLevel(linearClamp, uv, 0).x, fade);
}

// thicknessWs: SampleCascade と同じ契約(lit=0 / 遮蔽=キャスタまでの距離 / 情報なし=-1)。
public float ComputeSunShadow(LightingPassConstants c, SamplerState linearClamp, float3 worldPos, float3 N, float viewDepth, float2 pixel, out float thicknessWs,
    uint thicknessTaps = 1)
{
    thicknessWs = -1.0;
    const uint count = c.shadowCascadeCount;
    if (count == 0)
    {
        return 1.0;
    }
    // 近景末端の直線距離フェード(shadowDistance の末尾 10%)。遠景影が有効なときは行わない: フェードで 1.0 へ落とすと
    // 境界で一度明るくなってから遠景の影が戻る。遠景有効時の末端は遠景側(SampleFarShadow)がフェードする。
    const bool useFar = UseFarShadow(c);
    float distanceFade = 1.0;
    if (!useFar)
    {
        const float dist = length(worldPos - gViewParams.cameraWorldPos);
        const float fadeRange = max(c.shadowDistance * 0.1, 1e-3);
        distanceFade = saturate((c.shadowDistance - dist) / fadeRange);
        if (distanceFade <= 0.0)
        {
            return 1.0;
        }
    }

    if (c.shadowClipmap != 0)
    {
        return ComputeSunShadowClipmap(c, linearClamp, worldPos, N, pixel, useFar, distanceFade, thicknessWs, thicknessTaps);
    }

    uint cascade = SelectShadowCascade(c, viewDepth);
    if (cascade == 0xFFFFFFFF)
    {
        // 近景の分割レンジ外(最終段の splitFar より深い)= 遠景影を直接引く(無効なら従来どおり 1.0)。
        if (useFar)
        {
            float farCoverage;
            const float farShadow = SampleFarShadow(c, worldPos, N, farCoverage);
            return farCoverage >= 1.0 ? 1.0 : farShadow;
        }
        return 1.0;
    }

    // 分割境界ディザ: スライス末尾 20% の帯で、ブレンド率を閾値に確率昇格。
    // 昇格先(次カスケード)の球は自スライスを構造的に被覆する保証が無い(隣接スライスの球は大きめだが
    // フラスタム縁では外れ得る)ので、昇格先が被覆しなければ **選択カスケードへ戻す**(そちらは構造的に
    // 被覆)。昇格先→さらに次、へ落とすと確実に範囲外 = 光漏れ画素になる。
    const uint selectedCascade = cascade;
    {
        const float splitFar = ShadowCascadeSplit(c, cascade);
        const float splitNear = ShadowCascadeSplitNear(c, cascade);
        const float blendStart = lerp(splitNear, splitFar, 0.8);
        // 最終段からの昇格先は遠景影(有効なとき)。帯の規則(末尾 20%・同じ IGN)は近景同士と同じ。
        const bool canPromote = (cascade + 1 < count) || useFar;
        if (viewDepth > blendStart && canPromote)
        {
            const float blend = saturate((viewDepth - blendStart) / max(splitFar - blendStart, 1e-4));
            if (ShadowDitherNoise(pixel) < blend)
            {
                ++cascade; // cascade == count は「遠景」を意味する
            }
        }
    }

    if (cascade >= count)
    {
        // 最終段 → 遠景へ昇格。遠景が被覆しなければ選択段(最終段。構造的に被覆)へ戻す。
        float farCoverage;
        const float farShadow = SampleFarShadow(c, worldPos, N, farCoverage);
        if (farCoverage < 1.0)
        {
            thicknessWs = -1.0; // 遠景は透過厚みを持たない(地形のみ)
            return farShadow;
        }
        cascade = selectedCascade;
    }

    float coverage;
    float shadow = SampleCascade(c, linearClamp, cascade, worldPos, N, coverage, thicknessWs, thicknessTaps);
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
                if (useFar)
                {
                    float farCoverage;
                    const float farShadow = SampleFarShadow(c, worldPos, N, farCoverage);
                    return farCoverage >= 1.0 ? 1.0 : farShadow;
                }
                return 1.0;
            }
            ++cascade;
        }
        shadow = SampleCascade(c, linearClamp, cascade, worldPos, N, coverage, thicknessWs, thicknessTaps);
        if (coverage >= 1.0)
        {
            thicknessWs = -1.0;
            return 1.0;
        }
    }

    return lerp(1.0, shadow, distanceFade);
}

// カスケードのティント色(0=赤 1=緑 2=青 3=黄)。
// 遠景影(地形カスケード)の可視化色(r.Shadow.Visualize)。近景カスケードの赤・緑・青・黄と被らないマゼンタ。
public static const float3 kFarShadowTint = float3(1.0, 0.2, 1.0);

public float3 CascadeTint(uint cascade)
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
// thicknessWs = 受光点〜最前面キャスタの距離(格納深度を MakePerspectiveStandardZ の逆で線形化。
// near = spotShadowNearZ、far = 減衰半径(キャスタ側と同じ下限 0.5))。情報なし = -1。
public float ComputeSpotShadow(LightingPassConstants c, SamplerState linearClamp, uint lightIndex, float3 worldPos, float3 N, float radius, out float thicknessWs,
    uint thicknessTaps = 1)
{
    thicknessWs = -1.0;
    if (lightIndex >= c.spotShadowCount)
    {
        return 1.0;
    }
    const float4x4 m = c.spotShadowMatrices[lightIndex];
    const float4 clip = mul(m, float4(worldPos + N * c.spotShadowNormalOffset, 1.0));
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
    {
        // 厚みは内側へ縮めた点の光線で、補間せずに読む。受光側の距離は縮める前の点(SampleCascade と同じ理由。§8.12)。
        // w = 光源からの視線距離。
        // 縮める量 = 法線オフセット + タップの届く範囲(受光点の距離での 1 テクセルのワールド幅 = 2w / (解像度 × 行 0 の拡大率))。
        const uint tapCount = ShadowThicknessTapCount(thicknessTaps);
        const float4 clipSurface = mul(m, float4(worldPos, 1.0));
        const float texelWorld = 2.0 * clipSurface.w * c.spotShadowInvResolution / max(length(float3(m[0][0], m[0][1], m[0][2])), 1e-6);
        const float shrink = c.spotShadowNormalOffset + texelWorld * ShadowThicknessTapReach(tapCount);
        const float4 clipShrunk = mul(m, float4(worldPos - N * shrink, 1.0));
        const float2 uvShrunk = (clipShrunk.xy / max(clipShrunk.w, 1e-6)) * float2(0.5, -0.5) + 0.5;
        const float nearZ = max(c.spotShadowNearZ, 1e-3);
        const float farZ = max(radius, 0.5);
        // lightIndex はクラスタのライトリストから画素ごとに読んだもの。
        Texture2D<float> shadowMap = nonuniform((DescriptorHandle<Texture2D<float>>)c.spotShadowMapIndices[lightIndex]);
        float distanceDifference = 0.0;
        for (uint tap = 0; tap < tapCount; ++tap)
        {
            const float stored = LoadShadowDepthForThickness(shadowMap,
                uvShrunk + ShadowThicknessTapOffset(tap, tapCount) * c.spotShadowInvResolution, c.spotShadowInvResolution);
            const float storedW = nearZ * farZ / max(farZ - stored * (farZ - nearZ), 1e-4);
            distanceDifference += max(clipSurface.w - storedW, 0.0);
        }
        thicknessWs = distanceDifference / float(tapCount);
    }
    return SampleShadowPcf(c.spotShadowMapIndices[lightIndex], uv, ndc.z, c.spotShadowInvResolution);
}

// ポイントシャドウの面基底(C++ LocalShadowRenderer の kFaces と**完全一致**。+X,-X,+Y,-Y,+Z,-Z。right × up = back の右手系)。
static const float3 kPointFaceRight[6] = {
    float3(0, 0, 1), float3(0, 0, -1), float3(-1, 0, 0), float3(-1, 0, 0), float3(-1, 0, 0), float3(1, 0, 0) };
static const float3 kPointFaceUp[6] = {
    float3(0, 1, 0), float3(0, 1, 0), float3(0, 0, -1), float3(0, 0, 1), float3(0, 1, 0), float3(0, 1, 0) };
static const float3 kPointFaceForward[6] = {
    float3(1, 0, 0), float3(-1, 0, 0), float3(0, 1, 0), float3(0, -1, 0), float3(0, 0, 1), float3(0, 0, -1) };

// ポイント面(0..5)の距離マップ SRV。uint4×2 パッキング(face>>2 = 配列, face&3 = 成分)。
public uint GetPointShadowMapIndex(LightingPassConstants c, uint face)
{
    return c.pointShadowMapIndices[face >> 2][face & 3];
}

// ポイントシャドウ(先頭 1 灯)。方向の主軸で面を選び、正規化距離を手動比較する。
// thicknessWs = 受光点〜最前面キャスタの距離(距離マップなので正規化距離の差 × range)。情報なし = -1。
public float ComputePointShadow(LightingPassConstants c, SamplerState linearClamp, uint lightIndex, float3 worldPos, float3 lightPos, float range, out float thicknessWs)
{
    thicknessWs = -1.0;
    if (lightIndex != 0 || c.pointShadowEnabled == 0)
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

    // face は画素ごとの方向の主軸で決まる(面の境目が wave 内に入る)。
    Texture2D<float> distanceMap = nonuniform((DescriptorHandle<Texture2D<float>>)GetPointShadowMapIndex(c, face));
    const float stored = distanceMap.SampleLevel(linearClamp, uv, 0); // 正規化距離(クリア=1=遮蔽なし)
    // キャスタ側(LocalShadowRenderer)は range = max(radius, 0.25) で正規化して格納している。
    // 同じ下限クランプを掛けないと radius < 0.25 のライトで分母がずれ、全面誤シャドウになる。
    const float normRange = max(range, 0.25);
    const float current = length(d) / normRange;
    thicknessWs = max(current - stored, 0.0) * normRange;
    return (current - c.pointShadowBias > stored) ? 0.0 : 1.0;
}

// 直接光 1 灯の合成: 拡散(白アルベド)と鏡面を分けて評価し、lit へは diffuseColor 乗算済み拡散+鏡面、
// sssIrradiance へはアルベド乗算前の拡散放射照度(× 放射輝度)を足す。肌画素は呼び出し側が diffuseColor=0
// を渡して拡散を lit から抜き、sssIrradiance だけを SSS パスへ回す(非肌でも sssIrradiance は捨てるだけ)。
// 二層鏡面(肌): lobeMix > 0 なら alpha1 の GGX ローブを追加評価して lerp(単層 = alpha のみ)。
// 肌は油分の鋭いハイライトと角質層の広いハイライトが重なるため、単層 GGX では樹脂質に見える。
// 球面積光源(sourceRadius > 0)は specDir = 代表点方向 / specWiden = 半径/(2·距離) を渡す(既定 = 点光源)。
// energyCompensation = GGX 多重散乱の補償乗数(Brdf.slang SpecularEnergyCompensation)。
// 呼び出し側が split-sum LUT から 1 画素 1 回だけ求めて渡す。既定 1 = 補償なし(従来挙動)。
// clearCoat / clearCoatAlpha: クリアコート(ClearCoat.slang)。量 > 0 なら F0 = 0.04 のコートローブを重ね、
// 下地(拡散 + 鏡面)を (1 - Fc) で減衰する(コートで反射した光は下地に届かない)。0 = 従来どおり。
public float3 AccumulateDirectLight(float3 N, float3 viewDir, float3 lightDir, float nDotV, float3 diffuseColor, float3 f0,
    float alpha, float alpha1, float lobeMix, float3 radiance, inout float3 sssIrradiance,
    float3 specDir = float3(0.0, 0.0, 0.0), float specWiden = 0.0,
    float3 energyCompensation = float3(1.0, 1.0, 1.0),
    float clearCoat = 0.0, float clearCoatAlpha = 0.0)
{
    const float3 lSpec = specWiden > 0.0 ? specDir : lightDir;
    float3 diffuseWhite;
    float3 specular;
    EvaluateDirectBrdfSplitArea(N, viewDir, lightDir, lSpec, specWiden, nDotV, float3(1.0, 1.0, 1.0), f0, alpha, diffuseWhite, specular);
    if (lobeMix > 0.0)
    {
        float3 diffuseUnused;
        float3 specular1;
        EvaluateDirectBrdfSplitArea(N, viewDir, lightDir, lSpec, specWiden, nDotV, float3(1.0, 1.0, 1.0), f0, alpha1, diffuseUnused, specular1);
        specular = lerp(specular, specular1, lobeMix);
    }
    // クリアコート: コートローブ(面積光源のエネルギー正規化は下地と同じ式)+ 下地の減衰。
    float coatSpecular = 0.0;
    float baseAttenuation = 1.0;
    if (clearCoat > 0.0)
    {
        coatSpecular = ClearCoatSpecularDirect(N, viewDir, lSpec, nDotV, clearCoat, clearCoatAlpha, baseAttenuation)
            * SphereLightEnergy(clearCoatAlpha, specWiden);
    }
    sssIrradiance += diffuseWhite * radiance;
    return ((diffuseWhite * diffuseColor + specular * energyCompensation) * baseAttenuation + coatSpecular) * radiance;
}

// 肌の光のループへ渡す、その画素のプロファイルの値(Docs/Design/SubsurfaceScattering.md §8.1)。
// パス定数の写しを上書きして渡す形にはしない: 配列メンバを持つ大きい struct がスタックへ実体化され、動的 index の読みが遅くなる。
public struct SkinLightParams
{
    public float3 diffusionDistanceWs;   // 色別の拡散距離 d(透過率の減衰)
    public float transmissionScale;      // 背面光の透過の強さ(0 = 透過なし。Subsurface Scale 込み)
    public float shadowThicknessScale;   // シャドウ深度差 → 厚みの倍率(0 = 幾何厚みを使わない)
    public float3 transmissionTint;      // 透過光の色の補正(白 = 補正なし)
    public float transmissionNormalScale; // 透過の前方散乱ローブの法線の歪み(既定 0.3)
    public uint thicknessTaps;           // シャドウ深度差の厚みを平均するタップ数(1 / 4 / 9)
};

// 肌でない経路(forward・水など)が渡す値。透過の強さ 0 = 肌の項は評価されない。
public SkinLightParams NoSkinLightParams()
{
    SkinLightParams skin;
    skin.diffusionDistanceWs = float3(1.0, 1.0, 1.0);
    skin.transmissionScale = 0.0;
    skin.shadowThicknessScale = 0.0;
    skin.transmissionTint = float3(1.0, 1.0, 1.0);
    skin.transmissionNormalScale = kSubsurfaceTransmissionNormalScaleDefault;
    skin.thicknessTaps = 1;
    return skin;
}

// パス定数に入っている既定のプロファイル(表が無いとき・枠 0 と同じ値)。
public SkinLightParams DefaultSkinLightParams(LightingPassConstants c)
{
    SkinLightParams skin;
    skin.diffusionDistanceWs = c.sssDiffusionDistanceWs;
    skin.transmissionScale = c.sssTransmissionScale;
    skin.shadowThicknessScale = c.sssShadowThicknessScale;
    // パス定数には無い項目 = 既定値(表の枠 0 と同じ)。
    skin.transmissionTint = float3(1.0, 1.0, 1.0);
    skin.transmissionNormalScale = kSubsurfaceTransmissionNormalScaleDefault;
    skin.thicknessTaps = max(c.sssThicknessTaps, 1u);
    return skin;
}

// 肌の透過(背面光。耳・鼻・指の逆光)。radiance は影を掛けない放射輝度(厚みが遮蔽の表現そのもの)。
// geomThicknessWs = シャドウマップ由来の遮蔽厚み(-1 = 情報なし)× sssShadowThicknessScale、
// pinThicknessWs = マテリアルの追加厚み。両方無い(情報なし & 追加 0)ときは**透過しない**
// (厚みが分からないライトに固定厚みを当てると、厚い頭部・胴体にも一律の透過が乗る)。
// skin = その画素のプロファイルから取った値(SkinLightParams。遅延ライティングが G-Buffer の枠番号で表を引いて作る)。
public float3 SkinTransmission(SkinLightParams skin, float3 N, float3 viewDir, float3 lightDir, float geomThicknessWs, float pinThicknessWs, float3 radiance)
{
    float thickness = pinThicknessWs;
    if (geomThicknessWs >= 0.0 && skin.shadowThicknessScale > 0.0)
    {
        thickness += geomThicknessWs * skin.shadowThicknessScale;
    }
    else if (pinThicknessWs <= 0.0)
    {
        return float3(0.0, 0.0, 0.0);
    }
    // 透過して出る光も拡散(ランバート)なので、表の拡散(Diffuse() = 1/π)と同じく 1/π で正規化する。
    // 無いと透過だけ π 倍強くなり、明暗境界の影側が表より明るく光る(§8.12)。
    return BurleyTransmittance(thickness, skin.diffusionDistanceWs) * skin.transmissionTint
        * TransmissionGeometry(N, viewDir, lightDir, skin.transmissionNormalScale)
        * (skin.transmissionScale * INV_PI * radiance);
}

// ---- ローカルライトの入射(向き・減衰・影)。BRDF の評価と分けてある: 面の式(ShadePointLight / ShadeSpotLight)と、
//      面でない受光(髪の頂点ごとの照明 = Passes/HairLighting.slang)が同じ値を使う(式を二重に持たない)。----
public struct LocalLightSample
{
    public float3 lightDir;        // 受光点 → 光(単位)
    public float3 toLight;         // 受光点 → 光(正規化前)
    public float distance;
    public float3 unshadowed;      // 影を掛けない放射輝度(色 × 強さ × 距離減衰 × 円錐減衰)
    public float shadow;           // 1 = lit / 0 = 全遮蔽
    public float geomThicknessWs;  // シャドウ深度差の厚み(-1 = 情報なし)
    public float sourceRadius;     // 球面光源の半径
    public bool valid;             // false = 寄与なし(スポットの円錐の外)
};

public LocalLightSample EvaluatePointLight(LightingPassConstants c, SamplerState linearClamp, uint lightIndex, float3 worldPos)
{
    const GpuPointLight light = LoadPointLight(c.pointLightBufferIndex, lightIndex);
    LocalLightSample s;
    s.toLight = light.position - worldPos;
    s.distance = length(s.toLight);
    s.lightDir = s.toLight / max(s.distance, 1e-4);
    s.unshadowed = light.color * (light.intensity * PointAttenuation(s.distance, light.radius));
    s.shadow = ComputePointShadow(c, linearClamp, lightIndex, worldPos, light.position, light.radius, s.geomThicknessWs);
    s.sourceRadius = light.sourceRadius;
    s.valid = true;
    return s;
}

// N = 影の法線オフセットの向き。thicknessTaps = 厚みを平均するタップ数(肌だけ 1 より多い)。
public LocalLightSample EvaluateSpotLight(LightingPassConstants c, SamplerState linearClamp, uint lightIndex, float3 worldPos, float3 N,
    uint thicknessTaps = 1)
{
    const GpuSpotLight light = LoadSpotLight(c.spotLightBufferIndex, lightIndex);
    LocalLightSample s;
    s.toLight = light.position - worldPos;
    s.distance = length(s.toLight);
    s.lightDir = s.toLight / max(s.distance, 1e-4);
    const float attenuation = PointAttenuation(s.distance, light.radius)
        * SpotConeAttenuation(light.direction, s.lightDir, light.cosInner, light.cosOuter);
    s.unshadowed = float3(0.0, 0.0, 0.0);
    s.shadow = 1.0;
    s.geomThicknessWs = -1.0;
    s.sourceRadius = light.sourceRadius;
    s.valid = attenuation > 0.0;
    if (s.valid)
    {
        s.shadow = ComputeSpotShadow(c, linearClamp, lightIndex, worldPos, N, light.radius, s.geomThicknessWs, thicknessTaps);
        s.unshadowed = light.color * (light.intensity * attenuation);
    }
    return s;
}

/**
* クラスタ(clusterIndex 有効)か全件走査でローカルライトを順に訪れる(AccumulateLocalLights と同じ集合・同じ順)。
* 訪れた先が自分の式で積む(面でない受光用。面は AccumulateLocalLights)。
*/
public interface ILocalLightVisitor
{
    [mutating] void Visit(LocalLightSample light);
};

public void VisitLocalLights<TVisitor : ILocalLightVisitor>(LightingPassConstants c, SamplerState linearClamp, uint clusterIndex,
    float3 worldPos, float3 N, inout TVisitor visitor)
{
    if (clusterIndex != 0xFFFFFFFFu)
    {
        ByteAddressBuffer clusterCounts = (DescriptorHandle<ByteAddressBuffer>)c.clusterLightCountIndex;
        ByteAddressBuffer clusterIndices = (DescriptorHandle<ByteAddressBuffer>)c.clusterLightIndicesIndex;
        const uint count = clusterCounts.Load(clusterIndex * 4);
        const uint listBase = clusterIndex * c.maxLightsPerCluster;
        for (uint k = 0; k < count; ++k)
        {
            const uint entry = clusterIndices.Load((listBase + k) * 4);
            if ((entry & 0x80000000u) != 0)
            {
                const LocalLightSample spot = EvaluateSpotLight(c, linearClamp, entry & 0x7FFFFFFFu, worldPos, N);
                if (spot.valid)
                {
                    visitor.Visit(spot);
                }
            }
            else
            {
                visitor.Visit(EvaluatePointLight(c, linearClamp, entry, worldPos));
            }
        }
        return;
    }
    for (uint j = 0; j < c.pointLightCount; ++j)
    {
        visitor.Visit(EvaluatePointLight(c, linearClamp, j, worldPos));
    }
    for (uint i = 0; i < c.spotLightCount; ++i)
    {
        const LocalLightSample spot = EvaluateSpotLight(c, linearClamp, i, worldPos, N);
        if (spot.valid)
        {
            visitor.Visit(spot);
        }
    }
}

// ポイントライト1個ぶんの寄与(ブルート/クラスタ両経路で共有)。
public float3 ShadePointLight(LightingPassConstants c, SamplerState linearClamp, uint lightIndex, float3 N, float3 viewDir, float3 worldPos,
    float nDotV, float3 diffuseColor, float3 f0, float alpha, float alpha1, float lobeMix,
    bool isSubsurface, SkinLightParams skin, float pinThicknessWs, inout float3 sssIrradiance,
    float foliageTranslucency = 0.0, float3 foliageBaseColor = float3(0.0, 0.0, 0.0),
    float3 energyCompensation = float3(1.0, 1.0, 1.0),
    float clearCoat = 0.0, float clearCoatAlpha = 0.0)
{
    const LocalLightSample light = EvaluatePointLight(c, linearClamp, lightIndex, worldPos);
    if (isSubsurface && skin.transmissionScale > 0.0)
    {
        sssIrradiance += SkinTransmission(skin, N, viewDir, light.lightDir, light.geomThicknessWs, pinThicknessWs, light.unshadowed);
    }
    // 球面積光源: 鏡面だけ代表点方向 + エネルギー正規化(拡散/減衰/影は中心のまま)。
    float specWiden;
    const float3 specDir = SphereLightSpecularDir(N, viewDir, light.toLight, light.distance, light.sourceRadius, specWiden);
    return AccumulateDirectLight(N, viewDir, light.lightDir, nDotV, diffuseColor, f0, alpha, alpha1, lobeMix,
        light.unshadowed * light.shadow, sssIrradiance, specDir, specWiden, energyCompensation, clearCoat, clearCoatAlpha)
        + FoliageTransmission(N, viewDir, light.lightDir, foliageTranslucency, foliageBaseColor, light.unshadowed * light.shadow);
}

// スポットライト1個ぶんの寄与(距離減衰 × 円錐減衰)。
public float3 ShadeSpotLight(LightingPassConstants c, SamplerState linearClamp, uint lightIndex, float3 N, float3 viewDir, float3 worldPos,
    float nDotV, float3 diffuseColor, float3 f0, float alpha, float alpha1, float lobeMix,
    bool isSubsurface, SkinLightParams skin, float pinThicknessWs, inout float3 sssIrradiance,
    float foliageTranslucency = 0.0, float3 foliageBaseColor = float3(0.0, 0.0, 0.0),
    float3 energyCompensation = float3(1.0, 1.0, 1.0),
    float clearCoat = 0.0, float clearCoatAlpha = 0.0)
{
    const LocalLightSample light = EvaluateSpotLight(c, linearClamp, lightIndex, worldPos, N, isSubsurface ? skin.thicknessTaps : 1u);
    if (!light.valid)
    {
        return 0.0;
    }
    if (isSubsurface && skin.transmissionScale > 0.0)
    {
        sssIrradiance += SkinTransmission(skin, N, viewDir, light.lightDir, light.geomThicknessWs, pinThicknessWs, light.unshadowed);
    }
    float specWiden;
    const float3 specDir = SphereLightSpecularDir(N, viewDir, light.toLight, light.distance, light.sourceRadius, specWiden);
    return AccumulateDirectLight(N, viewDir, light.lightDir, nDotV, diffuseColor, f0, alpha, alpha1, lobeMix,
        light.unshadowed * light.shadow, sssIrradiance, specDir, specWiden, energyCompensation, clearCoat, clearCoatAlpha)
        + FoliageTransmission(N, viewDir, light.lightDir, foliageTranslucency, foliageBaseColor, light.unshadowed * light.shadow);
}

// ピクセルが属する froxel の線形インデックスを返す(reverse-Z 無限遠 → 線形 view 距離 = near/depth)。
public uint ComputeClusterIndex(LightingPassConstants c, int2 pixel, float depth)
{
    const float viewZ = c.clusterZNear / depth;
    const float logRatio = log2(c.clusterZFar / c.clusterZNear);
    const float zScale = float(c.clusterGridZ) / logRatio;
    const float zBias = -float(c.clusterGridZ) * log2(c.clusterZNear) / logRatio;
    uint slice = uint(max(log2(viewZ) * zScale + zBias, 0.0));
    slice = min(slice, c.clusterGridZ - 1);
    const uint tileX = min(uint(pixel.x) / c.clusterTileSizePx, c.clusterGridX - 1);
    const uint tileY = min(uint(pixel.y) / c.clusterTileSizePx, c.clusterGridY - 1);
    return tileX + c.clusterGridX * (tileY + c.clusterGridY * slice);
}

// ===== ローカル反射プローブ + アンビエント IBL(遅延ライティング / 水面 forward 共有)=====
public struct ReflectionProbeRecord // GpuReflectionProbe(96B)のミラー。レイアウトは C++ と一致必須
{
    public float3 position;
    public float invTransition;
    public float3 boxHalfExtents;
    public uint shape;          // 0=Sphere 1=Box(shapeAndMips 下位 8bit)
    public uint mipCount;       // per-probe prefiltered mip 数(解像度可変。shapeAndMips bit8-15)
    public float3 basisRight;
    public float influenceRadius;
    public float3 basisUp;
    public uint prefilteredCubeSrv;
    public float3 basisForward;
    public uint shSrv;
    public float3 captureOffsetWorld; // キャプチャ点 - position(パララックスの視点)
    public float brightness;
};

public ReflectionProbeRecord LoadReflectionProbe(uint bufferIndex, uint probeIndex)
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
// フェードは smoothstep(両端で傾き 0)。線形だとフェードの両端で明るさの傾きが折れ、縁に明暗の筋(マッハバンド)が見える
// (RendererTests ReflectionProbeComposition.InfluenceFadeHasNoStepsReversalsOrKinks)。
public float ComputeReflectionProbeWeight(ReflectionProbeRecord probe, float3 worldPos)
{
    float inside;
    if (probe.shape == 0)
    {
        // Sphere: 半径境界からのフェード。
        const float distance = length(worldPos - probe.position);
        inside = (probe.influenceRadius - distance) * probe.invTransition;
    }
    else
    {
        // Box: プローブローカル(basis = 回転の転置)での各軸残距離の最小 = 最も境界に近い軸でフェード。
        const float3 offset = worldPos - probe.position;
        const float3 local = abs(float3(
            dot(probe.basisRight, offset), dot(probe.basisUp, offset), dot(probe.basisForward, offset)));
        const float3 remain = probe.boxHalfExtents - local;
        inside = min(remain.x, min(remain.y, remain.z)) * probe.invTransition;
    }
    return smoothstep(0.0, 1.0, inside);
}

/**
* パララックス補正: キューブマップは**キャプチャ点から見た方向**の記録なので、そのまま反射方向で引くと
* 映り込みが受光面の位置に追従しない(壁に寄っても映り込みが動かない)。影響形状(Sphere/Box)を
* プロキシジオメトリとして反射レイ(worldPos + t·R)を内側から交差させ、キャプチャ点(= プローブ位置)
* から交点への方向でキューブを引く。重み > 0(= 形状の内側)でのみ呼ばれる前提(交差 t は常に正)。
*/
public float3 ParallaxCorrectReflection(ReflectionProbeRecord probe, float3 worldPos, float3 reflectionDir)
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
// giVolumeWeight: 拡散側にプローブボリューム(gi.bakevolume)が効いている割合(0..1)。ボリュームは
// 空間変化する焼き込みなので、反射プローブの SH(1 点キャプチャ)で上書きしない(鏡面だけ上書き)。
public void EvaluateAmbientIbl(LightingPassConstants c, SamplerState linearClamp, float3 worldPos, float3 N, float3 reflectionDir, float roughness, uint clusterIndex,
    float4 ssr, float3 skyIrradiance, float3 skySpecular, float skySpecularVisibility, float giVolumeWeight,
    out float3 outIrradiance, out float3 outSpecular)
{
    outIrradiance = skyIrradiance;
    outSpecular = skySpecular * skySpecularVisibility;
    if (c.reflectionProbeBufferIndex == kInvalidResourceIndex)
    {
        // プローブ無しでも SSR は最上層として効く(信頼度 lerp)。
        outSpecular = lerp(outSpecular, ssr.rgb, ssr.a);
        return;
    }

    // クラスタリスト(useClusters 時)か全プローブブルートか。どちらもリスト順 = サイズ降順が保存
    // されている(カリング CS が配列順 append)ので、ペインターズ合成(後勝ち)がそのまま成立する。
    const bool clustered = clusterIndex != 0xFFFFFFFFu
        && c.clusterProbeCountIndex != kInvalidResourceIndex;
    uint loopCount = c.reflectionProbeCount;
    if (clustered)
    {
        DescriptorHandle<ByteAddressBuffer> cntHandle = (DescriptorHandle<ByteAddressBuffer>)c.clusterProbeCountIndex;
        ByteAddressBuffer probeCounts = cntHandle;
        loopCount = min(probeCounts.Load(clusterIndex * 4), c.maxProbesPerCluster);
    }

    // クラスタリストのハンドルはループ外で 1 回(clustered=false のときは未使用のまま)。
    ByteAddressBuffer probeIndices = (DescriptorHandle<ByteAddressBuffer>)
        (clustered ? c.clusterProbeIndicesIndex : c.reflectionProbeBufferIndex);
    for (uint i = 0; i < loopCount; ++i)
    {
        uint probeIndex = i;
        if (clustered)
        {
            probeIndex = probeIndices.Load((clusterIndex * c.maxProbesPerCluster + i) * 4);
        }
        const ReflectionProbeRecord probe = LoadReflectionProbe(c.reflectionProbeBufferIndex, probeIndex);
        const float weight = ComputeReflectionProbeWeight(probe, worldPos);
        if (weight <= 0.0)
        {
            continue;
        }
        // probe はバッファから読んだレコード(クラスタ経路では画素ごと)。キューブと SH の index は一様でない。
        TextureCube<float4> prefiltered = nonuniform((DescriptorHandle<TextureCube<float4>>)probe.prefilteredCubeSrv);
        // パララックス補正した方向 + per-probe の mip 数(解像度可変)で引く。
        const float3 correctedDir = ParallaxCorrectReflection(probe, worldPos, reflectionDir);
        const float probeMip = roughness * float(max(probe.mipCount, 1) - 1);
        const float3 probeSpecular = prefiltered.SampleLevel(linearClamp, correctedDir, probeMip).rgb
            * probe.brightness;
        const float3 probeIrradiance = EvaluateIrradianceShNonUniform(probe.shSrv, N) * probe.brightness;
        outSpecular = lerp(outSpecular, probeSpecular, weight);
        outIrradiance = lerp(outIrradiance, probeIrradiance, weight * (1.0 - giVolumeWeight));
    }

    // SSR = 反射の最上層(信頼度 lerp)。外れた画素は上で合成したプローブ/スカイが残る = 層構造。
    outSpecular = lerp(outSpecular, ssr.rgb, ssr.a);
}

// ======================================================================
// 遅延ライティングと forward(半透明)が**同じコード**で照らすための組み立て部品(LitTranslucency.md §2.1)。
// 式を二重に持たない: 両方がこれらを呼び、違いは呼び側の分岐(肌・植生・クリアコート・SSR・SSAO・デバッグ表示)だけ。
// ======================================================================

/** 環境光の評価結果(クリアコートが中間値を使うので構造体で返す)。 */
public struct AmbientLighting
{
    public float3 baseDiffuseIrradiance; // 拡散の基底(GI ボリューム → 空 SH)。プローブ合成の前
    public float skyVisibility;          // 空のプリフィルタに掛ける空可視率(GI ボリュームが焼いた値)
    public float giVolumeWeight;         // 拡散に GI ボリュームが効いている割合
    public float3 irradiance;            // プローブ合成後の拡散放射照度
    public float3 specularRadiance;      // プローブ・SSR 合成後の鏡面放射輝度(プリフィルタ済み)
    public float3 specularIbl;           // 分割後の鏡面(単一散乱 + 多重散乱)。LUT が無ければ 0
    public float3 diffuseWeight;         // 拡散へ渡す残り(kD)。LUT が無ければ 1
    public float3 energyCompensation;    // 直接光の多重散乱補償。LUT が無ければ 1
    public float2 envBrdf;               // split-sum LUT の値(クリアコートが同じ LUT を別粗さで引く。LUT 無し = 0)
};

/** 空のプリフィルタキューブ(粗さ → mip)。無効なら 0。 */
public float3 SampleSkySpecularRadiance(LightingPassConstants c, SamplerState linearClamp, float3 reflectionDir, float roughness)
{
    if (c.prefilteredEnvIndex == kInvalidResourceIndex)
    {
        return float3(0.0, 0.0, 0.0);
    }
    TextureCube<float4> prefilteredEnv = (DescriptorHandle<TextureCube<float4>>)c.prefilteredEnvIndex;
    return prefilteredEnv.SampleLevel(linearClamp, reflectionDir, roughness * float(c.prefilteredMipCount - 1)).rgb;
}

/**
* 環境光の拡散の基底(反射プローブを合成する前)。優先順: ボリューム内 = GI プローブ(空間変化)→ ボリューム外/未ベイク = 空 SH →
* どちらも無ければ 0(影は黒)。定数環境光フォールバックは持たない(物理的に不正。環境光が要ればスカイライト or gi.bakevolume)。
* 返り値は SH 契約どおり cosine 畳み込み+1/π 込み(拡散反射率を掛ければそのまま放射輝度。追加の 1/π は掛けない)。
* skyVisibility = 空のプリフィルタ鏡面に掛ける空可視率、giVolumeWeight = GI ボリュームが効いている割合(反射プローブの SH が
* 上書きしない分)。どちらも EvaluateAmbientIbl へ渡す。遅延・forward(半透明)・水が同じ関数を使う。
*/
public float3 EvaluateAmbientDiffuseBase(LightingPassConstants c, float3 worldPos, float3 N, float3 viewDir,
    out float skyVisibility, out float giVolumeWeight)
{
    float3 irradiance = float3(0.0, 0.0, 0.0);
    skyVisibility = 1.0;
    giVolumeWeight = 0.0;
    const bool hasSkySh = c.skyIrradianceShIndex != kInvalidResourceIndex;
    if (c.probeIndexGridIndex != kInvalidResourceIndex)
    {
        float volumeWeight;
        float volumeSkyVisibility;
        const float3 volumeIrradiance = SampleProbeVolumeAdaptive(
            c.probeIndexGridIndex, c.probeIndexGridOffset, c.probeBrickMetaIndex, c.probeBrickMetaOffset, c.probePoolIndex,
            c.probeGridOriginWs, c.probeCellSizeWs, uint3(c.probeGridCountX, c.probeGridCountY, c.probeGridCountZ),
            worldPos, N, viewDir, c.probeNormalBiasWs, volumeWeight, volumeSkyVisibility);
        // 境界の半セル/無効プローブでは、空 SH があれば空へ、無ければ 0 へフェード(継ぎ目なし)。
        const float3 outside = hasSkySh ? EvaluateIrradianceSh(c.skyIrradianceShIndex, N) : float3(0.0, 0.0, 0.0);
        irradiance = lerp(outside, volumeIrradiance, volumeWeight);
        giVolumeWeight = volumeWeight;
        // 空可視率はそのまま使わず √ で緩める(モンテカルロの半球平均は鏡面ローブより過大に遮蔽するため)。
        skyVisibility = lerp(1.0, sqrt(saturate(volumeSkyVisibility * 2.0)), volumeWeight);
    }
    else if (hasSkySh)
    {
        irradiance = EvaluateIrradianceSh(c.skyIrradianceShIndex, N);
    }
    return irradiance;
}

/**
* 参加媒質(フォグ)の環境光 = 立体角平均の放射輝度(等方位相の in-scatter の入力)。優先順は EvaluateAmbientDiffuseBase と同じ:
* ボリューム内 = GI プローブ(SampleProbeVolumeIsotropic。屋内では空でなくその場のプローブを使う。壁越しのプローブは Chebyshev 可視性で抑える。面が無いので裏面の重みは無い)→ 範囲外・無効プローブ = 空 SH
* (IsotropicRadianceSh)→ どちらも無ければ 0。giVolumeWeight = GI ボリュームが効いている割合。
*/
public float3 EvaluateAmbientIsotropicRadiance(LightingPassConstants c, float3 worldPos, out float giVolumeWeight)
{
    giVolumeWeight = 0.0;
    const float3 sky = c.skyIrradianceShIndex != kInvalidResourceIndex
        ? IsotropicRadianceSh(c.skyIrradianceShIndex) : float3(0.0, 0.0, 0.0);
    if (c.probeIndexGridIndex == kInvalidResourceIndex)
    {
        return sky;
    }
    const float3 volume = SampleProbeVolumeIsotropic(
        c.probeIndexGridIndex, c.probeIndexGridOffset, c.probeBrickMetaIndex, c.probeBrickMetaOffset, c.probePoolIndex,
        c.probeGridOriginWs, c.probeCellSizeWs, uint3(c.probeGridCountX, c.probeGridCountY, c.probeGridCountZ),
        worldPos, giVolumeWeight);
    return lerp(sky, volume, giVolumeWeight);
}

/**
* 環境光: 拡散の基底(GI プローブボリューム(gi.bakevolume)→ 空 SH → 0)+ 空のプリフィルタ + 反射プローブ(+ SSR)+ split-sum の分割。
* clusterIndex = 反射プローブのクラスタ(0xFFFFFFFF = 全件)。ssr = SSR 項(使わない経路は 0)。
*/
public AmbientLighting EvaluateAmbientLighting(LightingPassConstants c, SamplerState linearClamp, float3 worldPos, float3 N,
    float3 viewDir, float nDotV, float3 f0, float roughness, uint clusterIndex, float4 ssr)
{
    AmbientLighting result;
    result.baseDiffuseIrradiance = EvaluateAmbientDiffuseBase(c, worldPos, N, viewDir, result.skyVisibility, result.giVolumeWeight);

    // ---- 鏡面: 空のプリフィルタを基底に、影響内の反射プローブ(サイズ降順のペインターズ)と SSR が上へ重なる。
    //      空可視率は空の項だけに掛ける(プローブはシーンを焼いている = 空遮蔽が既に入っている)。 ----
    const float3 reflectionDir = reflect(-viewDir, N);
    EvaluateAmbientIbl(c, linearClamp, worldPos, N, reflectionDir, roughness, clusterIndex, ssr,
        result.baseDiffuseIrradiance, SampleSkySpecularRadiance(c, linearClamp, reflectionDir, roughness),
        result.skyVisibility, result.giVolumeWeight, result.irradiance, result.specularRadiance);

    // ---- エネルギー分割(Fdez-Agüera 2019。Brdf.slang ComputeIblEnergySplit)。split-sum LUT 1 枚から、鏡面の単一散乱・
    //      多重散乱・拡散へ渡す残りを得る(鏡面が持ち去った分だけ拡散が減る = 合計が入射を超えない)。
    //      直接光は放射輝度と放射照度を分けて持てないので、解析光源向けの補償乗数を 1 画素 1 回求めて全灯へ渡す。
    //      LUT が無ければ鏡面 0・拡散素通し(分割なし)。 ----
    result.specularIbl = float3(0.0, 0.0, 0.0);
    result.diffuseWeight = float3(1.0, 1.0, 1.0);
    result.energyCompensation = float3(1.0, 1.0, 1.0);
    result.envBrdf = float2(0.0, 0.0);
    if (c.envBrdfLutIndex != kInvalidResourceIndex)
    {
        Texture2D<float2> envBrdfLut = (DescriptorHandle<Texture2D<float2>>)c.envBrdfLutIndex;
        result.envBrdf = envBrdfLut.SampleLevel(linearClamp, float2(nDotV, roughness), 0);
        const IblEnergySplit split = ComputeIblEnergySplit(f0, roughness, nDotV, result.envBrdf);
        // 多重散乱分はローブが広がっているので、プリフィルタ放射輝度ではなく放射照度で拾う。
        result.specularIbl = result.specularRadiance * split.singleScatterSpecular + result.irradiance * split.multiScatterSpecular;
        result.diffuseWeight = split.diffuseWeight;
        result.energyCompensation = SpecularEnergyCompensation(f0, result.envBrdf.x + result.envBrdf.y);
    }
    return result;
}

/**
* 平行光 i の入射: 方向・影付き放射輝度(色 × 強さ × 影 × 雲影)・影を掛けない放射輝度(肌の透過用。雲影は掛ける)・
* 鏡面の代表方向(太陽円盤)。先頭ライト = 太陽だけ CSM・雲影・大気透過率を掛ける(2 灯目以降は補助光扱い)。
* shadowViewDepth = ShadowViewDistance、pixel = カスケード境界のディザ用の画面位置。
*/
public void EvaluateDirectionalLight(LightingPassConstants c, SamplerState linearClamp, uint lightIndex, float3 worldPos,
    float3 N, float3 viewDir, float shadowViewDepth, float2 pixel,
    out float3 lightDir, out float3 shadowedRadiance, out float3 unshadowedRadiance, out float geomThicknessWs,
    out float3 specDir, out float specWiden, uint thicknessTaps = 1, uint excludeHairInstance = kHairShadowNoInstance)
{
    const GpuDirectionalLight light = LoadDirectionalLight(c.directionalLightBufferIndex, lightIndex);
    lightDir = normalize(-light.direction);
    geomThicknessWs = -1.0;
    float shadow = 1.0;
    float cloudShadow = 1.0;
    if (lightIndex == 0u)
    {
        shadow = ComputeSunShadow(c, linearClamp, worldPos, N, shadowViewDepth, pixel, geomThicknessWs, thicknessTaps);
        // 雲影と髪の影は影つき・影なしの両方に掛ける(影なし = 肌の透過の入射光。髪の陰の耳が髪を無視して透けない)。
        cloudShadow = SampleCloudShadow(c, linearClamp, worldPos)
            * HairSunShadow(c.hairShadowTileCount, c.hairShadowTilesIndex, c.hairShadowTilesOffset, c.hairShadowDepthIndex,
                c.hairShadowLayersIndex, linearClamp, worldPos, excludeHairInstance);
    }
    const float3 lightColor = (lightIndex == 0u) ? light.color * c.sunTransmittance : light.color;
    shadowedRadiance = lightColor * (light.intensity * shadow * cloudShadow);
    unshadowedRadiance = lightColor * (light.intensity * cloudShadow);
    // 太陽円盤(角半径): 鏡面だけ代表方向 + エネルギー正規化(拡散/影は中心方向のまま。点/スポットの球面光源と同じ扱い)。
    specDir = DirectionalLightSpecularDir(N, viewDir, lightDir, light.angularRadius, specWiden);
}

/**
* ローカルライト(ポイント + スポット)の寄与の和。clusterIndex 有効(0xFFFFFFFF 以外)= froxel のライトリスト
* (bit31 立 = スポット)、無効 = 全件。肌・植生・クリアコートの引数は遅延だけが使う(既定 = 無し)。
*/
public float3 AccumulateLocalLights(LightingPassConstants c, SamplerState linearClamp, uint clusterIndex,
    float3 N, float3 viewDir, float3 worldPos, float nDotV, float3 diffuseColor, float3 f0, float alpha, float alpha1, float lobeMix,
    bool isSubsurface, SkinLightParams skin, float pinThicknessWs, inout float3 sssIrradiance,
    float foliageTranslucency = 0.0, float3 foliageBaseColor = float3(0.0, 0.0, 0.0),
    float3 energyCompensation = float3(1.0, 1.0, 1.0), float clearCoat = 0.0, float clearCoatAlpha = 0.0)
{
    float3 lit = float3(0.0, 0.0, 0.0);
    if (clusterIndex != 0xFFFFFFFFu)
    {
        ByteAddressBuffer clusterCounts = (DescriptorHandle<ByteAddressBuffer>)c.clusterLightCountIndex;
        ByteAddressBuffer clusterIndices = (DescriptorHandle<ByteAddressBuffer>)c.clusterLightIndicesIndex;
        const uint count = clusterCounts.Load(clusterIndex * 4);
        const uint listBase = clusterIndex * c.maxLightsPerCluster;
        for (uint k = 0; k < count; ++k)
        {
            const uint entry = clusterIndices.Load((listBase + k) * 4);
            if ((entry & 0x80000000u) != 0)
            {
                lit += ShadeSpotLight(c, linearClamp, entry & 0x7FFFFFFFu, N, viewDir, worldPos, nDotV, diffuseColor, f0, alpha, alpha1,
                    lobeMix, isSubsurface, skin, pinThicknessWs, sssIrradiance, foliageTranslucency, foliageBaseColor, energyCompensation,
                    clearCoat, clearCoatAlpha);
            }
            else
            {
                lit += ShadePointLight(c, linearClamp, entry, N, viewDir, worldPos, nDotV, diffuseColor, f0, alpha, alpha1,
                    lobeMix, isSubsurface, skin, pinThicknessWs, sssIrradiance, foliageTranslucency, foliageBaseColor, energyCompensation,
                    clearCoat, clearCoatAlpha);
            }
        }
        return lit;
    }
    for (uint j = 0; j < c.pointLightCount; ++j)
    {
        lit += ShadePointLight(c, linearClamp, j, N, viewDir, worldPos, nDotV, diffuseColor, f0, alpha, alpha1, lobeMix,
            isSubsurface, skin, pinThicknessWs, sssIrradiance, foliageTranslucency, foliageBaseColor, energyCompensation, clearCoat, clearCoatAlpha);
    }
    for (uint s = 0; s < c.spotLightCount; ++s)
    {
        lit += ShadeSpotLight(c, linearClamp, s, N, viewDir, worldPos, nDotV, diffuseColor, f0, alpha, alpha1, lobeMix,
            isSubsurface, skin, pinThicknessWs, sssIrradiance, foliageTranslucency, foliageBaseColor, energyCompensation, clearCoat, clearCoatAlpha);
    }
    return lit;
}
