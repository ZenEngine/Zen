#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <array>
#include <cstdint>

namespace zen
{
	class MeshletScene;
	class PsoCache;
	class RenderGraph;
	class ShaderLibrary;
	struct MeshletCullOutputs;

	/**
	* メッシュレットの描画量の計数(デバッグ。`stats.Meshlet N` で N フレームごとの平均をログへ出す。0 = 何も積まない)。
	* 主ビューの相 1 / 相 2 と CSM のカスケードごとに、可視クラスタ数・三角形数(内訳: SW 担当・Masked)を GPU で数え、
	* MaxFramesInFlight フレーム遅れで読み戻す(UE との描画量の比較用。Docs/Design/MeshletShadowMasked.md)。
	* 1 つの描画パイプラインの主ビューを想定する(複数の主ビューがあると同じフレームの値が混ざる)。
	*/
	class ZNRENDERER_API MeshletStats final
	{
	public:
		enum class Slot : uint32_t
		{
			MainPhase1 = 0,
			MainPhase2,
			Cascade0,
			Cascade1,
			Cascade2,
			Cascade3,
			Count,
		};
		// [0..7] = MeshletStats.slang の計数、[8] 葉の数 / [9] 判定した仕事の数(階層カリングのカウンタの写し。木の経路だけ)、
		// [10] 根のクラスタ / [11] 根の三角形(MeshletStats.slang)。
		static constexpr uint32_t kValuesPerSlot{ 12 };

		MeshletStats(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~MeshletStats();

		MeshletStats(const MeshletStats&) = delete;
		MeshletStats& operator=(const MeshletStats&) = delete;

		/** stats.Meshlet が有効か(無効なら呼び出し側は AddCount を積まない)。 */
		[[nodiscard]] static bool Enabled();

		/** フレームの頭で呼ぶ: MaxFramesInFlight 前の結果を読んで集計し、N フレームごとにログへ出す。 */
		void BeginFrame(uint64_t frameIndex);

		/**
		* 可視リストの範囲を数えるパスを積む。rangeArgs = 範囲の DispatchMesh 引数(グループ数 = 要素数)、appendRange = 先頭を
		* counters[byte8] にする(相 2)、swSplit = 可視リストが [HW][SW] の 2 区画(先頭からの index >= counters[byte16] が SW)。
		*/
		void AddCount(RenderGraph& graph, const MeshletScene& scene, const MeshletCullOutputs& cull,
			RGBufferHandle rangeArgs, bool appendRange, bool swSplit, Slot slot);

	private:
		static constexpr uint32_t kSlotCount{ static_cast<uint32_t>(Slot::Count) };

		rhi::Device& _device;
		rhi::PipelineHandle _clearPipeline{};
		rhi::PipelineHandle _countPipeline{};
		rhi::BufferHandle _readback{}; // MaxFramesInFlight × kSlotCount × 8 uint
		uint64_t _frameIndex{ 0 };
		std::array<uint32_t, rhi::MaxFramesInFlight> _writtenMask{};   // フレームのリングの位置ごとに書いたスロット
		std::array<uint64_t, rhi::MaxFramesInFlight> _writtenFrame{};  // そのリングの位置を書いたフレーム + 1
		std::array<std::array<uint64_t, kValuesPerSlot>, kSlotCount> _sums{};
		std::array<uint32_t, kSlotCount> _samples{};
		uint32_t _framesAccumulated{ 0 };
		// MeshletScene のバケット構成(AddCount が最後に見た値。ログは BeginFrame で出すので持ち越す)。
		// masked = VisBufferRaster が opaque に加えて起動するバケット毎の DispatchMeshIndirect の本数、twoSided = cull None の別起動の有無。
		uint32_t _liveBucketCount{ 0 };
		uint32_t _maskedBucketCount{ 0 };
		bool _hasTwoSidedBuckets{ false };
	};
}
