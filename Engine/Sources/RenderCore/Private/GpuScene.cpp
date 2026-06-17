#include <ZnRenderCore/GpuScene.h>
#include <ZnCore/Containers/Span.h>

#include <ZnCore/AssertionMacros.h>

#include <algorithm>
#include <utility>

namespace zen
{
	GpuDrawBatch GpuDrawBatch::CreateIndexedIndirect(
		StringId inName,
		rhi::PipelineHandle inPipeline,
		rhi::BufferHandle inArgsBuffer,
		uint64_t inArgsOffset,
		uint32_t inMaxDrawCount,
		rhi::BufferHandle inCountBuffer,
		uint64_t inCountOffset,
		uint64_t inSortKey) noexcept
	{
		GpuDrawBatch batch{};
		batch.name = inName;
		batch.sortKey = inSortKey;
		batch.type = GpuDrawBatchType::DrawIndexedIndirect;
		batch.pipeline = inPipeline;
		batch.argsBuffer = inArgsBuffer;
		batch.argsOffset = inArgsOffset;
		batch.maxDrawCount = inMaxDrawCount;
		batch.countBuffer = inCountBuffer;
		batch.countOffset = inCountOffset;
		return batch;
	}

	GpuDrawBatch GpuDrawBatch::CreateIndirect(
		StringId inName,
		rhi::PipelineHandle inPipeline,
		rhi::BufferHandle inArgsBuffer,
		uint64_t inArgsOffset,
		uint32_t inMaxDrawCount,
		rhi::BufferHandle inCountBuffer,
		uint64_t inCountOffset,
		uint64_t inSortKey) noexcept
	{
		GpuDrawBatch batch{};
		batch.name = inName;
		batch.sortKey = inSortKey;
		batch.type = GpuDrawBatchType::DrawIndirect;
		batch.pipeline = inPipeline;
		batch.argsBuffer = inArgsBuffer;
		batch.argsOffset = inArgsOffset;
		batch.maxDrawCount = inMaxDrawCount;
		batch.countBuffer = inCountBuffer;
		batch.countOffset = inCountOffset;
		return batch;
	}

	void GpuDrawBatch::Execute(rhi::CommandContext& commandContext) const
	{
		if (pipeline.IsValid())
		{
			commandContext.SetPipeline(pipeline);
		}

		switch (type)
		{
		case GpuDrawBatchType::DrawIndirect:
			commandContext.DrawIndirect(
				argsBuffer,
				argsOffset,
				maxDrawCount,
				countBuffer,
				countOffset);
			break;
		case GpuDrawBatchType::DrawIndexedIndirect:
			commandContext.DrawIndexedIndirect(
				argsBuffer,
				argsOffset,
				maxDrawCount,
				countBuffer,
				countOffset);
			break;
		}
	}

	GpuSceneView::GpuSceneView() = default;
	GpuSceneView::~GpuSceneView() = default;

	GpuSceneView::GpuSceneView(GpuSceneViewDesc desc)
		: _desc{ desc }
	{
	}

	GpuSceneView::GpuSceneView(GpuSceneView&&) noexcept = default;
	GpuSceneView& GpuSceneView::operator=(GpuSceneView&&) noexcept = default;

	const GpuSceneViewDesc& GpuSceneView::GetDesc() const noexcept
	{
		return _desc;
	}

	void GpuSceneView::SetDesc(GpuSceneViewDesc desc) noexcept
	{
		_desc = desc;
	}

	StringId GpuSceneView::GetName() const noexcept
	{
		return _desc.name;
	}

	void GpuSceneView::SetName(StringId name) noexcept
	{
		_desc.name = name;
	}

	void GpuSceneView::SetViewport(const rhi::Viewport& viewport) noexcept
	{
		_desc.viewport = viewport;
		_desc.useViewport = true;
	}

	void GpuSceneView::ClearViewport() noexcept
	{
		_desc.useViewport = false;
	}

	void GpuSceneView::SetScissor(const rhi::ScissorRect& scissor) noexcept
	{
		_desc.scissor = scissor;
		_desc.useScissor = true;
	}

	void GpuSceneView::ClearScissor() noexcept
	{
		_desc.useScissor = false;
	}

	const GpuSceneViewResources& GpuSceneView::GetResources() const noexcept
	{
		return _resources;
	}

