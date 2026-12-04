#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderer/RenderAssetKey.h>
#include <ZnRenderer/RenderObjectTable.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/SlotMap.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Matrix44.h>
#include <cstdint>
#include <vector>

namespace zen
{
	class RenderMeshSystem;   // ZnRenderer/RenderMeshSystem.h

	struct SkinnedInstance;
	/** SkinningFeature のインスタンスハンドル(SkinningFeature.h と同じ型。ここではタグとしてだけ使う)。 */
	using SkinningHandle = dod::slot_map_key64<SkinnedInstance>;

	class TaskSystem;
	class MaterialSystem;

	/**
	* materialSlot 1 つ分のマテリアル結線。結線層(RenderSceneBinder)が ResMaterial から解決する:
	*  - pipeline    : マテリアルシェーダの PSO(MaterialShaderCache 所有。既定マテリアルは DefaultPipeline)
	*  - paramOffset : 共有マテリアルパラメータバッファ内のブロック先頭(bytes)
	*/
	/**
	* レイトレースで読む値 1 つの所在(パラメータブロック内オフセット)。値 = テクスチャ項 × 動的係数 × constantScale。
	* 型は Renderer 側のミラー(Engine の MaterialRtSource から RenderIntegration が写す。Renderer は Engine に依存しない)。
	*/
	struct MaterialRtSourceBinding final
	{
		static constexpr uint32_t kNone{ 0xFFFFFFFFu };

		bool valid{ false };
		uint32_t textureRefOffset{ kNone }; // テクスチャ参照欄(下位 24bit = SRV / 上位 8bit = 動的サンプラ。値 0xFFFFFFFF = 無効)の位置
		uint8_t textureChannel{ 0 };
		uint8_t uvSet{ 0 };
		uint32_t factorOffset{ kNone };     // 動的係数(float)の位置
		uint8_t factorComponentCount{ 0 };  // 1 = スカラ / 3 = rgb
		float constantScale[3]{ 1.0f, 1.0f, 1.0f };
		bool vertexColor{ false };          // ヒット点の頂点カラーを掛ける(マスク = a / ベースカラー = rgb)

		[[nodiscard]] bool operator==(const MaterialRtSourceBinding&) const noexcept = default;
	};

