// バッファ可視化のフルスクリーンパス(デバッグ用)。G-Buffer / SSAO / HDR シーンカラー等を
// モードに応じて表示用 LDR へ変換する。切り替えはコンソール変数 r.DebugView(C++ DebugViewPass)。
// bindless なので可視化対象ごとのシェーダバリアントは不要(SRV インデックスの差し替えのみ)。

// モード値。C++ 側 DebugViewMode(Renderer/Private/DebugViewPass.h)と一致させること。
static const uint kDebugViewAlbedo = 1;
static const uint kDebugViewNormal = 2;
static const uint kDebugViewRoughness = 3;
static const uint kDebugViewMetallic = 4;
static const uint kDebugViewDepth = 5;
static const uint kDebugViewSsao = 6;
static const uint kDebugViewSceneColorHdr = 7;
// レイトレースの検証ビュー(専用エントリ PsDebugViewRt。TLAS/シェーディングテーブルの正しさが直接見える)。
static const uint kDebugViewRtAlbedo = 8;
static const uint kDebugViewRtNormal = 9;
static const uint kDebugViewRtInstance = 10;
// 拡散アンビエント SH の可視化(ベイク前=空/ベイク後=プローブ の差分確認用)。
static const uint kDebugViewAmbientSh = 11;
// Hi-Z(深度ピラミッド)の可視化。hzbMip で表示するレベルを選ぶ(GPU オクルージョンの土台の確認用)。
static const uint kDebugViewHzb = 12;
// VisBuffer のメッシュレット分割(要 r.VisBuffer 1)。ラスタが実際に書いた画素だけが色づく。
static const uint kDebugViewMeshlet = 13;
// パイプライン帰属: 各画素をどのジオメトリ経路が描いたかで色分け(緑=VisBuffer/メッシュレット 赤=レガシー)。
static const uint kDebugViewPipelineAttribution = 14;
// ---- マイクロポリゴン(MPH)デバッグビュー(GDC2026 Anvil p91「Triangle Ratio View」/ p94 Overdraw 相当) ----
static const uint kDebugViewTriangleDensity = 15; // 三角形のスクリーン面積(緑=1三角形/px・青=粗い・赤=1px未満)
static const uint kDebugViewClusterLod = 16;      // クラスタ LOD 段(cullInfo.lodError×maxScale の log2 バンド)
static const uint kDebugViewRasterClass = 17;     // SW/HW ラスタ帰属(hybrid の slotClass)
static const uint kDebugViewOverdraw = 18;        // 画素あたりのラスタ回数(HW 経路の PS カウンタ)
// Unlit: ライティング無しの見た目確認。ジオメトリ = アルベドそのまま、背景(depth=0)= 空の HDR に露出のみ。
static const uint kDebugViewUnlit = 19;
// ---- シェーディング/ライティングの内訳(G-Buffer と各段の中間結果をそのまま見る) ----
static const uint kDebugViewShadingModel = 20;   // G-Buffer0 alpha のシェーディングモデル
static const uint kDebugViewWorldPosition = 21;  // 深度から復元したワールド座標(1m グリッド)
static const uint kDebugViewVelocity = 22;       // 速度バッファ(色相=向き・明度=大きさ)
static const uint kDebugViewLightComplexity = 23;// クラスタあたりのローカルライト件数
static const uint kDebugViewLuminance = 24;      // 露出後輝度の false color(EV 段)
static const uint kDebugViewNumericCheck = 25;   // NaN / Inf / 負値の検出
static const uint kDebugViewSsr = 26;            // SSR term
static const uint kDebugViewVolumetricFog = 27;  // フォグの inscatter / 透過率
static const uint kDebugViewSssDiffuse = 28;     // 肌の拡散放射照度
// ---- アセット/マテリアルの同定(要 r.VisBuffer 1。payload → インスタンス → スロットテーブル) ----
static const uint kDebugViewMaterialId = 29;       // マテリアル同一性(paramOffset)のハッシュ色
static const uint kDebugViewObjectId = 30;         // インスタンス同一性(pickingId)のハッシュ色
static const uint kDebugViewTexelDensity = 31;     // テクセル密度(1px あたりのテクセル数)
static const uint kDebugViewShaderComplexity = 32; // マテリアル PS のコスト熱図(cook 済み DXIL 長)
static const uint kDebugViewTerrainWorldData = 33;  // 地形 WorldData 層の熱図オーバーレイ(Lit に重ねる)
static const uint kDebugViewTextureStreaming = 34;  // テクスチャストリーミング: 要る mip と常駐 mip の比較(要 r.VisBuffer 1)
// ---- G-Buffer3(GBufferEmissiveAoUnlit.md)----
static const uint kDebugViewEmissive = 35;   // エミッシブ / Unlit の色(露出のみ・トーンマップ無し)
static const uint kDebugViewMaterialAo = 36; // マテリアル AO(白 = 遮蔽なし)
// ---- 肌 SSS(SubsurfaceScattering.md §8.5)----
static const uint kDebugViewSssProfile = 37;   // プロファイルの枠番号の色分け(明度 = Subsurface Scale)
static const uint kDebugViewSssThickness = 38; // 太陽の透過に使った厚み(ライティングが分離バッファへ書いた値)
// ---- テクスチャストリーミングの見積もりの検証(VideoMemoryBudget.md §8.4)----
static const uint kDebugViewPrimitiveDistance = 40; // 見積もりの距離(スロットの箱の一番近い点まで)と、画素の三角形までの実際の距離の比較(要 r.VisBuffer 1)
static const uint kDebugViewMeshUvDensity = 39; // cook の UV0 の密度と、画素の三角形の実際の UV0 の密度の比較(要 r.VisBuffer 1)

// パス定数(b2)。C++ は生成ミラー(.g.h の gDebugViewConstantsCB)を充填し SetPassConstants で供給する。
struct DebugViewPassConstants
{
    uint mode;            // kDebugView*(0 = None はパス自体が積まれない)
    uint albedoIndex;     // G-Buffer0(RGBA8 albedo)の SRV
    uint normalIndex;     // G-Buffer1(RG16F oct 法線)の SRV
    uint rmIndex;         // G-Buffer2(RGBA8 roughness/metallic/clearCoat/clearCoatRoughness)の SRV
    uint depthIndex;      // 深度(R32_Float, reverse-Z)の SRV
    uint ssaoIndex;       // SSAO AO term(R8_Uint, 255=遮蔽なし)の SRV
    uint sceneColorIndex; // HDR シーンカラー(RGBA16F)の SRV
    float exposure;       // SceneColorHdr / AmbientSh 表示用の露出(マニュアル値。自動露出バッファがあればそちらが優先)
    float nearPlane;      // reverse-Z 線形化用の near(ワールド単位)
    uint tlasIndex;       // RT モード: シーン TLAS(無効=RT シーン未構築)
    uint shadeTableIndex; // RT モード: ヒットシェーディングテーブル(raw SRV)
    uint shadeTableOffset;

    float4x4 invViewProj; // RT モード: カメラレイ復元(clip→world)

    float3 cameraPos;     // RT モード: レイ原点
    uint ambientShIndex;  // AmbientSh モード: 現在の拡散アンビエント SH(raw SRV。無効=無し)

    uint hzbIndex;        // Hzb モード: 深度ピラミッド全 mip の SRV(無効=無し)
    uint hzbMip;          // Hzb モード: 表示する mip レベル
    uint visBufferIndex;  // Meshlet モード: VisBuffer(Texture2D<uint>)の SRV(無効=VisBuffer 経路に入っていない)
    uint meshletInstancesIndex; // Meshlet モード: MeshletInstanceGpu 配列(80B)の raw SRV

    uint countersIndex;    // Meshlet モード: [0]=可視インスタンス数 [4]=合計スロット数
    uint drawArgsIndex;    // Meshlet モード: uint4 = D3D12_DRAW_ARGUMENTS
    uint visibleListIndex; // Meshlet モード: uint2 {instanceIndex, meshletIndex}
    uint occludedFlagsIndex; // Meshlet モード debug: per-slot occluded フラグ(赤で塗る。無効=なし)

    float4x4 meshletViewProj; // Meshlet モード: ラスタと同じ view-proj(VS の再現に使う)

    // SceneColorHdr / AmbientSh モード: 自動露出状態バッファ(AutoExposure.slang。Tonemap と同じ読み方)の
    // raw SRV。無効(0xFFFFFFFF)= マニュアル露出(exposure)。通常描画と同じ明るさで可視化するため。
    uint exposureBufferIndex;
    uint swRasterAll;     // RasterClass: 1 = r.VisBuffer.SwRaster 1(全 SW。masked スロットだけ HW)
    uint hzbWidth;        // Hzb モード: Hi-Z mip0 の幅(= 描画解像度を 2 冪へ切り上げた半分)
    uint hzbHeight;       // Hzb モード: Hi-Z mip0 の高さ

    // ---- MPH デバッグビュー(15-18) ----
    uint slotClassIndex;  // RasterClass: hybrid の密 slotClass(raw SRV。無効 = 非 hybrid = 全 HW)
    uint overdrawIndex;   // Overdraw: 画素毎ラスタ回数(raw SRV uint × w×h。無効 = 未計上)
    uint screenWidth;     // TriangleDensity: NDC → px 換算 / Overdraw: 行ストライド
    uint screenHeight;

    // ---- シェーディング内訳ビュー(20-28)。無効(0xFFFFFFFF)= その段が走っていない ----
    uint velocityIndex;    // Velocity: RG16F(UV 差 cur−prev。0 = 静的)
    uint ssrIndex;         // Ssr: rgb=放射輝度 a=信頼度
    uint sssIndex;         // SssDiffuse: 肌の拡散放射照度
    uint fogVolumeIndex;   // VolumetricFog: 積分済み froxel(Texture3D。グラフ外の永続)

    float fogMaxDistance;   // VolumetricFog: froxel の最遠距離(スライス写像。0 = フォグ無し)
    uint clusterCountIndex; // LightComplexity: per-cluster ライト件数(ByteAddressBuffer uint/cluster)
    uint clusterGridX;
    uint clusterGridY;

    uint clusterGridZ;
    uint clusterTileSizePx;
    uint clusterMaxLights;  // ヒートマップの飽和上限(= maxLightsPerCluster)
    float clusterZNear;

    float clusterZFar;
    // ---- アセット同定ビュー(29-32)----
    uint slotsIndex;            // スロットテーブル(8B {paramOffset, bucketWord})の raw SRV。無効 = 情報なし
    uint bucketCount;           // bucketMaterialInfo の有効長(0 = 情報なし = 全バケット 0 扱い)
    uint texelDensityReference; // TexelDensity: 参照テクスチャの辺長(px。実寸が読めないマテリアルの代用)

    uint materialParamsIndex;   // TexelDensity / RT 系: マテリアルパラメータバッファの raw SRV(実寸読み・所在の読み先)
    uint slotTexturesIndex;     // TextureStreaming: スロットごとのテクスチャ SRV 8 枚ぶん(raw 32B/要素 = C++ MeshletSlotTexturesGpu。スロットテーブルと同じ index)
    uint emissiveIndex;         // Emissive / MaterialAo: G-Buffer3(RGBA16F)の SRV。無効 = G-Buffer3 なし
    uint hideLabel;             // 1 = 左上のモード表示(DBG n)を描かない(r.DebugView.Label 0。比較用の撮影など)

    // バケット別マテリアル情報(C++ MeshletScene::PackBucketMaterialInfo。bit0..23 = PS DXIL dword 数 /
    // bit24 = パラメータブロックが既定レイアウト)。CB のスカラー配列は 16B ストライドへ膨らむので
    // uint4×8 で宣言し [i>>2][i&3] で引く(先頭 32 バケットだけ。デバッグ表示専用の制限で、描画の正しさには関与しない)。
    uint4 bucketMaterialInfo[8];

    // ---- 地形 WorldData ビュー(33)。TerrainWorldDataParams(48B)を平坦に運ぶ(C++ TerrainWorldDataGpu と同じ並び)----
    uint terrainTableSrv;        // 無効(0xFFFFFFFF)= 地形なし
    uint terrainSectorsX;
    uint terrainSectorsZ;
    uint terrainLodCount;
    float terrainOriginX;
    float terrainOriginZ;
    float terrainSectorSize;
    float terrainSampleSpacing;
    float terrainHeightOffset;
    float terrainHeightScale;
    uint terrainNodeCount;
    uint terrainSlot;            // 表示する層スロット(kTerrainWorldDataSlot*)

