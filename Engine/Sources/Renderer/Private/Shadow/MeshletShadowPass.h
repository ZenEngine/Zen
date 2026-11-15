#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/BoxSphereBound.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>

namespace zen::generated::targets::windows_dx12
{
	struct gMeshletShadowRasterCB; // パス定数の生成ミラー(実体は .cpp が include)
}

namespace zen
{
	class MeshletCullPass;
	class MeshletScene;
	class MeshletShadowPass;
	class MeshletStats;
	class RasterPassBuilder;
	class RenderGraph;
	class RenderGraphRegistry;
	class PsoCache;
	class ShaderLibrary;
	struct MeshletCullOutputs;
	struct MeshletDeferredCullOutputs;

	/**
	* Masked の影(マスク評価 PS)が読むマテリアルの入力(Docs/Design/MeshletShadowMasked.md)。
	* materialBufferSrv が無効なら Masked のバケットは描かない(Masked のスロットは共有 MS も飛ばすので、
	* その影は CPU 側の従来経路の packet が無い限り出ない = 結線の漏れはテストで検出する)。
	*/
	struct MeshletShadowMaterialInputs final
	{
		uint32_t materialBufferSrv{ 0xFFFFFFFFu }; // MaterialSystem::BufferSrvIndex(graph に Read を宣言しない = DrawPacket と同じ規約)
		float timeSeconds{ 0.0f };                 // マスクの Time(メインビューと同じ時刻)
	};

