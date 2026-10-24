#pragma once
#include <ZnRhi/RhiApi.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>
#include <ZnCore/Containers/Span.h>

namespace zen::rhi
{
	class DeviceNull;

	/**
	* Null RHI のコマンド記録コンテキスト。全てのコマンドは no-op。
	* D3D12 版と同じ公開サーフェスを持ち、描画コードがそのままコンパイルできるようにする。
	*/
	class ZNRHI_API CommandContextNull final
	{
	public:
		CommandContextNull(DeviceNull& device, CommandQueueType queueType)
			: _device{ device }
			, _queueType{ queueType }
		{
		}

		CommandContextNull(const CommandContextNull&) = delete;
		CommandContextNull& operator=(const CommandContextNull&) = delete;

		//------------------------------------------------------------------
		// パイプライン・バインディング
		//------------------------------------------------------------------

		void SetPipeline(PipelineHandle) {}
		void RestoreGlobalBindings() {}

		void SetPushConstants(const void*, uint32_t, uint32_t = 0) {}

		template<typename T>
		void SetPushConstants(const T& data)
		{
			static_assert(sizeof(T) % 4 == 0, "Push constants must be 4-byte aligned.");
			static_assert(sizeof(T) <= MaxRootSignatureDwords * 4, "Push constants exceed the root signature budget.");
			SetPushConstants(&data, sizeof(T) / 4);
		}

		void SetRootConstantBuffer(uint32_t, GpuVirtualAddress) {}
		void SetIndexBuffer(GpuVirtualAddress, uint64_t, IndexFormat) {}
		void SetViewport(const Viewport&) {}
		void SetScissorRect(const ScissorRect&) {}
		void SetStencilReference(uint8_t) {}

		//------------------------------------------------------------------
		// レンダリング
		//------------------------------------------------------------------

		void BeginRendering(const RenderingInfo&) {}
		void EndRendering() {}

		void Draw(uint32_t, uint32_t = 1, uint32_t = 0, uint32_t = 0) {}
		void DrawIndexed(uint32_t, uint32_t = 1, uint32_t = 0, int32_t = 0, uint32_t = 0) {}
		void Dispatch(uint32_t, uint32_t = 1, uint32_t = 1) {}
		void DispatchMesh(uint32_t, uint32_t = 1, uint32_t = 1) {}

		void DrawIndirect(BufferHandle, uint64_t, uint32_t, BufferHandle = {}, uint64_t = 0) {}
		void DrawIndexedIndirect(BufferHandle, uint64_t, uint32_t, BufferHandle = {}, uint64_t = 0) {}
		void DispatchIndirect(BufferHandle, uint64_t) {}
		void DispatchMeshIndirect(BufferHandle, uint64_t, uint32_t = 1) {}

		// レイトレース加速構造(no-op)
		void BuildBlas(AccelStructHandle, zen::Span<const BlasVertexSource> = {}) {}
		void UpdateBlas(AccelStructHandle, zen::Span<const BlasVertexSource> = {}) {}
		void CopyBlasCompacted(AccelStructHandle, AccelStructHandle) {}
		void BuildTlas(AccelStructHandle, zen::Span<const TlasInstance>) {}

		//------------------------------------------------------------------
		// バリア
		//------------------------------------------------------------------

		void Barrier(zen::Span<const GlobalBarrier>) {}
		void Barrier(const GlobalBarrier&) {}
		void Barrier(PipelineAccess, PipelineAccess) {}

		void TextureLayoutBarrier(zen::Span<const TextureBarrier>) {}
		void TextureLayoutBarrier(const TextureBarrier&) {}
		void TextureLayoutBarrierBegin(zen::Span<const TextureBarrier>) {}
		void TextureLayoutBarrierEnd(zen::Span<const TextureBarrier>) {}

		//------------------------------------------------------------------
		// コピー
		//------------------------------------------------------------------

		void CopyBuffer(BufferHandle, uint64_t, BufferHandle, uint64_t, uint64_t) {}
		void CopyBufferToTexture(TextureHandle, uint32_t, uint32_t, BufferHandle, uint64_t) {}
		void CopyTextureToBuffer(BufferHandle, uint64_t, TextureHandle, uint32_t, uint32_t) {}
		void ClearSamplerFeedback(SamplerFeedbackHandle) {}
		void ResolveSamplerFeedback(SamplerFeedbackHandle, TextureHandle, PipelineAccess, PipelineAccess) {}
		void CopyTexture(TextureHandle, TextureHandle) {}
		void CopyBufferToTexture(TextureHandle, const TextureCopyRegion&, BufferHandle, uint64_t) {}
		void CopyTextureToBuffer(BufferHandle, uint64_t, TextureHandle, const TextureCopyRegion&) {}
		void CopyTextureRegion(TextureHandle, const TextureCopyRegion&, TextureHandle, const TextureCopyRegion&) {}

		//------------------------------------------------------------------
		// デバッグ・プロファイル
		//------------------------------------------------------------------

		void BeginEvent(const char8_t*) {}
		void EndEvent() {}
		void WriteTimestamp(uint32_t) {}

		//------------------------------------------------------------------
		// 内部用
		//------------------------------------------------------------------

		void Open() {}
		void Close() {}

		[[nodiscard]] CommandQueueType GetQueueType() const { return _queueType; }
		[[nodiscard]] DeviceNull& GetDevice() const noexcept { return _device; }

	private:
		DeviceNull& _device;
		CommandQueueType _queueType;
	};
}
