#include <ZnCore/Misc/StringId.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnRenderCore/DrawList.h>
#include <ZnCore/Containers/Array.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnCore/Containers/Span.h>

#include <algorithm>
#include <cstddef>
#include <utility>

namespace zen
{
	RenderView::RenderView() = default;
	RenderView::~RenderView() = default;

	RenderView::RenderView(RenderViewDesc desc)
		: _desc{ desc }
	{
	}

	RenderView::RenderView(RenderView&&) noexcept = default;
	RenderView& RenderView::operator=(RenderView&&) noexcept = default;

	const RenderViewDesc& RenderView::GetDesc() const noexcept
	{
		return _desc;
	}

	void RenderView::SetDesc(RenderViewDesc desc) noexcept
	{
		_desc = desc;
	}

	StringId RenderView::GetName() const noexcept
	{
		return _desc.name;
	}

	void RenderView::SetName(StringId name) noexcept
	{
		_desc.name = name;
	}

	void RenderView::SetViewport(const rhi::Viewport& viewport) noexcept
	{
		_desc.viewport = viewport;
		_desc.useViewport = true;
	}

	void RenderView::ClearViewport() noexcept
	{
		_desc.useViewport = false;
	}

	void RenderView::SetScissor(const rhi::ScissorRect& scissor) noexcept
	{
		_desc.scissor = scissor;
		_desc.useScissor = true;
	}

	void RenderView::ClearScissor() noexcept
	{
		_desc.useScissor = false;
	}

	namespace
	{
		[[nodiscard]] constexpr size_t ListIndex(DrawListTag tag) noexcept
		{
			return static_cast<size_t>(tag);
		}
	}

	size_t RenderView::GetDrawPacketCount(DrawListTag tag) const noexcept
	{
		return _drawLists[ListIndex(tag)].Num();
	}

	bool RenderView::HasDrawPackets(DrawListTag tag) const noexcept
	{
		return !_drawLists[ListIndex(tag)].IsEmpty();
	}

	void RenderView::ReserveDrawPackets(DrawListTag tag, size_t count)
	{
		_drawLists[ListIndex(tag)].Reserve(count);
	}

	void RenderView::ResetDrawPackets() noexcept
	{
		for (TArray<DrawPacket>& list : _drawLists)
		{
			list.Reset();
		}
	}

	void RenderView::AddDrawPacket(DrawListTag tag, const DrawPacket& packet)
	{
		_drawLists[ListIndex(tag)].Add(packet);
	}

	void RenderView::AddDrawPacket(DrawListTag tag, DrawPacket&& packet)
	{
		_drawLists[ListIndex(tag)].Add(std::move(packet));
	}

	zen::Span<const DrawPacket> RenderView::GetDrawList(DrawListTag tag) const noexcept
	{
		const TArray<DrawPacket>& list{ _drawLists[ListIndex(tag)] };
		return zen::Span<const DrawPacket>{ list.GetData(), list.Num() };
	}

	void RenderView::SortDrawList(DrawListTag tag)
	{
		TArray<DrawPacket>& list{ _drawLists[ListIndex(tag)] };
		std::sort(
			list.begin(),
			list.end(),
			[](const DrawPacket& lhs, const DrawPacket& rhs)
			{
				return lhs.sortKey < rhs.sortKey;
			});
	}

	void RenderView::ExecuteDrawList(DrawListTag tag, rhi::CommandContext& commandContext) const
	{
		if (_desc.useViewport)
		{
			commandContext.SetViewport(_desc.viewport);
		}
		if (_desc.useScissor)
		{
			commandContext.SetScissorRect(_desc.scissor);
		}

		for (const DrawPacket& packet : _drawLists[ListIndex(tag)])
		{
			packet.Execute(commandContext);
		}
	}
}