	/**
	* シャドウレンダラ(CSM/ローカル)へ渡すメッシュレット GPU 駆動の結線一式。nullptr = レガシー packet
	* のみ(従来挙動)。有効時はシャドウビューごとに cull(ライト空間・ortho/透視 LOD・コーン無効)→
	* 同じシャドウパス内で DispatchMeshIndirect 追記描画する。レガシー側の提出は RenderView の
	* MeshletShadowSkip が MeshletPathSupported と同一判定で抜く(経路の二重描画/欠けを防ぐ共有判定)。
	*/
	struct MeshletShadowContext final
	{
		MeshletCullPass* cullPass{};
		MeshletShadowPass* shadowPass{};
		const MeshletScene* scene{};
		float lodPixelThreshold{ 1.0f }; // r.VisBuffer.LodPixelError(シャドウはシャドウテクセル基準で適用)
		// r.Shadow.Meshlet.LodPixelError.Masked: Masked のスロットを含むインスタンスだけの閾値(> 0 で lodPixelThreshold を置き換える)。
		float maskedLodPixelThreshold{ 0.0f };
		bool clusterLodEnabled{ true };  // r.VisBuffer.ClusterLod
		// シャドウの二相オクルージョン(r.Shadow.Meshlet.Occlusion 1。CSM カスケードのみ):
		// 前フレームのシャドウマップ HZB(Max 縮小・標準 Z)で相1をカリングし、occluded は退避 →
		// 相1深度から今フレーム HZB を作って相2で復活 → 追記描画(render-once。メインビューと同型)。
		// 出典: REAC 2025 Capcom p51-66(シャドウの二相オクルーダ=前フレームシャドウ持ち越し)。
		bool occlusionEnabled{ false };
		uint32_t occlusionMinHzbTexels{ 32 }; // r.Shadow.Meshlet.Occlusion.MinHzbTexels(粗 mip 保守化)
		// シーン深度再投影オクルージョン(r.Shadow.Meshlet.Occlusion 2。CSM カスケードのみ):
		// 今フレームのシーン深度をカスケード空間へ散布した「受光面 HZB」でカリングする。シャドウマップの
		// SPD(2048²×4)が不要 = 二相 HZB 生成の固定費なし・単相で完結(履歴/前フレーム行列も不要)。
		// 深度に無い受光面は forwardReceivers / receiverBounds で散布の前に格子へ印す(下)。GPU フィット SDSM でも動く。
		// 出典: GDC2026 Anvil MicroPoly p48(scene depth reprojection into shadow HZB)。
		bool occlusionReproject{ false };
		// 深度に無い受光面(Docs/Design/ShadowReceiverReprojectionGpuFit.md §7。どちらも graph 寿命のメモリ):
		// - forwardReceivers: 半透明・水面のサブメッシュの洗い済み packet(DrawListTags::ShadowReceiver。sortKey =
		//   ShadowReceiverPacketKind)。主ビューで深度テスト付きにラスタし、画素のワールド位置を印す(面そのもの = 正確)。
		// - receiverBounds: 粒・髪の世界の境界箱(主ビューの視錐台と交わるものだけ)。箱の矩形を箱の最遠 z で印す(保守的)。
		Span<const DrawPacket> forwardReceivers{};
		Span<const BoxSphereBounds> receiverBounds{};
		// 受光面の印を広げる距離(影テクセル。r.Shadow.Meshlet.Occlusion.ReceiverReachTexels)。影の参照は受光点から
		// 法線オフセット(1.5)+ PCF のタップ(半径 2)+ 比較の双線形(1)≈ 4.5 影テクセル横へ届くので、その分だけ受光面を広げる。
		uint32_t receiverReachTexels{ 5 };
		// async compute(r.Shadow.Meshlet.Async): カスケードのカリングチェーン(マルチビュー融合)と
		// 受光面 HZB を compute キューへ回し、グラフィックス(G-Buffer 残り/SSAO 等)と並走させる。
		// 履歴二相(mode 1)はシャドウ深度の SPD がグラフィックス記録に依存するため対象外。
		// 出典: GDC2026 Anvil p87(シャドウ SW ラスタを DeferredMaterial と並走させ -1ms)。
		bool asyncCompute{ false };
		RGTextureHandle sceneDepth{};   // 再投影ソース(今フレームの G-Buffer 深度。AddShadowPasses が充填)
		uint32_t sceneWidth{ 0 };
		uint32_t sceneHeight{ 0 };
		Matrix44f invMainViewProj{ Matrix44f::Identity }; // メイン NDC+depth → world(深度描画と同じジッタ入り行列の逆)
		MeshletShadowMaterialInputs material{}; // Masked の影のマスク評価(CollectDrawLists が充填)
		// r.Shadow.Meshlet.SwRaster: CSM カスケードの小さい不透明クラスタを SW ラスタ(32bit アトミックの深度)で描く。
		// カリングが投影半径 < swPixelThreshold(シャドウテクセル)のクラスタを SW 担当に振り分ける(Masked は常に HW)。
		bool swRaster{ false };
		// r.Shadow.Meshlet.UnorderedSlots: カスケードのカリングのスロット確保を順序なしにする(深度だけ = 結果は同じ。
		// Docs/Design/MeshletUnorderedSlotAlloc.md)。
		bool unorderedSlots{ true };
		// r.Meshlet.HierarchyCull: 影のカリングの階層カリング(0 / 1 / 2。Docs/Design/MeshletHierarchyCull.md)。
		uint32_t hierarchyCull{ 0 };
		// r.Shadow.Meshlet.HierarchyOcclusion: 木のノードを受光面の HZB で判定する(MeshletHierarchyCull.md §10。既定 0)。
		uint32_t hierarchyNodeOcclusion{ 0 };
		// r.Shadow.Meshlet.Occlusion.ReceiverSlices: 0 = 入る全カスケードへ印す / 1 = その画素が引くカスケード(スライス k と k + 1)だけ(既定) /
		// 2 = スライス k だけ(検査用の負例。境目の帯の影が欠ける)。
		uint32_t receiverSliceMode{ 1 };
		float swPixelThreshold{ 8.0f }; // r.Shadow.Meshlet.SwPixelThreshold
		// 寄与カリング(r.Shadow.Meshlet.MinContribution): 投影した境界球の直径がこのシャドウテクセル数未満のインスタンス /
		// クラスタを描かない(影マップの画素にほとんど寄与しない)。<=0 で無効。CSM カスケード(平行投影)だけが使う。
		float minContributionTexels{ 0.0f };
		MeshletStats* stats{ nullptr };  // 描画量の計数(stats.Meshlet。GBufferRenderer 所有。null = 数えない)
	};

