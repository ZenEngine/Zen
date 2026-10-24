#pragma once

#include <ZnCore/Misc/StringId.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnRhi/Rhi.h>
#include <ZnRenderCore/ShaderConstantSlot.h>

#include <cstdint>
#include <cstring>

namespace zen
{
	enum class DrawPacketType : uint8_t
	{
		Draw,
		DrawIndexed,
		DrawIndirect,
		DrawIndexedIndirect,
	};

	struct DrawPacketState final
	{
		rhi::PipelineHandle pipeline{};
		rhi::GpuVirtualAddress viewConstants{ 0 };
		rhi::GpuVirtualAddress indexBuffer{ 0 };
		uint64_t indexBufferSizeInBytes{ 0 };
		rhi::IndexFormat indexFormat{ rhi::IndexFormat::Uint32 };
	};

	struct DrawPacketArguments final
	{
		uint32_t vertexCount{ 0 };
		uint32_t indexCount{ 0 };
		uint32_t instanceCount{ 1 };
		uint32_t firstVertex{ 0 };
		uint32_t firstIndex{ 0 };
		int32_t vertexOffset{ 0 };
		uint32_t firstInstance{ 0 };

		rhi::BufferHandle indirectArgsBuffer{};
		uint64_t indirectArgsOffset{ 0 };
		uint32_t maxIndirectDrawCount{ 1 };
		rhi::BufferHandle indirectCountBuffer{};
		uint64_t indirectCountOffset{ 0 };
	};

	// O3DEのDrawPacketに近い、RenderCore側の描画単位。
	// RHI APIは増やさず、この情報をCommandContextへ展開する。
	struct DrawPacket final
	{
		StringId debugName{};
		uint64_t sortKey{ 0 };
		DrawPacketType type{ DrawPacketType::Draw };
		DrawPacketState state{};
		DrawPacketArguments arguments{};

		// per-draw のルート定数(b0)。Execute で pipeline/viewConstants の後に展開する。
		uint32_t pushConstantDwords{ 0 };
		uint8_t pushConstants[MaxPushConstantDwords * 4]{};

		/**
		* 型付きルート定数を設定する。サイズ上限(root 32bit 定数 = `pushConstants` 容量 =
		* `MaxPushConstantDwords`)を **コンパイル時に検査**する。これがフットガンの無い唯一の公開経路。
		*/
		template<typename T>
		void SetPushConstants(const T& data) noexcept
		{
			static_assert(sizeof(T) % 4 == 0, "push 定数は 4 バイト境界である必要がある");
			static_assert(sizeof(T) <= MaxPushConstantDwords * 4,
				"push 定数が root 32bit 定数の上限(MaxPushConstantDwords)を超えている");
			SetPushConstantsRaw(&data, sizeof(T) / 4);
		}

		[[nodiscard]] static DrawPacket CreateDraw(
			StringId name,
			rhi::PipelineHandle pipeline,
			uint32_t vertexCount,
			uint64_t sortKey = 0) noexcept
		{
			DrawPacket packet{};
			packet.debugName = name;
			packet.sortKey = sortKey;
			packet.type = DrawPacketType::Draw;
			packet.state.pipeline = pipeline;
			packet.arguments.vertexCount = vertexCount;
			return packet;
		}

		[[nodiscard]] static DrawPacket CreateDrawIndexed(
			StringId name,
			rhi::PipelineHandle pipeline,
			rhi::GpuVirtualAddress indexBuffer,
			uint64_t indexBufferSizeInBytes,
			rhi::IndexFormat indexFormat,
			uint32_t indexCount,
			uint64_t sortKey = 0) noexcept
		{
			DrawPacket packet{};
			packet.debugName = name;
			packet.sortKey = sortKey;
			packet.type = DrawPacketType::DrawIndexed;
			packet.state.pipeline = pipeline;
			packet.state.indexBuffer = indexBuffer;
			packet.state.indexBufferSizeInBytes = indexBufferSizeInBytes;
			packet.state.indexFormat = indexFormat;
			packet.arguments.indexCount = indexCount;
			return packet;
		}

