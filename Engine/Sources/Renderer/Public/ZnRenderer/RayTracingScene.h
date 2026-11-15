#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/RtSurfaceBakeCache.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <atomic>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace zen
{
	class MeshFeature;
	struct MeshInstance;
	class SkinningFeature;
	class RenderGraph;
	class RenderMeshSystem;
	class StaticMeshRenderResource;
	template<typename TRecord> class TGpuUploadArray;

	/**
	* シーンのレイトレース表現(TLAS + ヒットシェーディングテーブル)。RenderScene が所有する。
	*
	* - BLAS は **RenderMeshSystem(RenderSystem 配下・全シーン共有)が所有**する(BLAS の寿命は
	*   メッシュ GPU 実体と一体のため)。ここは per-scene の収集で必要な BLAS を引き、未生成なら
	*   生成してビルドパスを積むだけ。参照が消えたエントリの回収は system 側の tick sweep
	*   (RenderMeshSystem::BeginBlasUpdate)。
	* - TLAS は**需要のあるフレームだけ**作る。需要 = 読み手(RT 反射・パストレーサ・GI プローブのベイク / 動的更新・DebugView の
	*   RT 表示)のどれかがそのフレームに読むこと(消費者ゲート。RayTracingNode が判定して Update か SkipFrame を呼ぶ。
	*   Docs/Design/RayTracing.md §1.1)。
	* - 需要のあるフレームでも、前の Update から RT シーンの中身が変わりうる変化が無ければ収集も TLAS のビルドもせず、前の TLAS と
	*   シェーディング表をそのまま使う(据え置き。r.RayTracing.Retain。§1.2)。変化があれば全インスタンスで作り直す。変化 =
	*   MeshFeature::RayTracingChangeSerial / RenderMeshSystem::InvalidateSerial の前進、使う BLAS の作り直し・回収、根ブロックの公開、
	*   詰め直しの用意ができた BLAS、面の焼きの結果の変化。スキンの載るシーン(毎フレーム refit)と BLAS を作れないメッシュのある
	*   シーンは据え置かない。
	* - ヒットシェーディングテーブル: TLAS の InstanceID = そのインスタンスの先頭エントリ index、
	*   シェーダは InstanceID + GeometryIndex で 1 エントリ(64B)を引く。エントリは頂点/インデックス
	*   バッファの bindless SRV と、ベースカラー・マスク・しきい値の所在(パラメータブロック内オフセット)。
	* - アルファテスト: BLAS のジオメトリは非不透明で作り、マスクのサブメッシュを含まないインスタンスに
	*   TLAS の ForceOpaque を付ける。マスクを含むインスタンスの三角形は候補としてシェーダへ返り、
	*   ZnShaders.Scene.RayTracing がマスクの所在から読んだ値で採否を決める(生成マテリアルのマスク式は
	*   レイでは実行できないので、cook が形を解析した所在を使う)。
	*   テーブル本体は Upload の常駐バッファ(TGpuUploadArray。作り直したフレームだけ書き、据え置くフレームは Touch で使い続ける。
	*   r.RayTracing.Retain 0 では従来どおりフレームトランジェントへ毎フレーム書く)。
	*
	* デバイスがレイトレース非対応・メッシュ 0・需要の無いフレームは IsReady()=false(消費側はスキップ = 既存の縮退)。
	*/
	class ZNRENDERER_API RayTracingScene final
	{
	public:
		/** RenderScene の型キー登録名(RenderScene::Get<T>/Find<T>)。 */
		static constexpr const char8_t* kFeatureName{ u8"RayTracingScene" };

		/**
		* ヒットシェーディングテーブルの 1 エントリ(GPU 80B)。ZnShaders/Scene/RayTracing.slang の RtShadeEntry と一致させること。
		* *Ref はマテリアルのパラメータブロック(materialParamOffset)からのバイトオフセット(kNoRef = 無し)で、
		* RT は実行時にブロックを読む(Docs/Design/RayTracing.md §2.1)。
		*/
		struct ShadeEntry final
		{
			uint32_t vertexBufferSrv{ 0xFFFFFFFFu };
			uint32_t vertexOffsetBytes{ 0 }; // baseVertex 込み(index 値からの頂点ストライド基準)
			uint32_t indexBufferSrv{ 0xFFFFFFFFu };
			uint32_t indexOffsetBytes{ 0 };  // firstIndex 込み
			uint32_t indexIs16bit{ 0 };
			uint32_t materialParamOffset{ 0 }; // 共有マテリアルパラメータバッファ内のブロック先頭(bytes。MeshMaterialBinding.paramOffset)
			uint32_t materialFlags{ 0 };       // kShadeFlag* の組
			uint32_t clipValueRef{ kNoRef };   // マスクのしきい値(float)
			uint32_t opacityTextureRef{ kNoRef };
			uint32_t opacityFactorRef{ kNoRef };
			float opacityConstant{ 1.0f };
			uint32_t baseColorTextureRef{ kNoRef };
			uint32_t baseColorFactorRef{ kNoRef };
			float baseColorConstant[3]{ 1.0f, 1.0f, 1.0f };
			// マテリアルのヒット面を焼いたテクスチャ(RtSurfaceBake.md §3.6。kShadeFlagBaked のときだけ有効)。
			uint32_t bakedBaseSrv{ 0xFFFFFFFFu };       // A: リニアのベースカラー + 不透明度
			uint32_t bakedEmissiveSrv{ 0xFFFFFFFFu };   // B: 発光
			uint32_t bakedRoughMetalSrv{ 0xFFFFFFFFu }; // C: 粗さ・金属・AO
			uint32_t bakedReserved{ 0 };
		};
		static_assert(sizeof(ShadeEntry) == 80);

		static constexpr uint32_t kNoRef{ 0xFFFFFFFFu };
		/** materialFlags bit0: ブロックが既定マテリアルレイアウト(GpuMaterial 32B)。パストレーサが粗さ・金属度も読む。 */
		static constexpr uint32_t kShadeFlagDefaultLayout{ 1u << 0 };
		/**
		* materialFlags bit1: Masked でマスクの所在が分かっている。レイの候補をマスクの値 >= しきい値でテストする
		* (このサブメッシュを含むインスタンスは TLAS で ForceOpaque を付けない)。
		*/
		static constexpr uint32_t kShadeFlagAlphaTested{ 1u << 1 };
		/** materialFlags bit2: ベースカラーの所在が分かっている(無ければ RT は灰)。 */
		static constexpr uint32_t kShadeFlagBaseColorValid{ 1u << 2 };
		/** materialFlags bit3: ベースカラーの動的係数は rgb(無ければスカラを rgb へブロードキャスト)。 */
		static constexpr uint32_t kShadeFlagBaseColorFactorRgb{ 1u << 3 };
		/** materialFlags bit4 / bit5: マスク / ベースカラーのテクスチャを UV1 で読む(無ければ UV0)。 */
		static constexpr uint32_t kShadeFlagOpacityUv1{ 1u << 4 };
		static constexpr uint32_t kShadeFlagBaseColorUv1{ 1u << 5 };
		/** materialFlags bit8..9: マスクのテクスチャの成分(0..3)。 */
		static constexpr uint32_t kShadeOpacityChannelShift{ 8 };
		/**
		* materialFlags bit7: 両面マテリアル(MeshMaterialBinding::twoSided。布・葉など薄い 1 枚の面)。レイが裏面(巻き順)に当たっても
		* 「ジオメトリの内側」ではなく表として照明する(ラスタの cull None と同じ定義)。GI プローブの validity 減点・位置補正の対象外。
		*/
		static constexpr uint32_t kShadeFlagTwoSided{ 1u << 7 };
		/** materialFlags bit6: 肌(サブサーフェス)。パストレーサが体積内のランダムウォークを行う。 */
		static constexpr uint32_t kShadeFlagSubsurface{ 1u << 6 };
		/**
		* materialFlags bit10: マテリアルのヒット面を焼いたテクスチャがある(bakedBaseSrv 他)。RT はベースカラー・発光・粗さ・金属・
		* マスクを所在の解析ではなくこれから読む(RtSurfaceBake.md §3.6)。bit11: 焼いた面を UV1 で引く(グラフが UV1 だけを読む)。
		*/
		static constexpr uint32_t kShadeFlagBaked{ 1u << 10 };
		static constexpr uint32_t kShadeFlagBakedUv1{ 1u << 11 };
		/**
		* materialFlags bit12: 半透明(Translucent/Additive)。レイは素通りする(候補を確定しない)。ラスタでも半透明は影を落とさず
		* G-Buffer に載らないので、それと揃える(窓・ショーケースのガラスが GI と RT 反射の光を遮らない)。
		*/
		static constexpr uint32_t kShadeFlagTranslucent{ 1u << 12 };
		/**
		* materialFlags bit13: マスクにヒット点の頂点カラーの a を掛ける / bit14: ベースカラーに頂点カラーの rgb を掛ける(所在の解析が
		* 頂点カラーを乗算の項として見つけたとき。glTF の取り込みの COLOR_0)。焼いた面は頂点カラー = 1 で焼くので、bit13 のマスクは焼いた A.a
		* ではなく所在の式で判定し、bit14 は焼いたベースカラーにも掛ける(乗算の項なので焼いた値 × 頂点カラー = 式の値)。
		*/
		static constexpr uint32_t kShadeFlagOpacityVertexColor{ 1u << 13 };
		static constexpr uint32_t kShadeFlagBaseColorVertexColor{ 1u << 14 };
		/** materialFlags bit16..23: 肌のプロファイルの枠番号(シーンの表。bit6 が立っているときだけ意味を持つ)。 */
		static constexpr uint32_t kShadeSubsurfaceSlotShift{ 16 };

		/** 直近の Update の収集結果(統計/テスト用)。 */
		struct Stats final
		{
			uint32_t instanceCount{ 0 };
			/** マスクのサブメッシュを含む(= TLAS で ForceOpaque を付けなかった)インスタンス数。 */
			uint32_t alphaTestedInstanceCount{ 0 };
			uint32_t shadeEntryCount{ 0 };
			uint32_t blasBuildCount{ 0 };  // このフレームに記録した BLAS のビルド数(新規・作り直し)
			uint32_t blasUpdateCount{ 0 }; // このフレームに記録した BLAS の refit 数(スキンメッシュ)
			uint32_t blasCompactCount{ 0 }; // このフレームに記録した BLAS の詰め直し数(静的メッシュ。ビルドの数フレーム後に 1 回)
			/** 焼く対象なのにまだ焼けていない面を指したシェーディングエントリ数(このフレームは解析の値で描く)。 */
			uint32_t unbakedSurfaceCount{ 0 };
			/**
			* 焼いた結果がブロックの今の版より古いまま残ったマテリアル数(このフレームは古い焼きで描く。上限で焼き直しを次へ回した・
			* 書き換えがまだ GPU へ写っていない。RtSurfaceBakeCache::Stats::staleLastFrame)。単位はマテリアル(エントリではない)。
			*/
			uint32_t staleSurfaceCount{ 0 };
			/**
			* このフレームは収集も TLAS のビルドもせず、前の Update の TLAS とシェーディング表をそのまま使った(据え置き。§1.2)。
			* そのとき instanceCount 等は前の Update の値、BLAS の数は 0。
			*/
			bool retained{ false };
		};

		/**
		* 1 フレームの RT の需要(消費者ゲート。Docs/Design/RayTracing.md §1.1)。Any() が偽のフレームは TLAS を作らない
		* (SkipFrame。IsReady = false → 各消費者は既存の縮退 = SSR / 非 RT / 「RT シーン未構築」の表示へ落ちる)。
		*/
		struct Demand final
		{
			bool gateDisabled{ false }; // r.RayTracing.ConsumerGate 0(従来どおり毎フレーム作る。A/B と戻し用)
			bool reflections{ false };  // r.Reflections.Mode 3(RT 反射)
			bool pathTracer{ false };   // この scene を描く view のどれかがパストレーサを使う(RenderViewSettings::pathTracing)
			bool giVolume{ false };     // GI プローブ: 静的ベイクの進行中・このフレームの要求・動的更新(開始待ちを含む)
			bool viewLatch{ false };    // 前のフレームに view の消費者(DebugView の RT 表示)が需要を出した

			[[nodiscard]] bool Any() const noexcept { return gateDisabled || reflections || pathTracer || giVolume || viewLatch; }
			[[nodiscard]] bool operator==(const Demand&) const noexcept = default;
		};

		/** 焼きの追いつきを待つ上限(フレーム。SurfaceBakeSettled)。焼けないマテリアルで静的ベイクが止まり続けないため。 */
		static constexpr uint32_t kMaxSurfaceBakeWaitFrames{ 240 };

		/**
		* このインスタンスが TLAS に載るか(= レイが当たり得るか)。**レイトレースの対象範囲を決める側は
		* 必ずこれを使うこと**(プローブボリュームのベイク範囲など)。載らないものを範囲に含めると、
		* 見えないジオメトリのために空間が広がる(例: 海のスカートは 2000km 級の板)。
		*/
		[[nodiscard]] static bool IsTraceableInstance(const MeshInstance& instance) noexcept;

		RayTracingScene(rhi::Device& device, RenderMeshSystem& meshSystem);
		~RayTracingScene();

		RayTracingScene(const RayTracingScene&) = delete;
		RayTracingScene& operator=(const RayTracingScene&) = delete;

		/**
		* インスタンスを収集し、未ビルド BLAS のビルド + スキンの BLAS の refit + TLAS 再ビルド + テーブル更新のパスを graph へ積む。
		* 毎フレーム、G-Buffer より前(頂点アップロードと同キューなら順序で安全)に呼ぶ。
		* skinning を渡すとスキンメッシュも載せる(BLAS は SkinningFeature が持ち、スキニングのパスより後に積むこと)。
		* null ならスキンメッシュは載せない。
		* 前の Update から変化が無ければ(r.RayTracing.Retain 1)収集とビルドパスを省き、前の TLAS と表を使う(LastStats().retained)。
		* 面の焼きのパス(Record)は据え置くフレームも積む。
		*/
		void Update(RenderGraph& graph, const MeshFeature& meshes, SkinningFeature* skinning = nullptr);

		/** r.RayTracing.Retain(据え置きを使うか。既定 1)。 */
		[[nodiscard]] static bool RetainEnabled() noexcept;

		/**
		* マテリアルのヒット面の焼き(RtSurfaceBake.md)。Update がエントリのマテリアルを要求し、焼くパスを積む。
		* null = 焼かない(RT は解析の値)。RenderScene が RenderSystem の共有キャッシュを渡す。
		*/
		void SetSurfaceBake(RtSurfaceBakeCache* bake) noexcept { _surfaceBake = bake; }
		/** Time を読むマテリアルを焼く時刻(秒。描画の view の時刻。次の Update の焼きから使う)。 */
		void SetSurfaceBakeTime(float seconds) noexcept;

		/**
		* view の消費者(DebugView の RT 表示など、view の BuildGraph で初めて分かるもの)が需要を出す。ゲートの判定(PrepareScene)は
		* view より前に走るので、次のフレームの判定で使う(latch。表示を切り替えた最初のフレームだけ「RT シーン未構築」になる)。
		* どのスレッドから呼んでもよい。
		*/
		void NoteViewDemand() noexcept { _viewDemand.store(true, std::memory_order_relaxed); }
		/** 前のフレームまでに出た view の需要を取り出して消す(ゲートの判定 = scene につきフレーム 1 回)。 */
		[[nodiscard]] bool ConsumeViewDemand() noexcept { return _viewDemand.exchange(false, std::memory_order_relaxed); }

		/** ゲートの判定を記録する(開閉が変わったフレームだけログ。quietLog = true は Debug レベル = プレビュー / サムネイル)。 */
		void RecordDemand(const Demand& demand, bool quietLog);
		/** 直近に記録した需要(テスト・診断用)。 */
		[[nodiscard]] const Demand& LastDemand() const noexcept { return _lastDemand; }

		/**
		* 需要の無いフレーム: 収集・TLAS のビルドパス・焼きのパスを積まない(IsReady = false)。共有の回収だけは Update と同じ数え方で
		* 進める(RenderMeshSystem::BeginBlasUpdate = 参照の途絶えた BLAS の破棄・scratch の返却・詰め直し前の BLAS の破棄、
		* RtSurfaceBakeCache::AdvanceWithoutRequests = 長く要求されない焼きの解放)。tick は Update と同じく 1 進む(他のシーンの BLAS の
		* 猶予を変えない)ので、需要の無いフレームが kBlasRetireTicks 続くとこのシーンだけが使っていた BLAS は回収される(再開のフレームで
		* まとめて作り直す)。TLAS 本体は保持する(再開のフレームで中身を全部書き直す)。
		*/
		void SkipFrame();

		/**
		* このフレームのシェーディング表が、焼く対象の面をすべて今の版で焼いた結果で指しているか(Stats::unbakedSurfaceCount == 0
		* かつ staleSurfaceCount == 0)。静的な GI ベイクはこれが真になるまで進めない(ゲートを開けた直後は焼きが 1 フレーム
		* r.RtSurfaceBake.MaxPerFrame 個ずつしか追いつかない。閉じている間にブロックが書き換わったマテリアルの焼き直しも同じ。進めると、
		* その間のプローブは解析の値・古い焼きで焼かれ、次のスイープで撃ち直されるまで 1 スイープ目の公開に見え、バウンスへも持ち越される)。
		* 焼けないマテリアルで止まり続けないよう、偽が kMaxSurfaceBakeWaitFrames フレーム続いたら真を返す
		* (そのとき警告を 1 回出す = 静的ベイクを進める側だけが呼ぶこと)。
		*/
		[[nodiscard]] bool SurfaceBakeSettled();

		/**
		* このフレームの表に、未焼きの面・焼き直し待ちの面が残っているか(SurfaceBakeSettled の否定と同じ条件・同じ上限。警告は出さない)。
		* 結果を積み重ねる読み手(パストレーサの蓄積)が、焼きが追いつくまでの暫定のフレームを蓄積に残さないために使う。
		*/
		[[nodiscard]] bool SurfacesPending() const noexcept;

		/**
		* 表の面が焼けて変わった回数。未焼き・焼き直し待ちの面の数(unbakedSurfaceCount + staleSurfaceCount)が前の Update より減った
		* フレームで 1 進む(待ちの上限を超えた後に焼き上がった場合も進む)。結果を積み重ねる読み手(パストレーサ)は、値が変わったら
		* それまでの結果を捨てる。Time の周期の焼き直しでは進まない(時間で変わる材質は蓄積の対象外 = 従来どおり)。
		*/
		[[nodiscard]] uint64_t SurfaceSettleSerial() const noexcept { return _surfaceSettleSerial; }

		/** このフレームの TLAS/テーブルが有効か(非対応デバイス・メッシュ 0・需要の無いフレームは false)。 */
		[[nodiscard]] bool IsReady() const noexcept { return _ready; }
		[[nodiscard]] uint32_t TlasSrv() const noexcept { return _tlasSrv; }
		[[nodiscard]] uint32_t ShadeTableSrv() const noexcept { return _shadeTableSrv; }
		[[nodiscard]] uint32_t ShadeTableOffsetBytes() const noexcept { return _shadeTableOffsetBytes; }

		/** 生存 BLAS 数(統計/テスト用。所有者=RenderMeshSystem への転送)。 */
		[[nodiscard]] size_t BlasCount() const noexcept;

		/** 直近の Update の収集結果(非対応デバイスでは常に 0)。 */
		[[nodiscard]] const Stats& LastStats() const noexcept { return _stats; }

	private:
		/** このフレームに記録する BLAS のビルド/refit 1 件(グラフのフレームメモリへ複製するので trivially copyable)。 */
		struct BlasJob final
		{
			rhi::AccelStructHandle blas{};
			uint32_t sourceOffset{ 0 }; // 頂点の差し替え(BlasVertexSource)の先頭。sourceCount = 0 なら差し替えない
			uint32_t sourceCount{ 0 };
			bool update{ false };       // true = UpdateBlas(refit)、false = BuildBlas
			rhi::AccelStructHandle compactSource{}; // 有効 = blas へ詰め直してコピーする(CopyBlasCompacted)
		};

		/**
		* 据え置き(§1.2)の判定に使う、最後に作り直したときの入力。valid = 次のフレームで据え置いてよい形で作った
		* (スキン・BLAS の生成失敗が無く、インスタンスが 1 つ以上ある)。SkipFrame・作り直せなかった Update で偽に戻す。
		*/
		struct RetainState final
		{
			/** TLAS が指す静的メッシュの BLAS(固有メッシュごとに 1 件)。据え置くフレームは毎フレーム印を付ける(S2: 回収させない)。 */
			struct UsedBlas final
			{
				const StaticMeshRenderResource* mesh{ nullptr };
				rhi::AccelStructHandle handle{};
			};
			bool valid{ false };
			const MeshFeature* meshes{ nullptr };
			const RtSurfaceBakeCache* surfaceBake{ nullptr };
			uint64_t meshSerial{ 0 };       // MeshFeature::RayTracingChangeSerial
			uint64_t invalidateSerial{ 0 }; // RenderMeshSystem::InvalidateSerial
			std::vector<UsedBlas> usedBlas{};
			std::vector<rhi::AccelStructHandle> uncompacted{}; // まだ詰め直していない BLAS(用意ができたら作り直して詰める)
			std::vector<const StaticMeshRenderResource*> pendingRoots{}; // 根ブロックの公開待ちで載せなかったページ化メッシュ
			RtSurfaceBakeCache::RequestSnapshot bakeRequests{};
			uint32_t unbakedSurfaces{ 0 };
			Stats stats{};
		};

		/** 据え置けるか確かめ、据え置けるならこのフレームの仕事(BLAS の印・焼きの要求と Record・表の Touch)をして true。 */
		[[nodiscard]] bool TryRetain(RenderGraph& graph, const MeshFeature& meshes, uint64_t blasTick);
		/** 焼きの追いつき待ちの数え(SurfacesPending / SurfaceBakeSettled / SurfaceSettleSerial)を進める(作り直し・据え置きの共通)。 */
		void AdvanceSurfaceWait(uint32_t unbakedSurfaces, uint32_t staleSurfaces);

		rhi::Device& _device;
		RenderMeshSystem& _meshSystem; // 非所有(RenderSystem が所有)。BLAS ストレージの実体
		RtSurfaceBakeCache* _surfaceBake{ nullptr }; // 非所有(RenderSystem が所有)
		rhi::AccelStructHandle _tlas{};
		uint32_t _tlasCapacity{ 0 };
		uint32_t _tlasSrv{ 0xFFFFFFFFu };
		uint32_t _shadeTableSrv{ 0xFFFFFFFFu };
		uint32_t _shadeTableOffsetBytes{ 0 };
		bool _ready{ false };
		Stats _stats{};
		// 統計ログ用(構成が変わったフレームだけ出す)。
		uint32_t _loggedInstanceCount{ 0xFFFFFFFFu };
		uint32_t _loggedBlasCount{ 0xFFFFFFFFu };
		// 消費者ゲート。
		std::atomic<bool> _viewDemand{ false }; // view の消費者の需要(次のフレームの判定で消費する latch)
		Demand _lastDemand{};
		bool _demandRecorded{ false };          // 一度でも RecordDemand した(最初の判定もログに出す)
		uint32_t _surfaceBakeWaitFrames{ 0 };   // 未焼き・焼き直し待ちが続いたフレーム数(SurfacesPending / SurfaceBakeSettled の上限用)
		bool _surfaceBakeWaitWarned{ false };
		uint32_t _lastPendingSurfaces{ 0 };     // 前の Update の unbakedSurfaceCount + staleSurfaceCount(SurfaceSettleSerial 用)
		uint64_t _surfaceSettleSerial{ 0 };
		// 据え置き(§1.2)。
		RetainState _retain{};
		std::unique_ptr<TGpuUploadArray<ShadeEntry>> _shadeTable{}; // シェーディング表の常駐(r.RayTracing.Retain 1 のときに使う)
	};
}
