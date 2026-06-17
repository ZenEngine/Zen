#pragma once

#include <ZnRenderCore/RenderCoreApi.h>

#include <ZnCore/Containers/Array.h>
#include <ZnCore/Misc/StringId.h>
#include <ZnRhi/Rhi.h>

#include <cstdint>
#include <ZnCore/Containers/Span.h>

namespace zen
{
	struct GpuSceneResources final
	{
		rhi::BufferHandle instanceDataBuffer{};
		rhi::BufferHandle meshletDataBuffer{};
		rhi::BufferHandle materialDataBuffer{};
		rhi::BufferHandle transformDataBuffer{};

		uint32_t maxInstances{ 0 };
		uint32_t maxMeshlets{ 0 };
		uint32_t maxMaterials{ 0 };
	};

	struct GpuSceneViewResources final
	{
		rhi::BufferHandle visibleInstanceBuffer{};
		rhi::BufferHandle drawCommandBuffer{};
		rhi::BufferHandle drawCountBuffer{};
		rhi::BufferHandle materialBinBuffer{};
		rhi::TextureHandle visibilityBuffer{};

		uint32_t maxVisibleInstances{ 0 };
		uint32_t maxDrawCommands{ 0 };
	};

	enum class GpuDrawBatchType : uint8_t
	{
		DrawIndirect,
		DrawIndexedIndirect,
	};

	struct ZNRENDERCORE_API GpuDrawBatch final
	{
		StringId name{};
		uint64_t sortKey{ 0 };
		GpuDrawBatchType type{ GpuDrawBatchType::DrawIndexedIndirect };

		rhi::PipelineHandle pipeline{};
		rhi::BufferHandle argsBuffer{};
		uint64_t argsOffset{ 0 };
		uint32_t maxDrawCount{ 0 };
		rhi::BufferHandle countBuffer{};
		uint64_t countOffset{ 0 };

		[[nodiscard]] static GpuDrawBatch CreateIndexedIndirect(
			StringId name,
			rhi::PipelineHandle pipeline,
			rhi::BufferHandle argsBuffer,
			uint64_t argsOffset,
			uint32_t maxDrawCount,
			rhi::BufferHandle countBuffer = {},
			uint64_t countOffset = 0,
			uint64_t sortKey = 0) noexcept;

		[[nodiscard]] static GpuDrawBatch CreateIndirect(
			StringId name,
			rhi::PipelineHandle pipeline,
			rhi::BufferHandle argsBuffer,
			uint64_t argsOffset,
			uint32_t maxDrawCount,
			rhi::BufferHandle countBuffer = {},
			uint64_t countOffset = 0,
			uint64_t sortKey = 0) noexcept;

		void Execute(rhi::CommandContext& commandContext) const;
	};

	struct GpuSceneViewDesc final
	{
		StringId name{};
		rhi::Viewport viewport{};
		rhi::ScissorRect scissor{};
		bool useViewport{ false };
		bool useScissor{ false };
	};

	struct GpuSceneViewHandle final
	{
		uint32_t index{ 0xFFFFFFFFu };

		[[nodiscard]] constexpr bool IsValid() const noexcept { return index != 0xFFFFFFFFu; }
		[[nodiscard]] constexpr bool operator==(const GpuSceneViewHandle&) const noexcept = default;
	};

	class ZNRENDERCORE_API GpuSceneView final
	{
	public:
		GpuSceneView();
		~GpuSceneView();

		explicit GpuSceneView(GpuSceneViewDesc desc);

		GpuSceneView(const GpuSceneView&) = delete;
		GpuSceneView& operator=(const GpuSceneView&) = delete;
		GpuSceneView(GpuSceneView&&) noexcept;
		GpuSceneView& operator=(GpuSceneView&&) noexcept;

		[[nodiscard]] const GpuSceneViewDesc& GetDesc() const noexcept;
		void SetDesc(GpuSceneViewDesc desc) noexcept;

		[[nodiscard]] StringId GetName() const noexcept;
		void SetName(StringId name) noexcept;

		void SetViewport(const rhi::Viewport& viewport) noexcept;
		void ClearViewport() noexcept;

		void SetScissor(const rhi::ScissorRect& scissor) noexcept;
		void ClearScissor() noexcept;

		[[nodiscard]] const GpuSceneViewResources& GetResources() const noexcept;
		void SetResources(const GpuSceneViewResources& resources) noexcept;

		void ReserveBatches(size_t count);
		void ResetBatches() noexcept;
		void AddBatch(const GpuDrawBatch& batch);
		void AddBatch(GpuDrawBatch&& batch);
		void SortBatches();

		[[nodiscard]] bool HasBatches() const noexcept;
		[[nodiscard]] size_t GetBatchCount() const noexcept;
		[[nodiscard]] zen::Span<const GpuDrawBatch> GetBatches() const noexcept;
		[[nodiscard]] zen::Span<GpuDrawBatch> GetMutableBatches() noexcept;

		void ExecuteBatches(rhi::CommandContext& commandContext) const;

	private:
		GpuSceneViewDesc _desc{};
		GpuSceneViewResources _resources{};
		TArray<GpuDrawBatch> _batches{};
	};

	class ZNRENDERCORE_API GpuScene final
	{
	public:
		GpuScene();
		~GpuScene();

		GpuScene(const GpuScene&) = delete;
		GpuScene& operator=(const GpuScene&) = delete;
		GpuScene(GpuScene&&) noexcept;
		GpuScene& operator=(GpuScene&&) noexcept;

		[[nodiscard]] const GpuSceneResources& GetResources() const noexcept;
		void SetResources(const GpuSceneResources& resources) noexcept;

		void ReserveViews(size_t count);
		[[nodiscard]] GpuSceneViewHandle AddView(GpuSceneViewDesc desc);
		void ResetViews() noexcept;

		[[nodiscard]] bool HasViews() const noexcept;
		[[nodiscard]] size_t GetViewCount() const noexcept;
		[[nodiscard]] GpuSceneView& GetView(GpuSceneViewHandle handle);
		[[nodiscard]] const GpuSceneView& GetView(GpuSceneViewHandle handle) const;
		[[nodiscard]] zen::Span<const GpuSceneView> GetViews() const noexcept;
		[[nodiscard]] zen::Span<GpuSceneView> GetMutableViews() noexcept;
		[[nodiscard]] GpuSceneView* FindView(StringId name) noexcept;
		[[nodiscard]] const GpuSceneView* FindView(StringId name) const noexcept;

	private:
		GpuSceneResources _resources{};
		TArray<GpuSceneView> _views{};
	};
}