	struct MeshMaterialBinding final
	{
		rhi::PipelineHandle pipeline{};
		/**
		* 鏡映(transform の det<0)インスタンス用の G-Buffer PSO(winding 反転バリアント)。
		* レガシー raster は per-instance で index を入れ替えられないため PSO 側で front face を
		* 反転する(VisBuffer 経路の i1↔i2 入替と同じ意図)。無効 = pipeline で描く(反転なし)。
		*/
		rhi::PipelineHandle mirroredPipeline{};
		/**
		* VisBuffer マテリアルリゾルブの PSO(MaterialVertexPath::VisBufferResolve)。
		* 既定マテリアル=共有の既定リゾルブ / 生成マテリアル=cook 済み resolve PS。
		* 無効 = このマテリアルは VisBuffer 経路に乗れない(旧 cook 等 → レガシー描画)。
		*/
		rhi::PipelineHandle resolvePipeline{};
		/**
		* シャドウ depth の PSO(MaterialVertexPath::ShadowDepth)。**Masked または WPO のみ有効**で、
		* ShadowDepth リストの packet にこれを載せる(パス側の共通 depth PSO を per-draw で上書き)。
		* Masked = マスク discard 入り PS、WPO = 生成 VS(Opaque+WPO は PS 無しの depth-only)。
		* 無効 = 不透明扱い(従来どおり「洗い済み」packet でパス側 set-once の共通 PSO)。
		*/
		rhi::PipelineHandle shadowPipeline{};
		/** shadowPipeline の鏡映(det<0)インスタンス版(片面は巻き順が逆になるので別 PSO)。両面なら shadowPipeline と同じでよい。 */
		rhi::PipelineHandle shadowMirroredPipeline{};
		/**
		* ポイントライト距離マップの PSO(MaterialVertexPath::ShadowDistance)。Masked / WPO のみ有効。
		* 無効な距離 packet は共通 PSO で不透明縮退(ExecuteShadowPackets の復帰規約)。
		*/
		rhi::PipelineHandle shadowDistancePipeline{};
		/** shadowDistancePipeline の鏡映インスタンス版。 */
		rhi::PipelineHandle shadowDistanceMirroredPipeline{};
		/**
		* VisBuffer マスクラスタの PSO(MaterialVertexPath::VisBufferMask = エンジン MS + cook 産
		* マスク評価 PS のメッシュ PSO)。**Masked のみ有効**。無効かつ masked=true は
		* メッシュレット経路に乗せない(旧 cook → レガシー描画。マスク無視の穴あき欠落を防ぐ)。
		*/
		rhi::PipelineHandle visBufferMaskPipeline{};
		/**
		* メッシュレット影の Masked の PSO(MaterialVertexPath::MeshletShadowMask = エンジン MS + visBufferMaskPipeline と
		* 同じ cook 産マスク評価 PS。Docs/Design/MeshletShadowMasked.md)。**Masked のみ有効**。無効かつメッシュレット経路の
		* Masked スロットは、影だけそのサブメッシュを従来経路の packet で描く(GPU のバケット毎 dispatch にも乗らない)。
		*/
		rhi::PipelineHandle meshletShadowMaskPipeline{};
		/**
		* エフェクトの粒の PSO(MaterialVertexPath::ParticleSprite)。Translucent/Additive で粒用 PS を持つときだけ有効。
		* 無効 = 粒はこのマテリアルで描けない(エフェクトが組み込みスプライトへ倒す)。
		*/
		rhi::PipelineHandle particlePipeline{};
		/** エフェクトの粒のメッシュの PSO(MaterialVertexPath::ParticleMesh)。particlePipeline と同じ条件で有効。 */
		rhi::PipelineHandle particleMeshPipeline{};
		/** エフェクトの粒の帯の PSO(MaterialVertexPath::ParticleRibbon)。particlePipeline と同じ条件で有効。 */
		rhi::PipelineHandle particleRibbonPipeline{};
		/**
		* Masked マテリアルか(product の blendMode)。メッシュレット/VisBuffer 経路の除外判定
		* (MeshletPathSupported)と ShadowDistance リスト提出の判定に使う。PSO の有無と独立
		* (PSO 生成失敗時も Masked はメッシュレット経路に乗せない=マスク無視の穴あき欠落を防ぐ)。
		*/
		bool masked{ false };
		/**
		* 両面マテリアルか(product flags bit0。Foliage.md M1)。raster 系 PSO(pipeline/mirroredPipeline/
		* visBufferMaskPipeline)は cull None で作られ、VisBuffer 経路は両面バケット(MeshletScene::
		* TwoSided フラグ)の別 dispatch(cull None)が描く。リゾルブ/PS は裏面で法線を視線側へ反転する。
		*/
		bool twoSided{ false };
		/**
		* WPO(頂点ステージ = 生成 VS)を持つマテリアルか(product の vertexShaderChunk の有無)。
		* true のとき pipeline / shadowPipeline / shadowDistancePipeline は生成 VS 入りで作られており、
		* ShadowDepth/ShadowDistance リストへ per-draw PSO を載せる(Opaque でも共通 PSO では
		* オフセットが乗らないため)。VisBuffer 経路はリゾルブが頂点位置を offset 無しで復元してしまう
		* ため、MeshletPathSupported がレガシー経路へ落とす。
		*/
		bool usesVertexStage{ false };
		/**
		* 半透明(Translucent/Additive)マテリアルか(product の blendMode)。true のサブメッシュは
		* GBuffer/ShadowDepth へ提出せず、Translucent リストへ forwardPipeline で提出する
		* (TranslucencyPass.md §5)。Additive との区別は持たない: premultiplied 統一で PSO 差が無く
		* (PS 出力の alpha 差のみ)、Renderer はモードを知る必要がない。
		* 半透明マテリアルは pipeline(G-Buffer PSO)が**無効のまま** = MeshletPathSupported が
		* false へ倒れ、混在インスタンスは v0 では全体 legacy 提出になる(設計どおり)。
		*/
		bool translucent{ false };
		/**
		* 半透明を DOF / モーションブラーの後に合成する(product flags bit3。分離半透明。TranslucencyPass.md §10)。
		* true のサブメッシュは TranslucentAfterDof リストへ提出し、forwardPipeline / forwardMirroredPipeline / particle*Pipeline は
		* 別の層へ描くブレンド(alpha = 透過率を蓄積)で作られている。packet の b1 は unjittered の per-view 定数(TAA の後で合成するため)。
		*/
		bool translucentAfterDof{ false };
		/**
		* 水面(SingleLayerWater)か。true のサブメッシュは Water リストへ forwardPipeline
		* (MaterialVertexPath::WaterForward = 深度書き + velocity MRT)で提出し、GBuffer/ShadowDepth/
		* Translucent へは載せない。push 定数の gPrevVertexBufferIndex に overridePrevVertexSrv を載せる。
		*/
		bool water{ false };
		/**
		* water の VS が頂点を変位させるか(川の FBM 波 = Passes.RiverForward の VsRiverWater。RiverFeature が立てる)。
		* 影の受光面の印(DrawListTags::ShadowReceiver)をこの変位と同じ VS で描く(ShadowReceiverPacketKind::WaterDisplaced)。
		*/
		bool waterVertexDisplacement{ false };
		/**
		* 影の受光面の印の PSO(MaterialVertexPath::ShadowReceiverMark = cook 産の WPO の VS + 印の PS)。WPO を持つ半透明・水だけ有効。
		* 有効なら ShadowReceiver リストの packet にこれを載せる(印も変位後の面になる)。無効 = 共有の印 PSO(sortKey の経路)。
		*/
		rhi::PipelineHandle shadowReceiverMarkPipeline{};
		/**
		* デカール(Blend Mode = Decal。Docs/Design/Decal.md)か。true のマテリアルはメッシュの経路を持たない(pipeline 無効)。
		* DecalComponent の結線が decalOutsidePipeline / decalInsidePipeline と paramOffset を使う。
		*/
		bool decal{ false };
		/** デカールの PSO(カメラが箱の外 = MaterialVertexPath::DecalOutside / 中 = DecalInside)。decal のときだけ有効。 */
		rhi::PipelineHandle decalOutsidePipeline{};
		rhi::PipelineHandle decalInsidePipeline{};
		/**
		* 半透明 forward の PSO(MaterialVertexPath::TranslucentForward。premultiplied +
		* depth read-only GreaterEqual)。translucent のときのみ有効。water のときは WaterForward の PSO。
		*/
		rhi::PipelineHandle forwardPipeline{};
		/** 鏡映インスタンス用の半透明 forward PSO(winding 反転。mirroredPipeline と同じ規約)。 */
		rhi::PipelineHandle forwardMirroredPipeline{};
		uint32_t paramOffset{ 0 };
		/**
		* paramOffset のブロックが既定マテリアルレイアウト(DefaultMaterialParams=GpuMaterial 32B)か。
		* true ならレイのヒットシェーディング(パストレーサ)が粗さ・金属度も読み、RT のベースカラーは GpuMaterial の
		* baseColor(+0)× albedoTexture(+24)になる(rtBaseColor を設定しなくてよい)。
		*/
		bool rtDefaultMaterialLayout{ false };
		/**
		* 肌(拡散の分離が要るマテリアル)か、と、そのプロファイルの枠番号(シーンの表。0 = 既定)。
		* パストレーサが肌のヒットで体積内のランダムウォークを行う(SubsurfaceScattering.md §8.10)。
		*/
		bool rtSubsurface{ false };
		uint8_t rtSubsurfaceProfileSlot{ 0 };
		/**
		* レイトレースで読む値の所在(ブロック内オフセット。ResMaterial::RtSource から MaterialBindingCache が写す。
		* Docs/Design/RayTracing.md §2.1)。生成マテリアルの式はレイでは実行できないので、cook が形を解析した所在から
		* 実行時にブロックを読む(値の写しではないのでインスタンス・Dynamic Material Instance・既定テクスチャの差し替えが効く)。
		* invalid のベースカラー = 灰、invalid のマスク = 不透明。
		*/
		MaterialRtSourceBinding rtBaseColor{};
		MaterialRtSourceBinding rtOpacity{};
		MaterialRtSourceBinding rtClipValue{}; // マスクのしきい値(動的係数 = well-known パラメータ)
		/**
		* レイトレのヒット面を UV 空間に焼く CS の PSO(MaterialVertexPath::SurfaceBake。Docs/Design/RtSurfaceBake.md)。
		* 無効 = 焼かない(旧 cooked・既定マテリアル)。RtSurfaceBakeCache が paramOffset のブロックで焼く。
		*/
		rhi::PipelineHandle rtSurfaceBakePipeline{};
		/** グラフが読む画素の文脈(kMaterialSurfaceRead* の組)。Time を読むなら焼き直しの周期の対象。 */
		uint8_t rtSurfaceContextReads{ 0 };
		/**
		* マテリアル PS のコスト目安(cook 済み G-Buffer PS の DXIL dword 数。0 = エンジン組み込み/既定
		* マテリアル = 生成 PS なし)。ShaderComplexity デバッグビューの熱図の材料で、描画には使わない。
		* 命令数ではなくバイト長なので**相対比較用の近似**(逆アセンブルを避けるための割り切り)。
		*/
		uint32_t shaderCostDwords{ 0 };

