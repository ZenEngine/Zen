#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/TextureStreamer.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRhi/VideoMemoryBreakdown.h>
#include <ZnCore/DateTime.h>
#include <ZnCore/Strings/String.h>
#include <cstdint>

namespace zen
{
	/**
	* GPU メモリのダンプ(JSON。形式 "zen.gpu-memory" 版 1。Docs/Design/GpuMemoryView.md §4)の入力。
	* どの数字もバックエンド(D3D12 / 将来の別 API)に依らない形で持つ: RHI の VideoMemoryBreakdown(全件)・
	* RenderGraph の一時リソースのプール・テクスチャのストリーミング。無いものは null(その節を書かない)。
	*/
	struct GpuMemoryDumpInput final
	{
		const rhi::VideoMemoryBreakdown* breakdown{ nullptr };               // 必須(CollectVideoMemoryBreakdown(UINT32_MAX) = 全件)
		const RenderGraphResourcePool::MemoryStats* transient{ nullptr };     // RenderGraph の一時リソース(無ければ null)
		const TextureStreamer::Stats* streaming{ nullptr };                   // テクスチャのストリーミング(無ければ null)
		uint64_t frameIndex{ 0 };
		DateTime capturedAt{};
		String backend{};                                                      // 例 "d3d12" / "null"(表示用。読み手は値で分岐しない)
	};

	/** ダンプの JSON を組み立てる。失敗(JSON 生成の失敗)なら空文字列。 */
	[[nodiscard]] ZNRENDERER_API String BuildGpuMemoryDumpJson(const GpuMemoryDumpInput& input);
}
