#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/FrameGate.h>
#include <ZnRenderer/TerrainRenderResource.h>
#include <ZnRenderer/TerrainGenerationRef.h>
#include <ZnTerrainCook/Erosion.h> // TerrainErosionParams(CPU 参照と同じパラメータ型。純関数の型のみ)
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>
#include <cstdint>
#include <vector>

namespace zen
{
	class GpuUploadManager;
	class ShaderLibrary;
	class PsoCache;
	class RenderGraph;

	/**
	* 地形の**侵食ベイク**(ProceduralLandscape.md §3.1 Procedural 層 / §9 L7)。エディタの「Bake」= オフライン compute。
	* LOD0 の全体高さ場を 1 枚の R32F(W×H = sectorsX·256+1 × sectorsZ·256+1)に持ち、`Passes/TerrainErosion.slang` の
	* 液滴(水力)→ 熱侵食 → 差分化 を数フレームに分けて回す(CPU 参照 = ZnTerrainCook/Erosion.h。GPU が道具、CPU は参照)。
	*
	* 駆動: RenderScene が所有し、CollectNode が毎フレーム AddPasses を呼ぶ(TerrainEditSession と同じ場所)。
	* 液滴は**排他箱**のバッチで回す: 箱 = 一辺 2·reach + jitter の格子(reach = maxLifetime + ブラシ半径 + 2)、
	* 1 スレッド = 1 箱、箱内の液滴は中央 jitter² から出発して箱の外へは書かない = スレッド間で同じテクセルを触らず、
	* 場へ in-place で書ける(液滴 1 個の式は CPU 参照と同じ)。格子のオフセットはバッチごとにハッシュでずらす。
	* 1 フレームに液滴 kDropletsPerFrame 個(バッチ数上限 kMaxBatchesPerFrame)まで進め、液滴が尽きたら次フレームから
	* 熱侵食を 1 フレーム kMaxThermalIterationsPerFrame 反復ずつ、最後に差分化を 1 フレームで積む(1 フレーム 1 相。
	* 大きな地形/多い反復で 1 グラフが重くなりすぎないように)。進行はグラフが**実行されたとき**に確定し、差分化を含む
	* グラフの実行後に IsComplete() になる。最後のバッチは箱単位で切るので、実際の液滴数は
	* dropletCount を最大 1 バッチぶん超える。呼び側(EditorRuntime TerrainBrushSubsystem)は
	* 完了後に ReadbackSectorDelta(int16 257²。Procedural 層の保存差分)/ ReadbackSectorHeights(侵食後の高さ。
	* 物理と表示の更新用)をセクタごとに読む。読み戻しは完了時に 1 回だけ全体を同期読みしてキャッシュする。
	*
	* 場の組み立て: lod0Heights はセクタ 257² を record 採番順(z 外側 x 内側)に連結したもの(= product の物理 chunk /
	* ResTerrain::PhysicsHeights)。共有境界列は後のセクタが同じ値を持つので、単純に全体場へ書き重ねる(gather パスは不要)。
	*/
	class ZNRENDERER_API TerrainErosionBake final
	{
	public:
		static constexpr uint32_t kDropletsPerBox{ 32 };        // 出発領域が場に完全に入る箱の液滴数
		static constexpr uint32_t kDropletsPerFrame{ 16384 };   // 1 フレームの液滴数の目安(GPU 1 コマンドリストの重さ)
		static constexpr uint32_t kMaxBatchesPerFrame{ 256 };
		static constexpr uint32_t kMaxThermalIterationsPerFrame{ 16 }; // 熱侵食の 1 フレームの反復上限(全面 dispatch × 反復)
		static constexpr uint32_t kMaxBrushRadius{ 8 };         // TerrainErosion.slang kMaxBrushRadius と同値

		/** 液滴 1 バッチの箱格子(PlanBatch の結果。シェーダの出発領域と同じ整数式)。 */
		struct DropletBatchPlan final
		{
			int32_t boxOriginX{ 0 };
			int32_t boxOriginZ{ 0 };
			uint32_t boxesX{ 0 };
			uint32_t boxesZ{ 0 };
			uint32_t boxSize{ 0 };
			uint32_t reach{ 0 };
			uint32_t jitter{ 0 };
			uint32_t dropletCount{ 0 }; // このバッチで実際に回る液滴数
		};
		/** バッチ batchIndex の箱格子を決める(純関数。テストと AddPasses が共用)。 */
		[[nodiscard]] static DropletBatchPlan PlanBatch(uint32_t width, uint32_t height, const TerrainErosionParams& params, uint32_t batchIndex);

		TerrainErosionBake(rhi::Device& device, GpuUploadManager& uploads, ShaderLibrary& shaders, PsoCache& psoCache);
		~TerrainErosionBake();
		TerrainErosionBake(const TerrainErosionBake&) = delete;
		TerrainErosionBake& operator=(const TerrainErosionBake&) = delete;

