#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Containers/Span.h>
#include <cstdint>
#include <vector>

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
	*/
	class ProbeBakePass final
	{
	public:
		ProbeBakePass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~ProbeBakePass();

		ProbeBakePass(const ProbeBakePass&) = delete;
		ProbeBakePass& operator=(const ProbeBakePass&) = delete;

		/** ベイク済みボリュームを破棄して空 SH アンビエントへ戻す(gi.clearprobe)。 */
		void Clear()
		{
			_volumeReady = false;
			_volumeBaking = false;
		}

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
		* 使う=1 コマンドで多バウンス。Unity/UE のベイクと同じ体験)。
		*/
		void RequestVolumeBake(Span<const GeometryBounds> bounds, float minSpacing);

		/**
		* 毎フレームの GPU データ準備。インデックス格子とブリックメタをトランジェントへ上げる
		* (ライティング/ベイク/デバッグ球が同じフレームデータを参照する)。レイアウト未構築なら no-op。
		* ライティングより前・RT シーン更新後に 1 回呼ぶこと。
		*/
		void PrepareFrame();

		/** ボリュームベイクのタイムスライス(1 フレーム kProbesPerFrame 個)。要求消化中のみパスを積む。 */
		void AddVolumePass(RenderGraph& graph, const RayTracingScene& rtScene, uint32_t skyCubeSrv,
			uint32_t fallbackShSrv, const Vector3f& sunDirection, const Vector3f& sunIlluminance);

		[[nodiscard]] bool HasPendingVolumeWork() const noexcept { return _volumeBaking; }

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
		[[nodiscard]] RGTextureHandle AddDebugSpheresPass(RenderGraph& graph, RGTextureHandle sceneColor,
			RGTextureHandle sceneDepth, RenderView& view);

	private:
		static constexpr uint32_t kProbesPerFrame{ 64 };      // タイムスライス(64×16384 レイ/フレーム)
		static constexpr uint32_t kBounceSweeps{ 2 };         // 1 コマンドの自動バウンス回数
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
		rhi::PipelineHandle _volumePipeline{};        // CsProbeVolumeBake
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
		uint32_t _poolCapacityProbes{ 0 };
		uint32_t _totalProbes{ 0 };
		uint32_t _nextProbe{ 0 };
		uint32_t _sweepsRemaining{ 0 }; // 残りバウンススイープ(完了ごとにデクリメントし 0 で終了)
		bool _volumeBaking{ false };
		bool _volumeReady{ false };
	};
}
