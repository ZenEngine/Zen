#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Containers/Span.h>
#include <cstdint>
#include <vector>

namespace zen::generated::targets::windows_dx12
{
	struct gProbeBakeCB; // ZenShaderCompiler 生成のパス定数ミラー(Passes/ProbeBake)
}

namespace zen
{
	class RayTracingScene;
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;

	/**
	* 適応プローブボリューム(gi.bakevolume)。ジオメトリ密度に応じて密度が変わるブリック方式の
	* プローブ格子を CPU で構築し、各プローブを DXR インライン RayQuery でベイクする
	* (Passes/ProbeBake.slang)。レイが可視性を運ぶため屋内で空の寄与が正しく消える。
	*
	* データ契約(消費側 = DeferredCommon.SampleProbeVolumeAdaptive):
	*   - インデックス格子: セル寸 = 3×最小間隔 の一様格子。エントリ = (brickIndex<<2)|level。
	*   - ブリックメタ: float4{ originWs, probeSpacingWs }。ブリック = 4×4×4 プローブ(範囲 3×spacing)。
	*     レベル l のプローブ間隔 = 最小間隔 × 3^l(L0=ジオメトリ隣接、L1=近傍、L2=空間)。
	*   - プローブプール: 416B/プローブ(SH9+validity+skyVisibility+virtual offset+深度モーメント)。ピンポン 2 面で多バウンス収束。
	*
	* リーク対策: ベイク側 = virtual offset(埋没プローブの押し出し)+ validity(裏面ヒット率)
	* + 深度モーメント(8×8 oct の平均距離/分散)。サンプル側 = 法線バイアス + validity 加重
	* + Chebyshev 可視性テスト(壁越しプローブの遮断。DDGI/Unity APV 相当)。
	*
	* 生産者(静的ベイク→将来はライブ更新/アセットロード)を差し替えても消費側は不変。
	*
	* **所有者は RenderScene**(焼いた結果はレベルのデータであって view の状態ではない)。同じシーンを描く
	* 全 view(4 分割/プレビュー/プローブキャプチャ)が 1 つのボリュームを共有し、パイプラインを作り直しても
	* 焼き上がりは残る。ベイクの駆動はエンジンフレーム 1 回(RayTracingNode::PrepareScene)。
	*
	* @TODO 代表ビュー: いまはボリューム全体を 1 回焼き切るだけで、カメラを見ていない。将来ライブ更新
	*       (カメラ近傍のプローブを優先して焼く/遠方をストリームアウトする)へ広げるときは、シーンに
	*       「代表ビュー」(通常はメインカメラ)を渡して更新順の優先度づけに使う必要がある。現時点では
	*       未対応 = どの view から見ても更新順は同じ。
	*/
	class GiProbeVolume final
	{
	public:
		GiProbeVolume(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~GiProbeVolume();

		GiProbeVolume(const GiProbeVolume&) = delete;
		GiProbeVolume& operator=(const GiProbeVolume&) = delete;

		/** ベイク済みボリュームを破棄して空 SH アンビエントへ戻す(gi.clearprobe)。 */
		void Clear()
		{
			_volumeReady = false;
			_volumeBaking = false;
			_poolSweepDone[0] = false;
			_poolSweepDone[1] = false;
			_dynamic = false;
			_dynamicCleared = false;
		}

		/**
		* コンソール要求(gi.bakevolume / gi.clearprobe)の取り込み。要求は世代カウンタなので、
		* 取りこぼしも二重消費も起きない(誰が最初にフレームを準備したかに依存しない)。
		* ベイク要求はジオメトリ範囲が要るので、true のとき呼び出し側が RequestVolumeBake を呼ぶ。
		*/
		[[nodiscard]] bool PollBakeRequest(float& outMinSpacing) noexcept;
		[[nodiscard]] bool PollClearRequest() noexcept;

		/** ジオメトリ範囲(インスタンスのワールド AABB)。占有セル判定と全体範囲の算出に使う。 */
		struct GeometryBounds final
		{
			Vector3f min{};
			Vector3f max{};
		};

		/**
		* 適応格子を構築してベイクを要求する。bounds = 各メッシュインスタンスのワールド AABB。
		* AABB が重なるセル=L0、近傍=L1、それ以遠=L2 のブリックを配置する。総プローブ数が上限を
		* 超える場合は最小間隔を自動で広げる。
		* ベイクは kBounceSweeps 回自動で繰り返す(スイープ n は n-1 の結果をヒット面の間接光源に
		* 使う=1 コマンドで多バウンス)。
		*/
		void RequestVolumeBake(Span<const GeometryBounds> bounds, float minSpacing);

		/**
		* 毎フレームの GPU データ準備。インデックス格子とブリックメタをトランジェントへ上げる
		* (ライティング/ベイク/デバッグ球が同じフレームデータを参照する)。レイアウト未構築なら no-op。
		* ライティングより前・RT シーン更新後に 1 回呼ぶこと。
		*/
		void PrepareFrame();

		/**
		* ヒット面を照らす点光源・スポットライト(シーンのライト feature が持つ GPU バッファと件数)。
		* 件数は kMaxLocalLightsPerHit で頭打ち(ヒット 1 点につきライトごとにシャドウレイを 1 本撃つため)。超えた分は評価されない。
		*/
		struct LocalLights final
		{
			uint32_t pointBufferSrv{ 0xFFFFFFFFu };
			uint32_t pointCount{ 0 };
			uint32_t spotBufferSrv{ 0xFFFFFFFFu };
			uint32_t spotCount{ 0 };
		};
		static constexpr uint32_t kMaxLocalLightsPerHit{ 16 }; // 点 + スポットの合計

		/**
		* ボリュームベイクのタイムスライス(1 フレーム kProbesPerFrame 個)。要求消化中のみパスを積む。
		* materials = ヒットのベースカラー・マスクの所在の読み先(MaterialSystem::GraphRef。無効 = 灰・不透明)。
		*/
		void AddVolumePass(RenderGraph& graph, const RayTracingScene& rtScene, const MaterialBufferRef& materials,
			uint32_t skyCubeSrv, const Vector3f& sunDirection, const Vector3f& sunIlluminance,
			const LocalLights& localLights);

		[[nodiscard]] bool HasPendingVolumeWork() const noexcept { return _volumeBaking; }

		// ---- 動的更新(r.GI.Dynamic。Docs/Design/DynamicGlobalIlluminationPlan.md D1〜D7) ----
		// 静的ベイク(全スイープで焼いて公開)とは別の状態。1 つのボリュームはどちらか一方を取る:
		//   - 動的: 正本 1 本を毎フレーム少しずつ更新し続ける(巡回)。ライト・形状の変化へ再ベイク操作なしに追従する。
		//   - 動的の開始 = 配置を構築して凍結し、正本をゼロで埋める。そこから各プローブの準備度が上がり、消費側は空 SH から連続に移る。
		//   - gi.bakevolume は静的へ切り替える(r.GI.Dynamic が 1 のままでも静的のまま)。動的へ戻すのは gi.clearprobe か、
		//     r.GI.Dynamic の入れ直し(0 → 1)。どちらも動的が履歴なしで始まり直す。
		/** r.GI.Dynamic が 1 か(シーンの opt-in = RenderScene::GiProbeBakeEnabled は呼び出し側が見る)。 */
		[[nodiscard]] static bool DynamicRequested() noexcept;
		/** 動的更新の配置の最小プローブ間隔(r.GI.Dynamic.MinSpacing)。 */
		[[nodiscard]] static float DynamicMinSpacing() noexcept;
		/** 静的の焼き上がりも、静的ベイクの進行も、動的更新も無い(= 動的更新を自動で始めてよい)。 */
		[[nodiscard]] bool IsEmpty() const noexcept { return !_dynamic && !_volumeBaking && !_volumeReady; }
		[[nodiscard]] bool IsDynamic() const noexcept { return _dynamic; }
		/**
		* 「動的更新を望むか」(CVar × シーンの opt-in)を毎フレーム渡す。偽 → 真へ変わったフレームだけ true を返す
		* (= r.GI.Dynamic を入れ直した。呼び出し側は静的の焼き上がりを破棄して動的を履歴なしから始める)。
		*/
		[[nodiscard]] bool NoteDynamicWanted(const bool wanted) noexcept
		{
			const bool risingEdge{ wanted && !_dynamicWantedLastFrame };
			_dynamicWantedLastFrame = wanted;
			return risingEdge;
		}
		/**
		* 配置を構築して動的更新を始める(bounds・minSpacing は RequestVolumeBake と同じ)。構築できなければ(ジオメトリ無し・上限超過)
		* 何も始めない(IsDynamic() は false のまま)。
		*/
		void StartDynamic(Span<const GeometryBounds> bounds, float minSpacing);
		/**
		* 動的更新の 1 フレームぶん(エンジンフレーム 1 回。view の数に依らない)。初回は正本のゼロ埋めだけを積む。
		* 以後は「更新(正本を読み、生の結果をステージングへ)→ 反映(ステージングを正本へ混ぜる)」を積む。
		*/
		void AddDynamicUpdatePasses(RenderGraph& graph, const RayTracingScene& rtScene, const MaterialBufferRef& materials,
			uint32_t skyCubeSrv, const Vector3f& sunDirection, const Vector3f& sunIlluminance, const LocalLights& localLights);
		/** 診断: 配置を採用した回数(静的ベイクの開始・動的更新の開始のたびに進む。拒否・スキップでは進まない)。 */
		[[nodiscard]] uint64_t LayoutGeneration() const noexcept { return _layoutGeneration; }
		/** 診断: 動的更新を積んだ回数(エンジンフレーム単位。複数 view でも増えないことをテストが確かめる)。 */
		[[nodiscard]] uint64_t DynamicUpdateFrames() const noexcept { return _dynamicUpdateFrames; }
		/** 診断: 全プローブが 1 回ずつ更新されるまでのフレーム数の上限(巡回の周期)。動的でなければ 0。 */
		[[nodiscard]] uint32_t DynamicCycleFrames() const noexcept { return _dynamic ? _dynamicCycleFrames : 0; }

		/** ライティングがサンプル可能か(ベイク完了 + フレームデータ準備済み)。 */
		[[nodiscard]] bool VolumeSampleReady() const noexcept { return _volumeReady && _frameDataValid; }
		[[nodiscard]] uint32_t IndexGridSrv() const noexcept { return _frameIndexGridSrv; }
		[[nodiscard]] uint32_t IndexGridOffsetBytes() const noexcept { return _frameIndexGridOffset; }
		[[nodiscard]] uint32_t BrickMetaSrv() const noexcept { return _frameBrickMetaSrv; }
		[[nodiscard]] uint32_t BrickMetaOffsetBytes() const noexcept { return _frameBrickMetaOffset; }
		[[nodiscard]] uint32_t PoolSrv() const;
		[[nodiscard]] const Vector3f& GridOrigin() const noexcept { return _gridOrigin; }
		[[nodiscard]] float CellSizeWs() const noexcept { return _cellSize; }
		[[nodiscard]] const uint32_t* CellCounts() const noexcept { return _cellCounts; }
		[[nodiscard]] float NormalBiasWs() const noexcept { return _minSpacing * 0.25f; }

		/**
		* プローブのデバッグ球(r.GI.ShowProbes)。各プローブ位置に SH で陰影づけした小球を描く
		* (半径=所属ブリックの間隔比例・validity 低は赤)。ベイク中も描く(進捗が見える)。
		* レイアウト未構築なら no-op。
		*/
		/**
		* exposureStateSrv / manualExposure = 無効マーカー(赤)を表示基準で描くための露出。
		* 状態バッファはこのフレームの後段(PostProcess)が書くので、ここで読むのは 1 フレーム前の値
		* (デバッグ表示なので遅れは問題にならない。パスは積まない = 適応を二重に進めない)。
		*/
		[[nodiscard]] RGTextureHandle AddDebugSpheresPass(RenderGraph& graph, RGTextureHandle sceneColor,
			RGTextureHandle sceneDepth, RenderView& view, uint32_t exposureStateSrv, float manualExposure);

	private:
		static constexpr uint32_t kProbesPerFrame{ 64 };      // タイムスライス(64×16384 レイ/フレーム)
		// 1 コマンドの自動スイープ回数。1 回目 = 直接光の反射と空だけ(ヒット面の間接光は 0)、2 回目以降が前回の結果を間接光源にする
		// = 3 回で「空 → 面 → 面」の 2 回反射まで入る(ヒット面へ空 SH を足していた頃の 2 回と同じ次数)。
		static constexpr uint32_t kBounceSweeps{ 3 };
		static constexpr uint32_t kProbesPerBrick{ 64 };      // 4×4×4
		static constexpr uint32_t kMaxIndexCellsPerAxis{ 64 };
		static constexpr uint32_t kMaxTotalProbes{ 65536 };   // プール上限 65536×416B ≈ 27MB
		static constexpr uint32_t kProbeStrideBytes{ 416 };   // SH9+validity+skyVis+offset+深度モーメント(8×8 oct)
		static constexpr uint32_t kInvalidCell{ 0xFFFFFFFFu };

		struct BrickMeta final
		{
			float origin[3];
			float spacing;
		};
		static_assert(sizeof(BrickMeta) == 16, "BrickMeta must match float4 in shaders");

		rhi::Device& _device;
		/** ベイクと動的更新が共有するトレースの定数(TLAS・空・太陽・ライト・配置)を詰める。書き先・レイ数・対象範囲は呼び出し側。 */
		void FillTraceConstants(generated::targets::windows_dx12::gProbeBakeCB& constants, const RayTracingScene& rtScene,
			uint32_t skyCubeSrv, const Vector3f& sunDirection, const Vector3f& sunIlluminance, const LocalLights& localLights);

		rhi::PipelineHandle _volumePipeline{};        // CsProbeVolumeBake
		rhi::PipelineHandle _clearPipeline{};         // CsProbeVolumeClear(動的: 正本のゼロ埋め)
		rhi::PipelineHandle _updatePipeline{};        // CsProbeVolumeUpdate(動的: トレース → ステージング)
		rhi::PipelineHandle _commitPipeline{};        // CsProbeVolumeCommit(動的: ステージング → 正本)
		rhi::PipelineHandle _debugSpheresPipeline{};  // GiProbeDebug(デバッグ球・HDR ラスタ)

		// CPU レイアウト(RequestVolumeBake が構築、PrepareFrame が毎フレームトランジェントへ上げる)。
		std::vector<uint32_t> _indexGrid;  // セル → (brickIndex<<2)|level
		std::vector<BrickMeta> _bricks;
		Vector3f _gridOrigin{};
		float _cellSize{ 3.0f };
		float _minSpacing{ 1.0f };
		uint32_t _cellCounts[3]{ 0, 0, 0 };

		// フレームデータ(トランジェント。毎フレーム PrepareFrame が更新)。
		bool _frameDataValid{ false };
		uint32_t _frameIndexGridSrv{ 0xFFFFFFFFu };
		uint32_t _frameIndexGridOffset{ 0 };
		uint32_t _frameBrickMetaSrv{ 0xFFFFFFFFu };
		uint32_t _frameBrickMetaOffset{ 0 };

		// プローブプール。ピンポン: front=消費(ライティング/デバッグ球/再ベイクの間接光源)、
		// back=ベイク書き込み。完了時にスワップ(再ベイク中も front の照明が生き続ける)。
		rhi::BufferHandle _pools[2]{};
		uint32_t _poolFront{ 0 };
		// その面が「1 スイープぶん書き終わった」中身を持っているか。ベイク中のデバッグ球が、まだ焼いて
		// いないプローブ(= 0 埋め = validity 0 = 赤)を「壁の中の無効プローブ」として見せないための印。
		bool _poolSweepDone[2]{ false, false };
		uint32_t _poolCapacityProbes{ 0 };
		uint32_t _totalProbes{ 0 };
		uint32_t _nextProbe{ 0 };
		uint32_t _sweepsRemaining{ 0 }; // 残りバウンススイープ(完了ごとにデクリメントし 0 で終了)
		bool _volumeBaking{ false };
		bool _volumeReady{ false };

		// 動的更新の状態。正本 = _pools[0](_poolFront = 0 固定)。ステージング = 1 フレームの更新上限ぶんの生の結果。
		// (_pools[1] は静的ベイク用に確保されたまま使わない。動的専用の確保へ分けるのは後続。)
		bool _dynamic{ false };
		bool _dynamicWantedLastFrame{ false };  // NoteDynamicWanted の前フレームの値
		bool _dynamicCleared{ false };          // 正本のゼロ埋めを積んだか(確保直後のメモリは不定 = 必ず埋めてから読む)
		rhi::BufferHandle _staging{};
		uint32_t _stagingCapacityProbes{ 0 };
		uint64_t _dynamicUpdateFrames{ 0 };
		uint32_t _dynamicCycleFrames{ 0 };      // 総数 ÷ 1 フレームの更新数(切り上げ)。開始時と毎回の更新で更新する
		uint64_t _layoutGeneration{ 0 };        // 配置を採用するたびに進む(拒否・スキップでは進まない)

		bool _debugSkipLogged{ false }; // デバッグ球を描けない理由の 1 回だけログ(状態が直れば戻る)
		bool _lightLimitLogged{ false }; // ライト件数が kMaxLocalLightsPerHit を超えたときの 1 回だけログ(収まれば戻る)

		// コンソール要求の消化済み世代(グローバルカウンタと比較する。シーンごとに 1 回ずつ取り込む)。
		// 生成時にその時点の世代で初期化する(コンストラクタ)= 要求は発行時に存在するシーンだけが受ける。0 で始めると、
		// 一度 gi.bakevolume を打った後に作ったシーン(後から開いたレベル・プレビュー以外の新しいシーン)が初回フレームで焼き始める。
		uint64_t _consumedBakeRequest{ 0 };
		uint64_t _consumedClearRequest{ 0 };
	};
}