		/**
		* テクスチャストリーミングの要求先: このマテリアルが使うテクスチャの bindless SRV index(ストリーミング対象外も
		* 含む。TextureStreamer が対象外を無視する)。見積もり(TextureStreamer::AccumulateView)がインスタンスの距離から
		* ここへ要求を出す。先頭 kMaxStreamingTextures 個まで(超えた分は要求されない = mip tail のまま)。
		*/
		static constexpr uint32_t kMaxStreamingTextures{ 8 };
		uint32_t streamingTextureSrvs[kMaxStreamingTextures]{};
		/**
		* streamingTextureSrvs と同じ並び: そのテクスチャを読む UV の出どころ(MaterialProductTexture::uvSetMask。1 = UV0 だけ・
		* 2 = UV1 だけ・それ以外 = 両方 / 不明)。見積もりがメッシュの UV0 / UV1 のどちらの密度を使うかを決める。
		*/
		uint8_t streamingTextureUvMasks[kMaxStreamingTextures]{};
		uint8_t streamingTextureCount{ 0 };
		/**
		* streamingTextureSrvs と同じ並び: そのテクスチャを読む UV の倍率(タイリング)の逆数(MaterialProductTexture::uvScale ×
		* パラメータの値、の逆数。1 = 倍率なし / 不明)。見積もりは「メッシュの UV 1 単位が画面上で何ピクセルか」にこれを掛けて
		* 「テクスチャ 1 枚が画面上で何ピクセルか」にする(4 倍のタイリング = 0.25 = 2 段粗い mip で足りる)。
		*/
		float streamingTextureInvUvScales[kMaxStreamingTextures]{ 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };

		/**
		* 同値比較。結線層(binder)の per-entity 再導出が前回と同じ結果を出したかの判定に使う
		* (MeshFeature::SetMesh の空回り防止)。全メンバが trivially comparable なので既定実装でよい。
		*/
		[[nodiscard]] bool operator==(const MeshMaterialBinding&) const noexcept = default;
	};

