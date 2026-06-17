#pragma once

#include <ZnCore/Misc/StringId.h>
#include <ZnRhi/Rhi.h>

#include <cstdint>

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
		rhi::GpuVA frameConstants{ 0 };
		rhi::GpuVA indexBuffer{ 0 };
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
			rhi::GpuVA indexBuffer,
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
			if (state.frameConstants != 0)
			{
				commandContext.SetFrameConstants(state.frameConstants);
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
				commandContext.DrawIndexedIndirect(
					arguments.indirectArgsBuffer,
					arguments.indirectArgsOffset,
					arguments.maxIndirectDrawCount,
					arguments.indirectCountBuffer,
					arguments.indirectCountOffset);
				break;
			}
		}
	};
}