	/**
	* 影の SW ラスタ(CsShadowSwRaster)の 1 グループが受け持つクラスタ数。影のカリングのビュー(MeshletCullViewParams::swClustersPerGroup)へ
	* 入れて SW 担当の起動引数を ceil(SW 担当の数 / これ) にする。MeshletShadowSwRaster.slang の同名の定数と同じ値
	* (Docs/Design/ShadowSwRasterSpeedup.md §4)。
	*/
	inline constexpr uint32_t kShadowSwClustersPerGroup{ 4 };
	/** 影の SW ラスタの合成のタイル(テクセル)。MeshletShadowSwRaster.slang の同名の定数と同じ値(Docs/Design/ShadowSwRasterSpeedup.md §5)。 */
	inline constexpr uint32_t kShadowSwTileSize{ 32 };

	/**
	* SW ラスタの深度(MeshletShadowPass::CreateSwTarget / AddSwRasterPasses の出力)。depth 無効 = SW を使わない(HW だけ)。
	* depth と tileMarks は全カスケードで共有する 1 枚(CreateSwTarget がフレームで 1 回クリアし、以後は合成が使ったテクセルを、
	* 一覧のパスが印を空に戻す)。tileList / mergeArgs はカスケードごと(AddSwRasterPasses が作る)。
	*/
	struct MeshletShadowSw final
	{
		RGBufferHandle depth{};     // raw: uint × width × height(asuint(深度)。クリア = asuint(1.0))
		RGBufferHandle tileMarks{}; // raw: uint × ceil(tilesX × tilesY / 32)(SW が触れたタイルのビット)
		RGBufferHandle tileList{};  // raw: uint × tilesX × tilesY(印の立ったタイルの番号。一覧のパスが詰める)
		RGBufferHandle mergeArgs{}; // DrawIndirect {6, タイル数, 0, 0}
		uint32_t width{ 0 };
		uint32_t height{ 0 };
		uint32_t tilesX{ 0 };
		uint32_t tilesY{ 0 };
		[[nodiscard]] bool IsValid() const noexcept { return depth.IsValid(); }
	};

	/**
	* Masked のビン分け(Passes/MeshletShadowBin.slang)の出力。Masked のクラスタをマテリアルのバケットごとの区画へ並べ、
	* ビンごとの DispatchMesh 引数を持つ(各ビンは自分のクラスタだけを起動する)。ビン = バケット × 2 + ラスタの種類
	* (0 = HW メッシュシェーダ / 1 = SW ラスタの枠。今は常に 0 個)。binCount 0 = Masked の影を描くバケットが無い。
	*/
	struct MeshletShadowBins final
	{
		static constexpr uint32_t kRasterKinds{ 2 };
		static constexpr uint32_t kArgsStrideBytes{ 16 };
		// 所属リストの要素数 = 可視数 × これ(多材質クラスタは自分の範囲が属するビンにそれぞれ 1 回入る = 多重所属。
		// Docs/Design/MeshletMultiMaterialClusters.md R7)。所属が 2 以上になるのは片面・両面・Masked のバケットをまたぐ多材質クラスタだけ。
		// 超えた所属は書かない(区画を丸める)。延べ所属数と超過はビンのカウンタの末尾 2 語に毎回書く。
		static constexpr uint32_t kMembershipBudget{ 2 };
		RGBufferHandle binnedList{}; // uint × capacity × kMembershipBudget(可視リストの slot index)
		RGBufferHandle binRanges{};  // uint2 {offset, count} × binCount
		RGBufferHandle binArgs{};    // DispatchMesh 引数 × binCount(16B 間隔)
		uint32_t binCount{ 0 };
		// 不透明のビン(片面 = opaqueBinBase、両面 = +1。Docs/Design/ShadowOpaqueBins.md)。0xFFFFFFFF = 不透明はビンに入れない。
		uint32_t opaqueBinBase{ 0xFFFFFFFFu };
		[[nodiscard]] bool IsValid() const noexcept { return binCount > 0; }
	};