		[[nodiscard]] static DrawPacket CreateDrawIndirect(
			StringId name,
			rhi::PipelineHandle pipeline,
			rhi::BufferHandle argsBuffer,
			uint64_t argsOffset,
			uint32_t maxCount,
			uint64_t sortKey = 0) noexcept
		{
			DrawPacket packet{};
			packet.debugName = name;
			packet.sortKey = sortKey;
			packet.type = DrawPacketType::DrawIndirect;
			packet.state.pipeline = pipeline;
			packet.arguments.indirectArgsBuffer = argsBuffer;
			packet.arguments.indirectArgsOffset = argsOffset;
			packet.arguments.maxIndirectDrawCount = maxCount;
			return packet;
		}

		[[nodiscard]] static DrawPacket CreateDrawIndexedIndirect(
			StringId name,
			rhi::PipelineHandle pipeline,
			rhi::BufferHandle argsBuffer,
			uint64_t argsOffset,
			uint32_t maxCount,
			uint64_t sortKey = 0) noexcept
		{
			DrawPacket packet{};
			packet.debugName = name;
			packet.sortKey = sortKey;
			packet.type = DrawPacketType::DrawIndexedIndirect;
			packet.state.pipeline = pipeline;
			packet.arguments.indirectArgsBuffer = argsBuffer;
			packet.arguments.indirectArgsOffset = argsOffset;
			packet.arguments.maxIndirectDrawCount = maxCount;
			return packet;
		}

		void Execute(rhi::CommandContext& commandContext) const
		{
			if (state.pipeline.IsValid())
			{
				commandContext.SetPipeline(state.pipeline);
			}
			if (state.viewConstants != 0)
			{
				SetShaderConstants(commandContext, ShaderConstantSlot::View, state.viewConstants);
			}
			if (pushConstantDwords != 0)
			{
				commandContext.SetPushConstants(pushConstants, pushConstantDwords);
			}

			switch (type)
			{
			case DrawPacketType::Draw:
				commandContext.Draw(
					arguments.vertexCount,
					arguments.instanceCount,
					arguments.firstVertex,
					arguments.firstInstance);
				break;
			case DrawPacketType::DrawIndexed:
				if (state.indexBuffer != 0 && state.indexBufferSizeInBytes != 0)
				{
					commandContext.SetIndexBuffer(
						state.indexBuffer,
						state.indexBufferSizeInBytes,
						state.indexFormat);
				}
				commandContext.DrawIndexed(
					arguments.indexCount,
					arguments.instanceCount,
					arguments.firstIndex,
					arguments.vertexOffset,
					arguments.firstInstance);
				break;
			case DrawPacketType::DrawIndirect:
				commandContext.DrawIndirect(
					arguments.indirectArgsBuffer,
					arguments.indirectArgsOffset,
					arguments.maxIndirectDrawCount,
					arguments.indirectCountBuffer,
					arguments.indirectCountOffset);
				break;
			case DrawPacketType::DrawIndexedIndirect:
				if (state.indexBuffer != 0 && state.indexBufferSizeInBytes != 0)
				{
					commandContext.SetIndexBuffer(
						state.indexBuffer,
						state.indexBufferSizeInBytes,
						state.indexFormat);
				}
				commandContext.DrawIndexedIndirect(
					arguments.indirectArgsBuffer,
					arguments.indirectArgsOffset,
					arguments.maxIndirectDrawCount,
					arguments.indirectCountBuffer,
					arguments.indirectCountOffset);
				break;
			}
		}

	private:
		// バイト列での設定は内部専用(template 版が実装先として使う)。`sizeInDwords` が上限を超えても
		// release で no-op な `ZEN_EXPECTS` に頼らず、memcpy を必ずバッファ容量にクランプしてメモリ破壊を防ぐ。
		void SetPushConstantsRaw(const void* data, uint32_t sizeInDwords) noexcept
		{
			ZEN_EXPECTS(sizeInDwords <= MaxPushConstantDwords);
			pushConstantDwords = (sizeInDwords < MaxPushConstantDwords) ? sizeInDwords : MaxPushConstantDwords;
			std::memcpy(pushConstants, data, static_cast<size_t>(pushConstantDwords) * 4);
		}
	};
}
