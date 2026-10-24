#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/TextureStreamer.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/ShaderConstantSlot.h> // MakeGlobalRootSignatureDesc
#include <ZnRhi/Rhi.h>
#include <ZnCore/Strings/String.h>
#include <Passes/SamplerFeedbackTest.CsSamplerFeedbackTestWrite.g.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

// mip の選び方を GPU の Sampler Feedback(MinMip)で検算する(D3D12・Sampler Feedback Tier 0.9 以上。非対応なら理由付き SKIP)。
// 明示勾配の標本ごとに WriteSamplerFeedbackGrad で「そのサンプルが触れる最も細かい mip」をフィードバックマップへ書かせ、
// デコードして読み戻した値(= テクスチャユニットが実際に選んだ mip)を Zen の式と比べる。
//   1. 等方な勾配: GPU の mip = ストリーミングの見積もり TextureStreamer::MipForPixelsPerUv(floor(log2(辺 / 画素あたり UV)))
//   2. 常駐 mip のクランプ: 本番のマテリアルのヘルパー(ZenMaterial.sampleBindless2DGrad。クランプ値は常駐下限 mip 表
//      = bindless 固定番号 0)で引いて、常駐より細かい mip を決して使わない。WriteSamplerFeedbackGrad の clamp 引数は記録に
//      反映しない GPU がある(2026-10-04 実測。DXIL には渡っている)ので、これは**実際のサンプル**で確かめる:
//      mip k の値が k のテクスチャを 3 線形で引くと、返る値 = 使った LOD そのもの。
//   4. 同じ Submit の中で デコード → 読み出し → 再デコード しても、先のデコード結果を読み出し前に上書きしない(デコード先の同期)
//   3. 異方な勾配: 線形サンプラは長軸、異方性サンプラはそれより細かい mip を触れる(見積もりが長軸基準だと足りない側)
// 標本は 1 つずつ(毎回クリアして)書く。粗い mip のサンプルはフィードバックマップの広い範囲に記録されるので、同じマップに
// 複数の標本を書くと互いの値を汚す。デコード後は領域(128×128 テクセル)ごと 1 バイト(0xFF = 触れていない)。
namespace zen::test
{
	namespace
	{
		using Constants = generated::targets::windows_dx12::gSamplerFeedbackTestCB;
		constexpr uint32_t kSize{ 2048 };
		constexpr uint32_t kMips{ 12 };
		constexpr uint32_t kRegion{ 128 };
		constexpr uint32_t kResolved{ kSize / kRegion }; // 16
		constexpr uint32_t kSlotsPerRow{ kResolved / 2 }; // 1 つおきの領域 = 8 × 8 = 64 標本

		struct FeedbackCase final
		{
			float uv[2];
			float ddx[2];
			float ddy[2];
			float clampLod;
			uint32_t aniso;
		};
		static_assert(sizeof(FeedbackCase) == 32);

		/** 標本 slot を置く領域(1 つおき)の中心の UV と、その領域のデコード後の座標。 */
		void SlotPlacement(const uint32_t slot, float uv[2], uint32_t& rx, uint32_t& ry)
		{
			rx = (slot % kSlotsPerRow) * 2;
			ry = (slot / kSlotsPerRow) * 2;
			uv[0] = (static_cast<float>(rx) + 0.5f) / static_cast<float>(kResolved);
			uv[1] = (static_cast<float>(ry) + 0.5f) / static_cast<float>(kResolved);
		}

		/** 勾配の長さ(mip 0 のテクセル数)= major / minor の軸平行な楕円。 */
		[[nodiscard]] FeedbackCase MakeCase(const uint32_t slot, const float majorTexels, const float minorTexels, const float clampLod,
			const bool aniso)
		{
			FeedbackCase c{};
			uint32_t rx, ry;
			SlotPlacement(slot, c.uv, rx, ry);
			c.ddx[0] = majorTexels / static_cast<float>(kSize);
			c.ddy[1] = minorTexels / static_cast<float>(kSize);
			c.clampLod = clampLod;
			c.aniso = aniso ? 1u : 0u;
			return c;
		}

