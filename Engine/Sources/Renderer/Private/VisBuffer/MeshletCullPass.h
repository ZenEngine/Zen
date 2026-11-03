#pragma once
#include <ZnRenderer/MeshStreamer.h> // MeshStreamingFeedback
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderView.h> // CameraPositionFromWorldToView 等(ビュー行列ユーティリティ)
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class PsoCache;
	class ShaderLibrary;
	class MeshletScene;

	/**
	* viewProj(clip = M·v・カラムメジャー)からワールド空間フラスタム 6 平面(法線内向き・正規化)を
	* 抽出する(Gribb-Hartmann)。D3D クリップ(z∈[0,w])前提で reverse-Z 無限遠にも対応
	* (退化した far 平面は常時可視の平面に落とす)。
	*/
	ZNRENDERER_API void BuildMeshletFrustumPlanes(const Matrix44f& viewProj, float outPlanes[6][4]);

	/** 標準 Z(near→0。シャドウのライト空間 viewProj)版。抽出規約以外は上と同じ。 */
	ZNRENDERER_API void BuildMeshletFrustumPlanesStandardZ(const Matrix44f& viewProj, float outPlanes[6][4]);

	/**
	* パンケーキングするシャドウ(CSM/スポット = ラスタが depthClipEnable=false)用: 標準 Z 抽出の後、
	* **near 平面を常時通過に無効化**する。ライト near より手前のキャスターはレガシーが depth clamp で
	* 深度 0 に潰して描く契約なので、カリングが near で球を落とすと**影が欠ける**(SDSM でカスケードの
	* Z レンジが毎フレーム動く高速移動中に、カーテン等の影が一瞬消える実バグの原因)。
	* far 側は落としてよい(受光面より奥のキャスターは遮蔽に寄与しない)。
	*/
	ZNRENDERER_API void BuildMeshletShadowFrustumPlanes(const Matrix44f& viewProj, float outPlanes[6][4]);

	/**
	* グループ数を 2D にタイル化して Dispatch する(D3D12 の各次元 65535 上限対策。x = 最大 4096・y = 残り)。
	* シェーダ側は FlatTiledGroupIndex(ZnShaders.Scene.MeshletGpuScene)でフラット index を復元し、
	* 端数グループを範囲ガードで空回りさせる。タイル幅はシェーダの kDispatchTileWidth と一致。
	*/
	ZNRENDERER_API void DispatchTiled2D(rhi::CommandContext& ctx, uint32_t groupCount);

	/** 遮蔽の判定の集計バッファ(occlusionDebug)の大きさ。先頭 256 B = 集計、以降 = 診断の分類の度数(MeshletCull.slang の kCls*Base)。 */
	inline constexpr uint32_t kMeshletOcclusionProbeBytes{ 4096 };

	/** カリングのビューパラメータ(フラスタム平面はワールド空間・法線内向き)。 */
	struct MeshletCullViewParams final
	{
		// 監査(stats.Meshlet.DumpVisible のフレームの主ビュー相 1。MeshletHierarchyCull.md §13): 木の歩き方をインスタンス・段ごとに、
		// メッシュの木の形をメッシュごとに数えて MeshletCullOutputs::auditInstances / auditMeshes へ出す。
		bool audit{ false };
		float frustumPlanes[6][4]{};
		Vector3f cameraPos{};
		float lodScale{ 0.0f };          // 投影誤差換算係数(誤差[world]*lodScale/距離 = px)
		float lodPixelThreshold{ 0.0f }; // <=0 で常に LOD0

		// GPU オクルージョンカリング(前フレーム Hi-Z)。hzb 無効 or occlusionEnabled=false でスキップ。
		Matrix44f prevViewProj{ Matrix44f::Identity }; // 前フレーム unjittered viewProj(球を前フレームクリップへ投影)
		RGTextureHandle hzb{};           // 前フレーム Hi-Z(R32_Float・mip0 は半解像度)。無効 = テストしない
		uint32_t hzbWidth{ 0 };          // Hi-Z mip0 の幅(= 描画解像度を 2 冪へ切り上げた半分)
		uint32_t hzbHeight{ 0 };
		uint32_t hzbMipCount{ 0 };
		bool occlusionEnabled{ false };  // false = テストをスキップ(初回/リサイズ/CVar off)
		bool occlusionDebug{ false };    // true = カリングせず occlusion 判定を occludedFlags に記録(可視化用)
		// この mip で HZB がこの値未満なら occlusion スキップ(保守化)。1 = 常に判定(メインビューの既定。
		// r.VisBuffer.Occlusion.MinHzbTexels)。シャドウは r.Shadow.Meshlet.Occlusion.MinHzbTexels(既定 32)。
		uint32_t occlusionMinHzbTexels{ 1 };
		// 球で隠れていないクラスタを頂点の矩形で判定し直す(r.VisBuffer.Occlusion.VertexRefine。透視の主ビューだけ効く。
		// 相 2(AddDeferredCullPass の hzb1View)にも同じ値を渡すこと。MeshletCookQuality.md §31)。
		bool occlusionVertexRefine{ false };
		// 球で隠れていないクラスタを cook のクラスタの箱(8 隅)で判定し直す(r.VisBuffer.Occlusion.ClusterBox。主ビューの透視・正射影だけ効く。
		// 相 2 にも同じ値を渡すこと。RenderPipeline.md §2-1-h)。
		bool occlusionClusterBox{ false };
		// 診断(r.VisBuffer.OcclusionDebug 2。occlusionDebug のときだけ): 代わりの判定の分類をスロットごとに書く(AddOcclusionClassifyPasses が集計)。
		bool occlusionClassify{ false };
		uint32_t classifyWidth{ 0 };  // 診断: 画面の大きさ(画素中心を含まない矩形の判定)
		uint32_t classifyHeight{ 0 };
		// クラスタ LOD DAG cut を使うか(切り分け用)。false = LOD0 固定。ページ化は未常駐の間だけ粗い常駐 cut で代用。
		// LOD0 印の無い旧ページ化 cook だけは閾値 0 の近似(ロード時に診断。厳密な固定には再 cook が必要)。
		bool clusterLodEnabled{ true };
		// 二相 render-once(Phase B): true で相1が occluded クラスタを deferredList へ退避(相2 の候補)。
		bool twoPhaseDeferred{ false };
		// ハイブリッド SW/HW 分類の閾値(投影半径 px)。>0 でカリングが slotClass(0=HW/1=SW)を書き、
		// 両ラスタはそれを読むだけ(判定はカリングの1箇所 = FMA 契約差による食い違いを排除)。0=分類なし。
		float swPixelThreshold{ 0.0f };
		// 主ビューの部分 SW clear/merge 用(任意)。32px タイル、row-major の 1bit/tile、
		// ceil(ceil(width/32)*ceil(height/32)/32)*4 B の UAV raw buffer を呼び手が確保する。
		// InstanceCull が 0 初期化し、クラスタの SW 分類時に OR する。空シーン(capacity=0)では後段を使わない。
		// swTileViewProj は実ラスタと同じ現在フレームのジッタ込み行列。prevViewProj の代用は禁止。
		// reverse-Z の主ビューだけ。変形するインスタンス・near/w を跨ぐ球は全タイルへ安全側に倒す。
		RGBufferHandle swTileMarks{};
		Matrix44f swTileViewProj{ Matrix44f::Identity };
		uint32_t swTileWidth{ 0 };
		uint32_t swTileHeight{ 0 };
		// 平行投影ビュー(シャドウカスケード / エディタの正射影メインビュー)。透視メインビューは既定のまま。
		// orthoLod: LOD 誤差・SW/HW 分類・コーンカリングを距離不変(誤差[world]×lodScale・視線=viewForward)で
		// 評価する。CSM カスケードでは lodScale = 1/texelWorldSize = 「誤差がシャドウテクセル何個ぶんか」、
		// 正射影メインビューでは 0.5·画面高/halfHeight(= px/world)。occlusionOrtho=false のまま orthoLod=true なら
		// HZB 判定は reverse-Z 平行投影プローブ(ComputeHzbProbeOrthoReverseZ)を使う。
		bool orthoLod{ false };
		Vector3f viewForward{ 0.0f, 0.0f, -1.0f }; // 透視の LOD 投影と正射影のコーンカリングに使う視線(正規化・ワールド)
		// coneCullEnabled=false: backface cone カリングをしない。シャドウは CullMode::None で片面
		// キャスター(カーテン等の一枚板)を拾う契約なので、コーンで裏向きクラスタを落とすと影が欠ける。
		bool coneCullEnabled{ true };
		// occlusionOrtho=true: HZB 判定を ortho 標準 Z(シャドウカスケード)で行う。hzb には
		// **Max 縮小**の Hi-Z(タイル最遠 = 最大値)を渡すこと。prevViewProj = 前フレームのカスケード
		// viewProj(SDSM/スナップで毎フレーム動く=リプロジェクションで吸収)。
		bool occlusionOrtho{ false };
		// true = hzb は**今フレーム**のもの(影の受光面の再投影)。遮蔽の判定に今フレームの変換を使い、cascadeFit があれば
		// 球を投影する行列もフィットバッファから読む。false = 前フレームの HZB(履歴二相)= 前フレームの変換と prevViewProj。
		bool occlusionCurrentFrame{ false };
		// このビットが立つインスタンスを不可視扱いで除外する(instance flags と AND)。今は全ビューが 0
		// (かつてシャドウビューが Masked 入りインスタンスを除外していたが、Masked はスロット単位の分担になった =
		// Docs/Design/MeshletShadowMasked.md §3.1)。
		uint32_t excludeFlagsMask{ 0 };
		// 寄与カリング: 投影した境界球の直径(lodScale 換算 = 影テクセル)がこれ未満のインスタンス / クラスタを描かない。
		// **orthoLod のビューだけ**(透視は光軸から外れた球の投影を距離の式で小さく見積もるので判定しない)。<=0 で無効。
		// CSM カスケードが r.Shadow.Meshlet.MinContribution を入れる(Docs/Design/ShadowContributionCulling.md)。
		float minContributionPx{ 0.0f };
		// Masked のスロットを含むインスタンス(kMeshletInstanceFlagHasMasked)だけの切り口の閾値。> 0 でそのインスタンスの lodPixelThreshold を
		// 置き換える。CSM カスケードが r.Shadow.Meshlet.LodPixelError.Masked を入れる(葉の影を粗くする計測用)。<= 0 で無効。
		float maskedLodPixelThreshold{ 0.0f };
		// SW ラスタの 1 グループが受け持つクラスタ数(SW 担当の起動引数 = ceil(SW 担当の数 / これ))。主ビューの SW ラスタは 1、
		// 影の SW ラスタは kShadowSwClustersPerGroup(Docs/Design/ShadowSwRasterSpeedup.md §4)。
		uint32_t swClustersPerGroup{ 1 };
		// スロットの確保を順序なしにする(wave ごとのアトミック + slotInstance 表。スキャンと二分探索をしない)。深度だけのビュー
		// (CSM のカスケード)だけ: 主ビューは深度が同じ面の勝者が描画順で決まるので決定的な確保が要る(Docs/Design/MeshletUnorderedSlotAlloc.md)。
		bool unorderedSlots{ false };
		// 階層カリング(Docs/Design/MeshletHierarchyCull.md §8 = 段ごとの走査と bit の詰め。既定 0 = 従来。1 の結果は 0 と同じ):
		// 0 = 予約した全スロットを判定 / 1 = 木で判定する仕事を絞る / 2 = 木の経路だが枝を捨てない(全部の葉を積む。経路の一致の確認用)。
		// 詰める経路(occlusionDebug 以外)だけ。
		uint32_t hierarchyCull{ 0 };
		// 木のノード(根 = インスタンス)の遮蔽(r.Meshlet.HierarchyCull.Occlusion。MeshletHierarchyCull.md §9。既定 0)。木の経路の二相
		// (hierarchyCull != 0 かつ twoPhaseDeferred)だけ効く: 1 = 相 1 で前フレームの Hi-Z に隠れたノードを展開せずに退避し、相 2 が今フレームの
		// Hi-Z で判定し直す(ページ化メッシュは対象外 = 遮蔽の前に要求を出す契約)/ 2 = ページ化メッシュも対象(隠れたままのノードの下の
		// 常駐ページに使用の印を付け続ける)/ 3 = 2 の印なし(計測用)。描く集合は 0 と同じ。
		uint32_t hierarchyNodeOcclusion{ 0 };
		// 真 SDSM(GPU フィット): 有効時、フラスタム平面と lodScale は上の CPU 値でなく
		// このバッファ(ShadowCascadeFit.slang レイアウト・cascade*256 ブロック)から GPU が読む。
		RGBufferHandle cascadeFit{};
		uint32_t cascadeFitOffsetBytes{ 0 };
		// メッシュのページストリーミングの使用 / 要求リスト(Docs/Design/MeshStreaming.md §7)。有効なビュー(メインビュー)だけ
		// カリングが書く。無効 = 要求を出さない(影など。常駐しているものだけで描く)。
		MeshStreamingFeedback streamingFeedback{};
		// 影のキャッシュの層(Docs/Design/ShadowCache.md §4.1): 0 = 全部 / 1 = 静的(層ビット 1)だけ / 2 = 動的(層ビット 0)だけ。
		// layerBits = インスタンスのスロットごとに 1 bit の raw バッファ(永続。読みの順序を張るため追跡ハンドルを渡す)、
		// layerBitsSrv = その bindless SRV。layerSelect 0 なら読まない。
		uint32_t layerSelect{ 0 };
		RGBufferHandle layerBits{};
		uint32_t layerBitsSrv{ 0xFFFFFFFFu };
	};

	/** カリングの出力(後段 = VisBuffer ラスタが消費)。 */
	struct MeshletCullOutputs final
	{
		// 監査(MeshletCullViewParams::audit のときだけ有効)。auditInstances = 段ごと 8 uint × 16 + インスタンスごと 8 uint、
		// auditMeshes = メッシュレコードごと 22 uint(MeshletCull.slang の CsMeshletAuditMeshes)。
		RGBufferHandle auditInstances{};
		RGBufferHandle auditMeshes{};
		uint32_t auditInstanceCount{ 0 };
		uint32_t auditMeshCount{ 0 };
		// [byte0]=可視インスタンス数 [byte4]=合計スロット数 [byte8]=相1の生存クラスタ数(詰め後。
		// 相2の追記詰めベース+相2ラスタの slotBase)[byte12]=相2の復活クラスタ数(二相のみ)
		// [byte16]=HW 担当の数(詰め後。2 区画に詰めたときの SW 区画の先頭。詰めない経路では未定義)。32B。
		RGBufferHandle counters{};
		// uint2 {instanceIndex, meshletIndex} × capacity(meshletIndex = 0xFFFFFFFF = 空きスロット)。
		// 単相・非 debug では**スロット詰め後の密リスト**(生存分が先頭に連続・順序は予約スロット順を保存)。
		// 二相/occlusionDebug では疎(予約スロット= index)のまま。形式はどちらも凍結契約と同一。
		RGBufferHandle visibleList{};
		RGBufferHandle meshDispatchArgs{}; // D3D12_DISPATCH_MESH_ARGUMENTS 1 個(グループ数 = 詰め後は生存クラスタ数)
		RGBufferHandle visibleInstances{}; // インスタンス index 直引きテーブル uint4 {lodOffset, lodCount(0=不可視), baseOffset, 0}
		RGBufferHandle occludedFlags{};    // debug: per-slot occluded フラグ(occlusionDebug 時のみ有効)
		RGBufferHandle occlusionProbe{};   // debug: occlusion 判定の集計 4 KiB(occlusionDebug 時のみ。256B 以降は診断の分類の度数)
		RGBufferHandle occlusionClass{};   // 診断: スロットごとの分類 uint2(occlusionClassify 時のみ)
		RGBufferHandle occlusionInstanceFlags{}; // 診断: インスタンスごとの OR uint(occlusionClassify 時のみ)
		// 二相(Phase B render-once): 相1で occluded だったクラスタ(相2 で hzb1 再判定する候補)。
		// deferred が有効(twoPhaseDeferred)なときだけ確保・書き込み。
		// 従来の経路は疎(スロット = index・空きは meshletIndex = 0xFFFFFFFF)。木の経路(§8)は密(件数 = hierarchyCounters[byte12])。
		RGBufferHandle deferredList{};     // uint2 {instanceIndex, meshletIndex} × capacity(相1 で occluded)
		bool deferredListIsCompact{ false };
		RGBufferHandle hierarchyDeferredArgs{}; // 木の経路の二相だけ: 相 2(退避の一覧の再判定)の起動引数(相 1 の BitScan が書く)
		// ノードの遮蔽(hierarchyNodeOcclusion)のときだけ: 相 1 で退避したノード uint2 {インスタンス, ノード}(件数 = hierarchyCounters[byte20])と、
		// 相 2 の再判定の起動引数(相 1 の BitScan が書く)、相 1 の定数(フレームの配列。相 2 の判定が LOD・視錐台の定数をそのまま使う)と段数。
		RGBufferHandle hierarchyDeferredNodes{};
		RGBufferHandle hierarchyDeferredNodeArgs{};
		const void* hierarchyPhase1Constants{ nullptr };
		uint32_t hierarchyLevelCount{ 0 };
		MeshStreamingFeedback hierarchyStreamingFeedback{}; // 相 2 の判定と印だけの走査が書く使用 / 要求のリスト(主ビューだけ)
		// ハイブリッド分類(uint/slot: 0=HW, 1=SW)。swPixelThreshold>0 のときだけ確保・書き込み。
		RGBufferHandle slotClass{};
		// 2 区画に詰めたとき(hybrid かつ詰める経路)だけ有効: 密リスト = [HW 担当][SW 担当]。HW ラスタは hwDispatchArgs で先頭から、
		// SW ラスタは swDispatchArgs で counters[byte16] から起動する(担当でない側の全数起動をしない。MeshletRevision.md B4-a)。
		// 無効なら従来どおり meshDispatchArgs で全数を起動し、分類の検査で読み飛ばす(occlusionDebug = 詰めない経路)。
		RGBufferHandle hwDispatchArgs{};
		RGBufferHandle swDispatchArgs{};
		// 主ビューの部分タイル処理だけ: swTileMarks が有効かつ 2 区画へ詰めるとき、相 1 の Scan が書く 32 B。
		// dispatch@0 / draw@16。SW が空なら dispatch.x / instanceCount = 0。無効なら消費側で引数を作る。
		RGBufferHandle swTileArgs{};
		// 階層カリングの経路だけ(256 B。MeshletHierarchyCull.md §8.2): [byte0] 葉の数 [byte4] 仕事の数(= 判定したスロット数)
		// [byte8] 生存 [byte12] 退避 [byte16] 復活(相 2)。統計・テスト用。
		RGBufferHandle hierarchyCounters{};
		uint32_t capacity{ 0 };
	};

	/** 二相 render-once の相2(AddDeferredCullPass)の出力。 */
	struct MeshletDeferredCullOutputs final
	{
		// 復活クラスタのリスト(デバッグ/テスト用。ラスタは密リストを使う)。従来の経路は疎(スロット = 相1の予約 index)、
		// 木の経路は密(件数 = 相 1 の hierarchyCounters[byte16]。{インスタンス, クラスタ})。
		RGBufferHandle revivedList{};
		// 相2 ラスタ用 dispatch 引数(グループ数 = 復活クラスタ数・2D タイル)。無効 = 相2なし。
		RGBufferHandle meshDispatchArgs{};
	};

	/**
	* メッシュレット GPU カリング(InstanceCull → Scan → VisibleListClear → MeshletCull)。
	* スロットは **決定的割り当て**(インスタンス順の base + LOD 内 index。アトミック追記なし):
	* 深度タイの勝者が描画順=スロット順で決まるため、決定性が絵のフレーム安定性に直結する。
	*
	* 描画は **1 コマンドの DispatchMeshIndirect**(グループ数 = 合計スロット数)。**1 グループ = 1 スロット**で、
	* スロット番号はメッシュシェーダの SV_GroupID がそのまま与える(頂点 ID からの逆算は存在しない)。
	* メッシュレット単位でカリングされたスロットは可視リストが {0, 0xFFFFFFFF} のまま残り、MS が
	* SetMeshOutputCounts(0, 0) で即終了する。
	* **空きマーカーを meshletIndex 側に置く**のは、{instanceIndex, meshletIndex} という形式が cook 済み
	* マテリアルの resolve DXIL(MaterialCooker が焼き込む)と共有する凍結契約だから(変えると再 cook まで
	* 法線/UV が壊れ、範囲外インスタンス読みで GPU クラッシュする)。
	* 空シーンは全パススキップ(capacity 0)。
	*/
	class ZNRENDERER_API MeshletCullPass final
	{
	public:
		MeshletCullPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~MeshletCullPass();

		MeshletCullPass(const MeshletCullPass&) = delete;
		MeshletCullPass& operator=(const MeshletCullPass&) = delete;

		[[nodiscard]] MeshletCullOutputs AddPasses(
			RenderGraph& graph, const MeshletScene& scene, const MeshletCullViewParams& view);

		/** AddMultiViewPasses の最大ビュー数(CSM 4 + 予備。ポイント 6 面を 1 括りにする分も許容)。 */
		static constexpr uint32_t kMaxMultiViews{ 8 };

		/**
		* **マルチコンテキスト一括カリング**(GDC2026 Anvil p41 の単一パス多コンテキストの Zen 版):
		* 複数シャドウビューのカリングチェーンを「ステージ毎に 1 つの RG パス × ビュー数 dispatch」へ融合する。
		* dispatch 数は同じだが、ステージ間バリア/パイプライン切替がビュー数ぶん → 1 回に減る
		* (カリングの固定費はディスパッチ間の依存ドレイン = MPH が 6→3 dispatch 削減で攻めたのと同じ項)。
		* 出力はビュー毎に独立した MeshletCullOutputs(AddPasses と同一契約)= ラスタ側は無改修。
		*
		* **制約**(シャドウビュー前提。破ると assert): twoPhaseDeferred なし・occlusionDebug なし。
		* ハイブリッド分類(swPixelThreshold > 0。影の SW ラスタ)は可。オクルージョン(単相。受光面再投影 HZB 等)は可。
		* 決定性は AddPasses と同一(ビュー毎に独立の決定的スロット+順序保存 compaction)。
		*/
		void AddMultiViewPasses(
			RenderGraph& graph, const MeshletScene& scene,
			Span<const MeshletCullViewParams> views, MeshletCullOutputs* outResults);

		/**
		* 二相 render-once の相2: 相1 の deferredList(occluded だったクラスタ)を hzb1 で再判定し、
		* 生き残り(= disoccluded)を**相1の密リスト末尾へ追記詰め**([n1, n1+n2)。順序保存=決定的)する。
		* 相2 ラスタは phase1.visibleList(密)+ 返り値の meshDispatchArgs(グループ数 = 復活数)+
		* slotBase = counters[byte8] で描く。hzb1View は hzb=hzb1・prevViewProj=現フレーム unjittered・
		* occlusionEnabled=true を持つこと。
		*/
		[[nodiscard]] MeshletDeferredCullOutputs AddDeferredCullPass(
			RenderGraph& graph, const MeshletScene& scene, const MeshletCullOutputs& phase1,
			const MeshletCullViewParams& hzb1View);

		/**
		* 診断(r.VisBuffer.OcclusionDebug 2。MeshletCookQuality.md §31): 遮蔽なしで描いた VisBuffer の画素を持つスロットに印を付け、
		* スロットの分類(数・三角形)とインスタンスの OR の度数を cull.occlusionProbe へ足す。cull.occlusionClass が無効なら何もしない。
		*/
		void AddOcclusionClassifyPasses(RenderGraph& graph, const MeshletScene& scene, const MeshletCullOutputs& cull,
			RGTextureHandle visBuffer, uint32_t width, uint32_t height);

	private:
		/** 相 1 が木の経路(deferredListIsCompact)のときの相 2(退避の一覧の再判定 + bit の詰めの追記)。 */
		[[nodiscard]] MeshletDeferredCullOutputs AddDeferredCullListPasses(
			RenderGraph& graph, const MeshletScene& scene, const MeshletCullOutputs& phase1, const MeshletCullViewParams& hzb1View);
		/** ノードの遮蔽(MeshletHierarchyCull.md §9)の相 2: 退避したノードを hzb1 で判定し直し、走査と判定を相 2 の bitset / 復活の一覧へ足す。 */
		void AddNodeRetestPasses(RenderGraph& graph, const MeshletScene& scene, const MeshletCullOutputs& phase1, const MeshletCullViewParams& hzb1View,
			RGBufferHandle hwBits2, RGBufferHandle survivors2);

		rhi::Device& _device;
		rhi::PipelineHandle _visibleListClearPipeline{};
		rhi::PipelineHandle _instanceCullPipeline{};
		rhi::PipelineHandle _scanPipeline{};
		rhi::PipelineHandle _countersClearPipeline{};
		rhi::PipelineHandle _slotFillPipeline{};
		// 段ごとの走査と bit の詰め(Docs/Design/MeshletHierarchyCull.md §8)。
		rhi::PipelineHandle _hierarchyClearPipeline{};
		rhi::PipelineHandle _auditMeshesPipeline{}; // 監査(CsMeshletAuditMeshes)
		rhi::PipelineHandle _hierarchySeedPipeline{};
		rhi::PipelineHandle _hierarchyLevelPipeline{};
		rhi::PipelineHandle _meshletCullWorkPipeline{};
		rhi::PipelineHandle _deferredCullListPipeline{};
		rhi::PipelineHandle _hierarchyRetestPipeline{}; // ノードの遮蔽の相 2 の入口(CsMeshletHierarchyRetestNodes)
		rhi::PipelineHandle _bitBlockScanPipeline{};
		rhi::PipelineHandle _bitScanPipeline{};
		rhi::PipelineHandle _bitScatterPipeline{};
		rhi::PipelineHandle _meshletCullPipeline{};
		rhi::PipelineHandle _deferredCullPipeline{};
		// スロット詰め(compaction): count(ブロック生存数)/ scan(排他プレフィックス+args 上書き)/
		// scatter(密リストへ順序保存で詰め)。単相・非 debug のときだけ使う。
		rhi::PipelineHandle _compactScanPipeline{};
		rhi::PipelineHandle _compactScatterPipeline{};
		rhi::PipelineHandle _classifyMarkPipeline{};
		rhi::PipelineHandle _classifyHistoPipeline{};
		rhi::PipelineHandle _classifyInstancesPipeline{};
	};
}