	void GpuSceneView::SetResources(const GpuSceneViewResources& resources) noexcept
	{
		_resources = resources;
	}

	void GpuSceneView::ReserveBatches(size_t count)
	{
		_batches.Reserve(count);
	}

	void GpuSceneView::ResetBatches() noexcept
	{
		_batches.Reset();
	}

	void GpuSceneView::AddBatch(const GpuDrawBatch& batch)
	{
		_batches.Add(batch);
	}

	void GpuSceneView::AddBatch(GpuDrawBatch&& batch)
	{
		_batches.Add(std::move(batch));
	}

	void GpuSceneView::SortBatches()
	{
		std::sort(
			_batches.begin(),
			_batches.end(),
			[](const GpuDrawBatch& lhs, const GpuDrawBatch& rhs)
			{
				return lhs.sortKey < rhs.sortKey;
			});
	}

	bool GpuSceneView::HasBatches() const noexcept
	{
		return !_batches.IsEmpty();
	}

	size_t GpuSceneView::GetBatchCount() const noexcept
	{
		return _batches.Num();
	}

	zen::Span<const GpuDrawBatch> GpuSceneView::GetBatches() const noexcept
	{
		return zen::Span<const GpuDrawBatch>{ _batches.GetData(), _batches.Num() };
	}

	zen::Span<GpuDrawBatch> GpuSceneView::GetMutableBatches() noexcept
	{
		return zen::Span<GpuDrawBatch>{ _batches.GetData(), _batches.Num() };
	}

	void GpuSceneView::ExecuteBatches(rhi::CommandContext& commandContext) const
	{
		if (_desc.useViewport)
		{
			commandContext.SetViewport(_desc.viewport);
		}
		if (_desc.useScissor)
		{
			commandContext.SetScissorRect(_desc.scissor);
		}

		for (const GpuDrawBatch& batch : _batches)
		{
			batch.Execute(commandContext);
		}
	}

	GpuScene::GpuScene() = default;
	GpuScene::~GpuScene() = default;

	GpuScene::GpuScene(GpuScene&&) noexcept = default;
	GpuScene& GpuScene::operator=(GpuScene&&) noexcept = default;

	const GpuSceneResources& GpuScene::GetResources() const noexcept
	{
		return _resources;
	}

	void GpuScene::SetResources(const GpuSceneResources& resources) noexcept
	{
		_resources = resources;
	}

	void GpuScene::ReserveViews(size_t count)
	{
		_views.Reserve(count);
	}

	GpuSceneViewHandle GpuScene::AddView(GpuSceneViewDesc desc)
	{
		const size_t index{ _views.Num() };
		_views.Emplace(desc);
		return GpuSceneViewHandle{ .index = static_cast<uint32_t>(index) };
	}

	void GpuScene::ResetViews() noexcept
	{
		_views.Reset();
	}

	bool GpuScene::HasViews() const noexcept
	{
		return !_views.IsEmpty();
	}

	size_t GpuScene::GetViewCount() const noexcept
	{
		return _views.Num();
	}

	GpuSceneView& GpuScene::GetView(GpuSceneViewHandle handle)
	{
		ZEN_ASSERT(handle.index < _views.Num());
		return _views[handle.index];
	}

	const GpuSceneView& GpuScene::GetView(GpuSceneViewHandle handle) const
	{
		ZEN_ASSERT(handle.index < _views.Num());
		return _views[handle.index];
	}

	zen::Span<const GpuSceneView> GpuScene::GetViews() const noexcept
	{
		return zen::Span<const GpuSceneView>{ _views.GetData(), _views.Num() };
	}

	zen::Span<GpuSceneView> GpuScene::GetMutableViews() noexcept
	{
		return zen::Span<GpuSceneView>{ _views.GetData(), _views.Num() };
	}

	GpuSceneView* GpuScene::FindView(StringId name) noexcept
	{
		for (GpuSceneView& view : _views)
		{
			if (view.GetName() == name)
			{
				return &view;
			}
		}
		return nullptr;
	}

	const GpuSceneView* GpuScene::FindView(StringId name) const noexcept
	{
		for (const GpuSceneView& view : _views)
		{
			if (view.GetName() == name)
			{
				return &view;
			}
		}
		return nullptr;
	}
}