	/** MeshFeature が保持する 1 インスタンス(POD レコード。GPUScene 化の際はこのままバッファレコードへ寄せる)。 */
	struct MeshInstance final
	{
		const StaticMeshRenderResource* mesh{ nullptr };   // 非所有(ResourceManager 側の資産が所有)
		std::vector<MeshMaterialBinding> slotMaterials{};  // materialSlot → {PSO, パラメータオフセット}
		Matrix44f transform{ Matrix44f::Identity };
		Matrix44f prevTransform{ Matrix44f::Identity };    // 前フレームの transform(TAA velocity 用。EndFrame で追従)
		bool prevValid{ false };                           // 初回 acquire 直後は prev 無し(velocity 0 扱い)
		// transform が前回の EndFrame から変わり、prevTransform の追従待ちの列(MeshFeature::_prevPending)に入っている
		// (列の重複除去用。EndFrame が追従させて下ろす)。
		bool prevPending{ false };
		// ピッキング/選択はインスタンス単位の永続データ(メッシュレット/GPUScene 化でもレコードごと移行できる)。
		uint32_t pickingId{ 0 };                           // GPU ピッキング ID(0 = ピック対象外。binder が採番)
		// Per-Instance Random の種(マテリアルの Per-Instance Random ノード。MaterialObjectContext.md O3)。ラスタは push 定数、
		// VisBuffer はインスタンス記録の列 0 の w で運ぶ(インスタンスごとの記録は増やさない)。既定はハンドルから導く。
		uint32_t randomSeed{ 0 };
		bool selected{ false };                            // 選択中(アウトラインのマスク描画対象)
		/** 半透明ソート深度の上書き(< 0 = 自動 = bounds 中心の視線深度)。カメラを内包する巨大メッシュ
		* (海の水平線スカート等)は中心深度が小さく「最も手前」に化けるので、+∞ を渡して最初に描かせる。 */
		float translucentSortDepthOverride{ -1.0f };

		// --- スキンメッシュ(SkinningFeature が毎フレーム SetSkinnedFrameState で供給)---
		// 0 = 非スキン(mesh の VB を使う)。非 0 ならメッシュレット経路の vertexBufferSrv を
		// スキン済みバッファ(同一 16B パック形式)へ差し替える。SRV は ping-pong で毎フレーム変わる。
		uint32_t skinnedVertexSrv{ 0 };
		uint32_t skinnedPrevVertexSrv{ 0 };     // velocity 用(前フレームのスキン済み VB)
		float skinnedBounds[4]{};               // ローカル球 {center.xyz, radius}。swept(prev∪cur)前提
		SkinningHandle skinning{};              // 供給元のスキンインスタンス(レイトレースの BLAS と量子化窓を引く。無効 = 引かない)

		// --- 頂点バッファ差し替え(非スキン。地形ノード等の GPU 生成頂点)---
		// 0 = 差し替えなし(mesh の VB)。非 0 ならメッシュレット経路の vertexBufferSrv をこの SRV(同一 16B パック
		// 形式+32B ヘッダ)へ差し替える。skinned と違い flags(Skinned/Moved)は立てない=静的ジオメトリ扱い
		// (cone は mesh 側で無効化しておく契約)。overrideBounds はインスタンス球(ローカル)を上書きする。
		uint32_t vertexBufferOverrideSrv{ 0 };
		float overrideBounds[4]{};
		bool hasOverrideBounds{ false };
		// velocity 用(前フレームの override VB。海洋等の毎フレーム GPU 生成頂点が ping-pong で供給)。
		// 非 0 で Moved フラグが立ち、velocity MS が prev 位置をこのバッファから読む(スキンと同機構)。
		uint32_t overridePrevVertexSrv{ 0 };

		// --- 従来経路(CPU の DrawPacket)が要るインスタンスの集合(MeshFeature::_legacySet)内の位置 ---
		// kNoLegacyPos = 入っていない = メッシュレット経路だけで描ける(静的な不透明。view がメッシュレット経路を使うときは
		// CollectDrawPackets が走査しない)。分類は MeshFeature::NeedsLegacyPackets、維持は MeshFeature の API(Reclassify)。
		static constexpr uint32_t kNoLegacyPos{ 0xFFFFFFFFu };
		uint32_t legacyPos{ kNoLegacyPos };
	};

	/** MeshFeature 内の 1 インスタンスを指す安定ハンドル(index+version)。取得側(WorldRenderBinding)が保持する。 */
	using MeshHandle = dod::slot_map_key64<MeshInstance>;

	/**
	* VisBuffer(メッシュレット GPU 駆動)経路が現状正しく描けるインスタンスか:
	* meshlet データあり+全サブメッシュの slot 結線が解決済み+**既定マテリアルレイアウト(GpuMaterial 32B)**。
	* グラフ生成マテリアルはリゾルブがパラメータを誤読するため、resolve permutation(MaterialCooker)が
	* 入るまでレガシー経路に残す。MeshFeature の GBuffer 提出スキップと MeshletScene の収集は
	* **必ずこの判定を共有する**(片側だけだと消える/二重描画になる)。
	*/
	[[nodiscard]] ZNRENDERER_API bool MeshletPathSupported(const MeshInstance& instance);