    uint meshletMeshesIndex;     // Meshlet モード: メッシュレコードの表(MeshletMeshGpu 80B)の raw SRV
    uint meshletIdEncode;        // Meshlet モード: 1 = 色にメッシュレット番号 + 1、2 = インスタンス番号 + 1 をそのまま書く(r.DebugView.MeshletId。計測用。0 = 未被覆)
    uint slotUvDensityIndex;     // MeshUvDensity / PrimitiveDistance: スロットごとの見積もりの入力(raw 32B/要素 = C++ MeshletSlotEstimateGpu。スロットテーブルと同じ index)
    uint maxAnisotropy;          // TextureStreaming: マテリアルのサンプラの異方性の上限(r.Material.MaxAnisotropy。1 = 異方性なし)

    uint streamingTextureIndex;  // TextureStreaming: スロットの何枚目のテクスチャを見るか(0..7。r.DebugView.StreamingTexture)
    uint streamingEncode;        // TextureStreaming: 1 = 色の代わりに「テクスチャの SRV 番号 + 要る mip」を数値で書く(r.DebugView.StreamingEncode)
    uint _padStreaming0;
    uint _padStreaming1;
};
ConstantBuffer<DebugViewPassConstants> gDebugViewConstants : register(b2);

import ZnShaders.Core.Color;
import ZnShaders.Core.Sampling;         // InterleavedGradientNoise(Depth / Hi-Z ビューのディザ)
import ZnShaders.Scene.MeshVertex;
import ZnShaders.Scene.MeshletGpuScene;  // MPH ビュー: payload → 可視リスト → インスタンス/メッシュレット/三角形の復元
import ZnShaders.Scene.TextureStreaming; // TextureStreaming ビュー: 常駐下限 mip 表
import ZnShaders.Scene.RayTracing;       // RT 検証ビュー: トレース(候補ループ + マスクのアルファテスト)
import ZnShaders.Core.Normal;           // OctDecode(G-Buffer 法線)
import ZnShaders.Core.View;             // CameraRayDirection(RT モードのカメラレイ)
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.Debug.S2h;             // シェーダ内デバッグ印字(左上のモード表示)
import ZnShaders.Shading.DeferredCommon; // EvaluateIrradianceSh(AmbientSh モード)
import ZnShaders.PostProcess.ExposureState; // ResolveExposure(Tonemap と同じ自動露出の解決)
import ZnShaders.Shading.Subsurface;       // ShadingModel: 肌 SSS の alpha 枡
import ZnShaders.Shading.Foliage;          // ShadingModel: 植生の alpha 枡
import ZnShaders.Shading.ClearCoat;        // ShadingModel: クリアコートの alpha 印(量は G-Buffer2 b)
import ZnShaders.Shading.GBufferEmissive;  // ShadingModel: Unlit の alpha 印 / Emissive・MaterialAo: G-Buffer3
import ZnShaders.Terrain.WorldData;        // TerrainWorldData: 地形 WorldData 層のサンプラ
import ZnShaders.Shading.VolumetricFogVolume; // VolumetricFog: 積分済みボリュームの読み方(合成と共有)

// LinearClamp(静的サンプラ s2)。VolumetricFog の froxel(3D)を引くのに使う。
SamplerState gDebugLinearClamp : register(s2);

// 表示用露出(自動露出バッファが有効かつ初期化済みならその値、それ以外はマニュアル値。Tonemap と同じ規則)。
float DebugViewExposure()
{
    return ResolveExposure(gDebugViewConstants.exposureBufferIndex, gDebugViewConstants.exposure);
}

[shader("vertex")]
FullscreenVsOut VsDebugView(uint id : SV_VertexID)
{
    return MakeFullscreenTriangleVertex(id);
}

float4 SampleFloatTexture(uint srvIndex, int2 pixel)
{
    DescriptorHandle<Texture2D<float4>> handle = (DescriptorHandle<Texture2D<float4>>)srvIndex;
    Texture2D<float4> texture = handle;
    return texture.Load(int3(pixel, 0));
}

// Hi-Z の指定 mip を読む。Hi-Z は 2 冪サイズ(HzbPass::HalfDimension)で、SPD が画面全体をその
// 全域へ写している(= Hi-Z の uv は画面 uv と同じ。SSR / メッシュレットカリングもこの写像で読む)。
// 画面が 2 冪でないとき mip0 は画面の厳密な半分ではないので、シフトではなく uv で引くこと。
float SampleHzbMip(uint srvIndex, int2 pixel, uint mip, uint2 hzbSize, uint2 screenSize)
{
    Texture2D<float4> texture = (DescriptorHandle<Texture2D<float4>>)srvIndex;
    const int2 mipSize = int2(max(hzbSize >> mip, uint2(1, 1)));
    const float2 uv = (float2(pixel) + 0.5) / float2(max(screenSize, uint2(1, 1)));
    const int2 texel = clamp(int2(uv * float2(mipSize)), int2(0, 0), mipSize - 1);
    return texture.Load(int3(texel, int(mip))).x;
}

// 整数 ID から色相を散らす(隣接 ID を別色にする = 境界が見える)。RtInstance / Meshlet が共用。
float3 DebugHashColor(uint v)
{
    v ^= v >> 16; v *= 0x7FEB352Du; v ^= v >> 15; v *= 0x846CA68Bu; v ^= v >> 16;
    return float3(float(v & 1023) / 1023.0, float((v >> 10) & 1023) / 1023.0, float((v >> 20) & 1023) / 1023.0);
}

// VisBuffer payload の復号(リゾルブと同じ規約: payload-1 = slot<<7 | triangleIndex)。payload==0 は未被覆。
/**
* 実行で変わらないインスタンスの同一性(色分け用)= 位置(行列の平行移動)+ メッシュの範囲(同じ位置の別メッシュを分ける)のハッシュ。
* GPU シーンのスロット番号・pickingId はメッシュが届いた順で割り当てる = 非同期の読み込みの順で実行ごとに変わるので色に使わない
* (同じ設定で撮った 2 枚の色が違うと RenderCheck の決定性が壊れる)。
*/
uint DebugStableInstanceKey(MeshletInstanceRecord instance)
{
    uint key = PcgHash(asuint(instance.column3.x));
    key = PcgHash(key ^ asuint(instance.column3.y));
    key = PcgHash(key ^ asuint(instance.column3.z));
    key = PcgHash(key ^ asuint(instance.aabbCenter.x) ^ asuint(instance.aabbExtent.y));
    return PcgHash(key ^ asuint(instance.aabbCenter.z) ^ asuint(instance.aabbExtent.x));
}

struct DebugVisPayload
{
    bool covered;
    uint slot;
    uint triangleIndex;
};
DebugVisPayload DebugDecodeVisBuffer(int2 pixel)
{
    DebugVisPayload r;
    r.covered = false;
    r.slot = 0;
    r.triangleIndex = 0;
    if (gDebugViewConstants.visBufferIndex == 0xFFFFFFFF)
    {
        return r;
    }
    Texture2D<uint> visBuffer = (DescriptorHandle<Texture2D<uint>>)gDebugViewConstants.visBufferIndex;
    const uint payload = visBuffer.Load(int3(pixel, 0));
    if (payload == 0)
    {
        return r;
    }
    const uint packed = payload - 1;
    r.covered = true;
    r.slot = packed >> 7;
    r.triangleIndex = packed & 0x7F;
    return r;
}

// 「VisBuffer 経路に入っていない / 未被覆」の共通色(MPH ビューで共用)。
// view 空間距離 → 対数グレー(~1m で暗灰、kDebugDepthLog2Range = 4 km 付近で白)。出力は 8 bit なので、
// 1 段の量子化(log2 で 12/255 ≈ 4.7% の距離差)が斜めの面で等高線状の帯(マッハバンド)に見える →
// 量子化の前に ±0.5 LSB の IGN ディザを足して帯を消す(平均値は変えない)。
static const float kDebugDepthLog2Range = 12.0;
float3 DebugDepthGray(float viewDepth, int2 pixel)
{
    const float gray = saturate(log2(1.0 + viewDepth) / kDebugDepthLog2Range);
    const float dither = (InterleavedGradientNoise(float2(pixel)) - 0.5) / 255.0;
    return saturate(gray + dither).xxx;
}

float3 DebugMphBackground(bool visBufferAvailable)
{
    return visBufferAvailable ? float3(0.02, 0.02, 0.03) : float3(0.25, 0.0, 0.25);
}

// 符号付き対数量を 3 色ランプへ: t<0 = 赤(細かすぎ)/ t=0 = 緑(基準)/ t>0 = 青(粗い)。span = 飽和幅(log2)。
/**
* TextureStreaming ビュー(34)の色。スロットのマテリアルの先頭テクスチャ(慣例でアルベド)について、
* この画素が要る mip(= log2(1px あたりのテクセル数)。三角形の UV 面積 × テクスチャ寸法 / スクリーン面積)と
* 常駐している最も細かい mip(常駐下限 mip 表)を比べる。分類は Titanfall 2 の mip デバッグ表示と同じ考え方:
*   緑   = 常駐 mip が要る mip と一致(適正)
*   黄   = 1 段不足(もう 1 段細かい mip を読めば鮮明になる)/ 橙 = 2 段以上不足
*   水色 = 常駐が細かすぎる(使わない解像度を抱えている)/ 青 = 2 段以上過剰
*   赤   = mip 0 まで常駐していても解像度が足りない(テクスチャ自体の解像度不足)
*   灰   = ストリーミング対象外(全 mip 常駐の通常テクスチャ・固定・テクスチャなし)
* 要る mip は画素ごとの厳密値、ストリーマの要求はインスタンス単位の見積もり(距離 × 画面解像度。1 フレーム遅れ)
* なので、見積もりの粗さがそのまま色に出る(近い/遠いの偏りを調べるための表示)。
*/
float3 DebugTextureStreamingColor(uint slotTableIndex, float uvArea, float screenArea, float2 uvMajorMinorPerPixel)
{
    if (gDebugViewConstants.slotTexturesIndex == 0xFFFFFFFF)
    {
        return float3(0.25, 0.0, 0.25); // スロット→テクスチャの表が無い
    }
    ByteAddressBuffer slotTextures = (DescriptorHandle<ByteAddressBuffer>)gDebugViewConstants.slotTexturesIndex;
    // スロットごとに 8 枚ぶん(C++ MeshletSlotTexturesGpu 32B)。見るのは streamingTextureIndex 枚目(既定 0 = 先頭 = 慣例でアルベド)。
    // 語 = SRV 番号(下位 24 bit)| UV の倍率の符号(上位 8 bit = round((log2(倍率) + 8) × 8))。0xFFFFFFFF = テクスチャなし。
    const uint slotWord = slotTextures.Load(slotTableIndex * 32u + min(gDebugViewConstants.streamingTextureIndex, 7u) * 4u);
    if (slotWord == 0xFFFFFFFFu)
    {
        return float3(0.30, 0.30, 0.30); // テクスチャなし
    }
    const uint srv = slotWord & 0x00FFFFFFu;
    // マテリアルが UV に掛けている倍率(タイリング)。メッシュの UV の微分に掛ける = テクスチャ 1 枚が小さく写るぶん要る mip が粗くなる。
    const float uvScaleLog2 = float(slotWord >> 24) / 8.0 - 8.0;
    const uint tableByte = LoadTextureStreamingByte(srv);
    if ((tableByte & kTextureStreamedFlag) == 0)
    {
        return float3(0.45, 0.45, 0.45); // ストリーミング対象外(全 mip 常駐)
    }
    const float residentMip = float(tableByte & 0x7Fu);

    // srv は画素のスロットから引いたテクスチャ = wave 内で一様とは限らない(nonuniform 必須。RenderCheck の判定根拠)。
    Texture2D<float4> texture = nonuniform((DescriptorHandle<Texture2D<float4>>)srv);
    uint width, height, mipCount;
    texture.GetDimensions(0, width, height, mipCount);
    // 1px あたりのテクセル数は、サンプラの mip 選択と同じ形で出す: UV の画面微分の長い軸 ÷ 異方性の上限 と 短い軸 の大きい方
    // (異方性なし = 長い軸。斜めの面は長い軸に合わせて粗い mip が選ばれる)。面積比(縦横の平均)だと、斜めの面で実際より細かい mip を
    // 「要る」と数えてしまう。寸法は正方形でないテクスチャのために縦横の平均を使う。
    const float texelScale = sqrt(float(width) * float(height));
    const float anisotropy = float(max(gDebugViewConstants.maxAnisotropy, 1u));
    const float texelsPerPixel = max(uvMajorMinorPerPixel.x / anisotropy, uvMajorMinorPerPixel.y) * texelScale;
    const float wantedMip = log2(max(texelsPerPixel, 1e-6)) + uvScaleLog2; // < 0 = mip 0 でも拡大表示(解像度不足)
    const float wantedTop = floor(max(wantedMip, 0.0));
    if (gDebugViewConstants.streamingEncode != 0)
    {
        // 計測用: R・G = SRV 番号の下位 16 bit、B = 128 + round((要る mip + 4) × 8)(0..126 = mip −4..11.75 を 1/8 段で)。
        // B ≥ 128 が「値あり」の印(このビューの他の色は B < 128)。スクリーンショットをテクスチャごとに集計して、
        // 「画面の全画素の要る mip の最小」を出す(VideoMemoryBudget.md §8.4)。
        const uint code = uint(clamp(round((wantedMip + 4.0) * 8.0), 0.0, 126.0));
        return float3(float(srv & 0xFFu), float((srv >> 8) & 0xFFu), float(128u + code)) / 255.0;
    }

    if (wantedMip < 0.0 && residentMip == 0.0)
    {
        return float3(0.95, 0.10, 0.10);
    }
    const float gap = residentMip - wantedTop; // 正 = 不足 / 負 = 過剰
    if (gap >= 2.0) { return float3(1.00, 0.50, 0.05); }
    if (gap >= 1.0) { return float3(0.95, 0.90, 0.15); }
    if (gap <= -2.0) { return float3(0.15, 0.30, 0.95); }
    if (gap <= -1.0) { return float3(0.20, 0.85, 0.95); }
    return float3(0.15, 0.80, 0.25);
}

