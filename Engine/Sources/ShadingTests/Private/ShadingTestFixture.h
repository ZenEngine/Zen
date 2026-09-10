#pragma once
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Strings/String.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace zen::test
{
	/**
	* シェーディング(BRDF)数値テスト共通のフィクスチャ。
	* コンピュートを 1 回 dispatch して float バッファを CPU へ読み戻すだけの最小構成。
	* テクスチャも描画も使わないため RhiTests のフィクスチャとは別に持つ。
	*/
	// シェーダは push constants のみを使う(バインドレス UAV 添字を push で渡す)。
	// 静的サンプラは不要だが、ルートシグネチャの形は RHI の要求どおり最小で埋める。
	[[nodiscard]] inline rhi::GlobalRootSignatureDesc ShadingTestRootSignatureDesc()
	{
		return rhi::GlobalRootSignatureDesc
		{
			.pushConstantDwords = 36,
			.rootCbvCount = 2
		};
	}

	class ShadingTest : public ::testing::Test
	{
	public:
		void SetUp() override
		{
			_device = rhi::CreateDevice(rhi::DeviceDesc{
				.validationLevel = rhi::ValidationLevel::Full,
				.rootSignature = ShadingTestRootSignatureDesc() });
			if (!_device)
			{
				GTEST_SKIP() << "RHIデバイスを生成できません(SM6.6/ResourceBindingTier3/EnhancedBarriers未対応)";
			}
			_device->ClearValidationMessages();
		}

		void TearDown() override
		{
			if (!_device)
			{
				return;
			}

			_device->WaitIdle();
			const std::vector<String> validationMessages{ _device->DrainValidationMessages() };
			for (const String& message : validationMessages)
			{
				ADD_FAILURE() << AsChar(message.c_str());
			}
		}

		[[nodiscard]] rhi::Device& Device() { return *_device; }

		template<typename T>
		[[nodiscard]] static zen::Span<const std::byte> AsBytes(const T& array)
		{
			return zen::Span<const std::byte>{ reinterpret_cast<const std::byte*>(array), sizeof(array) };
		}

		/**
		* コンピュートを dispatch し、UAV バッファ(float × count)を CPU へ読み戻す。
		* push は Push 定数構造体、groupsX/Y はスレッドグループ数。
		*/
		template<typename PushT>
		[[nodiscard]] std::vector<float> DispatchAndReadFloats(
			zen::Span<const std::byte> computeShader,
			PushT& push,
			uint32_t groupsX,
			uint32_t groupsY,
			uint32_t floatCount)
		{
			const uint64_t byteSize{ static_cast<uint64_t>(floatCount) * sizeof(float) };
			const rhi::BufferHandle target{ _device->CreateBuffer({ .sizeInBytes = byteSize,
				.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc,
				.memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"BrdfEnergyOut" }) };
			const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = byteSize,
				.usage = rhi::BufferUsage::CopyDst,
				.memory = rhi::MemoryAccess::Readback, .debugName = u8"BrdfEnergyRb" }) };
			const rhi::PipelineHandle pso{ _device->CreateComputePipeline({
				.computeShader = computeShader, .debugName = u8"BrdfEnergyPSO" }) };

			push.uavIndex = _device->GetUavIndex(target);

			SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
				{
					ctx.SetPipeline(pso);
					ctx.SetPushConstants(push);
					ctx.Dispatch(groupsX, groupsY, 1);
					ctx.Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::CopySrc);
					ctx.CopyBuffer(readback, 0, target, 0, byteSize);
				});

			std::vector<float> values(floatCount);
			std::memcpy(values.data(), _device->GetMappedAddress(readback), static_cast<size_t>(byteSize));

			_device->DestroyPipeline(pso);
			_device->DestroyBuffer(readback);
			_device->DestroyBuffer(target);
			return values;
		}

		/** 単一のコマンドコンテキストを記録・サブミットし、CPUで完了を待つ。 */
		template<typename RecordFn>
		void SubmitAndWait(rhi::CommandQueueType queueType, RecordFn&& record)
		{
			rhi::CommandContext* context{ _device->AcquireContext(queueType) };
			record(*context);
			rhi::CommandContext* contexts[]{ context };
			const rhi::SyncPoint syncPoint{ _device->GetQueue(queueType).Submit(contexts) };
			_device->WaitCpu(syncPoint);
		}

	private:
		std::unique_ptr<rhi::Device> _device{};
	};
}