	/**
	* メッシュレット**シャドウ**経路が描けるインスタンスか(= MeshletPathSupported)。Masked のスロットはスロット単位で分担する
	* (Docs/Design/MeshletShadowMasked.md §3.1): 影 PSO(meshletShadowMaskPipeline)があればバケット毎の Masked 影 MS が描き、
	* 無ければそのサブメッシュだけ従来経路の packet が描く(MeshletShadowSubMeshByLegacy)。インスタンスごとの除外はしない。
	*/
	[[nodiscard]] ZNRENDERER_API bool MeshletShadowPathSupported(const MeshInstance& instance);

	/**
	* メッシュレット影の対象インスタンスで、このサブメッシュ(マテリアルスロット)の深度の影を従来経路の packet で描くか。
	* true = Masked で影 PSO が無い(GPU は共有 MS がこのスロットを飛ばし、バケット毎 dispatch も無い = CPU が描かないと欠ける)。
	* GPU 側の対 = MeshletScene のバケットの影 PSO の有無(同じ binding から決まる。バケットの同一性に含める)。
	*/
	[[nodiscard]] ZNRENDERER_API bool MeshletShadowSubMeshByLegacy(const MeshMaterialBinding& binding);

	/**
	* メッシュ描画の FeatureProcessor(O3DE RPI 流)。mesh が参加できる draw list(GBuffer /
	* ShadowDepth / Velocity / Picking / SelectionMask)へ、view の DrawListMask に従い
	* インスタンス 1 回走査で描画候補を提出する。
	* PSO はマテリアル由来(MeshMaterialBinding が持つ。所有は MaterialShaderCache)で、feature 自身は
	* 描画技術を持たない。インスタンスは**保持型**: Acquire/SetTransform/SetMesh/Release のハンドル API で
	* 増分更新される。毎フレームの仕事は保持データからの DrawPacket 収集のみ。
	* 収集はインスタンス数に比例させない: 従来経路(CPU の packet)が要るインスタンスの集合(_legacySet)を API の更新時に
	* 分類して持ち(NeedsLegacyPackets)、view がメッシュレット経路を使う(GBuffer と影の両方をスキップし、ワイヤフレームでない)
	* ときはその集合だけを走査する(Docs/Design/RenderBinding.md §2-4)。それ以外の view(レガシー描画・ワイヤフレーム)は全件。
	* インスタンスは **render resource を参照**(geometry は所有しない)。資産とその寿命は上位(ResourceManager)が
	* 持つ。renderer は Asset(Engine 層)を知らず Resource(RenderCore/Renderer 層)だけ扱う(循環回避 +
	* 規約「app=Asset, renderer=Resource」)。
	*/
	class ZNRENDERER_API MeshFeature final : public IRenderFeature
	{
	public:
		/** RenderScene の型キー登録名(RenderScene::Get<T>/Find<T>)。 */
		static constexpr const char8_t* kFeatureName{ u8"MeshFeature" };

		explicit MeshFeature(rhi::Device& device);
		~MeshFeature() override;

		/**
		* mesh インスタンスを登録し、以後の更新/解除に使う安定ハンドルを返す。`mesh`(render resource)は
		* **非所有参照**(呼び側が寿命を保証)。`slotMaterials[materialSlot]` = マテリアル結線(PSO + パラメータ)。
		*/
		[[nodiscard]] MeshHandle AcquireMesh(
			const StaticMeshRenderResource& mesh, std::vector<MeshMaterialBinding> slotMaterials, const Matrix44f& transform);

		/** 変換だけを更新する(transform 編集の高頻度経路)。無効ハンドルは no-op。 */
		void SetTransform(MeshHandle handle, const Matrix44f& transform);

		/** 参照 mesh と slot 結線を差し替える(参照アセット/マテリアル変更)。無効ハンドルは no-op。 */
		void SetMesh(MeshHandle handle, const StaticMeshRenderResource& mesh, std::vector<MeshMaterialBinding> slotMaterials);

		/** インスタンスを外す(component 破棄/detach)。無効ハンドルは no-op(冪等)。 */
		void ReleaseMesh(MeshHandle handle);

		/** GPU ピッキング ID を設定する(0 = ピック対象外。binder が entity と対応づけて採番)。 */
		void SetPickingId(MeshHandle handle, uint32_t pickingId);

		/** 選択状態を設定する(アウトラインのマスク描画対象)。無効ハンドルは no-op。 */
		void SetSelected(MeshHandle handle, bool selected);

		/**
		* Per-Instance Random の種を設定する(binder が個体の識別子から決める。同じ個体は毎回同じ種にする)。
		* 未設定のインスタンスはハンドルから導いた種(同じ順に作れば同じ値)。無効ハンドルは no-op。
		*/
		void SetInstanceRandomSeed(MeshHandle handle, uint32_t seed);