/**
* MeshUvDensity ビュー(39)の色。テクスチャストリーミングの見積もりが使う cook の UV0 の密度(サブメッシュごとに 1 つ。面積で重み付けした
* 低い側の代表値)と、この画素の三角形の実際の UV0 の密度(sqrt(UV 面積 / 物体空間の面積))を比べる。差は mip の段数(log2)で見る:
*   緑   = 一致(±0.5 段)
*   水色 = 実際の方が 0.5〜1.5 段高い = 見積もりはこの面に細かすぎる mip を要求する(過剰)/ 青 = 1.5 段以上
*   黄   = 実際の方が 0.5〜1.5 段低い = 見積もりはこの面に粗すぎる mip を要求する(不足)/ 橙 = 1.5 段以上
*   灰   = cook の密度が不明(0。見積もりは直径の近似)
* 代表値は低い側なので、水色・青が多いのが普通。画面の大半が水色・青なら、代表値が低すぎる(= 全体に細かく要求しすぎ)。
* 物体空間で比べる(インスタンスの拡大は入れない。見積もりは最大の拡大率で割るので、非一様な拡大の過剰は別に乗る)。
*/
float3 DebugMeshUvDensityColor(uint slotTableIndex, float uvArea, float objectArea)
{
    if (gDebugViewConstants.slotUvDensityIndex == 0xFFFFFFFF)
    {
        return float3(0.25, 0.0, 0.25); // スロット→密度の表が無い
    }
    ByteAddressBuffer slotUvDensity = (DescriptorHandle<ByteAddressBuffer>)gDebugViewConstants.slotUvDensityIndex;
    const float cooked = slotUvDensity.Load<float>(slotTableIndex * 32u);
    if (!(cooked > 0.0))
    {
        return float3(0.30, 0.30, 0.30);
    }
    const float actual = sqrt(uvArea / max(objectArea, 1e-20));
    const float steps = log2(max(actual, 1e-20) / cooked); // 正 = 実際の方が高い = 見積もりが細かすぎる
    if (steps >= 1.5) { return float3(0.15, 0.30, 0.95); }
    if (steps >= 0.5) { return float3(0.20, 0.85, 0.95); }
    if (steps <= -1.5) { return float3(1.00, 0.50, 0.05); }
    if (steps <= -0.5) { return float3(0.95, 0.90, 0.15); }
    return float3(0.15, 0.80, 0.25);
}

/**
* PrimitiveDistance ビュー(40)の色。テクスチャストリーミングの見積もりが使う距離(スロットの箱 = サブメッシュの箱かメッシュ全体の箱を
* インスタンスの行列で置いたものの、カメラに一番近い点まで。下限 0.05)と、この画素の三角形までの実際の距離を、mip の段数(log2)で比べる:
*   緑   = 一致(±0.5 段)
*   水色 = 実際の方が 0.5〜1.5 段遠い = 見積もりはこの面に細かすぎる mip を要求する(過剰)/ 青 = 1.5 段以上
*   黄・橙 = 実際の方が近い(箱が形を包んでいない。出てはいけない)
*   灰   = 箱が無い
* 見積もりは箱の一番近い点の距離を、その箱を使うテクスチャ全体に使う。奥行きのある物(壁・地面・建物)は遠い部分ほど青くなる。
*/
float3 DebugPrimitiveDistanceColor(uint slotTableIndex, MeshletInstanceRecord instance, float3 trianglePositionWorld)
{
    if (gDebugViewConstants.slotUvDensityIndex == 0xFFFFFFFF)
    {
        return float3(0.25, 0.0, 0.25);
    }
    ByteAddressBuffer slotEstimate = (DescriptorHandle<ByteAddressBuffer>)gDebugViewConstants.slotUvDensityIndex;
    const uint base = slotTableIndex * 32u;
    if (slotEstimate.Load(base + 28u) == 0u)
    {
        return float3(0.30, 0.30, 0.30);
    }
    const float3 boxCenter = slotEstimate.Load<float3>(base + 4u);
    const float3 boxHalfExtent = slotEstimate.Load<float3>(base + 16u);
    // C++ の DistanceToOrientedBox と同じ式(列が直交する前提。点を箱の軸へ射影して、軸ごとのはみ出しをワールドの長さで足す)。
    const float3 origin = TransformPoint(instance, float3(0.0, 0.0, 0.0));
    const float3 offset = gDebugViewConstants.cameraPos - origin;
    const float3 columns[3] = {
        TransformDirection(instance, float3(1.0, 0.0, 0.0)),
        TransformDirection(instance, float3(0.0, 1.0, 0.0)),
        TransformDirection(instance, float3(0.0, 0.0, 1.0)) };
    float distanceSquared = 0.0;
    [unroll] for (uint axis = 0; axis < 3; ++axis)
    {
        const float lengthSquared = dot(columns[axis], columns[axis]);
        if (lengthSquared > 1e-20)
        {
            const float local = dot(columns[axis], offset) / lengthSquared;
            const float excess = max(abs(local - boxCenter[axis]) - boxHalfExtent[axis], 0.0);
            distanceSquared += excess * excess * lengthSquared;
        }
    }
    const float estimated = max(sqrt(distanceSquared), 0.05);
    const float actual = max(length(trianglePositionWorld - gDebugViewConstants.cameraPos), 1e-4);
    const float steps = log2(actual / estimated); // 正 = 実際の方が遠い = 見積もりが細かすぎる
    if (steps >= 1.5) { return float3(0.15, 0.30, 0.95); }
    if (steps >= 0.5) { return float3(0.20, 0.85, 0.95); }
    if (steps <= -1.5) { return float3(1.00, 0.50, 0.05); }
    if (steps <= -0.5) { return float3(0.95, 0.90, 0.15); }
    return float3(0.15, 0.80, 0.25);
}

float3 DebugLogRamp(float t, float span)
{
    const float u = clamp(t / span, -1.0, 1.0);
    const float3 red = float3(0.90, 0.12, 0.10);
    const float3 green = float3(0.10, 0.80, 0.18);
    const float3 blue = float3(0.15, 0.35, 0.95);
    return u < 0.0 ? lerp(green, red, -u) : lerp(green, blue, u);
}

