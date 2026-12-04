#include <ZnRhi/RhiFwd.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnCore/Containers/Span.h>

#include <algorithm>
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

	const RenderViewDesc& RenderView::GetDesc() const
	{
		return _desc;
	}

	void RenderView::SetDesc(RenderViewDesc desc)
	{
		_desc = desc;
	}

	StringId RenderView::GetName() const
	{
		return _desc.name;
	}

	void RenderView::SetName(StringId name)
	{
		_desc.name = name;
	}

	void RenderView::SetViewport(const rhi::Viewport& viewport)
	{
		_desc.viewport = viewport;
		_desc.useViewport = true;
	}

	void RenderView::ClearViewport()
	{
		_desc.useViewport = false;
	}

	void RenderView::SetScissor(const rhi::ScissorRect& scissor)
	{
		_desc.scissor = scissor;
		_desc.useScissor = true;
	}

	void RenderView::ClearScissor()
	{
		_desc.useScissor = false;
	}

	namespace
	{
		[[nodiscard]] size_t ListIndex(DrawListTag tag) noexcept
		{
			ZEN_EXPECTS(tag.IsValid());
			return tag.Index();
		}
	}

	size_t RenderView::NumDrawPackets(DrawListTag tag) const
	{
		return _drawLists[ListIndex(tag)].Num();
	}

	bool RenderView::HasDrawPackets(DrawListTag tag) const
	{
		return !_drawLists[ListIndex(tag)].IsEmpty();
	}

	void RenderView::ReserveDrawPackets(DrawListTag tag, size_t count)
	{
		_drawLists[ListIndex(tag)].Reserve(count);
	}

	void RenderView::ResetDrawPackets()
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

	zen::Span<const DrawPacket> RenderView::GetDrawList(DrawListTag tag) const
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