		class SamplerFeedbackHarness final
		{
		public:
			/** 0 = OK / 1 = デバイス無し / 2 = Sampler Feedback 非対応 / 3 = PSO / 資源を作れない。 */
			[[nodiscard]] uint32_t Init()
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Full,
					.rootSignature = zen::MakeGlobalRootSignatureDesc() });
				if (!_device) { return 1; }
				if (!_device->SupportsSamplerFeedback()) { return 2; }
				_device->ClearValidationMessages();
				_shaders = std::make_unique<ShaderLibrary>();
				_psoCache = std::make_unique<PsoCache>(*_device);
				rhi::ComputePipelineDesc desc{};
				desc.computeShader = _shaders->GetBytecode("Passes.SamplerFeedbackTest", "CsSamplerFeedbackTestWrite");
				desc.debugName = u8"SamplerFeedbackTestWrite";
				_pipeline = _psoCache->GetOrCreate(desc);
				rhi::ComputePipelineDesc lodDesc{};
				lodDesc.computeShader = _shaders->GetBytecode("Passes.SamplerFeedbackTest", "CsSampleGradClampTest");
				lodDesc.debugName = u8"SampleGradClampTest";
				_lodPipeline = _psoCache->GetOrCreate(lodDesc);
				_mipIndexTexture = CreateMipIndexTexture();
				rhi::TextureCreateDesc textureDesc{};
				textureDesc.width = kSize;
				textureDesc.height = kSize;
				textureDesc.numMipLevels = static_cast<uint8_t>(kMips);
				textureDesc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
				textureDesc.usage = rhi::TextureUsage::ShaderResource;
				textureDesc.debugName = u8"SamplerFeedbackTestTexture"; // 中身は使わない(フィードバックは座標と勾配だけで決まる)
				_texture = _device->CreateTexture(textureDesc);
				_feedback = _device->CreateSamplerFeedback(rhi::SamplerFeedbackDesc{ .pairedTexture = _texture,
					.mipRegionWidth = kRegion, .mipRegionHeight = kRegion, .debugName = u8"SamplerFeedbackTestMap" });
				rhi::TextureCreateDesc resolvedDesc{};
				resolvedDesc.width = kResolved;
				resolvedDesc.height = kResolved;
				resolvedDesc.format = rhi::TextureFormat::R8_Uint;
				resolvedDesc.usage = rhi::TextureUsage::CopySource;
				resolvedDesc.debugName = u8"SamplerFeedbackTestResolved";
				_resolved = _device->CreateTexture(resolvedDesc);
				_readback = _device->CreateBuffer({ .sizeInBytes = 256 * kResolved, .usage = rhi::BufferUsage::CopyDst,
					.memory = rhi::MemoryAccess::Readback, .debugName = u8"SamplerFeedbackTestReadback" });
				if (!_pipeline.IsValid() || !_lodPipeline.IsValid() || !_texture.IsValid() || !_feedback.IsValid() || !_resolved.IsValid()
					|| !_mipIndexTexture.IsValid())
				{
					return 3;
				}
				uint32_t w{ 0 };
				uint32_t h{ 0 };
				_device->GetSamplerFeedbackResolvedSize(_feedback, w, h);
				if (w != kResolved || h != kResolved) { return 3; }
				return 0;
			}

			~SamplerFeedbackHarness()
			{
				if (!_device) { return; }
				_device->WaitIdle();
				if (_feedback.IsValid()) { _device->DestroySamplerFeedback(_feedback); }
				if (_texture.IsValid()) { _device->DestroyTexture(_texture); }
				if (_resolved.IsValid()) { _device->DestroyTexture(_resolved); }
				if (_mipIndexTexture.IsValid()) { _device->DestroyTexture(_mipIndexTexture); }
				if (_minMipTable.IsValid())
				{
					_device->BindWellKnownBufferSrv(rhi::WellKnownSrv::TextureMinMip, rhi::BufferHandle{}); // 破棄の前に外す
					_device->DestroyBuffer(_minMipTable);
				}
				if (_linearSampler.IsValid()) { _device->DestroySampler(_linearSampler); }
				if (_readback.IsValid()) { _device->DestroyBuffer(_readback); }
				for (const rhi::BufferHandle b : _buffers) { _device->DestroyBuffer(b); }
				_device->WaitIdle();
				_psoCache.reset();
			}

			[[nodiscard]] std::vector<String> ValidationErrors()
			{
				std::vector<String> errors{};
				for (const String& message : _device->DrainValidationMessages())
				{
					if (std::strstr(AsChar(message.c_str()), "WARNING") == nullptr) { errors.push_back(message); }
				}
				return errors;
			}

			/**
			* 1 つの Submit の中で「クリア → A を書く → デコード → 読み出し → クリア → B を書く → デコード → 読み出し」。
			* デコード先の同期(2 回目のデコードが 1 回目の読み出しを待つ)が無いと A の結果が B に化ける。
			*/
			[[nodiscard]] std::pair<std::vector<uint8_t>, std::vector<uint8_t>> RunPairInOneSubmit(const FeedbackCase& a, const FeedbackCase& b)
			{
				const rhi::BufferHandle readbacks[2]{
					_device->CreateBuffer({ .sizeInBytes = 256 * kResolved, .usage = rhi::BufferUsage::CopyDst,
						.memory = rhi::MemoryAccess::Readback, .debugName = u8"SamplerFeedbackPairReadbackA" }),
					_device->CreateBuffer({ .sizeInBytes = 256 * kResolved, .usage = rhi::BufferUsage::CopyDst,
						.memory = rhi::MemoryAccess::Readback, .debugName = u8"SamplerFeedbackPairReadbackB" }) };
				_buffers.push_back(readbacks[0]);
				_buffers.push_back(readbacks[1]);
				const FeedbackCase cases[2]{ a, b };
				_device->BeginFrame();
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				if (!_textureReady)
				{
					context->TextureLayoutBarrier({ .texture = _texture, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::SrvCompute });
					_textureReady = true;
				}
				for (uint32_t i = 0; i < 2; ++i)
				{
					const rhi::BufferHandle caseBuffer{ _device->CreateBuffer({ .sizeInBytes = static_cast<uint32_t>(sizeof(FeedbackCase)),
						.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::Upload, .debugName = u8"SamplerFeedbackPairCase" }) };
					std::memcpy(_device->GetMappedAddress(caseBuffer), &cases[i], sizeof(FeedbackCase));
					_buffers.push_back(caseBuffer);
					Constants constants{};
					constants.textureSrv = _device->GetSrvIndex(_texture);
					constants.feedbackUav = _device->GetSamplerFeedbackUavIndex(_feedback);
					constants.casesSrv = _device->GetSrvIndex(caseBuffer);
					constants.count = 1;
					context->ClearSamplerFeedback(_feedback);
					context->SetPipeline(_pipeline);
					UploadPassConstants(*_device, *context, constants);
					context->Dispatch(1, 1, 1);
					context->ResolveSamplerFeedback(_feedback, _resolved, _resolvedState, rhi::PipelineAccess::CopySrc);
					_resolvedState = rhi::PipelineAccess::CopySrc;
					context->CopyTextureToBuffer(readbacks[i], 0, _resolved, 0, 0);
				}
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
				_device->EndFrame();
				std::pair<std::vector<uint8_t>, std::vector<uint8_t>> out{};
				for (uint32_t i = 0; i < 2; ++i)
				{
					std::vector<uint8_t>& m{ i == 0 ? out.first : out.second };
					m.resize(static_cast<size_t>(kResolved) * kResolved);
					const auto* mapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(readbacks[i])) };
					for (uint32_t y = 0; y < kResolved; ++y)
					{
						std::memcpy(m.data() + static_cast<size_t>(y) * kResolved, mapped + static_cast<size_t>(y) * 256, kResolved);
					}
				}
				return out;
			}

			/** 標本を書いてデコードし、kResolved² の MinMip(0xFF = 触れていない)を返す。 */
			[[nodiscard]] std::vector<uint8_t> Run(const std::vector<FeedbackCase>& cases)
			{
				const uint32_t count{ static_cast<uint32_t>(cases.size()) };
				const rhi::BufferHandle caseBuffer{ _device->CreateBuffer({ .sizeInBytes = count * static_cast<uint32_t>(sizeof(FeedbackCase)),
					.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::Upload, .debugName = u8"SamplerFeedbackTestCases" }) };
				std::memcpy(_device->GetMappedAddress(caseBuffer), cases.data(), cases.size() * sizeof(FeedbackCase));
				_buffers.push_back(caseBuffer);

				Constants constants{};
				constants.textureSrv = _device->GetSrvIndex(_texture);
				constants.feedbackUav = _device->GetSamplerFeedbackUavIndex(_feedback);
				constants.casesSrv = _device->GetSrvIndex(caseBuffer);
				constants.count = count;

				_device->BeginFrame();
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				if (!_textureReady)
				{
					context->TextureLayoutBarrier({ .texture = _texture, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::SrvCompute });
					_textureReady = true;
				}
				context->ClearSamplerFeedback(_feedback);
				context->SetPipeline(_pipeline);
				UploadPassConstants(*_device, *context, constants);
				context->Dispatch((count + 63u) / 64u, 1, 1);
				context->ResolveSamplerFeedback(_feedback, _resolved, _resolvedState, rhi::PipelineAccess::CopySrc);
				_resolvedState = rhi::PipelineAccess::CopySrc;
				context->CopyTextureToBuffer(_readback, 0, _resolved, 0, 0);
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
				_device->EndFrame();

				std::vector<uint8_t> minMip(static_cast<size_t>(kResolved) * kResolved);
				const auto* mapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(_readback)) };
				for (uint32_t y = 0; y < kResolved; ++y)
				{
					std::memcpy(minMip.data() + static_cast<size_t>(y) * kResolved, mapped + static_cast<size_t>(y) * 256, kResolved);
				}
				return minMip;
			}

			/**
			* 常駐下限 mip 表に residentMinMip を書き、本番のヘルパー(sampleBindless2DGrad)で mip 番号のテクスチャを標本ごとに引いて、
			* 使われた LOD を返す。
			*/
			[[nodiscard]] std::vector<float> RunSampleLod(const std::vector<FeedbackCase>& cases, const uint8_t residentMinMip)
			{
				const uint32_t count{ static_cast<uint32_t>(cases.size()) };
				const uint32_t textureSrv{ _device->GetSrvIndex(_mipIndexTexture) };
				if (!_linearSampler.IsValid())
				{
					rhi::SamplerDesc samplerDesc{};
					samplerDesc.addressU = rhi::SamplerAddressMode::Clamp;
					samplerDesc.addressV = rhi::SamplerAddressMode::Clamp;
					samplerDesc.addressW = rhi::SamplerAddressMode::Clamp;
					_linearSampler = _device->CreateSampler(samplerDesc); // 3 線形・異方性なし
					_minMipTable = _device->CreateBuffer({ .sizeInBytes = ((textureSrv + 4u) & ~3u),
						.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::Upload, .debugName = u8"SamplerFeedbackMinMipTable" });
					std::memset(_device->GetMappedAddress(_minMipTable), 0, (textureSrv + 4u) & ~3u);
					_device->BindWellKnownBufferSrv(rhi::WellKnownSrv::TextureMinMip, _minMipTable);
				}
				// 表は SRV index ごとに 1 バイト(bit 0..6 = 常駐している最も細かい mip)。前の描画は待ち終えている(Run は同期実行)。
				static_cast<uint8_t*>(_device->GetMappedAddress(_minMipTable))[textureSrv] = residentMinMip;
				const rhi::BufferHandle caseBuffer{ _device->CreateBuffer({ .sizeInBytes = count * static_cast<uint32_t>(sizeof(FeedbackCase)),
					.usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::Upload, .debugName = u8"SampleGradClampCases" }) };
				std::memcpy(_device->GetMappedAddress(caseBuffer), cases.data(), cases.size() * sizeof(FeedbackCase));
				const rhi::BufferHandle result{ _device->CreateBuffer({ .sizeInBytes = count * 4u,
					.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::GpuOnly,
					.debugName = u8"SampleGradClampResult" }) };
				const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = count * 4u, .usage = rhi::BufferUsage::CopyDst,
					.memory = rhi::MemoryAccess::Readback, .debugName = u8"SampleGradClampReadback" }) };
				_buffers.push_back(caseBuffer);
				_buffers.push_back(result);
				_buffers.push_back(readback);
				Constants constants{};
				constants.packedTextureRef = textureSrv | (_device->GetSamplerIndex(_linearSampler) << 24); // MaterialTextureRef.h のパック
				constants.casesSrv = _device->GetSrvIndex(caseBuffer);
				constants.count = count;
				constants.resultUav = _device->GetUavIndex(result);
				_device->BeginFrame();
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->SetPipeline(_lodPipeline);
				UploadPassConstants(*_device, *context, constants);
				context->Dispatch((count + 63u) / 64u, 1, 1);
				context->Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::CopySrc);
				context->CopyBuffer(readback, 0, result, 0, count * 4u);
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
				_device->EndFrame();
				std::vector<float> lods(count);
				std::memcpy(lods.data(), _device->GetMappedAddress(readback), count * 4u);
				return lods;
			}

		private:
			/** mip k の全テクセルが k(R32_Float)のテクスチャ。寸法・mip 数はフィードバックの対のテクスチャと同じ。 */
			[[nodiscard]] rhi::TextureHandle CreateMipIndexTexture()
			{
				rhi::TextureCreateDesc desc{};
				desc.width = kSize;
				desc.height = kSize;
				desc.numMipLevels = static_cast<uint8_t>(kMips);
				desc.format = rhi::TextureFormat::R32_Float;
				desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
				desc.debugName = u8"SamplerFeedbackMipIndexTexture";
				const rhi::TextureHandle texture{ _device->CreateTexture(desc) };
				if (!texture.IsValid())
				{
					return texture;
				}
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
				std::vector<rhi::BufferHandle> stagings{};
				for (uint32_t mip = 0; mip < kMips; ++mip)
				{
					const uint32_t size{ kSize >> mip };
					const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(texture, mip) };
					const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = layout.totalBytes,
						.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"SamplerFeedbackMipIndexStaging" }) };
					uint8_t* mapped{ static_cast<uint8_t*>(_device->GetMappedAddress(staging)) };
					const float value{ static_cast<float>(mip) };
					for (uint32_t y = 0; y < size; ++y)
					{
						float* row{ reinterpret_cast<float*>(mapped + static_cast<size_t>(y) * layout.rowPitchInBytes) };
						for (uint32_t x = 0; x < size; ++x) { row[x] = value; }
					}
					context->CopyBufferToTexture(texture, mip, 0, staging, 0);
					stagings.push_back(staging);
				}
				context->TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::SrvCompute });
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
				for (const rhi::BufferHandle staging : stagings) { _device->DestroyBuffer(staging); }
				return texture;
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
			rhi::PipelineHandle _pipeline{};
			rhi::PipelineHandle _lodPipeline{};
			rhi::TextureHandle _mipIndexTexture{};
			rhi::TextureHandle _texture{};
			rhi::SamplerFeedbackHandle _feedback{};
			rhi::TextureHandle _resolved{};
			rhi::BufferHandle _readback{};
			std::vector<rhi::BufferHandle> _buffers{};
			bool _textureReady{ false };
			rhi::PipelineAccess _resolvedState{ rhi::PipelineAccess::Undefined }; // デコード先の直前の使い方
			rhi::SamplerHandle _linearSampler{};
			rhi::BufferHandle _minMipTable{};
		};

		[[nodiscard]] uint8_t ReadSlot(const std::vector<uint8_t>& minMip, const uint32_t slot)
		{
			float uv[2];
			uint32_t rx, ry;
			SlotPlacement(slot, uv, rx, ry);
			return minMip[static_cast<size_t>(ry) * kResolved + rx];
		}

		/** 標本を 1 つずつ(マップをクリアして)書き、その標本の領域の MinMip を並べて返す。 */
		[[nodiscard]] std::vector<uint8_t> RunEach(SamplerFeedbackHarness& harness, const std::vector<FeedbackCase>& cases)
		{
			std::vector<uint8_t> results{};
			for (uint32_t i = 0; i < cases.size(); ++i)
			{
				results.push_back(ReadSlot(harness.Run({ cases[i] }), i));
			}
			return results;
		}

		/** 初期化を確かめて SKIP / 失敗を振り分ける(テストごとの前置き)。 */