[shader("pixel")]
float4 PsDebugView(FullscreenVsOut input) : SV_Target0
{
    const int2 pixel = int2(input.position.xy); // 全バッファ画面同寸 → 1:1 Load

    float3 color = float3(1.0, 0.0, 1.0); // 未知モードはマゼンタ
    switch (gDebugViewConstants.mode)
    {
    case kDebugViewAlbedo:
        color = LinearToSrgb(SampleFloatTexture(gDebugViewConstants.albedoIndex, pixel).rgb);
        break;
    case kDebugViewUnlit:
    {
        // Unlit = アルベド(エミッシブは足さない。G-Buffer3 は Emissive ビューで見る)。ただし Shading Model = Unlit の画素は
        // Unlit の色(G-Buffer3 rgb)を出す。背景は空を残して「ライティングだけ抜いた」絵にする(SceneColorHdr と同じ露出・クリップ)。
        const float unlitDepth = SampleFloatTexture(gDebugViewConstants.depthIndex, pixel).x;
        if (unlitDepth <= 0.0 && gDebugViewConstants.sceneColorIndex != 0xFFFFFFFF)
        {
            color = LinearToSrgb(saturate(SampleFloatTexture(gDebugViewConstants.sceneColorIndex, pixel).rgb * DebugViewExposure()));
        }
        else
        {
            const float4 albedo = SampleFloatTexture(gDebugViewConstants.albedoIndex, pixel);
            color = IsUnlitPixel(albedo.a) && gDebugViewConstants.emissiveIndex != 0xFFFFFFFF
                ? LinearToSrgb(saturate(SampleFloatTexture(gDebugViewConstants.emissiveIndex, pixel).rgb * DebugViewExposure()))
                : LinearToSrgb(albedo.rgb);
        }
        break;
    }
    case kDebugViewNormal:
        color = OctDecode(SampleFloatTexture(gDebugViewConstants.normalIndex, pixel).xy) * 0.5 + 0.5;
        break;
    case kDebugViewRoughness:
        color = SampleFloatTexture(gDebugViewConstants.rmIndex, pixel).xxx;
        break;
    case kDebugViewMetallic:
        color = SampleFloatTexture(gDebugViewConstants.rmIndex, pixel).yyy;
        break;
    case kDebugViewDepth:
    {
        // reverse-Z(無限遠 far)→ view 空間距離 = near / depth。対数スケールでグレースケール化
        // (DebugDepthGray。depth=0(遠平面)は黒)。
        const float depth = SampleFloatTexture(gDebugViewConstants.depthIndex, pixel).x;
        if (depth <= 0.0)
        {
            color = float3(0.0, 0.0, 0.0);
        }
        else
        {
            color = DebugDepthGray(gDebugViewConstants.nearPlane / depth, pixel);
        }
        break;
    }
    case kDebugViewSsao:
    {
        // ジオメトリ無し(reverse-Z 深度 0 = 遠平面)は AO=1(白)固定。背景の view 空間深度は
        // 遠平面で退化し、XeGTAO のサンプル歩幅が巨大化 + テンポラルノイズ回転で AO term が
        // 毎フレームちらつく。実ライティングは背景に SSAO を掛けない(depth=0 は baseColor 直返し)
        // ので無害だが、生 term を出すこのデバッグ表示だけがそれを見せてしまう。深度でマスクして消す。
        const float ssaoDepth = SampleFloatTexture(gDebugViewConstants.depthIndex, pixel).x;
        if (ssaoDepth <= 0.0 || gDebugViewConstants.ssaoIndex == 0xFFFFFFFF)
        {
            // SSAO Off(r.SSAO.Quality 0)= AO term 無し=遮蔽なし、も同じく白。
            color = float3(1.0, 1.0, 1.0);
        }
        else
        {
            DescriptorHandle<Texture2D<uint>> ssaoHandle = (DescriptorHandle<Texture2D<uint>>)gDebugViewConstants.ssaoIndex;
            Texture2D<uint> ssaoTex = ssaoHandle;
            color = (float(ssaoTex.Load(int3(pixel, 0))) / 255.0).xxx;
        }
        break;
    }
    case kDebugViewSceneColorHdr:
        // トーンマップ無しの生 HDR(露出のみ)。1.0 超のクリップ領域がそのまま白で見える。
        color = LinearToSrgb(saturate(SampleFloatTexture(gDebugViewConstants.sceneColorIndex, pixel).rgb * DebugViewExposure()));
        break;
    case kDebugViewAmbientSh:
    {
        // G-Buffer 法線で現在の拡散アンビエント SH を評価する(gi.bakeprobe 前後の比較用)。
        // ジオメトリ無し(depth=0)は黒、SH 無しは暗い赤。
        const float depth = SampleFloatTexture(gDebugViewConstants.depthIndex, pixel).x;
        if (depth <= 0.0)
        {
            color = float3(0.0, 0.0, 0.0);
        }
        else if (gDebugViewConstants.ambientShIndex == 0xFFFFFFFF)
        {
            color = float3(0.25, 0.0, 0.0);
        }
        else
        {
            const float3 n = OctDecode(SampleFloatTexture(gDebugViewConstants.normalIndex, pixel).xy);
            const float3 irradiance = EvaluateIrradianceSh(gDebugViewConstants.ambientShIndex, n);
            color = LinearToSrgb(saturate(irradiance * DebugViewExposure()));
        }
        break;
    }
    case kDebugViewHzb:
    {
        // 深度ピラミッド(reverse-Z なので各 texel = タイル内の最遠深度)。深度モードと同じ対数グレースケール。
        if (gDebugViewConstants.hzbIndex == 0xFFFFFFFF)
        {
            color = float3(0.25, 0.0, 0.25);
        }
        else
        {
            const float depth = SampleHzbMip(gDebugViewConstants.hzbIndex, pixel, gDebugViewConstants.hzbMip,
                uint2(gDebugViewConstants.hzbWidth, gDebugViewConstants.hzbHeight),
                uint2(gDebugViewConstants.screenWidth, gDebugViewConstants.screenHeight));
            if (depth <= 0.0)
            {
                color = float3(0.0, 0.0, 0.0);
            }
            else
            {
                color = DebugDepthGray(gDebugViewConstants.nearPlane / depth, pixel);
            }
        }
        break;
    }
    case kDebugViewMeshlet:
    {
        // VisBuffer(R32_UINT)を **リゾルブと同じ規約**で復号する: payload-1 → slot<<7 | triangleIndex。
        // slot は可視メッシュレット 1 個と 1:1 なので、visibleList を読まずにメッシュレット分割が出る。
        // 色 = slot のハッシュ、明度 = 三角形 index(メッシュレット内の三角形境界も見える)。
        if (gDebugViewConstants.visBufferIndex == 0xFFFFFFFF)
        {
            color = float3(0.25, 0.0, 0.25); // VisBuffer 経路に入っていない(r.VisBuffer 0 / メッシュレット無し)
            break;
        }
        Texture2D<uint> visBuffer = (DescriptorHandle<Texture2D<uint>>)gDebugViewConstants.visBufferIndex;
        const uint payload = visBuffer.Load(int3(pixel, 0));
        if (payload == 0)
        {
            // クリア値 = **ラスタが 1 画素も書いていない**(黒に見える絵の直接の証拠)。番号の書き出しでは 0 = 未被覆。
            color = gDebugViewConstants.meshletIdEncode != 0 ? float3(0.0, 0.0, 0.0) : float3(0.02, 0.02, 0.03);
            break;
        }
        const uint packed = payload - 1;
        const uint slot = packed >> 7;
        const uint triangleIndex = packed & 0x7F;
        // **色はメッシュレットの同一性から引く**。slot は「今フレームの可視リスト内の位置」なのでカメラを動かすと変わる。
        // インスタンスの番号も使わない(DebugStableInstanceKey)。実行で変わらないインスタンスの同一性 + メッシュレット番号から引く。
        // +1 しているのは DebugHashColor(0) が真っ黒になり「描かれていない」と区別できなくなるため。
        uint tint = slot + 1;
        if (gDebugViewConstants.visibleListIndex != 0xFFFFFFFF && gDebugViewConstants.meshletInstancesIndex != 0xFFFFFFFF
            && gDebugViewConstants.meshletMeshesIndex != 0xFFFFFFFF)
        {
            ByteAddressBuffer visibleList = (DescriptorHandle<ByteAddressBuffer>)gDebugViewConstants.visibleListIndex;
            const uint2 visible = visibleList.Load2(slot * 8); // {instanceIndex, meshletIndex}
            const MeshletInstanceRecord identity = LoadMeshletInstance(gDebugViewConstants.meshletInstancesIndex,
                gDebugViewConstants.meshletMeshesIndex, visible.x);
            tint = PcgHash(DebugStableInstanceKey(identity) ^ visible.y) + 1u;
            if (gDebugViewConstants.meshletIdEncode != 0)
            {
                // 計測用(MeshletCookQuality.md §28): メッシュレット番号 + 1 を 24 bit で RGB8 にそのまま書く(画素をクラスタへ帰属させる)。
                // 2 = インスタンス番号 + 1(画素を資産へ帰属させる。§42)。
                const uint id = (gDebugViewConstants.meshletIdEncode == 2u ? visible.x : visible.y) + 1u;
                color = float3(float(id & 0xFFu), float((id >> 8) & 0xFFu), float((id >> 16) & 0xFFu)) / 255.0;
                break;
            }
        }
        color = DebugHashColor(tint) * (0.65 + 0.35 * (float(triangleIndex) / 127.0));
        // debug(r.VisBuffer.OcclusionDebug): このスロットが「occlusion で消される判定」だったら赤く塗る。
        // 見えているのに赤い = 過剰カリング(誤って消えるメッシュレット)を目で特定できる。
        if (gDebugViewConstants.occludedFlagsIndex != 0xFFFFFFFF)
        {
            ByteAddressBuffer occludedFlags = (DescriptorHandle<ByteAddressBuffer>)gDebugViewConstants.occludedFlagsIndex;
            if (occludedFlags.Load(slot * 4) != 0)
            {
                color = lerp(color, float3(1.0, 0.0, 0.0), 0.75);
            }
        }
        break;
    }
    case kDebugViewPipelineAttribution:
    {
        // どのジオメトリ経路が各画素を描いたかで色分け(Anvil の緑/青/赤デバッグビュー相当)。
        // 緑 = VisBuffer/メッシュレット経路 / 赤 = レガシーラスタ(= 高速経路から落ちた物)/ 暗 = 背景。
        // 判定: VisBuffer 被覆(payload != 0)= メッシュレット、深度あり & VisBuffer 未被覆 = レガシー。
        // visBufferIndex が無効(r.VisBuffer 0)なら被覆ゼロ扱い = 深度のある画素は全てレガシー(正しい)。
        const float depth = SampleFloatTexture(gDebugViewConstants.depthIndex, pixel).x;
        uint payload = 0;
        if (gDebugViewConstants.visBufferIndex != 0xFFFFFFFF)
        {
            Texture2D<uint> visBuffer = (DescriptorHandle<Texture2D<uint>>)gDebugViewConstants.visBufferIndex;
            payload = visBuffer.Load(int3(pixel, 0));
        }
        if (payload != 0)
        {
            color = float3(0.10, 0.80, 0.18); // メッシュレット / VisBuffer 経路
        }
        else if (depth > 0.0)
        {
            color = float3(0.85, 0.12, 0.10); // レガシーラスタ経路(深度はあるが VisBuffer 未被覆)
        }
        else
        {
            color = float3(0.02, 0.02, 0.03); // 背景
        }
        // 形が読めるよう深度で軽く陰影(帰属の色相は保ち明度だけ変える)。
        if (depth > 0.0)
        {
            const float viewDepth = gDebugViewConstants.nearPlane / depth;
            color *= 0.55 + 0.45 * saturate(log2(1.0 + viewDepth) / 16.0);
        }
        break;
    }
    case kDebugViewTriangleDensity:
    {
        // GDC2026 Anvil p91「Triangle Ratio View」: 画素を描いた三角形のスクリーン面積を、payload → 可視リスト →
        // インスタンス → メッシュレット三角形 → 3 頂点をラスタと同じ行列で投影して求める。
        // 緑 = 1 三角形/px(LOD 閾値 r.VisBuffer.LodPixelError の狙い)/ 青 = 粗い(LOD を上げられる余地)/
        // 赤 = 1px 未満(HW ラスタの 2x2 quad が空回り = SW ラスタ / r.VisBuffer.SwPixelThreshold の対象)。
        const bool available = gDebugViewConstants.visBufferIndex != 0xFFFFFFFF
            && gDebugViewConstants.visibleListIndex != 0xFFFFFFFF
            && gDebugViewConstants.meshletInstancesIndex != 0xFFFFFFFF && gDebugViewConstants.meshletMeshesIndex != 0xFFFFFFFF;
        const DebugVisPayload vis = DebugDecodeVisBuffer(pixel);
        if (!available || !vis.covered)
        {
            color = DebugMphBackground(available);
            break;
        }
        const uint2 visible = LoadVisibleListEntry(gDebugViewConstants.visibleListIndex, vis.slot);
        const MeshletInstanceRecord instance = LoadMeshletInstance(gDebugViewConstants.meshletInstancesIndex, gDebugViewConstants.meshletMeshesIndex, visible.x);
        ByteAddressBuffer meshletData = instance.MeshletData();
        const uint4 header = LoadMeshletHeader(meshletData, visible.y);
        const uint3 tri = LoadMeshletTriangle(meshletData, instance.trianglesOffsetBytes, header, vis.triangleIndex, false);
        ByteAddressBuffer vertices = instance.Vertices();
        const float2 screenSize = float2(gDebugViewConstants.screenWidth, gDebugViewConstants.screenHeight);
        float2 screen[3];
        [unroll] for (uint k = 0; k < 3; ++k)
        {
            const uint globalVertex = LoadMeshletGlobalVertex(meshletData, instance.verticesOffsetBytes, header, tri[k]);
            const float3 positionWorld = TransformPoint(instance,
                LoadMeshVertexPosition(vertices, globalVertex * kMeshVertexStrideBytes));
            const float4 clip = mul(gDebugViewConstants.meshletViewProj, float4(positionWorld, 1.0));
            // near またぎ(w<=0)の頂点は面積が発散するので w を下限クランプ(可視画素は必ず前方にある)。
            const float w = max(clip.w, 1e-4);
            screen[k] = (clip.xy / w) * float2(0.5, -0.5) * screenSize;
        }
        const float2 e1 = screen[1] - screen[0];
        const float2 e2 = screen[2] - screen[0];
        const float areaPx = max(0.5 * abs(e1.x * e2.y - e1.y * e2.x), 1e-6);
        // log2(面積): 0 = 1px(緑)。±4 段で飽和(赤 = 1/16px 以下、青 = 16px 以上)。
        color = DebugLogRamp(log2(areaPx), 4.0);
        break;
    }
    case kDebugViewClusterLod:
    {
        // クラスタ LOD 段。DAG にレベル番号は無いので、cullInfo.lodError(ローカル)× maxScale = ワールド誤差の
        // log2 バンドで着色する(DAG は 1 段ごとに誤差が概ね倍になる = バンド ≒ レベル)。同一メッシュ内の
        // 段差(粗 LOD が混じる境目)と、遠景で粗くなっているかが読める。cullInfo 無し(v2 cook)は灰色。
        const bool available = gDebugViewConstants.visBufferIndex != 0xFFFFFFFF
            && gDebugViewConstants.visibleListIndex != 0xFFFFFFFF
            && gDebugViewConstants.meshletInstancesIndex != 0xFFFFFFFF && gDebugViewConstants.meshletMeshesIndex != 0xFFFFFFFF;
        const DebugVisPayload vis = DebugDecodeVisBuffer(pixel);
        if (!available || !vis.covered)
        {
            color = DebugMphBackground(available);
            break;
        }
        const uint2 visible = LoadVisibleListEntry(gDebugViewConstants.visibleListIndex, vis.slot);
        const MeshletInstanceRecord instance = LoadMeshletInstance(gDebugViewConstants.meshletInstancesIndex, gDebugViewConstants.meshletMeshesIndex, visible.x);
        if (instance.cullInfoOffsetBytes == 0)
        {
            color = float3(0.45, 0.45, 0.45); // DAG 無し(離散 LOD の v2 cook)
            break;
        }
        ByteAddressBuffer meshletData = instance.MeshletData();
        // MeshletCullInfo(48B): lodCenter(12) lodRadius(4) **lodError(4 @16)** parentCenter/Radius/Error。
        const float lodErrorLocal = asfloat(meshletData.Load(instance.cullInfoOffsetBytes + visible.y * kMeshletCullInfoStrideBytes + 16));
        const float errorWorld = lodErrorLocal * instance.maxScale;
        if (errorWorld <= 0.0)
        {
            color = float3(0.95, 0.95, 0.95); // 誤差 0 = LOD0(最詳細・簡約前)
            break;
        }
        // バンド = floor(log2(誤差[mm]))。色相を 1 段ずつ回す(隣接段が別色 = 境目が見える)。
        const int band = int(floor(log2(max(errorWorld * 1000.0, 1.0))));
        color = DebugHashColor(uint(band) * 2654435761u + 7u) * 0.85 + 0.15;
        break;
    }
    case kDebugViewRasterClass:
    {
        // SW/HW ラスタ帰属。シアン = HW(メッシュシェーダ)/ オレンジ = SW(コンピュート)。
        //   r.VisBuffer.SwRaster 0(既定)/ SW 非対応 GPU: 全 HW。
        //   1(全 SW): masked スロットだけ HW(マスク評価は PS の契約。VisBufferSwRaster.slang と同じ判定)。
        //   2(hybrid): カリングが 1 回だけ書いた密 slotClass を読む。
        const bool available = gDebugViewConstants.visBufferIndex != 0xFFFFFFFF;
        const DebugVisPayload vis = DebugDecodeVisBuffer(pixel);
        if (!available || !vis.covered)
        {
            color = DebugMphBackground(available);
            break;
        }
        bool sw = gDebugViewConstants.slotClassIndex != 0xFFFFFFFF
            && MeshletSlotIsSw(gDebugViewConstants.slotClassIndex, vis.slot);
        if (gDebugViewConstants.swRasterAll != 0)
        {
            sw = true;
            if (gDebugViewConstants.slotsIndex != 0xFFFFFFFF && gDebugViewConstants.visibleListIndex != 0xFFFFFFFF
                && gDebugViewConstants.meshletInstancesIndex != 0xFFFFFFFF && gDebugViewConstants.meshletMeshesIndex != 0xFFFFFFFF)
            {
                const uint2 visible = LoadVisibleListEntry(gDebugViewConstants.visibleListIndex, vis.slot);
                const MeshletInstanceRecord instance = LoadMeshletInstance(gDebugViewConstants.meshletInstancesIndex, gDebugViewConstants.meshletMeshesIndex, visible.x);
                ByteAddressBuffer meshletData = instance.MeshletData();
                const uint4 header = LoadMeshletHeader(meshletData, visible.y);
                // 画素の三角形の材質で見る(多材質クラスタ = MeshletMultiMaterialClusters.md R10)。
                sw = !MeshletSlotBucketHasFlag(LoadMeshletSlotRecordOfTriangle(gDebugViewConstants.slotsIndex, meshletData, instance, header,
                    vis.triangleIndex).y, kMeshletSlotBucketMasked);
            }
        }
        color = sw ? float3(0.95, 0.55, 0.10) : float3(0.10, 0.70, 0.85);
        color *= 0.7 + 0.3 * (float(vis.triangleIndex) / 127.0); // 三角形境界を薄く見せる
        break;
    }
    case kDebugViewOverdraw:
    {
        // 画素あたりのラスタ回数(HW 経路の PS が InterlockedAdd したカウンタ。深度テスト前の全フラグメント =
        // クラスタ内/クラスタ間の重なりがそのまま出る。GDC2026 Anvil p94 の「Overdraw/Clusters」相当)。
        // 1 = 暗緑 → 2 黄 → 4 橙 → 8+ 赤。0 = 背景。SW ラスタ / cook 済み masked PS は計上しない(既知制限)。
        if (gDebugViewConstants.overdrawIndex == 0xFFFFFFFF)
        {
            color = float3(0.25, 0.0, 0.25);
            break;
        }
        ByteAddressBuffer overdraw = (DescriptorHandle<ByteAddressBuffer>)gDebugViewConstants.overdrawIndex;
        const uint count = overdraw.Load((uint(pixel.y) * gDebugViewConstants.screenWidth + uint(pixel.x)) * 4);
        if (count == 0)
        {
            color = float3(0.02, 0.02, 0.03);
            break;
        }
        const float t = saturate(log2(float(count)) / 3.0); // 1→0, 8→1
        const float3 low = float3(0.05, 0.45, 0.10);
        const float3 mid = float3(0.95, 0.85, 0.15);
        const float3 high = float3(0.95, 0.15, 0.10);
        color = t < 0.5 ? lerp(low, mid, t * 2.0) : lerp(mid, high, (t - 0.5) * 2.0);
        break;
    }
    case kDebugViewShadingModel:
    {
        // G-Buffer0 alpha の枡(Foliage.slang の符号化)をそのまま色分けする。ライティングの分岐が
        // 「どの画素で」効いているかが一目で分かる(肌の SSS が意図せず全身に載っている等)。
        //   灰 = 既定(alpha = 1.0) / 赤 = 肌 SSS(明度 = 厚み) / 緑 = 植生(明度 = 透過量) /
        //   青 = クリアコート(明度 = コート量。G-Buffer2 b) / 黄 = Unlit / 暗 = 背景
        const float smDepth = SampleFloatTexture(gDebugViewConstants.depthIndex, pixel).x;
        if (smDepth <= 0.0)
        {
            color = float3(0.02, 0.02, 0.03);
            break;
        }
        const float alpha = SampleFloatTexture(gDebugViewConstants.albedoIndex, pixel).a;
        if (IsFoliagePixel(alpha))
        {
            color = float3(0.10, 0.80, 0.18) * (0.35 + 0.65 * DecodeFoliageTranslucency(alpha));
        }
        else if (IsSubsurfacePixel(alpha))
        {
            color = float3(0.95, 0.25, 0.30) * (0.35 + 0.65 * saturate(DecodeSubsurfaceThickness(alpha)));
        }
        else if (IsClearCoatPixel(alpha))
        {
            const float coat = SampleFloatTexture(gDebugViewConstants.rmIndex, pixel).z;
            color = float3(0.20, 0.45, 0.95) * (0.35 + 0.65 * saturate(coat));
        }
        else if (IsUnlitPixel(alpha))
        {
            color = float3(0.95, 0.80, 0.15);
        }
        else
        {
            color = float3(0.55, 0.55, 0.58); // 既定(不透明 GGX)
        }
        break;
    }
    case kDebugViewSssProfile:
    {
        // 肌画素の G-Buffer2 の b(プロファイルの枠番号)を色分けし、a(1 − Subsurface Scale)を明度にする。
        // 「どの肌がどのプロファイルで描かれているか」「マスクで Scale を落とした所」が見える。
        //   枠 0(既定のプロファイル)= 白 / それ以外 = 枠番号のハッシュ色 / 灰 = 肌でない / 暗 = 背景
        const float spDepth = SampleFloatTexture(gDebugViewConstants.depthIndex, pixel).x;
        if (spDepth <= 0.0)
        {
            color = float3(0.02, 0.02, 0.03);
            break;
        }
        if (!IsSubsurfacePixel(SampleFloatTexture(gDebugViewConstants.albedoIndex, pixel).a))
        {
            color = float3(0.12, 0.12, 0.13);
            break;
        }
        const float4 spRm = SampleFloatTexture(gDebugViewConstants.rmIndex, pixel);
        const uint spSlot = DecodeSubsurfaceProfileSlot(spRm.z);
        const float3 slotColor = spSlot == 0u ? float3(0.9, 0.9, 0.9) : DebugHashColor(spSlot * 2654435761u + 7u) * 0.8 + 0.2;
        color = slotColor * (0.2 + 0.8 * DecodeSubsurfaceScale(spRm.w));
        break;
    }
    case kDebugViewSssThickness:
    {
        // 太陽の透過に使った厚み(シャドウ深度差 × 倍率 + 厚みピン)。ライティングが分離バッファへ
        // (厚み [m], 情報あり, 肌) を書いている。青 = 薄い(よく透ける)→ 緑 → 赤 = 5cm 以上。
        //   マゼンタ = 分離バッファなし(r.SSS 0 / 肌のマテリアルなし)/ 暗い灰 = 肌でない / 明るい灰 = 肌だが厚みの情報なし(透過しない)
        if (gDebugViewConstants.sssIndex == 0xFFFFFFFF)
        {
            color = float3(0.25, 0.0, 0.25);
            break;
        }
        const float3 thicknessSample = SampleFloatTexture(gDebugViewConstants.sssIndex, pixel).rgb;
        if (thicknessSample.b <= 0.0)
        {
            color = float3(0.12, 0.12, 0.13);
            break;
        }
        if (thicknessSample.g <= 0.0)
        {
            color = float3(0.5, 0.5, 0.5);
            break;
        }
        const float t = saturate(thicknessSample.r / 0.05);
        color = t < 0.5 ? lerp(float3(0.1, 0.3, 1.0), float3(0.1, 0.9, 0.2), t * 2.0)
            : lerp(float3(0.1, 0.9, 0.2), float3(1.0, 0.15, 0.1), t * 2.0 - 1.0);
        break;
    }
    case kDebugViewEmissive:
    case kDebugViewMaterialAo:
    {
        // G-Buffer3: rgb = エミッシブ(シーンカラーの空間)/ a = マテリアル AO。背景(depth = 0)は暗。
        // G-Buffer3 が無い経路(emissiveIndex 無効)はマゼンタ。
        const float emDepth = SampleFloatTexture(gDebugViewConstants.depthIndex, pixel).x;
        if (gDebugViewConstants.emissiveIndex == 0xFFFFFFFF)
        {
            color = float3(1.0, 0.0, 1.0);
            break;
        }
        if (emDepth <= 0.0)
        {
            color = float3(0.02, 0.02, 0.03);
            break;
        }
        const float4 emissiveAo = SampleFloatTexture(gDebugViewConstants.emissiveIndex, pixel);
        color = gDebugViewConstants.mode == kDebugViewEmissive
            ? LinearToSrgb(saturate(emissiveAo.rgb * DebugViewExposure()))
            : saturate(emissiveAo.a).xxx;
        break;
    }
    case kDebugViewWorldPosition:
    {
        // 深度 + invViewProj でワールド座標を復元し、1m 周期の frac で色帯にする。取り込み単位の
        // スケール違いや原点ずれ、遠景での深度精度の破綻がそのまま縞の乱れとして見える。
        const float wpDepth = SampleFloatTexture(gDebugViewConstants.depthIndex, pixel).x;
        if (wpDepth <= 0.0)
        {
            color = float3(0.02, 0.02, 0.03);
            break;
        }
        const float2 ndc = input.uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
        const float4 hp = mul(gDebugViewConstants.invViewProj, float4(ndc, wpDepth, 1.0));
        const float3 worldPos = hp.xyz / hp.w;
        color = frac(worldPos); // 1m グリッド(R=X G=Y B=Z)
        break;
    }
    case kDebugViewTerrainWorldData:
    {
        // 地形 WorldData 層の熱図(Decima の Debug Paint / UE のレイヤー可視化に相当。ProceduralLandscape.md §13.7)。
        // 深度 → ワールド XZ → WorldData サンプラ(地表合成・配置と同じ整数テクセル)。地形の外・層なしは Lit のまま。
        // 熱図 = 0 は地形が透ける暗青 → 青 → 緑 → 黄 → 赤(1)。Lit(露出後)に値に応じた重みで重ねる。
        float3 lit = float3(0.02, 0.02, 0.03);
        if (gDebugViewConstants.sceneColorIndex != 0xFFFFFFFF)
        {
            lit = saturate(SampleFloatTexture(gDebugViewConstants.sceneColorIndex, pixel).rgb * DebugViewExposure());
        }
        const float wdDepth = SampleFloatTexture(gDebugViewConstants.depthIndex, pixel).x;
        color = LinearToSrgb(lit);
        if (wdDepth <= 0.0 || gDebugViewConstants.terrainTableSrv == 0xFFFFFFFF)
        {
            break;
        }
        const float2 ndc = input.uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
        const float4 hp = mul(gDebugViewConstants.invViewProj, float4(ndc, wdDepth, 1.0));
        const float3 worldPos = hp.xyz / hp.w;
        TerrainWorldDataParams p;
        p.tableSrv = gDebugViewConstants.terrainTableSrv;
        p.sectorsX = gDebugViewConstants.terrainSectorsX;
        p.sectorsZ = gDebugViewConstants.terrainSectorsZ;
        p.lodCount = gDebugViewConstants.terrainLodCount;
        p.originX = gDebugViewConstants.terrainOriginX;
        p.originZ = gDebugViewConstants.terrainOriginZ;
        p.sectorSizeMeters = gDebugViewConstants.terrainSectorSize;
        p.sampleSpacing = gDebugViewConstants.terrainSampleSpacing;
        p.heightOffset = gDebugViewConstants.terrainHeightOffset;
        p.heightScale = gDebugViewConstants.terrainHeightScale;
        p.nodeCount = gDebugViewConstants.terrainNodeCount;
        p._pad = 0;
        float v;
        if (!SampleTerrainWorldDataUnorm(p, gDebugViewConstants.terrainSlot, worldPos.xz, 0, v))
        {
            break;
        }
        const float t = saturate(v);
        float3 heat;
        if (t < 0.25)      heat = lerp(float3(0.05, 0.05, 0.4), float3(0.0, 0.4, 1.0), t / 0.25);
        else if (t < 0.5)  heat = lerp(float3(0.0, 0.4, 1.0), float3(0.0, 0.9, 0.2), (t - 0.25) / 0.25);
        else if (t < 0.75) heat = lerp(float3(0.0, 0.9, 0.2), float3(1.0, 0.9, 0.0), (t - 0.5) / 0.25);
        else               heat = lerp(float3(1.0, 0.9, 0.0), float3(1.0, 0.1, 0.0), (t - 0.75) / 0.25);
        const float weight = lerp(0.15, 0.75, t); // 0 に近い所は地形が透けて見える
        color = LinearToSrgb(lerp(lit, heat, weight));
        break;
    }
    case kDebugViewVelocity:
    {
        // 速度バッファ(UV 差 cur−prev。TAA / モーションブラーの入力そのもの)。
        //   色相 = 移動方向 / 明度 = 大きさ(px。log スケールで 16px が最大)
        //   濃い灰 = velocity 0 の画素(= 静的扱い。TAA はカメラ再投影で埋める)
        if (gDebugViewConstants.velocityIndex == 0xFFFFFFFF)
        {
            color = float3(0.25, 0.0, 0.25); // velocity 未生成(TAA off かつ水なし)
            break;
        }
        const float2 velocityUv = SampleFloatTexture(gDebugViewConstants.velocityIndex, pixel).xy;
        const float2 velocityPx = velocityUv * float2(gDebugViewConstants.screenWidth, gDebugViewConstants.screenHeight);
        const float speed = length(velocityPx);
        if (speed <= 1e-5)
        {
            color = float3(0.12, 0.12, 0.14);
            break;
        }
        const float2 dir = velocityPx / speed;
        // 方向を色車輪へ(右=赤寄り 左=シアン寄り 上下で緑が振れる)。飽和は log2(1+px)/4。
        const float3 wheel = float3(0.5 + 0.5 * dir.x, 0.5 - 0.5 * dir.y, 0.5 + 0.5 * dir.x * dir.y);
        color = wheel * saturate(log2(1.0 + speed) / 4.0);
        break;
    }
    case kDebugViewLightComplexity:
    {
        // クラスタ(froxel)あたりのローカルライト件数。ライティングパスが実際に走査する件数なので、
        // 「ライトを置きすぎて重い」場所と、クラスタ上限(maxLightsPerCluster)への飽和が直接見える。
        // 0 件 = 暗灰 → 上限 = 赤。クラスタ無効(ポイントライト 0 等)はマゼンタ。
        if (gDebugViewConstants.clusterCountIndex == 0xFFFFFFFF || gDebugViewConstants.clusterMaxLights == 0)
        {
            color = float3(0.25, 0.0, 0.25);
            break;
        }
        const float lcDepth = SampleFloatTexture(gDebugViewConstants.depthIndex, pixel).x;
        if (lcDepth <= 0.0)
        {
            color = float3(0.02, 0.02, 0.03);
            break;
        }
        // クラスタ index の写像は SceneLighting.ComputeClusterIndex と同一式(ライティングと同じ枡を見る)。
        const float clusterViewZ = gDebugViewConstants.clusterZNear / lcDepth;
        const float logRatio = log2(gDebugViewConstants.clusterZFar / gDebugViewConstants.clusterZNear);
        const float zScale = float(gDebugViewConstants.clusterGridZ) / logRatio;
        const float zBias = -float(gDebugViewConstants.clusterGridZ) * log2(gDebugViewConstants.clusterZNear) / logRatio;
        const uint slice = min(uint(max(log2(clusterViewZ) * zScale + zBias, 0.0)), gDebugViewConstants.clusterGridZ - 1);
        const uint tileX = min(uint(pixel.x) / gDebugViewConstants.clusterTileSizePx, gDebugViewConstants.clusterGridX - 1);
        const uint tileY = min(uint(pixel.y) / gDebugViewConstants.clusterTileSizePx, gDebugViewConstants.clusterGridY - 1);
        const uint clusterIndex = tileX + gDebugViewConstants.clusterGridX * (tileY + gDebugViewConstants.clusterGridY * slice);
        ByteAddressBuffer clusterCounts = (DescriptorHandle<ByteAddressBuffer>)gDebugViewConstants.clusterCountIndex;
        const uint lightCount = min(clusterCounts.Load(clusterIndex * 4), gDebugViewConstants.clusterMaxLights);
        if (lightCount == 0)
        {
            color = float3(0.06, 0.06, 0.08);
            break;
        }
        const float tLight = saturate(float(lightCount) / float(gDebugViewConstants.clusterMaxLights));
        const float3 lcLow = float3(0.05, 0.35, 0.85);
        const float3 lcMid = float3(0.95, 0.85, 0.15);
        const float3 lcHigh = float3(0.95, 0.15, 0.10);
        color = tLight < 0.5 ? lerp(lcLow, lcMid, tLight * 2.0) : lerp(lcMid, lcHigh, (tLight - 0.5) * 2.0);
        break;
    }
    case kDebugViewLuminance:
    {
        // 露出後輝度の false color。中間グレー(0.18)を基準に ±EV で着色するので、露出が合っているか・
        // 白飛び / 黒潰れがどこかを、数値を読まずに判定できる。
        //   紺 = −4EV 以下 / 青 / 緑 = ±0EV(中間グレー)/ 黄 / 赤 = +2EV 以上 / 白 = 表示域クリップ
        const float3 lumHdr = SampleFloatTexture(gDebugViewConstants.sceneColorIndex, pixel).rgb;
        const float luma = max(LumaRec601(max(lumHdr, float3(0.0, 0.0, 0.0))) * DebugViewExposure(), 1e-6);
        if (luma >= 1.0)
        {
            color = float3(1.0, 1.0, 1.0);
            break;
        }
        const float ev = log2(luma / 0.18); // 0 = 中間グレー
        const float u = saturate((ev + 4.0) / 6.0) * 4.0; // −4EV..+2EV を 4 区間へ
        const float3 e0 = float3(0.02, 0.02, 0.10);
        const float3 e1 = float3(0.10, 0.30, 0.90);
        const float3 e2 = float3(0.10, 0.85, 0.20);
        const float3 e3 = float3(0.95, 0.85, 0.15);
        const float3 e4 = float3(0.95, 0.15, 0.10);
        color = u < 1.0 ? lerp(e0, e1, u)
            : (u < 2.0 ? lerp(e1, e2, u - 1.0)
            : (u < 3.0 ? lerp(e2, e3, u - 2.0) : lerp(e3, e4, u - 3.0)));
        break;
    }
    case kDebugViewNumericCheck:
    {
        // HDR シーンカラーの数値健全性。1 画素でも NaN が出ると TAA / Bloom で画面全体へ伝播するので、
        // どのパスが壊したかを切り分ける最初の一手になる。健全な画素は暗い輝度グレースケール。
        //   マゼンタ = NaN / 黄 = Inf / シアン = 負値
        const float3 numHdr = SampleFloatTexture(gDebugViewConstants.sceneColorIndex, pixel).rgb;
        if (any(isnan(numHdr)))
        {
            color = float3(1.0, 0.0, 1.0);
        }
        else if (any(isinf(numHdr)))
        {
            color = float3(1.0, 1.0, 0.0);
        }
        else if (any(numHdr < 0.0))
        {
            color = float3(0.0, 1.0, 1.0);
        }
        else
        {
            color = (saturate(LumaRec601(numHdr) * DebugViewExposure()) * 0.35).xxx;
        }
        break;
    }
    case kDebugViewSsr:
    {
        // SSR term そのもの(合成前)。レイが画面外 / Hi-Z で失敗した領域が暗く落ちるので、
        // 反射が出ない原因が SSR 側か合成側かを分けられる。
        if (gDebugViewConstants.ssrIndex == 0xFFFFFFFF)
        {
            color = float3(0.25, 0.0, 0.25); // r.SSR 0 か履歴未確定
            break;
        }
        color = LinearToSrgb(saturate(SampleFloatTexture(gDebugViewConstants.ssrIndex, pixel).rgb * DebugViewExposure()));
        break;
    }
    case kDebugViewVolumetricFog:
    {
        // 積分済み froxel を画素深度で引く(合成パスと同一のスライス写像)。rgb = inscatter を
        // 単独で出す(透過率と混ぜない = フォグがどれだけ載っているかがそのまま読める)。
        if (gDebugViewConstants.fogVolumeIndex == 0xFFFFFFFF || gDebugViewConstants.fogMaxDistance <= 0.0)
        {
            color = float3(0.25, 0.0, 0.25); // フォグボリューム無し
            break;
        }
        const float fogDepth = SampleFloatTexture(gDebugViewConstants.depthIndex, pixel).x;
        const float fogViewZ = fogDepth > 0.0 ? (gDebugViewConstants.nearPlane / fogDepth) : gDebugViewConstants.fogMaxDistance;
        Texture3D<float4> fogVolume = (DescriptorHandle<Texture3D<float4>>)gDebugViewConstants.fogVolumeIndex;
        const float4 fog = SampleIntegratedFog(fogVolume, gDebugLinearClamp, input.uv, fogViewZ, gDebugViewConstants.fogMaxDistance);
        color = LinearToSrgb(saturate(fog.rgb * DebugViewExposure()));
        break;
    }
    case kDebugViewSssDiffuse:
    {
        // 肌の拡散放射照度(ライティングが分離して書き、Subsurface パスが円盤ぼかしを掛ける入力)。
        // ここが真っ黒なら SSS 経路に入っていない(ShadingModel ビューと合わせて見る)。
        if (gDebugViewConstants.sssIndex == 0xFFFFFFFF)
        {
            color = float3(0.25, 0.0, 0.25); // r.SSS 0 / 肌画素なし
            break;
        }
        color = LinearToSrgb(saturate(SampleFloatTexture(gDebugViewConstants.sssIndex, pixel).rgb * DebugViewExposure()));
        break;
    }
    case kDebugViewMaterialId:
    case kDebugViewObjectId:
    case kDebugViewTexelDensity:
    case kDebugViewShaderComplexity:
    case kDebugViewTextureStreaming:
    case kDebugViewMeshUvDensity:
    case kDebugViewPrimitiveDistance:
    {
        // アセット/マテリアルの同定系(要 r.VisBuffer 1)。payload → 可視リスト → インスタンス →
        // メッシュレットヘッダ → スロットテーブルの経路を 4 モードで共有する。
        //   MaterialId       = paramOffset(マテリアル同一性。CAS ストアのオフセット)のハッシュ色
        //   ObjectId         = pickingId(インスタンス同一性。エディタの選択 ID と同じ採番)のハッシュ色
        //   TexelDensity     = UV 面積 × テクスチャ辺長² / スクリーン面積 の平方根(1px あたりテクセル数)
        //   ShaderComplexity = バケットのマテリアル PS コスト(cook 済み DXIL dword 数)の熱図
        const bool available = gDebugViewConstants.visBufferIndex != 0xFFFFFFFF
            && gDebugViewConstants.visibleListIndex != 0xFFFFFFFF
            && gDebugViewConstants.meshletInstancesIndex != 0xFFFFFFFF && gDebugViewConstants.meshletMeshesIndex != 0xFFFFFFFF;
        const DebugVisPayload vis = DebugDecodeVisBuffer(pixel);
        if (!available || !vis.covered)
        {
            color = DebugMphBackground(available);
            break;
        }
        const uint2 visible = LoadVisibleListEntry(gDebugViewConstants.visibleListIndex, vis.slot);
        const MeshletInstanceRecord instance = LoadMeshletInstance(gDebugViewConstants.meshletInstancesIndex, gDebugViewConstants.meshletMeshesIndex, visible.x);

        if (gDebugViewConstants.mode == kDebugViewObjectId)
        {
            // pickingId = 0 は「ピック対象外」(エディタ外のランタイムや装飾ジオメトリ)。灰色で区別する。
            // 色は pickingId(届いた順の採番 = 実行ごとに変わる)ではなく実行で変わらないインスタンスの同一性から引く。
            // +1 は DebugHashColor(0) が真っ黒になり未被覆と混ざるのを避けるため(Meshlet ビューと同じ理由)。
            color = instance.pickingId == 0 ? float3(0.35, 0.35, 0.38)
                : DebugHashColor(DebugStableInstanceKey(instance) + 1u);
            break;
        }

        // 以降はスロットテーブル(マテリアル)が要る。未設定ならマゼンタ。
        if (gDebugViewConstants.slotsIndex == 0xFFFFFFFF)
        {
            color = float3(0.25, 0.0, 0.25);
            break;
        }
        ByteAddressBuffer meshletData = instance.MeshletData();
        const uint4 header = LoadMeshletHeader(meshletData, visible.y);
        // 画素の三角形の材質(多材質クラスタは範囲表から。R10)。
        const uint triangleSlot = MeshletMaterialSlotOfTriangle(meshletData, instance.trianglesOffsetBytes, header, vis.triangleIndex);
        const uint2 slotRecord = LoadMeshletSlotRecord(gDebugViewConstants.slotsIndex, instance.slotTableOffset, triangleSlot);
        const uint paramOffset = slotRecord.x;
        const uint bucket = MeshletSlotBucket(slotRecord.y);

        if (gDebugViewConstants.mode == kDebugViewMaterialId)
        {
            // paramOffset は内容アドレス共有ストア(CAS)のバイトオフセット = マテリアル 1 つに 1 値。同じマテリアルを共有するメッシュが
            // 同色になる = アトラス化/インスタンス化の確認に使える。ただしオフセット自体は登録順(= 読み込みの順)で実行ごとに変わるので、
            // 色はブロックの中身(先頭 16B。CAS なので同じ中身 = 同じマテリアル)とシェーダ(バケットの PS コスト)から引く。
            uint materialKey = paramOffset + 1u;
            if (gDebugViewConstants.materialParamsIndex != 0xFFFFFFFF)
            {
                ByteAddressBuffer materialParams = (DescriptorHandle<ByteAddressBuffer>)gDebugViewConstants.materialParamsIndex;
                const uint4 head = materialParams.Load4(paramOffset);
                const uint shaderInfo = bucket < 32u ? gDebugViewConstants.bucketMaterialInfo[bucket >> 2][bucket & 3u] : 0u;
                materialKey = PcgHash(PcgHash(PcgHash(PcgHash(head.x) ^ head.y) ^ head.z) ^ head.w ^ shaderInfo) + 1u;
            }
            color = DebugHashColor(materialKey);
            break;
        }

        // バケット別マテリアル情報(uint4[8] に 32 バケット分。bit0..23 = PS DXIL dword / bit24 = 既定レイアウト)。
        uint materialInfo = 0;
        if (bucket < gDebugViewConstants.bucketCount && bucket < 32)
        {
            materialInfo = gDebugViewConstants.bucketMaterialInfo[bucket >> 2][bucket & 3];
        }

        if (gDebugViewConstants.mode == kDebugViewShaderComplexity)
        {
            const uint costDwords = materialInfo & 0x00FFFFFFu;
            if (costDwords == 0)
            {
                // 生成 PS なし = 既定マテリアル or エンジン組み込み(地形/海洋/インポスタ)。
                // コストが無いのではなく**測れない**ので、熱図の色域とは別の青灰で区別する。
                color = float3(0.20, 0.28, 0.40);
                break;
            }
            // 熱図の基準: 1024 dword(4KB)を「重い」の目安に置く。log2 で 8 段(32 dword → 8192 dword)を
            // 緑 → 黄 → 赤へ写す。絶対値ではなく**シーン内の相対比較**に使う枡。
            const float t = saturate((log2(float(costDwords)) - 5.0) / 8.0);
            const float3 scLow = float3(0.10, 0.70, 0.20);
            const float3 scMid = float3(0.95, 0.85, 0.15);
            const float3 scHigh = float3(0.95, 0.12, 0.10);
            color = t < 0.5 ? lerp(scLow, scMid, t * 2.0) : lerp(scMid, scHigh, (t - 0.5) * 2.0);
            break;
        }

        // ---- kDebugViewTexelDensity ----
        // 三角形の 3 頂点をラスタと同じ行列で投影し、スクリーン面積と UV 面積を出す。
        // テクセル辺長 = sqrt(uvArea × W × H / screenArea) = 1px に載るテクセル数。
        // 1.0(緑)= テクスチャ解像度がぴったり / < 1(青)= 過剰(解像度が無駄)/ > 1(赤)= 不足(ぼやける)。
        const uint3 tri = LoadMeshletTriangle(meshletData, instance.trianglesOffsetBytes, header, vis.triangleIndex, false);
        ByteAddressBuffer vertices = instance.Vertices();
        const float2 screenSize = float2(gDebugViewConstants.screenWidth, gDebugViewConstants.screenHeight);
        float2 screen[3];
        float2 uvs[3];
        float3 objectPositions[3];
        float3 worldCentroid = float3(0.0, 0.0, 0.0);
        [unroll] for (uint k = 0; k < 3; ++k)
        {
            const uint globalVertex = LoadMeshletGlobalVertex(meshletData, instance.verticesOffsetBytes, header, tri[k]);
            const MeshVertex v = LoadMeshVertex(vertices, globalVertex * kMeshVertexStrideBytes);
            const float3 positionWorld = TransformPoint(instance, v.position);
            const float4 clip = mul(gDebugViewConstants.meshletViewProj, float4(positionWorld, 1.0));
            const float w = max(clip.w, 1e-4); // near またぎの発散を防ぐ(可視画素は必ず前方)
            screen[k] = (clip.xy / w) * float2(0.5, -0.5) * screenSize;
            uvs[k] = v.uv;
            objectPositions[k] = v.position;
            worldCentroid += positionWorld / 3.0;
        }
        if (gDebugViewConstants.mode == kDebugViewPrimitiveDistance)
        {
            // 画素の距離は三角形の重心で代表する(メッシュレットの三角形は小さい。UV が退化した三角形でも距離は出す)。
            color = DebugPrimitiveDistanceColor(instance.slotTableOffset + triangleSlot, instance, worldCentroid);
            break;
        }
        const float2 se1 = screen[1] - screen[0];
        const float2 se2 = screen[2] - screen[0];
        const float screenArea = max(0.5 * abs(se1.x * se2.y - se1.y * se2.x), 1e-6);
        const float2 ue1 = uvs[1] - uvs[0];
        const float2 ue2 = uvs[2] - uvs[0];
        const float uvArea = 0.5 * abs(ue1.x * ue2.y - ue1.y * ue2.x);
        if (uvArea <= 0.0)
        {
            color = float3(0.45, 0.0, 0.45); // UV が退化(面積 0)= 密度が定義できない
            break;
        }

        if (gDebugViewConstants.mode == kDebugViewMeshUvDensity)
        {
            const float objectArea = 0.5 * length(cross(objectPositions[1] - objectPositions[0], objectPositions[2] - objectPositions[0]));
            color = DebugMeshUvDensityColor(instance.slotTableOffset + triangleSlot, uvArea, objectArea);
            break;
        }
        if (gDebugViewConstants.mode == kDebugViewTextureStreaming)
        {
            // UV の画面微分(2x2 のヤコビアン J = [ue1 ue2] · [se1 se2]^-1)の特異値 = 1px あたりの UV の変化の長い軸・短い軸。
            const float det = se1.x * se2.y - se1.y * se2.x;
            const float invDet = abs(det) > 1e-12 ? 1.0 / det : 0.0;
            const float2 dUvDx = (ue1 * se2.y - ue2 * se1.y) * invDet;
            const float2 dUvDy = (ue2 * se1.x - ue1 * se2.x) * invDet;
            const float sumSquares = dot(dUvDx, dUvDx) + dot(dUvDy, dUvDy);
            const float jacobian = abs(dUvDx.x * dUvDy.y - dUvDx.y * dUvDy.x);
            const float spread = sqrt(max(sumSquares * sumSquares - 4.0 * jacobian * jacobian, 0.0));
            const float2 majorMinor = float2(sqrt(max(0.5 * (sumSquares + spread), 0.0)), sqrt(max(0.5 * (sumSquares - spread), 0.0)));
            color = DebugTextureStreamingColor(instance.slotTableOffset + triangleSlot, uvArea, screenArea, majorMinor);
            break;
        }
        // テクスチャ寸法: 既定マテリアルレイアウト(GpuMaterial 32B)のバケットだけは**実寸**を読む。
        // 生成マテリアルはブロックレイアウトが不定でアルベド欄の位置が分からないため、参照辺長
        // (r.DebugView.TexelReference)で代用する。bit24 のガードが無いと不定バイトを
        // ディスクリプタ index として使ってしまう。
        float2 textureSize = float2(gDebugViewConstants.texelDensityReference, gDebugViewConstants.texelDensityReference);
        if ((materialInfo & (1u << 24)) != 0 && gDebugViewConstants.materialParamsIndex != 0xFFFFFFFF)
        {
            ByteAddressBuffer materialParams = (DescriptorHandle<ByteAddressBuffer>)gDebugViewConstants.materialParamsIndex;
            // GpuMaterial: baseColor(16) roughness(4) metallic(4) albedoTextureIndex(4 @ +24)。
            // 欄は「SRV index 下位 24bit + サンプラ 上位 8bit」のパック(ZnRenderer/MaterialTextureRef.h)。
            const uint packedRef = materialParams.Load(paramOffset + 24);
            const uint albedoSrv = packedRef & 0x00FFFFFFu;
            if (albedoSrv != 0x00FFFFFFu) // 未解決(0xFFFFFFFF)の復号値 = テクスチャ無し
            {
                Texture2D<float4> albedoTex = nonuniform((DescriptorHandle<Texture2D<float4>>)albedoSrv); // 画素のスロットレコードから読んだ index
                uint texW, texH, texMips;
                albedoTex.GetDimensions(0, texW, texH, texMips);
                if (texW > 0 && texH > 0)
                {
                    textureSize = float2(texW, texH);
                }
            }
        }
        const float texelArea = uvArea * textureSize.x * textureSize.y;
        const float texelsPerPixel = sqrt(texelArea / screenArea);
        // log2(密度): 0 = 1:1(緑)。±3 段で飽和(赤 = 8 テクセル/px 以上 = 不足、青 = 1/8 以下 = 過剰)。
        color = DebugLogRamp(-log2(max(texelsPerPixel, 1e-6)), 3.0);
        break;
    }
    default:
        break;
    }

    // S2H オーバーレイ: 左上に現在のモード番号(どのビューを見ているかの明示)。r.DebugView.Label 0 で消す。
    if (gDebugViewConstants.hideLabel == 0)
    {
        ContextGather s2h;
        s2h_init(s2h, input.position.xy);
        s2h_setScale(s2h, 2.0);
        s2h_setCursor(s2h, float2(8, 8));
        s2h.textColor = float4(1.0, 0.85, 0.2, 1.0);
        s2h_printTxt(s2h, _D, _B, _G, _SPACE);
        s2h_printInt(s2h, int(gDebugViewConstants.mode));

        // Meshlet モードは **GPU が実際に読んだ値**を続けて印字する。「画面は真っ黒なのに args は非ゼロ」
        // のような食い違いを、CPU 側の readback(数フレーム遅延・別経路)を介さずその場で確定させる。
        //   VIS <可視インスタンス数> <合計スロット数>       ← カリングの counters
        //   ARG <DispatchMesh のグループ数> <y>            ← ラスタが読む間接引数(= 合計スロット数)
        //   LST <slot0 の instanceIndex> <meshletIndex>     ← 可視リスト(meshletIndex = -1 は空きスロット)
        //   MAT <model 列0.x> <平行移動 xyz>                ← インスタンス変換(全 0 なら頂点が原点へ潰れる)
        if (gDebugViewConstants.mode == kDebugViewMeshlet && gDebugViewConstants.countersIndex != 0xFFFFFFFF)
        {
            ByteAddressBuffer counters = (DescriptorHandle<ByteAddressBuffer>)gDebugViewConstants.countersIndex;
            ByteAddressBuffer drawArgs = (DescriptorHandle<ByteAddressBuffer>)gDebugViewConstants.drawArgsIndex;
            ByteAddressBuffer visibleList = (DescriptorHandle<ByteAddressBuffer>)gDebugViewConstants.visibleListIndex;
            const uint2 counts = counters.Load2(0);
            const uint4 args0 = drawArgs.Load4(0);
            const uint2 list0 = visibleList.Load2(0); // {instanceIndex, meshletIndex}
            const uint instanceIndex = list0.x;
            // レコードは正典ローダで読む(手書きのオフセットはレイアウト変更で黙って壊れる。M1 で 128B → 80B + メッシュ記録)。
            const bool canReadInstance = gDebugViewConstants.meshletInstancesIndex != 0xFFFFFFFF
                && gDebugViewConstants.meshletMeshesIndex != 0xFFFFFFFF;
            MeshletInstanceRecord instance = (MeshletInstanceRecord)0;
            if (canReadInstance)
            {
                instance = LoadMeshletInstance(gDebugViewConstants.meshletInstancesIndex, gDebugViewConstants.meshletMeshesIndex,
                    instanceIndex);
            }
            const float4 column0 = instance.column0;
            const float4 column3 = instance.column3;

            s2h_printLF(s2h);
            s2h_printTxt(s2h, _V, _I, _S, _SPACE);
            s2h_printInt(s2h, int(counts.x));
            s2h_printSpace(s2h, 1.0);
            s2h_printInt(s2h, int(counts.y));

            // 単一コマンドの D3D12_DISPATCH_MESH_ARGUMENTS: {合計スロット数, 1, 1}(グループ数 = メッシュレット数)。
            s2h_printLF(s2h);
            s2h_printTxt(s2h, _A, _R, _G, _SPACE);
            s2h_printInt(s2h, int(args0.x));
            s2h_printSpace(s2h, 1.0);
            s2h_printInt(s2h, int(args0.y));

            s2h_printLF(s2h);
            s2h_printTxt(s2h, _L, _S, _T, _SPACE);
            s2h_printInt(s2h, int(list0.x));
            s2h_printSpace(s2h, 1.0);
            s2h_printInt(s2h, int(list0.y));

            s2h_printLF(s2h);
            s2h_printTxt(s2h, _M, _A, _T, _SPACE);
            s2h_printFloat(s2h, column0.x);
            s2h_printSpace(s2h, 1.0);
            s2h_printFloat(s2h, column3.x);
            s2h_printSpace(s2h, 1.0);
            s2h_printFloat(s2h, column3.y);
            s2h_printSpace(s2h, 1.0);
            s2h_printFloat(s2h, column3.z);

            // ---- VS(VisBufferRaster.slang)の頂点フェッチを slot0/三角形0/頂点0 について再現する ----
            // カリングが一切触らない領域(頂点バッファ SRV・meshletVertices/triangles オフセット)を
            // ここで初めて読む。ラスタだけが空になる症状は、この区間で座標が壊れていれば説明がつく。
            const float4 column1 = instance.column1;
            const float4 column2 = instance.column2;

            // 空きスロット(meshIndex 0 = SRV 0)・読めないときは頂点を引かない(無効な SRV を読まない)。
            uint globalVertex = 0;
            float3 positionLocal = float3(0.0, 0.0, 0.0);
            if (canReadInstance && instance.meshIndex != 0)
            {
                ByteAddressBuffer meshletData = instance.MeshletDataGroupUniform();
                const uint4 header = meshletData.Load4(list0.y * 32 + 16); // {cone, vertexOffset, triangleOffset, counts}
                const uint packedTriangle = meshletData.Load(instance.trianglesOffsetBytes + header.z * 4);
                const uint localVertex = packedTriangle & 0xFF;
                globalVertex = meshletData.Load(instance.verticesOffsetBytes + (header.y + localVertex) * 4);
                positionLocal = LoadMeshVertexPosition(instance.VerticesGroupUniform(), globalVertex * kMeshVertexStrideBytes);
            }
            const float3 positionWorld = column0.xyz * positionLocal.x + column1.xyz * positionLocal.y
                + column2.xyz * positionLocal.z + column3.xyz;
            const float4 clip = mul(gDebugViewConstants.meshletViewProj, float4(positionWorld, 1.0));

            s2h_printLF(s2h);
            s2h_printTxt(s2h, _S, _R, _V, _SPACE);
            s2h_printInt(s2h, int(instance.meshIndex)); // メッシュ記録の番号(SRV は記録が持つ。0 = 空き)
            s2h_printSpace(s2h, 1.0);
            s2h_printInt(s2h, int(instance.lodCount));
            s2h_printSpace(s2h, 1.0);
            s2h_printInt(s2h, int(globalVertex));

            s2h_printLF(s2h);
            s2h_printTxt(s2h, _P, _O, _S, _SPACE);
            s2h_printFloat(s2h, positionWorld.x);
            s2h_printSpace(s2h, 1.0);
            s2h_printFloat(s2h, positionWorld.y);
            s2h_printSpace(s2h, 1.0);
            s2h_printFloat(s2h, positionWorld.z);

            // 末尾寄りのスロット(100)の可視リスト。meshletIndex == kEmptyMeshlet なら空きスロット(メッシュレット単位でカリング済み)。
            {
                const uint2 list100 = visibleList.Load2(100 * 8);
                s2h_printLF(s2h);
                s2h_printTxt(s2h, _L, _1, _0, _0, _SPACE);
                s2h_printInt(s2h, int(list100.x)); // instanceIndex
                s2h_printSpace(s2h, 1.0);
                s2h_printInt(s2h, int(list100.y)); // meshletIndex(kEmptyMeshlet = 空き)
            }

            s2h_printLF(s2h);
            s2h_printTxt(s2h, _C, _L, _P, _SPACE);
            s2h_printFloat(s2h, clip.x);
            s2h_printSpace(s2h, 1.0);
            s2h_printFloat(s2h, clip.y);
            s2h_printSpace(s2h, 1.0);
            s2h_printFloat(s2h, clip.z);
            s2h_printSpace(s2h, 1.0);
            s2h_printFloat(s2h, clip.w);
        }
        color = color * (1.0 - s2h.dstColor.a) + s2h.dstColor.rgb; // premultiplied 合成
    }
    return float4(color, 1.0);
}

