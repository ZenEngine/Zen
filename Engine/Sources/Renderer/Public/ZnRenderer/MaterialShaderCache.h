#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace zen
{
	class ShaderLibrary;

	/**
	* マテリアル PSO の頂点経路(頂点ファクトリ次元)。同じマテリアル PS を異なる VS と組む permutation。
	* 追加時は MaterialShaderCache.cpp の VertexEntryOf に VS エントリを足すだけでよい。
	*/
	enum class MaterialVertexPath : uint8_t
	{
		Standard = 0,     // VsMeshGBufferMaterial(draw 毎 push 定数の頂点 pull)
		VisBufferResolve, // **コンピュート PSO**(VS なし)。バイトコードは VisBufferResolveComputeStage<M> の CS(cook 産/エンジン組み込み)
		// シャドウ depth(Masked 用)。VS は Standard と共用(b1 = ライト viewProj の差し替え規約)、
		// PS は MeshMaterialShadowPixelStage<M> の cook 産(マスク評価+discard のみ)。
		// ステートは共通シャドウ PSO(ShadowDepth.slang 消費側)と一致させる:
		// 標準 Z Less / カリング無し / パンケーキング / 同一 depth バイアス。
		// **既定 PSO は無い**(Opaque はパス側の共通 depth PSO で描くため。DefaultPipeline は無効を返す)。
		ShadowDepth,
		// ポイントライト距離マップ(Masked 用)。VS は Standard と共用、PS は
		// MeshMaterialShadowDistancePixelStage<M> の cook 産(マスク discard + R16F 正規化距離)。
		// ステートは共通距離 PSO(ShadowDistancePipeline)と一致。既定 PSO は無い(ShadowDepth と同じ)。
		ShadowDistance,
		// VisBuffer マスクラスタ(Masked 用)。**メッシュ PSO**: MS はエンジン共有
		// (Passes.VisBufferRaster / MsVisBufferRasterMasked)、PS は VisBufferMaskPixelStage<M> の
		// cook 産(マスク評価+discard+payload 出力)。ステートは opaque の VisBufferRaster PSO と
		// 一致(R32_UINT + D32 reverse-Z Greater・Back cull)。既定 PSO は無い。
		VisBufferMask,
		// 半透明 forward(Translucent/Additive 用。TranslucencyPass.md §3)。VS は Standard と共用、
		// PS は MeshMaterialForwardPixelStage<M> の cook 産(HDR color+alpha。premultiplied 契約 =
		// rgb は opacity 乗算済み・Additive は alpha=0)。ステート: ブレンド color = One/InvSrcAlpha・
		// alpha = Zero/One(SceneColorHdr の既存 alpha 温存)+ depth write OFF / GreaterEqual
		// (reverse-Z read-only)+ RTV は SceneColorHdr 1 枚。Additive と PSO 差は無い = path 1 本。
		// 既定 PSO = マゼンタ 50%(バイトコード欠落でも描画は止めない)。
		TranslucentForward,
		// 水面 forward(Ocean.md)。**準不透明**: 深度を書く(reverse-Z Greater)+ RT0 SceneColorHdr + RT1 velocity
		// (R16G16F。TAA motion vector)。ブレンドなし。VS は水専用(Passes.OceanForward / VsOceanWater =
		// ping-pong VB の前フレーム頂点から velocity)。PS は OceanWaterPixelStage<M> の cook 産 or 組み込み
		// PsOceanForward。消費 = WaterPass(スカイ/雲の後・半透明の前)。既定 PSO は無い(海側が組み込みへ倒す)。
		WaterForward,
		// エフェクトの粒(EffectSystem.md §3-2)。VS はエンジン共有(Passes.EffectSprite / VsEffectSprite = 表示 SoA から
		// 板を展開)、PS は EffectParticleMaterialPixelStage<M> の cook 産(粒の b0 で動く forward 段)。
		// ステートは TranslucentForward と同じ(premultiplied・depth read-only)で、板は裏返らないので cull None。
		// 既定 PSO は無い(粒用 PS が無いマテリアルはエフェクト側が組み込みスプライトへ倒す)。
		ParticleSprite,
		// エフェクトの粒のメッシュ(Mesh Renderer)。VS はエンジン共有(Passes.EffectMesh / VsEffectMesh = 表示 SoA の位置・向き・
		// 大きさでメッシュの頂点を変換)、PS は ParticleSprite と同じ cook 産(署名が同じ)。ステートは ParticleSprite と同じで cull Back。
		ParticleMesh,
		// エフェクトの粒の帯(Ribbon Renderer)。VS はエンジン共有(Passes.EffectRibbon / VsEffectRibbon)、PS は ParticleSprite と同じ。
		// ステートは ParticleSprite と同じ(cull None)。
		ParticleRibbon,
		// レイトレのヒット面を UV 空間に焼く(Docs/Design/RtSurfaceBake.md)。**コンピュート PSO**(バイトコード =
		// MaterialSurfaceBakeComputeStage<M> の CS。cook 産・全ブレンドモード)。消費 = RtSurfaceBakeCache。既定 PSO は無い
		// (焼く CS が無いマテリアルは焼かず、RT は解析の値のまま)。
		SurfaceBake,
		// デカール(Blend Mode = Decal。Docs/Design/Decal.md)。VS はエンジン共有(Passes.Decal / VsDecalBox = 箱のインスタンス描画)、
		// PS は DecalMaterialPixelStage<M> の cook 産。ターゲットは G-Buffer の 0〜2(色・法線・粗さ/金属)+ read-only 深度。
		// RT0 / RT2 はアルファブレンド(RT2 は RG だけ)、法線は PS が混ぜて全書き。既定 PSO は無い(PS の無いデカールは描かない)。
		// Outside = カメラが箱の外: 表面 + 深度テスト GreaterEqual(reverse-Z。完全に隠れた画素は early-Z で棄てる)。
		DecalOutside,
		// Inside = カメラが箱の中(表面が near でクリップされる): 裏面 + 深度テストなし。
		DecalInside,
		// メッシュレット影の Masked(Docs/Design/MeshletShadowMasked.md)。**メッシュ PSO**: MS はエンジン共有
		// (Passes.MeshletShadowRaster / MsMeshletShadowRasterMasked)、PS は VisBufferMask と同じ cook 産のマスク評価 PS
		// (payload の出力は色ターゲット無しで捨てる)。ステートは MeshletShadowPass の深度 PSO と一致
		// (標準 Z Less・depth clip off・バイアス 32 / 2.5・片面 / 両面・D32)。既定 PSO は無い。
		MeshletShadowMask,
		// 影の受光面の印(WPO を持つ半透明・水。Docs/Design/ShadowReceiverReprojectionGpuFit.md §7)。VS は cook 産の生成 VS(VsMaterial =
		// 頂点オフセット込み・出力 MeshVsOut)、PS はエンジン共有の Passes.ShadowReceiverHzb / PsReceiverMarkMaterial(UAV へ印すだけ。
		// GetOrCreateShadowReceiverMark が引く)。ステート: 色なし + シーン深度 read-only GreaterEqual + cull None。既定 PSO は無い
		// (WPO の無いマテリアルは CascadedShadowRenderer の共有の印 PSO で描く)。
		ShadowReceiverMark,
		Count,
	};

	/**
	* マテリアルシェーダ(=グラフから生成された PS)の PSO キャッシュ。
	*
	* キーは (生成ソースのハッシュ, 頂点経路)。パス=GBuffer / ステート=不透明は現状 1 通りに固定
	* (次元を足すときにキー構造体へさらに拡張する)。
	* **同じグラフ構造(=同じ生成ソース)のマテリアルは PSO を共有し、パラメータ値だけ違うものは
	* 新しい PSO を作らない**(値はソースに焼かれずパラメータバッファ側にあるため hash が一致する)。
	*
	* VS は頂点経路ごとに共有(Standard = MeshGBuffer.slang の VsMeshGBufferMaterial)。PS は cook 済み
	* マテリアル(.znasset の bulk)の DXIL を受け取る。bytecode を持たないマテリアルは DefaultPipeline
	* (PsMeshGBufferDefault = 固定 PBR)で描く。
	*
	* エントリはセッション中保持する(ホットリロードで hash が変わると新エントリが増える。
	* 旧 PSO は再利用に備えて破棄しない=エディタ用途では許容。上限管理は将来の仕事)。
	* device を ctor 注入し dtor で全 PSO 破棄(**device 破棄より前に破棄すること**)。
	*/
	class ZNRENDERER_API MaterialShaderCache final
	{
	public:
		MaterialShaderCache(rhi::Device& device, ShaderLibrary& shaders);
		~MaterialShaderCache();

		MaterialShaderCache(const MaterialShaderCache&) = delete;
		MaterialShaderCache& operator=(const MaterialShaderCache&) = delete;

		/**
		* 既定マテリアル(固定 PBR)の PSO。グラフ未割当/palette/バイトコード欠落の slot はこれで描く。
		* mirrored = 鏡映(det<0)インスタンス用の winding 反転バリアント(Back cull の経路 =
		* Standard / TranslucentForward のみ存在。他経路は base を返す)。
		*/
		[[nodiscard]] rhi::PipelineHandle DefaultPipeline(
			MaterialVertexPath path = MaterialVertexPath::Standard, bool mirrored = false) const noexcept
		{
			const rhi::PipelineHandle variant{ mirrored ? _defaultMirroredPipelines[static_cast<size_t>(path)]
				: rhi::PipelineHandle{} };
			return variant.IsValid() ? variant : _defaultPipelines[static_cast<size_t>(path)];
		}

		/**
		* (生成ソースハッシュ, 頂点経路, 鏡映)に対応する PSO を返す(未作成なら psBytecode から作成してキャッシュ)。
		* psBytecode が空、または PSO 生成に失敗した場合は DefaultPipeline を返す(描画は止めない)。
		*
		* vsBytecode は WPO マテリアルの生成 VS(cook 産)。空 = 経路の共有 VS(従来)。非空なら共有 VS の
		* 代わりに使う(VS の有無は生成ソースの関数 = sourceHash に織り込み済みなのでキーは増えない)。
		* **例外**: ShadowDepth は「vsBytecode 非空 + psBytecode 空」を depth-only PSO として許す
		* (Opaque+WPO のシャドウ = マスク評価は不要だが頂点オフセットは必要)。
		* mirrored は winding 反転バリアント(呼び出し側は Back cull の経路でのみ要求すること。
		* **DXIL は PSO 化後に evict されるため、必要なバリアントは binding 構築時に同時作成する**)。
		* separateLayer = 半透明 forward / 粒の経路で、SceneColorHdr ではなく分離半透明の層へ描くブレンド(alpha = 透過率の蓄積。
		* TranslucencyPass.md §10)。他の経路では無視される。
		*/
		[[nodiscard]] rhi::PipelineHandle GetOrCreate(std::string_view sourceHash, Span<const std::byte> psBytecode,
			MaterialVertexPath path = MaterialVertexPath::Standard,
			Span<const std::byte> vsBytecode = Span<const std::byte>{},
			bool mirrored = false,
			bool twoSided = false,
			bool separateLayer = false);

		/**
		* 影の受光面の印の PSO(MaterialVertexPath::ShadowReceiverMark)。WPO を持つ半透明・水のマテリアルの生成 VS(vsBytecode)と
		* エンジン共有の印の PS を組む。vsBytecode が空(WPO 無し)なら無効を返す(共有の印 PSO で描く)。キャッシュは GetOrCreate と同じ。
		*/
		[[nodiscard]] rhi::PipelineHandle GetOrCreateShadowReceiverMark(std::string_view sourceHash, Span<const std::byte> vsBytecode);

		//------------------------------------------------------------------
		// PSO の生成を同期点の外へ出す(Docs/Design/RenderThread_WorldPartition_FastGeo_Review.md §7-6 の段 3a)。
		// 結線層は同期点の中で「このマテリアルが使う PSO は揃っているか」を確かめ(Begin / EndDeferredCreation の間に
		// GetOrCreate を呼ぶ)、無い物は生成の要求だけを積む。作るのは描画フレームの頭(ProcessDeferredCreations)。
		//------------------------------------------------------------------

		/**
		* 以後の GetOrCreate / GetOrCreateShadowReceiverMark は、キャッシュに無い PSO を**作らない**: 生成の要求を積んで
		* (シェーダのバイト列は写しを持つ = 呼び手は直後にバイト列を捨ててよい。同じ PSO の要求は 1 回だけ)無効なハンドルを返す。
		* キャッシュにある物・既定へ倒す物は今までどおり返す。EndDeferredCreation までの間だけ有効。
		*/
		void BeginDeferredCreation() noexcept;
		/** Begin からの間に「まだ無い(要求中)」だった PSO の数を返して、普通の動作へ戻す。0 = 全部揃っている。 */
		[[nodiscard]] uint32_t EndDeferredCreation() noexcept;
		/** 積まれた要求を先頭から作る(描画フレームの頭)。maxCount = 1 回に作る数の上限(0 = 無制限)。作れなかった物は覚えて頼み直さない。 */
		void ProcessDeferredCreations(uint32_t maxCount);
		/** r.AssetPrep.MaxPipelinesPerFrame を上限にして ProcessDeferredCreations を呼ぶ(RenderSystem::BeginRenderFrame が呼ぶ)。 */
		void BeginFrame();
		/** まだ作っていない要求の数(撮影・ロード画面が「揃った」を判定するのに使う)。 */
		[[nodiscard]] size_t PendingDeferredCreationCount() const noexcept { return _deferredQueue.size(); }
		/** ProcessDeferredCreations が要求を 1 つでも片付けるたびに進む番号(待っている側が「何か進んだ」を知る)。 */
		[[nodiscard]] uint64_t DeferredCreationSerial() const noexcept { return _deferredSerial; }

		/**
		* GetOrCreate / GetOrCreateShadowReceiverMark に使った時間の累計(秒)と、新しく作った PSO の数の累計。
		* 計測用(同期点の内訳 = stats.SyncPoint が、前後の差を取る)。キャッシュに当たった呼び出しの時間も含む(小さい)。
		*/
		[[nodiscard]] double LookupSeconds() const noexcept { return _lookupSeconds; }
		[[nodiscard]] uint64_t CreatedPipelineCount() const noexcept { return _createdPipelines; }

	private:
		double _lookupSeconds{ 0.0 };     // LookupSeconds
		uint64_t _createdPipelines{ 0 };  // CreatedPipelineCount

		/** PSO キー(ソースハッシュ × 頂点経路 × 鏡映 winding)。 */
		struct PipelineKey final
		{
			std::string sourceHash{};
			MaterialVertexPath vertexPath{ MaterialVertexPath::Standard };
			bool mirrored{ false };
			bool twoSided{ false }; // cull None バリアント(Standard / VisBufferMask。Foliage.md M1)
			bool separateLayer{ false }; // 分離半透明の層へ描くブレンド(TranslucentForward / Particle*。TranslucencyPass.md §10)

			[[nodiscard]] bool operator==(const PipelineKey&) const = default;
		};
		struct PipelineKeyHash final
		{
			[[nodiscard]] size_t operator()(const PipelineKey& key) const noexcept
			{
				return std::hash<std::string>{}(key.sourceHash)
					^ (static_cast<size_t>(key.vertexPath) * 0x9E3779B97F4A7C15ull)
					^ (key.mirrored ? 0x517CC1B727220A95ull : 0ull)
					^ (key.twoSided ? 0x2545F4914F6CDD1Dull : 0ull)
					^ (key.separateLayer ? 0x6A09E667F3BCC909ull : 0ull);
			}
		};

		[[nodiscard]] rhi::PipelineHandle CreateGBufferPipeline(
			MaterialVertexPath path, Span<const std::byte> psBytecode, const char8_t* debugName,
			Span<const std::byte> vsBytecode = Span<const std::byte>{}, bool mirrored = false,
			bool twoSided = false, bool separateLayer = false) const;

		rhi::Device& _device;
		ShaderLibrary& _shaders;
		rhi::PipelineHandle _defaultPipelines[static_cast<size_t>(MaterialVertexPath::Count)]{};
		// 鏡映(winding 反転)バリアントの既定 PSO。Back cull の経路(Standard/TranslucentForward)
		// のみ有効、他は無効のまま(DefaultPipeline が base へフォールバック)。
		rhi::PipelineHandle _defaultMirroredPipelines[static_cast<size_t>(MaterialVertexPath::Count)]{};
		std::unordered_map<PipelineKey, rhi::PipelineHandle, PipelineKeyHash> _pipelines{};

		/** 生成の要求 1 件(シェーダのバイト列は写し)。 */
		struct DeferredCreation final
		{
			PipelineKey key{};
			bool receiverMark{ false };      // GetOrCreateShadowReceiverMark の PSO(PS はエンジン共有)
			std::vector<std::byte> ps{};
			std::vector<std::byte> vs{};
		};
		/** キーの PSO を作ってキャッシュへ入れる(GetOrCreate の生成部分。失敗は無効を返し、キャッシュしない)。 */
		[[nodiscard]] rhi::PipelineHandle CreateAndCache(const PipelineKey& key, Span<const std::byte> psBytecode, Span<const std::byte> vsBytecode);
		[[nodiscard]] rhi::PipelineHandle CreateAndCacheReceiverMark(const PipelineKey& key, Span<const std::byte> vsBytecode);
		/** 要求を積む(同じキーは 1 回だけ)。 */
		void QueueDeferredCreation(const PipelineKey& key, bool receiverMark, Span<const std::byte> psBytecode, Span<const std::byte> vsBytecode);

		bool _deferCreation{ false };
		uint32_t _deferredMisses{ 0 };
		uint64_t _deferredSerial{ 0 };
		std::vector<DeferredCreation> _deferredQueue{};                            // 到着順
		std::unordered_set<PipelineKey, PipelineKeyHash> _deferredQueued{};        // 待ち行列にあるキー(重複の要求を積まない)
		std::unordered_set<PipelineKey, PipelineKeyHash> _deferredFailed{};        // 作れなかったキー(頼み直さない)
		bool _warnedStaleResolve{ false }; // 古い cook(リゾルブがピクセルシェーダ)の警告は 1 回だけ
	};
}