	/** builder 時に Read 宣言した cull 出力(execute でそのまま registry 解決へ渡す)。 */
	struct MeshletShadowDraw final
	{
		RGBufferReadAccess visibleList{};
		RGBufferReadAccess meshDispatchArgs{};
		uint32_t instancesSrv{ 0 };
		uint32_t meshesSrv{ 0 };     // メッシュレコードの表(MeshletScene::MeshesSrv)
		uint32_t capacity{ 0 };
		uint32_t windSrv{ 0xFFFFFFFFu }; // 植生の風(MeshletScene::FoliageWindSrv。影も同じ変位で描く)
		// 真 SDSM(GPU フィット): 有効時、MS は viewProj を CPU 定数でなくこのバッファ
		// (cascadeFitOffsetBytes ブロックの列 4 本)から読む。無効 = 従来の viewProj 定数。
		RGBufferReadAccess cascadeFit{};
		uint32_t cascadeFitOffsetBytes{ 0 };
		// 片面/両面の振り分け(片面スロット = cull Back の PSO、両面スロット = cull None の PSO の 2 回 dispatch)。
		uint32_t slotsSrv{ 0xFFFFFFFFu };
		bool hasTwoSidedBuckets{ false };
		// Masked(共有 MS は Masked のスロットを飛ばす。深度の経路だけ影 PSO のあるバケットをバケット毎に描く)。
		// バケットの PSO は execute で scene から読む(描画シーンは graph の構築〜実行の間は書き換わらない = RenderSceneWriteGate)。
		bool hasMaskedBuckets{ false };
		const MeshletScene* scene{ nullptr };
		MeshletShadowMaterialInputs material{};
		// Masked のビン(無効 = Masked のバケットは描かない)。
		RGBufferReadAccess binnedList{};
		RGBufferReadAccess binRanges{};
		RGBufferReadAccess binArgs{};
		uint32_t binCount{ 0 };
		uint32_t opaqueBinBase{ 0xFFFFFFFFu }; // 有効なら不透明は片面 / 両面のビンを 1 回ずつ起動する(全体を 2 回起動しない)
		// SW ラスタの深度(有効なら合成パスで深度へ書き、読んだテクセルを空に戻す = ReadWrite)・合成するタイルの一覧と
		// DrawIndirect の引数と、HW 担当だけの起動引数(カリングが 2 区画に詰めたとき)。
		RGBufferWriteAccess swDepth{};
		RGBufferReadAccess swTileList{};
		RGBufferReadAccess swMergeArgs{};
		uint32_t swWidth{ 0 };
		uint32_t swHeight{ 0 };
		uint32_t swTilesX{ 0 };
		RGBufferReadAccess hwDispatchArgs{};
	};

	/**
	* メッシュレットシャドウラスタ(HW メッシュシェーダ・depth-only / ポイント距離マップ)。
	* レガシー深度 PSO と同じラスタ契約(標準 Z・Less・CullMode::None・パンケーキング・バイアス)で、
	* シャドウパスの packet 実行の**後に同一パス内で**追記描画する(Load/Store の往復なし)。
	* 出典: REAC 2025 Capcom スライド 51-66(シャドウのメッシュレット化)。
	*/
	class ZNRENDERER_API MeshletShadowPass final
	{
	public:
		MeshletShadowPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~MeshletShadowPass();

		MeshletShadowPass(const MeshletShadowPass&) = delete;
		MeshletShadowPass& operator=(const MeshletShadowPass&) = delete;

		/**
		* シャドウ raster パスの builder で cull 出力を Read 宣言する。capacity 0 は無効(execute は no-op)。
		* cascadeFit 有効時(真 SDSM)は viewProj をフィットバッファ(cascadeFitOffsetBytes ブロック)から
		* 読む宣言も併せて行う(ExecuteDepth の viewProj 引数は未使用になる)。
		*/
		[[nodiscard]] MeshletShadowDraw Declare(RasterPassBuilder& builder,
			const MeshletScene& scene, const MeshletCullOutputs& cull,
			RGBufferHandle cascadeFit = {}, uint32_t cascadeFitOffsetBytes = 0,
			const MeshletShadowMaterialInputs& material = {}, const MeshletShadowBins& bins = {},
			const MeshletShadowSw& sw = {}) const;

