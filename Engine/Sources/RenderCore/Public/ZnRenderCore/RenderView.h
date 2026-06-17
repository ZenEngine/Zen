#pragma once

#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderCoreApi.h>

#include <ZnCore/Containers/Array.h>
#include <ZnCore/Misc/StringId.h>

#include <ZnCore/Containers/Span.h>

namespace zen
{
	struct RenderViewDesc final
	{
		StringId name{};
		rhi::Viewport viewport{};
		rhi::ScissorRect scissor{};
		bool useViewport{ false };
		bool useScissor{ false };
	};

	// O3DEのView/DrawPacket収集に近い、RenderCore側のview単位描画リスト。
	// RenderGraph/RHIの公開APIは変えず、RenderGraph pass内でExecuteDrawPacketsするための中間表現。
	class ZNRENDERCORE_API RenderView final
	{
	public:
		RenderView();
		~RenderView();

		explicit RenderView(RenderViewDesc desc);

		RenderView(const RenderView&) = delete;
		RenderView& operator=(const RenderView&) = delete;
		RenderView(RenderView&&) noexcept;
		RenderView& operator=(RenderView&&) noexcept;

		[[nodiscard]] const RenderViewDesc& GetDesc() const noexcept;
		void SetDesc(RenderViewDesc desc) noexcept;

		[[nodiscard]] StringId GetName() const noexcept;
		void SetName(StringId name) noexcept;

		void SetViewport(const rhi::Viewport& viewport) noexcept;
		void ClearViewport() noexcept;

		void SetScissor(const rhi::ScissorRect& scissor) noexcept;
		void ClearScissor() noexcept;

		[[nodiscard]] size_t GetDrawPacketCount() const noexcept;
		[[nodiscard]] bool HasDrawPackets() const noexcept;

		void ReserveDrawPackets(size_t count);
		void ResetDrawPackets() noexcept;

		void AddDrawPacket(const DrawPacket& packet);
		void AddDrawPacket(DrawPacket&& packet);

		[[nodiscard]] zen::Span<const DrawPacket> GetDrawPackets() const noexcept;
		[[nodiscard]] zen::Span<DrawPacket> GetMutableDrawPackets() noexcept;

		void SortDrawPackets();
		void ExecuteDrawPackets(rhi::CommandContext& commandContext) const;

	private:
		RenderViewDesc _desc{};
		TArray<DrawPacket> _drawPackets{};
	};
}
