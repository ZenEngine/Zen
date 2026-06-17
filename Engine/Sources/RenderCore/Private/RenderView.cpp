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

	size_t RenderView::GetDrawPacketCount() const noexcept
	{
		return _drawPackets.Num();
	}

	bool RenderView::HasDrawPackets() const noexcept
	{
		return !_drawPackets.IsEmpty();
	}

	void RenderView::ReserveDrawPackets(size_t count)
	{
		_drawPackets.Reserve(count);
	}

	void RenderView::ResetDrawPackets() noexcept
	{
		_drawPackets.Reset();
	}

	void RenderView::AddDrawPacket(const DrawPacket& packet)
	{
		_drawPackets.Add(packet);
	}

	void RenderView::AddDrawPacket(DrawPacket&& packet)
	{
		_drawPackets.Add(std::move(packet));
	}

	zen::Span<const DrawPacket> RenderView::GetDrawPackets() const noexcept
	{
		return zen::Span<const DrawPacket>{ _drawPackets.GetData(), _drawPackets.Num() };
	}

	zen::Span<DrawPacket> RenderView::GetMutableDrawPackets() noexcept
	{
		return zen::Span<DrawPacket>{ _drawPackets.GetData(), _drawPackets.Num() };
	}

	void RenderView::SortDrawPackets()
	{
		std::sort(
			_drawPackets.begin(),
			_drawPackets.end(),
			[](const DrawPacket& lhs, const DrawPacket& rhs)
			{
				return lhs.sortKey < rhs.sortKey;
			});
	}

	void RenderView::ExecuteDrawPackets(rhi::CommandContext& commandContext) const
	{
		if (_desc.useViewport)
		{
			commandContext.SetViewport(_desc.viewport);
		}
		if (_desc.useScissor)
		{
			commandContext.SetScissorRect(_desc.scissor);
		}

		for (const DrawPacket& packet : _drawPackets)
		{
			packet.Execute(commandContext);
		}
	}
}