		/**
		* ベイク開始(進行中なら破棄して始め直す)。heightUnit = 出力差分の int16 1 単位(m。Procedural 層の HeightUnit)。
		* 失敗(セクタ数 0 / 高さ不足)は false。
		*/
		[[nodiscard]] bool Begin(const TerrainRenderResource& terrain, Span<const float> lod0Heights,
			const TerrainErosionParams& params, float heightUnit);
		/** 世代を保持して開始(通常経路)。ベイクが生きている間その世代は破棄されない(ResourceGenerationSwap.md §2.6)。 */
		[[nodiscard]] bool Begin(TerrainGenerationRef hold, Span<const float> lod0Heights,
			const TerrainErosionParams& params, float heightUnit);
		void End();
		[[nodiscard]] bool IsActive() const noexcept { return _state.phase != Phase::Idle; }
		[[nodiscard]] bool IsComplete() const noexcept { return _state.phase == Phase::Complete; }
		/** 進捗 0..1(液滴の消化率。熱侵食/差分化は最後のフレームに含む)。 */
		[[nodiscard]] float Progress() const noexcept;
		[[nodiscard]] const TerrainRenderResource* Terrain() const noexcept { return _terrain; }
		[[nodiscard]] uint32_t SectorsX() const noexcept { return _sectorsX; }
		[[nodiscard]] uint32_t SectorsZ() const noexcept { return _sectorsZ; }
		[[nodiscard]] uint32_t Width() const noexcept { return _width; }
		[[nodiscard]] uint32_t Height() const noexcept { return _height; }

		/**
		* 進行中なら今フレームぶんのパスを積む(完了/未開始は no-op)。**フレームに 1 回**(同一 frameIndex の
		* 再呼び出し = 2 つ目以降の view は no-op。FrameGate)。進行はグラフの実行後に確定する。
		*/
		void AddPasses(RenderGraph& graph, uint64_t frameIndex);
		/** ゲート無し版(テスト/オフライン駆動: 呼び側が 1 回ごとにグラフを実行する)。 */
		void AddPasses(RenderGraph& graph);

		/** 完了後: セクタの Procedural 層差分(int16 257²、後 − 前)。未完了は false。 */
		[[nodiscard]] bool ReadbackSectorDelta(uint32_t sectorX, uint32_t sectorZ, std::vector<int16_t>& out);
		/** 完了後: セクタの侵食後高さ(float32 257²)。未完了は false。 */
		[[nodiscard]] bool ReadbackSectorHeights(uint32_t sectorX, uint32_t sectorZ, std::vector<float>& out);

		/** セクタ連結(257² × n)→ 全体場 W×H(共有境界は後勝ち = 同値)。純関数(テストと Begin が共用)。 */
		static void GatherGlobalField(Span<const float> lod0Heights, uint32_t sectorsX, uint32_t sectorsZ, std::vector<float>& out);

	private:
		enum class Phase : uint8_t { Idle, Droplets, Thermal, ToDelta, Complete };
		/** 進行状態(記録時は作業コピーを進め、グラフの実行後にまとめて確定する)。 */
		struct BakeState final
		{
			Phase phase{ Phase::Idle };
			bool fieldReady[2]{};  // 場テクスチャが SrvPixel(アップロード済み or 実行済みグラフが import した)
			bool deltaReady{ false };
			uint32_t dropletsDone{ 0 };
			uint32_t batchIndex{ 0 };
			uint32_t dropletSlots{ 0 }; // 液滴 index の払い出し(ハッシュの入力)
			uint32_t thermalDone{ 0 };
			uint32_t fieldIndex{ 0 };   // 現在の場(ダブルバッファ)
		};
		void DestroyTextures();
		[[nodiscard]] bool EnsureReadback();
		[[nodiscard]] std::vector<std::byte> ReadbackTexture(rhi::TextureHandle texture, uint32_t bytesPerPixel);
		template<class T>
		void SliceSector(const std::vector<T>& field, uint32_t sectorX, uint32_t sectorZ, std::vector<T>& out) const;

		rhi::Device& _device;
		GpuUploadManager& _uploads;
		rhi::PipelineHandle _dropletsPipeline{};
		rhi::PipelineHandle _thermalPipeline{};
		rhi::PipelineHandle _toDeltaPipeline{};

		const TerrainRenderResource* _terrain{ nullptr };
		TerrainGenerationRef _hold{}; // 使っている世代の保持(空 = 所有者管理)
		TerrainErosionParams _params{};
		float _heightUnit{ 0.01f };
		uint32_t _sectorsX{ 0 };
		uint32_t _sectorsZ{ 0 };
		uint32_t _width{ 0 };
		uint32_t _height{ 0 };
		BakeState _state{};
		uint32_t _serial{ 0 };      // Begin/End ごとに進む(実行後コールバックが別セッションへ確定しないように)
		FrameGate _passGate{};

		rhi::TextureHandle _field[2]{};
		rhi::TextureHandle _before{};
		rhi::TextureHandle _delta{};
		uint32_t _fieldSrv[2]{ 0xFFFFFFFFu, 0xFFFFFFFFu };
		uint32_t _beforeSrv{ 0xFFFFFFFFu };

		bool _readbackDone{ false };
		std::vector<int16_t> _deltaCpu{};
		std::vector<float> _afterCpu{};
	};
}