// ===== レイトレース検証ビュー(専用エントリ) =====
// RayQuery を含むシェーダは DXR 非対応ハードで PSO 生成に失敗するため、基本の PsDebugView から
// 分離する(C++ DebugViewPass は SupportsRayTracing のときだけこの PSO を作る)。

// 16/32bit インデックス読みは Scene.MeshVertex の LoadMeshIndex(テーブルレイアウトは RayTracingScene::ShadeEntry)。
SamplerState gDebugLinearWrap : register(s3);

[shader("pixel")]
float4 PsDebugViewRt(FullscreenVsOut input) : SV_Target0
{
    if (gDebugViewConstants.tlasIndex == 0xFFFFFFFF)
    {
        return float4(0.25, 0.0, 0.0, 1.0); // RT シーン未構築(非対応/メッシュ 0)
    }

    // カメラレイ(無限遠 reverse-Z の depth=0 逆射影 = 純方向。パス定数の invViewProj を使う)。
    const float3 dir = CameraRayDirection(gDebugViewConstants.invViewProj, input.uv);

    DescriptorHandle<RaytracingAccelerationStructure> tlasHandle =
        (DescriptorHandle<RaytracingAccelerationStructure>)gDebugViewConstants.tlasIndex;
    RaytracingAccelerationStructure tlas = tlasHandle;

    RayDesc ray;
    ray.Origin = gDebugViewConstants.cameraPos;
    ray.Direction = dir;
    ray.TMin = 0.0;
    ray.TMax = 10000.0;
    RtShadeTable shadeTable;
    shadeTable.srvIndex = gDebugViewConstants.shadeTableIndex;
    shadeTable.offsetBytes = gDebugViewConstants.shadeTableOffset;
    shadeTable.materialParamsSrv = gDebugViewConstants.materialParamsIndex;
    const RtHit hit = RtTraceClosest(tlas, ray, 0xFF, shadeTable, gDebugLinearWrap);

    if (!hit.hit)
    {
        return float4(0.03, 0.05, 0.10, 1.0); // ミス = 空色
    }

    const uint entryIndex = hit.instanceId + hit.geometryIndex;
    if (gDebugViewConstants.mode == kDebugViewRtInstance)
    {
        return float4(DebugHashColor(entryIndex), 1.0);
    }

    // シェーディングテーブルから三角形をフェッチ(RayTracingScene::ShadeEntry 64B。正典 = ZnShaders.Scene.RayTracing)。
    const RtShadeEntry entry = LoadRtShadeEntry(shadeTable, entryIndex);

    ByteAddressBuffer vertices = entry.Vertices();
    ByteAddressBuffer indices = entry.Indices();
    const uint primitiveIndex = hit.primitiveIndex;
    const uint i0 = LoadMeshIndex(indices, entry.indexOffsetBytes, entry.indexIs16bit, primitiveIndex * 3 + 0);
    const uint i1 = LoadMeshIndex(indices, entry.indexOffsetBytes, entry.indexIs16bit, primitiveIndex * 3 + 1);
    const uint i2 = LoadMeshIndex(indices, entry.indexOffsetBytes, entry.indexIs16bit, primitiveIndex * 3 + 2);
    const MeshVertex v0 = LoadMeshVertex(vertices, entry.vertexOffsetBytes + i0 * kMeshVertexStrideBytes);
    const MeshVertex v1 = LoadMeshVertex(vertices, entry.vertexOffsetBytes + i1 * kMeshVertexStrideBytes);
    const MeshVertex v2 = LoadMeshVertex(vertices, entry.vertexOffsetBytes + i2 * kMeshVertexStrideBytes);
    const float3 p0 = v0.position;
    const float3 p1 = v1.position;
    const float3 p2 = v2.position;

    // 法線は反変 = WorldToObject(逆行列)の row-vector 積(= 逆転置)。ObjectToWorld 直変換だと
    // 非一様スケールで歪む。DXR が両行列を提供しているのはこのため。
    const float3x3 worldToObject = (float3x3)hit.worldToObject;
    float3 n = mul(cross(p1 - p0, p2 - p0), worldToObject);
    n = normalize(n + float3(1e-12, 0.0, 0.0));
    if (dot(n, dir) > 0.0)
    {
        n = -n;
    }

    if (gDebugViewConstants.mode == kDebugViewRtNormal)
    {
        return float4(n * 0.5 + 0.5, 1.0);
    }

    // kDebugViewRtAlbedo: 所在から読んだベースカラー × 固定方向の簡易陰影(形状確認用)。
    const float2 bary = hit.barycentrics;
    const float2 uv0 = v0.uv;
    const float2 uv1 = v1.uv;
    const float2 uv2 = v2.uv;
    const float2 uv = uv0 * (1.0 - bary.x - bary.y) + uv1 * bary.x + uv2 * bary.y;
    const float3 albedo = RtEvaluateBaseColor(shadeTable, entry, primitiveIndex, bary, uv, gDebugLinearWrap, 2.0);
    const float shade = 0.25 + 0.75 * saturate(dot(n, normalize(float3(0.4, 0.8, 0.3))));
    return float4(LinearToSrgb(saturate(albedo * shade)), 1.0);
}