		/** 64bit の識別子 → Per-Instance Random の種(binder が entity の識別子から作るときの共通の混ぜ方)。 */
		[[nodiscard]] static uint32_t InstanceRandomSeedFrom(uint64_t key) noexcept
		{
			// 64bit の値を 32bit へよく混ぜる(Murmur3 の最終段 fmix64)。
			key ^= key >> 33;
			key *= 0xff51afd7ed558ccdull;
			key ^= key >> 33;
			key *= 0xc4ceb9fe1a85ec53ull;
			key ^= key >> 33;
			return static_cast<uint32_t>(key);
		}

		/**
		* スキンメッシュの今フレーム状態を設定する(毎フレーム。binder の SyncSkinnedPoses 経由)。
		* curSrv/prevSrv = SkinningFeature::GetFrameState、boundsLocal = swept 球(前∪現ポーズの
		* ジョイント AABB 合成。二相オクルージョンが prev transform×現 bounds で引くため)。
		* SRV が毎フレーム変わるので内部で meshlet dirty を積む。
		*/
		void SetSkinnedFrameState(MeshHandle handle, uint32_t curSrv, uint32_t prevSrv,
			const Vector3f& boundsCenterLocal, float boundsRadiusLocal, SkinningHandle skinning = {});

		/**
		* 頂点バッファ差し替え(非スキン。GPU 生成頂点=地形ノード)。srv=0 で解除。bounds はローカル球
		* {center.xyz, radius}(null = mesh の球のまま)。SRV/球が変わったときだけ差分を積む。
		*/
		void SetVertexBufferOverride(MeshHandle handle, uint32_t srv, const float* boundsLocal);

		/**
		* velocity 用の前フレーム override VB(0 = なし)。非 0 でインスタンスは Moved(velocity 対象)になり、
		* velocity MS が prev 位置をこのバッファから読む(スキンの prev VB と同機構)。毎フレーム ping-pong で
		* 変わる想定なので、値が変わったら差分を積む。
		*/
		void SetVertexBufferOverridePrev(MeshHandle handle, uint32_t prevSrv);
		/** 半透明ソート深度の上書き(負 = 自動)。値が大きいほど先に描かれる(遠→手前)。 */
		void SetTranslucentSortDepth(MeshHandle handle, float viewDepth);

		/** 全インスタンスの選択を解除する(選択セット差し替えの起点)。SetSelectionList の一覧も空になる。 */
		void ClearSelection();

		/**
		* 選択を一覧で入れ替える(差分ではなく「今の選択」そのものを渡す。スキンメッシュの節の適用が使う)。
		* 一覧は組(送り手の種類)ごと: 同じ組の前の一覧で付けた印を外し、新しい一覧に付ける。ほかの組の印と、SetSelected で
		* 個別に付けた印には触れない。一覧の中の、もう無いハンドルは無視する(外れた / 作り直された描画物)。
		*/
		enum class SelectionGroup : uint8_t { StaticMesh, SkinnedMesh, Count };
		void SetSelectionList(SelectionGroup group, Span<const MeshHandle> handles);

		/** 選択中のインスタンスが 1 つでもあるか(アウトラインパスの実行判定)。 */
		[[nodiscard]] bool HasSelection() const noexcept { return _selectedCount > 0; }

		/**
		* **ゲーム側(結線層)の、静的メッシュの入口**(コマンド。RenderCommandList に `&MeshFeature::SetStaticMesh` などと値を積む)。
		* 資産はキー(Guid + 世代)で指し、ここが資産の表(SetMeshSystem で渡された RenderMeshSystem)から引く。積んでよいのは
		* GPU への準備が済んだ資産だけ(結線層の約束。引けないのは契約違反 = ログと assert。その描画物は作らない / 前の状態のまま)。
		*  - SetStaticMesh: その ID の描画物を、無ければ作り、あれば置き換える(資産・材質・姿勢)。pickingId / randomSeed は作る時にだけ使う。
		*  - SetStaticMeshTransform: 姿勢だけ(無い ID は何もしない)。
		*  - RemoveStaticMesh: 外す(無い ID・世代違いは何もしない)。
		*  - SetStaticMeshSelected: 選択の印(描画物ごと。無い ID は何もしない)。
		* ハンドルの入口(AcquireMesh / SetMesh / SetTransform / ReleaseMesh / SetSelected …)は、描画側の内部(ほかの Feature)と
		* テストの物で、結線層からは呼ばない(presubmit の規則 render-integration-no-feature-handle-api)。
		* ID(RenderObjectId)→ ハンドルの表はこの Feature が持つ。
		*/
		void SetStaticMesh(StaticMeshObjectId id, const RenderAssetKey& mesh, std::vector<MeshMaterialBinding> materials,
			const Matrix44f& transform, uint32_t pickingId, uint32_t randomSeed);
		void SetStaticMeshTransform(StaticMeshObjectId id, const Matrix44f& transform);
		void RemoveStaticMesh(StaticMeshObjectId id);
		void SetStaticMeshSelected(StaticMeshObjectId id, bool selected);
		/** 資産の表(非所有。RenderScene が作る時に渡す。SetStaticMesh がキーから GPU 実体を引く)。 */
		void SetMeshSystem(const RenderMeshSystem* meshSystem) noexcept { _meshSystem = meshSystem; }
		/** コマンドで作られて生きている静的メッシュの数(テスト・診断用)。 */
		[[nodiscard]] size_t StaticObjectCount() const noexcept { return _staticObjects.Count(); }