		/**
		* 全カスケードで共有する SW 深度とタイルの印を作り、1 回だけクリアするパスを積む(フレームで 1 回。width × height は
		* 全カスケードの影マップの解像度)。
		*/
		[[nodiscard]] MeshletShadowSw CreateSwTarget(RenderGraph& graph, uint32_t width, uint32_t height) const;

		/**
		* SW 担当の不透明クラスタの SW ラスタ(ラスタ → 印の立ったタイルの一覧)を target へ積む。正射影(CSM)専用(near クリップをしない)。
		* シャドウ raster パスの前に呼び、結果を Declare へ渡す(ExecuteDepth が印のタイルだけを合成して深度へ書き、SW 深度を空に戻す。
		* HW は HW 担当だけを描く)。同じ target を使う次のカスケードは、このカスケードの raster パスの後に積むこと(RenderGraph の依存で順序が付く)。
		* カリングがハイブリッド分類で 2 区画に詰めていない(cull.swDispatchArgs が無効)・target が無効なら何も積まない。
		* cascadeFit が有効なら viewProj の代わりにフィットバッファを読む。
		*/
		[[nodiscard]] MeshletShadowSw AddSwRasterPasses(RenderGraph& graph, const MeshletScene& scene,
			const MeshletCullOutputs& cull, const Matrix44f& viewProj, const MeshletShadowSw& target,
			RGBufferHandle cascadeFit = {}, uint32_t cascadeFitOffsetBytes = 0) const;
		/**
		* SW ラスタの wave 詰め(r.Shadow.Meshlet.SwRaster.WavePack): true = CsShadowSwRasterPacked(1 グループ 64 スレッドで同じ
		* kShadowSwClustersPerGroup クラスタを wave 内で詰める。起動の引数は同じ・結果は旧版とバイト一致。Docs/Design/RenderPipeline.md §2-1-l)。
		*/
		void SetSwWavePack(const bool wavePack) noexcept { _swWavePack = wavePack; }
		/**
		* SW ラスタのスキャンライン版(r.Shadow.Meshlet.SwRaster.Scanline): true = CsShadowSwRasterScanline(wave の中に x 幅のある三角形が
		* あれば行ごとの x の区間だけを書く。結果は矩形版とバイト一致。Docs/Design/RenderPipeline.md §2-1-l)。wave 詰め(SetSwWavePack)が優先。
		*/
		void SetSwScanline(const bool scanline) noexcept { _swScanline = scanline; }
		/**
		* 検証用: 有効なら、影の SW ラスタが三角形を描いたループを数える(uint 2 個: [0] = スキャンライン版、[1] = 矩形版。同じグラフの
		* バッファ・0 クリア済み)。本番は使わない。
		*/
		void SetSwTestCountersForTests(const RGBufferHandle counters) noexcept { _swTestCounters = counters; }
		/** 1 ビューだけの SW ラスタ(CreateSwTarget + 上)。 */
		[[nodiscard]] MeshletShadowSw AddSwRasterPasses(RenderGraph& graph, const MeshletScene& scene,
			const MeshletCullOutputs& cull, const Matrix44f& viewProj, uint32_t width, uint32_t height,
			RGBufferHandle cascadeFit = {}, uint32_t cascadeFitOffsetBytes = 0) const;