#define ZEN_SAMPLER_FEEDBACK_INIT(harness)                                                                                  \
		switch ((harness).Init())                                                                                          \
		{                                                                                                                  \
		case 0: break;                                                                                                     \
		case 1: GTEST_SKIP() << "RHI デバイスを生成できません。";                                                        \
		case 2: GTEST_SKIP() << "Sampler Feedback 非対応のデバイス(D3D12 の Sampler Feedback Tier 0.9 以上が要る)。"; \
		default: FAIL() << "Sampler Feedback のテスト資源(PSO / フィードバックマップ / デコード先)を作れない";        \
		}
	}

	TEST(SamplerFeedbackMip, IsotropicGradientMatchesStreamingEstimate)
	{
		SamplerFeedbackHarness harness{};
		ZEN_SAMPLER_FEEDBACK_INIT(harness)
		// 勾配の長さ L = 2^(k + 0.5) テクセル(mip の境から半段離す)。線形・異方性の両サンプラ(等方な勾配では同じ mip)。
		std::vector<FeedbackCase> cases{};
		std::vector<float> lengths{};
		for (int32_t k = -2; k <= 5; ++k)
		{
			const float length{ std::exp2(static_cast<float>(k) + 0.5f) };
			for (const bool aniso : { false, true })
			{
				cases.push_back(MakeCase(static_cast<uint32_t>(cases.size()), length, length, 0.0f, aniso));
				lengths.push_back(length);
			}
		}
		const std::vector<uint8_t> gpuMips{ RunEach(harness, cases) };
		uint32_t mismatches{ 0 };
		for (uint32_t i = 0; i < cases.size(); ++i)
		{
			const uint8_t gpu{ gpuMips[i] };
			// ストリーミングの見積もり: 画面上の UV 1 単位のピクセル数 = 1 / (1 画素あたりの UV) = 辺 / L。
			const uint8_t estimate{ TextureStreamer::MipForPixelsPerUv(kSize, kSize, kMips, static_cast<float>(kSize) / lengths[i], 0.0f) };
			std::printf("[feedback iso] L = %7.3f テクセル/画素 %s: GPU mip %u / 見積もり %u\n",
				lengths[i], cases[i].aniso != 0 ? "異方性" : "線形  ", gpu, estimate);
			mismatches += gpu == estimate ? 0u : 1u;
			EXPECT_EQ(gpu, estimate) << "L = " << lengths[i] << ": GPU が選んだ mip とストリーミングの見積もりが違う";
		}
		EXPECT_EQ(mismatches, 0u);
		// 細かい mip の標本 1 つだけなら、遠くの領域は触れていない(0xFF)= クリアとデコードが効いている。
		const std::vector<uint8_t> single{ harness.Run({ MakeCase(0, 1.0f, 1.0f, 0.0f, false) }) };
		EXPECT_EQ(single[0], 0u) << "標本の領域に mip 0 が記録されない";
		EXPECT_EQ(single[static_cast<size_t>(kResolved) * kResolved - 1], 0xFFu) << "標本から遠い領域にフィードバックが書かれた(クリアかデコードの破れ)";
		for (const String& error : harness.ValidationErrors()) { ADD_FAILURE() << AsChar(error.c_str()); }
	}

	TEST(SamplerFeedbackMip, ResidencyClampNeverSamplesFinerMips)
	{
		SamplerFeedbackHarness harness{};
		ZEN_SAMPLER_FEEDBACK_INIT(harness)
		// 本番のマテリアルのヘルパー(sampleBindless2DGrad)は clamp = 常駐下限 mip 表の値(LoadTextureMinMip)。細かい mip が要る
		// 勾配でも、常駐より細かい mip は決して使わない(使うと予約テクスチャの未マップ領域 = 未定義の読み)。
		// 期待する LOD = clamp(max(log2(L), 常駐下限), 0, mip 数 − 1)(3 線形なので返る値 = その LOD)。
		const float lengths[]{ 0.25f, 1.0f, std::exp2(2.5f), std::exp2(4.5f), std::exp2(7.25f) };
		const uint8_t residents[]{ 0, 1, 2, 3, 5, 6 };
		uint32_t finer{ 0 };
		for (const uint8_t resident : residents)
		{
			std::vector<FeedbackCase> cases{};
			for (const float length : lengths)
			{
				cases.push_back(MakeCase(0, length, length, 0.0f, false));
			}
			const std::vector<float> lods{ harness.RunSampleLod(cases, resident) };
			for (size_t i = 0; i < cases.size(); ++i)
			{
				const float expected{ std::clamp((std::max)(std::log2(lengths[i]), static_cast<float>(resident)), 0.0f, static_cast<float>(kMips - 1)) };
				std::printf("[sample clamp] L = %8.3f・常駐下限 %u: 使った LOD %.3f(期待 %.3f)\n", lengths[i], resident, lods[i], expected);
				// LOD の小数部はハードウェアで 8bit 程度に丸まる。
				EXPECT_NEAR(lods[i], expected, 0.02f) << "L = " << lengths[i] << "・常駐下限 " << static_cast<uint32_t>(resident);
				finer += lods[i] < static_cast<float>(resident) - 0.01f ? 1u : 0u;
			}
		}
		EXPECT_EQ(finer, 0u) << "常駐下限より細かい mip を使ったサンプルがある";
		for (const String& error : harness.ValidationErrors()) { ADD_FAILURE() << AsChar(error.c_str()); }
	}

	TEST(SamplerFeedbackMip, TwoDecodesInOneSubmitKeepFirstResult)
	{
		SamplerFeedbackHarness harness{};
		ZEN_SAMPLER_FEEDBACK_INIT(harness)
		// A(mip 2)と B(mip 4)を同じ Submit で順にデコード・読み出しする。2 回目のデコードが 1 回目の読み出しを待たないと
		// A の読み出しが B の値(4)になり、クリアが効かないと B の値が A との最小(2)になる。
		const auto [first, second]{ harness.RunPairInOneSubmit(MakeCase(0, std::exp2(2.5f), std::exp2(2.5f), 0.0f, false),
			MakeCase(0, std::exp2(4.5f), std::exp2(4.5f), 0.0f, false)) };
		std::printf("[feedback pair] 1 回目 mip %u / 2 回目 mip %u\n", ReadSlot(first, 0), ReadSlot(second, 0));
		EXPECT_EQ(ReadSlot(first, 0), 2u) << "1 回目のデコード結果が読み出し前に上書きされた(デコード先の同期)";
		EXPECT_EQ(ReadSlot(second, 0), 4u) << "2 回目の前のクリアが効いていない";
		for (const String& error : harness.ValidationErrors()) { ADD_FAILURE() << AsChar(error.c_str()); }
	}

	TEST(SamplerFeedbackMip, AnisotropicGradientUsesFinerMipThanMajorAxis)
	{
		SamplerFeedbackHarness harness{};
		ZEN_SAMPLER_FEEDBACK_INIT(harness)
		// 長軸 2^4.5 テクセル(等方なら mip 4)、短軸 = 長軸 / r。線形サンプラは長軸で mip を決める(= 4)。異方性サンプラ(16×)は
		// 長軸に沿って複数回引くので mip を短軸側へ下げる(4 より細かい)。下限は短軸の mip(floor(log2(短軸)))。
		// ストリーミングの見積もりは画面の大きさ(等方)基準なので、斜めに見る面では異方性サンプラの要る mip より粗い側に倒れうる
		// (ここでは GPU の振る舞いの範囲だけを確かめ、見積もりとの差は表示する)。
		const float major{ std::exp2(4.5f) };
		const float ratios[]{ 2.0f, 4.0f, 8.0f, 16.0f };
		std::vector<FeedbackCase> cases{};
		for (const float r : ratios)
		{
			cases.push_back(MakeCase(static_cast<uint32_t>(cases.size()), major, major / r, 0.0f, false));
			cases.push_back(MakeCase(static_cast<uint32_t>(cases.size()), major, major / r, 0.0f, true));
		}
		const std::vector<uint8_t> gpuMips{ RunEach(harness, cases) };
		const uint8_t majorMip{ TextureStreamer::MipForPixelsPerUv(kSize, kSize, kMips, static_cast<float>(kSize) / major, 0.0f) };
		for (uint32_t i = 0; i < std::size(ratios); ++i)
		{
			const float r{ ratios[i] };
			const uint8_t linear{ gpuMips[i * 2] };
			const uint8_t aniso{ gpuMips[i * 2 + 1] };
			const int32_t minorMip{ static_cast<int32_t>(std::floor(std::log2(major / r))) };
			std::printf("[feedback aniso] 長短比 %4.0f: 線形 mip %u / 異方性 mip %u / 長軸の見積もり %u / 短軸の mip %d\n",
				r, linear, aniso, majorMip, minorMip);
			EXPECT_EQ(linear, majorMip) << "長短比 " << r << ": 線形サンプラは長軸の mip";
			EXPECT_LE(aniso, linear) << "長短比 " << r << ": 異方性サンプラが線形より粗い mip";
			EXPECT_GE(static_cast<int32_t>(aniso), (std::max)(minorMip, 0)) << "長短比 " << r << ": 異方性サンプラが短軸より細かい mip";
		}
		// 長短比 4 以上なら異方性サンプラは長軸より細かい mip を使う(16× の異方性フィルタが効いている証拠)。
		EXPECT_LT(gpuMips[2 * 2 + 1], majorMip) << "異方性フィルタが効いていない(静的サンプラ s4 が異方性でない?)";
		for (const String& error : harness.ValidationErrors()) { ADD_FAILURE() << AsChar(error.c_str()); }
	}
}