		/** 全インスタンスの読み取り走査(RayTracingScene の TLAS 収集用)。 */
		[[nodiscard]] const dod::slot_map<MeshInstance>& Instances() const noexcept { return _instances; }
		/**
		* インスタンスの集合の版(インスタンスを足す・外すたびに変わる。値はプロセス全体で一意 = 別の MeshFeature と重ならない)。
		* 同じ値の間は、Instances() の要素の集合とアドレスが変わらない(インスタンスの一覧を作って使い回す側が見る。
		* TextureStreamer の見積もり)。変形・マテリアルの差し替えでは変わらない。
		*/
		[[nodiscard]] uint64_t InstanceSetVersion() const noexcept { return _instanceSetVersion; }

		/**
		* 従来経路(CPU の DrawPacket)が要るインスタンスか(集合の分類の規則。メッシュレット経路の view での収集対象):
		*  - メッシュレット経路で描けない(MeshletPathSupported が false。meshlet 無し・結線未解決・リゾルブ PSO 無し・WPO・
		*    Masked で CVar off / マスク PSO 無し)
		*  - 選択中(SelectionMask の packet はメッシュレット経路でも CPU が出す)
		*  - 半透明 / 水面 / Masked のサブメッシュを持つ(Translucent / Water / ShadowReceiver / 距離マップ・Masked 影の packet)
		* velocity と picking はメッシュレット経路のインスタンスでは CPU が出さない(MS 再ラスタ / payload 直引き)ので条件に入らない。
		* 分類に効く変更(Acquire / SetMesh / SetSelected / ClearSelection / Release)は API 側で集合を直す。
		* r.VisBuffer.Masked は Masked のインスタンスにしか効かず、それは常に集合の中なので、切り替えで分類は変わらない。
		*/
		[[nodiscard]] static bool NeedsLegacyPackets(const MeshInstance& instance);

		/** 従来経路の packet が要るインスタンスの数(= メッシュレット経路の view での走査の対象。診断・テスト用)。 */
		[[nodiscard]] size_t LegacyPacketInstanceCount() const noexcept { return _legacySet.size(); }

		/** 直前の CollectDrawPackets が見たインスタンスの数(診断・テスト用)。 */
		[[nodiscard]] size_t LastCollectVisitedCount() const noexcept { return _lastCollectVisited; }

		/**
		* RT シーン(TLAS・シェーディング表)の中身が変わりうる変更の通し番号(RayTracingScene の据え置き。Docs/Design/RayTracing.md §1.2)。
		* 追加・解除・transform・mesh / マテリアル結線・スキンの入り切り・頂点差し替えの入り切りで進む。RT が読まないもの
		* (ピッキング ID・Per-Instance Random の種・選択・半透明のソート深度・前フレームの差し替え VB)では進まない。
		* 頂点差し替えのインスタンス(地形・海。TLAS に載らない)の transform と解除でも進まない。
		* インスタンスの書き手はすべてこのクラスの API を通る(_instances は非公開)ので、描画側の内部の書き手もここで拾われる。
		*/
		[[nodiscard]] uint64_t RayTracingChangeSerial() const noexcept { return _rayTracingSerial; }

		/**
		* 共有マテリアルパラメータバッファの所有者(MaterialSystem・非所有参照)。SRV index は **record 時に
		* 毎フレーム pull する**(index をキャッシュすると、バッファ再生成=SRV 変化で stale index を焼き込み
		* 無効 descriptor 読み → DEVICE_HUNG になる。ライトが RenderViewport から pull されるのと同じ規約)。
		*/
		void SetMaterialSystem(const MaterialSystem* materials) { _materials = materials; }

		/**
		* DrawPacket 収集の並列化に使う TaskSystem(非所有。EngineLoop が注入)。null なら逐次収集。
		* 収集はインスタンスをチャンク分割して worker で並列構築し、チャンク順(=インスタンス順)に
		* view へ連結するため、結果の並びは逐次収集と同一(決定的)。
		*/
		void SetTaskSystem(TaskSystem* taskSystem) noexcept { _taskSystem = taskSystem; }

		/**
		* view の DrawListMask が要求する各リストへ、インスタンス 1 回走査で候補を提出する:
		*  - GBuffer      : マテリアル PSO + b1 設定済み(80B push)
		*  - ShadowDepth  : PSO 無効/b1=0 の「洗い済み」packet(パス先頭で set-once)
		*  - Velocity     : 動いたインスタンスのみ(MeshVelocity.slang の 136B push)
		*  - Picking      : pickingId != 0 のみ(MeshPicking.slang の 80B push)
		*  - SelectionMask: selected のみ(SelectionOutline.slang の 80B push。複数選択=マスクの合併)
		*/
		void CollectDrawPackets(RenderView& view) override;

		/**
		* 描画フレーム末に 1 回(RenderSystem::EndRenderFrame → RenderScene::EndRenderFrame。ビュー数非依存):
		* prevTransform を現 transform へ追従させる。
		* これを呼ばないと velocity が出続ける/出ないので、呼び忘れは TAA のゴーストとして現れる。
		* 追従させるのは前回の EndFrame から transform が変わったインスタンスだけ(SetTransform が積む列。transform の
		* 書き手は AcquireMesh = prev も同じ値で始まる と SetTransform だけ)。不変条件「EndFrame の後は全インスタンスで
		* prevTransform == transform」は全件を写していたときと同じ(Docs/Design/TemporalAntiAliasing.md §2 の velocity)。
		*/
		void EndFrame();