		/**
		* Masked のビン分けのパス(Prepare → Classify → Reserve → Scatter)を積む。深度の経路(CSM・スポット)でシャドウ raster
		* パスの前に呼び、結果を Declare へ渡す。rangeArgs = 起動範囲の DispatchMesh 引数(相 1 = cull.meshDispatchArgs)、
		* appendRange = 範囲の先頭を counters[byte8] にする(相 2 の追記領域)。
		* 不透明の片面 / 両面のビン(Docs/Design/ShadowOpaqueBins.md)は、opaqueBins かつシーンに両面のバケットがあるときだけ作る
		* (両面が無ければ全体の 1 回の起動で済む)。影 PSO のある Masked のバケットも不透明のビンも無ければ何も積まない。
		* opaqueBins = false は比較用(従来の全体 2 回の起動)。
		*/
		[[nodiscard]] MeshletShadowBins AddBinPasses(RenderGraph& graph, const MeshletScene& scene,
			const MeshletCullOutputs& cull, RGBufferHandle rangeArgs, bool appendRange = false, bool opaqueBins = true) const;

		/** depth-only 追記(CSM カスケード/スポット)。パスの深度ターゲットへ DispatchMeshIndirect 1 発。 */
		void ExecuteDepth(const RenderGraphRegistry& registry, const MeshletShadowDraw& draw,
			rhi::CommandContext& ctx, const Matrix44f& viewProj) const;

		/** 距離マップ追記(ポイント面。R16F 正規化距離 + D32)。レガシー PsShadowDistance と同一の量。 */
		void ExecuteDistance(const RenderGraphRegistry& registry, const MeshletShadowDraw& draw,
			rhi::CommandContext& ctx, const Matrix44f& viewProj,
			const Vector3f& lightPosition, float invRange) const;

		/**
		* 二相 render-once の相2: 復活クラスタ(相1の密リスト末尾 [n1, n1+n2) に追記詰め済み)を
		* 既存のシャドウマップへ **Load_Store で追記描画**する独立パスを積む。slotBase = counters[byte8]。
		*/
		void AddDepthAppendPass(RenderGraph& graph, const MeshletScene& scene,
			const MeshletCullOutputs& phase1, const MeshletDeferredCullOutputs& deferred,
			RGTextureHandle shadowMap, const Matrix44f& viewProj, const MeshletShadowMaterialInputs& material = {}) const;

	private:
		/**
		* 共通経路: draw の SRV/容量を定数へ充填し DispatchMeshIndirect(無効 draw は no-op)。片面 → 両面 →
		* maskedBuckets なら影 PSO のある Masked のバケットごと(深度の経路だけ。距離マップの Masked は従来経路)。
		*/
		void Dispatch(const RenderGraphRegistry& registry, const MeshletShadowDraw& draw,
			rhi::CommandContext& ctx, rhi::PipelineHandle pipeline, rhi::PipelineHandle twoSidedPipeline,
			generated::targets::windows_dx12::gMeshletShadowRasterCB& constants, bool maskedBuckets) const;

		rhi::Device& _device;
		rhi::PipelineHandle _depthPipeline{};          // 片面スロット(表面だけ。ShadowDrawSupport.h)
		rhi::PipelineHandle _depthTwoSidedPipeline{};  // 両面スロット(cull None)    // depth-only(PS 無し。CSM/スポット)
		rhi::PipelineHandle _distancePipeline{};
		rhi::PipelineHandle _distanceTwoSidedPipeline{}; // R16F 正規化距離 + D32(ポイント 6 面)
		// Masked のビン分け(Passes/MeshletShadowBin.slang)。
		rhi::PipelineHandle _binPreparePipeline{};
		rhi::PipelineHandle _binClassifyPipeline{};
		rhi::PipelineHandle _binReservePipeline{};
		rhi::PipelineHandle _binScatterPipeline{};
		// 不透明の SW ラスタ(Passes/MeshletShadowSwRaster.slang)。
		rhi::PipelineHandle _swClearPipeline{};
		rhi::PipelineHandle _swRasterPipeline{};
		rhi::PipelineHandle _swRasterPackedPipeline{}; // 同上の wave 詰め版
		rhi::PipelineHandle _swRasterScanlinePipeline{}; // 同上のスキャンライン版
		bool _swWavePack{ false };
		bool _swScanline{ false };
		RGBufferHandle _swTestCounters{};
		rhi::PipelineHandle _swTileListPipeline{};
		rhi::PipelineHandle _swMergePipeline{};
	};
}