		/** prevTransform の追従待ち(前回の EndFrame から transform が変わったインスタンス)の数(テスト・診断用)。 */
		[[nodiscard]] size_t PrevPendingCount() const noexcept { return _prevPending.size(); }

		/**
		* SetMesh / SetTransform が呼ばれた回数(同値で早期 return した呼び出しも数える。テスト・診断用)。
		* 結線層の「姿勢だけの変更では upsert(SetMesh)を呼ばない」経路(Docs/Design/ComponentBinding.md R2)の観測点。
		*/
		[[nodiscard]] uint64_t SetMeshCallCount() const noexcept { return _setMeshCalls; }
		[[nodiscard]] uint64_t SetTransformCallCount() const noexcept { return _setTransformCalls; }

		/**
		* メッシュレット GPU シーン(MeshletScene)への差分通知キュー。feature は「何が変わったか」だけを
		* 積み、解釈(永続スロット管理・レコード構築)は MeshletScene::Update が消費して行う。
		* dirty = 追加/transform/mesh/pickingId が変わったハンドル(重複あり得る=消費側が dedupe)。
		* released = 解放されたハンドル(slot_map からは消えているので TryGet 不可。scene 側の
		* handle→slot マップで解決する)。mutable なのは、描画パス(const RenderScene 経由)から
		* 消費するため(RenderScene::GetMeshletScene() と同じ理由)。
		*/
		struct MeshletDirtyQueues final
		{
			std::vector<MeshHandle> dirty{};
			std::vector<MeshHandle> released{};
		};
		[[nodiscard]] MeshletDirtyQueues& MeshletDirty() const noexcept { return _meshletDirty; }

		/** ハンドル → インスタンス(無効ハンドルは null。MeshletScene の差分適用用)。 */
		[[nodiscard]] const MeshInstance* TryGetInstance(MeshHandle handle) const noexcept
		{
			return _instances.get(handle);
		}

	private:
		void MarkMeshletDirty(MeshHandle handle) const { _meshletDirty.dirty.push_back(handle); }
		/** 分類し直して _legacySet に入れる / から外す(分類に効く値を書いた API が呼ぶ)。 */
		void Reclassify(MeshHandle handle, MeshInstance& instance);
		void RemoveFromLegacySet(MeshInstance& instance);

		rhi::Device& _device;
		TaskSystem* _taskSystem{ nullptr };          // 収集並列化の供給元(非所有。null = 逐次)
		const MaterialSystem* _materials{ nullptr }; // 共有マテリアルバッファ(非所有。SRV は毎フレーム pull)
		const RenderMeshSystem* _meshSystem{ nullptr }; // 資産の表(非所有。SetStaticMesh がキーから引く)
		dod::slot_map<MeshInstance> _instances{};    // 保持型(handle で増分更新)
		uint64_t _instanceSetVersion{ NextInstanceSetVersion() }; // InstanceSetVersion
		[[nodiscard]] static uint64_t NextInstanceSetVersion() noexcept;
		uint32_t _selectedCount{ 0 };                // 選択中インスタンス数(HasSelection の O(1) 判定)
		RenderObjectTable<StaticMeshObjectId, MeshHandle> _staticObjects{}; // RenderObjectId → ハンドル(コマンドで作った静的メッシュ)
		// SetSelectionList で印を付けた一覧(組ごと。次の一覧と入れ替える)
		std::vector<MeshHandle> _selectionLists[static_cast<size_t>(SelectionGroup::Count)]{};
		uint64_t _rayTracingSerial{ 0 };             // RT シーンの中身が変わりうる変更の通し番号(RayTracingChangeSerial)
		uint64_t _setMeshCalls{ 0 };                 // SetMesh の呼び出し回数(SetMeshCallCount。テスト・診断用)
		uint64_t _setTransformCalls{ 0 };            // SetTransform の呼び出し回数(SetTransformCallCount。テスト・診断用)
		mutable MeshletDirtyQueues _meshletDirty{};  // メッシュレット GPU シーンの差分キュー(上記 doc 参照)
		// prevTransform の追従待ち(SetTransform で transform が変わったハンドル。MeshInstance::prevPending で重複除去)。
		// 解放されたハンドルは残ってよい(EndFrame が引けないものを飛ばす。slot_map の版で再利用のスロットとも区別される)。
		std::vector<MeshHandle> _prevPending{};
		// 従来経路の packet が要るインスタンス(NeedsLegacyPackets が true のもの。生きているハンドルだけ = Release で外す)。
		// 走査の順は slot の番号順(全件走査と同じ並び)。出し入れで乱れるので、収集の直前に並べ直す(_legacySetSorted)。
		std::vector<MeshHandle> _legacySet{};
		bool _legacySetSorted{ true };
		size_t _lastCollectVisited{ 0 };            // 直前の収集が見たインスタンスの数(LastCollectVisitedCount)
	};
}
