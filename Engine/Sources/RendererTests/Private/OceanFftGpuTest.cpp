#include <ZnRenderer/OceanSimulation.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Strings/String.h>
#include <gtest/gtest.h>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <random>
#include <vector>

// FFT 海洋の GPU パス(Passes/OceanFft.slang)を実 GPU で検証する(Docs/Design/Ocean.md §5):
//  - 2D 逆 FFT(Stockham)が CPU の素朴な逆 DFT と一致する(128/256/512、乱数複素入力、impulse)
//  - Finalize が単一波(k 1 本)で解析値(変位振幅・スペクトル厳密 slope)と一致する
namespace zen::test
{
	namespace
	{
		[[nodiscard]] float HalfToFloat(const uint16_t h)
		{
			const uint32_t sign{ static_cast<uint32_t>(h >> 15) << 31 };
			uint32_t exponent{ static_cast<uint32_t>((h >> 10) & 0x1F) };
			uint32_t mantissa{ static_cast<uint32_t>(h & 0x3FF) };
			uint32_t bits{};
			if (exponent == 0)
			{
				if (mantissa == 0)
				{
					bits = sign;
				}
				else
				{
					exponent = 127 - 15 + 1;
					while ((mantissa & 0x400) == 0)
					{
						mantissa <<= 1;
						--exponent;
					}
					mantissa &= 0x3FF;
					bits = sign | (exponent << 23) | (mantissa << 13);
				}
			}
			else if (exponent == 31)
			{
				bits = sign | 0x7F800000u | (mantissa << 13);
			}
			else
			{
				bits = sign | ((exponent + 127 - 15) << 23) | (mantissa << 13);
			}
			float f{};
			std::memcpy(&f, &bits, sizeof(f));
			return f;
		}

		class OceanFftGpuTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Full, .rootSignature = zen::MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				_device->ClearValidationMessages();
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
				_shaders = std::make_unique<ShaderLibrary>();
				_psoCache = std::make_unique<PsoCache>(*_device);
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				_psoCache.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			void SubmitAndWait(const std::function<void(rhi::CommandContext&)>& record)
			{
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				record(*context);
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
			}

			/** 任意フォーマットの 2D テクスチャ(SRV|UAV|Copy)を作り、bytesPerTexel の生データを流し込んで SrvCompute へ上げる。 */
			[[nodiscard]] rhi::TextureHandle CreateFilled(const uint32_t size, const rhi::TextureFormat format, const uint32_t bytesPerTexel,
				const uint8_t mips, const std::function<void(uint32_t, uint32_t, uint8_t*)>& fill)
			{
				rhi::TextureCreateDesc desc{};
				desc.width = size;
				desc.height = size;
				desc.format = format;
				desc.numMipLevels = mips;
				desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::UnorderedAccess
					| rhi::TextureUsage::CopyDestination | rhi::TextureUsage::CopySource;
				desc.debugName = u8"OceanTest";
				const rhi::TextureHandle texture{ _device->CreateTexture(desc) };
				const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(texture, 0) };
				const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = layout.totalBytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"OceanTestStaging" }) };
				uint8_t* mapped{ static_cast<uint8_t*>(_device->GetMappedAddress(staging)) };
				std::memset(mapped, 0, static_cast<size_t>(layout.totalBytes));
				for (uint32_t y = 0; y < size; ++y)
				{
					for (uint32_t x = 0; x < size; ++x)
					{
						fill(x, y, mapped + static_cast<size_t>(y) * layout.rowPitchInBytes + static_cast<size_t>(x) * bytesPerTexel);
					}
				}
				SubmitAndWait([&](rhi::CommandContext& context)
					{
						context.TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
						context.CopyBufferToTexture(texture, 0, 0, staging, 0);
						context.TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::SrvCompute });
					});
				_device->DestroyBuffer(staging);
				return texture;
			}

			/** mip 0 を生バイトで読み戻す(CopySrc レイアウト前提)。 */
			/**
			* mip 0 を読み戻す。current が CopySrc 以外なら、CopySrc への遷移とコピー後の復帰をコピーと同じコマンドリストに
			* 入れる(遷移だけの独立提出は D3D12 警告 1356 = バリアだけの ExecuteCommandLists になる)。
			*/
			[[nodiscard]] std::vector<uint8_t> Readback(const rhi::TextureHandle texture, const uint32_t size, const uint32_t bytesPerTexel,
				const rhi::PipelineAccess current = rhi::PipelineAccess::CopySrc)
			{
				const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(texture, 0) };
				const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = layout.totalBytes,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"OceanTestReadback" }) };
				SubmitAndWait([&](rhi::CommandContext& context)
					{
						if (current != rhi::PipelineAccess::CopySrc)
						{
							context.TextureLayoutBarrier({ .texture = texture, .before = current, .after = rhi::PipelineAccess::CopySrc });
						}
						context.CopyTextureToBuffer(readback, 0, texture, 0, 0);
						if (current != rhi::PipelineAccess::CopySrc)
						{
							context.TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::CopySrc, .after = current });
						}
					});
				std::vector<uint8_t> bytes(static_cast<size_t>(size) * size * bytesPerTexel);
				const uint8_t* mapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
				for (uint32_t y = 0; y < size; ++y)
				{
					std::memcpy(bytes.data() + static_cast<size_t>(y) * size * bytesPerTexel,
						mapped + static_cast<size_t>(y) * layout.rowPitchInBytes, static_cast<size_t>(size) * bytesPerTexel);
				}
				_device->DestroyBuffer(readback);
				return bytes;
			}

			/** シミュレーション出力(定常 kOutputSteadyAccess)の mip 0 を読み戻す(状態は読み戻し後に元へ戻る)。 */
			[[nodiscard]] std::vector<uint8_t> ReadbackSteady(const rhi::TextureHandle texture, const uint32_t size, const uint32_t bytesPerTexel)
			{
				return Readback(texture, size, bytesPerTexel, OceanSimulation::kOutputSteadyAccess);
			}

			/** 1 フレームぶんのシミュレーション(FFT → Finalize → foam)を回す。 */
			void RunSimulationFrame(OceanSimulation& simulation, const float timeSeconds)
			{
				RenderGraph graph{ *_device, *_pool };
				simulation.AddPasses(graph, timeSeconds, 0.0f, 0.0f);
				graph.Compile();
				graph.Execute();
				_device->WaitIdle();
			}

			/** GPU 逆 FFT を回して (re, im) を返す。 */
			[[nodiscard]] std::vector<std::complex<float>> RunIfft(const uint32_t n, const std::vector<std::complex<float>>& input)
			{
				const rhi::TextureHandle inOut{ CreateFilled(n, rhi::TextureFormat::R32G32_Float, 8, 1,
					[&](uint32_t x, uint32_t y, uint8_t* dst)
					{
						const float v[2]{ input[y * n + x].real(), input[y * n + x].imag() };
						std::memcpy(dst, v, sizeof(v));
					}) };
				const rhi::TextureHandle scratch{ CreateFilled(n, rhi::TextureFormat::R32G32_Float, 8, 1, [](uint32_t, uint32_t, uint8_t*) {}) };
				{
					OceanSimulation simulation{ *_device, *_shaders, *_psoCache };
					RenderGraph graph{ *_device, *_pool };
					const RGTextureHandle rgInOut{ graph.ImportTexture(u8"OceanTestInOut", inOut, _device->GetTextureDesc(inOut),
						rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::CopySrc) };
					const RGTextureHandle rgScratch{ graph.ImportTexture(u8"OceanTestScratch", scratch, _device->GetTextureDesc(scratch),
						rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute) };
					simulation.AddIfft2DPasses(graph, rgInOut, rgScratch, n);
					graph.Compile();
					graph.Execute();
					_device->WaitIdle();
				}
				const std::vector<uint8_t> bytes{ Readback(inOut, n, 8) };
				std::vector<std::complex<float>> out(static_cast<size_t>(n) * n);
				for (size_t i = 0; i < out.size(); ++i)
				{
					float v[2]{};
					std::memcpy(v, bytes.data() + i * 8, sizeof(v));
					out[i] = { v[0], v[1] };
				}
				_device->DestroyTexture(inOut);
				_device->DestroyTexture(scratch);
				return out;
			}

			/** CPU 参照: 正規化なし逆 DFT(符号 +)。 */
			[[nodiscard]] static std::vector<std::complex<double>> ReferenceIdft(const uint32_t n, const std::vector<std::complex<float>>& input)
			{
				// 分離可能: 行方向 → 列方向。
				std::vector<std::complex<double>> rows(static_cast<size_t>(n) * n);
				std::vector<std::complex<double>> twiddle(n);
				for (uint32_t k = 0; k < n; ++k)
				{
					twiddle[k] = std::polar(1.0, 2.0 * 3.14159265358979323846 * static_cast<double>(k) / static_cast<double>(n));
				}
				for (uint32_t y = 0; y < n; ++y)
				{
					for (uint32_t x = 0; x < n; ++x)
					{
						std::complex<double> sum{};
						for (uint32_t k = 0; k < n; ++k)
						{
							sum += std::complex<double>{ input[y * n + k] } * twiddle[static_cast<size_t>(k) * x % n];
						}
						rows[y * n + x] = sum;
					}
				}
				std::vector<std::complex<double>> out(static_cast<size_t>(n) * n);
				for (uint32_t x = 0; x < n; ++x)
				{
					for (uint32_t y = 0; y < n; ++y)
					{
						std::complex<double> sum{};
						for (uint32_t k = 0; k < n; ++k)
						{
							sum += rows[k * n + x] * twiddle[static_cast<size_t>(k) * y % n];
						}
						out[y * n + x] = sum;
					}
				}
				return out;
			}

			void CompareWithReference(const uint32_t n)
			{
				std::mt19937 rng{ 1234u + n };
				std::uniform_real_distribution<float> dist{ -1.0f, 1.0f };
				std::vector<std::complex<float>> input(static_cast<size_t>(n) * n);
				for (auto& v : input) v = { dist(rng), dist(rng) };
				const std::vector<std::complex<float>> gpu{ RunIfft(n, input) };
				const std::vector<std::complex<double>> ref{ ReferenceIdft(n, input) };
				// 値の大きさは ~N(乱数の和)。fp32 の累積誤差として 1e-3 × N を許容。
				const double tolerance{ 1e-3 * n };
				double worst{ 0.0 };
				for (size_t i = 0; i < gpu.size(); ++i)
				{
					worst = (std::max)(worst, std::abs(std::complex<double>{ gpu[i] } - ref[i]));
				}
				EXPECT_LT(worst, tolerance) << "N=" << n;
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
		};
	}

	TEST_F(OceanFftGpuTest, ImpulseBecomesConstant)
	{
		const uint32_t n{ 128 };
		std::vector<std::complex<float>> input(static_cast<size_t>(n) * n);
		input[0] = { 1.0f, 0.0f };
		const std::vector<std::complex<float>> gpu{ RunIfft(n, input) };
		for (size_t i = 0; i < gpu.size(); ++i)
		{
			ASSERT_NEAR(gpu[i].real(), 1.0f, 1e-5f) << i;
			ASSERT_NEAR(gpu[i].imag(), 0.0f, 1e-5f) << i;
		}
	}

	TEST_F(OceanFftGpuTest, MatchesReferenceIdft128) { CompareWithReference(128); }
	TEST_F(OceanFftGpuTest, MatchesReferenceIdft256) { CompareWithReference(256); }
	TEST_F(OceanFftGpuTest, MatchesReferenceIdft512) { CompareWithReference(512); }

	TEST_F(OceanFftGpuTest, HermitianPackingSeparatesTwoRealSignals)
	{
		// z(k) = A(k) + i·B(k)(A, B 共に Hermitian)→ IFFT の real = a(x)、imag = b(x)。
		// A = 単一コサイン(index ±3)、B = 単一コサイン(index ±5)。
		const uint32_t n{ 128 };
		std::vector<std::complex<float>> input(static_cast<size_t>(n) * n);
		input[3] += { 0.5f, 0.0f };
		input[n - 3] += { 0.5f, 0.0f };
		input[5] += { 0.0f, 0.5f };
		input[n - 5] += { 0.0f, 0.5f };
		const std::vector<std::complex<float>> gpu{ RunIfft(n, input) };
		for (uint32_t x = 0; x < n; ++x)
		{
			const float a{ std::cos(2.0f * 3.14159265f * 3.0f * static_cast<float>(x) / static_cast<float>(n)) };
			const float b{ std::cos(2.0f * 3.14159265f * 5.0f * static_cast<float>(x) / static_cast<float>(n)) };
			ASSERT_NEAR(gpu[x].real(), a, 1e-4f) << x;
			ASSERT_NEAR(gpu[x].imag(), b, 1e-4f) << x;
		}
	}

	TEST_F(OceanFftGpuTest, SingleWaveFinalizeMatchesAnalytic)
	{
		// z0 に k = 3Δk の単一波(index N/2±3、振幅 A/2)、z2 に対応するスペクトル微分 hx = i·k·h を置き、
		// IFFT ×4 → Finalize。期待: h(x) = A cos(kx)(全行)、Dx=Dz=0、derivs.x = -A k sin(kx)
		// (スペクトル厳密勾配 = sinc 減衰なしの解析値一致)、derivs.y/z/w = 0。
		const uint32_t n{ 128 };
		const float amplitude{ 2.0f };
		const float patchLength{ 64.0f };
		const float texelSize{ patchLength / static_cast<float>(n) };
		const float k{ 2.0f * 3.14159265f * 3.0f / patchLength };
		std::vector<std::complex<float>> spec0(static_cast<size_t>(n) * n);
		std::vector<std::complex<float>> spec2(static_cast<size_t>(n) * n);
		spec0[static_cast<size_t>(n / 2) * n + n / 2 + 3] = { amplitude * 0.5f, 0.0f };
		spec0[static_cast<size_t>(n / 2) * n + n / 2 - 3] = { amplitude * 0.5f, 0.0f };
		// hx(k) = i·kx·h(k)(±k で kx の符号が変わる)。
		spec2[static_cast<size_t>(n / 2) * n + n / 2 + 3] = { 0.0f, k * amplitude * 0.5f };
		spec2[static_cast<size_t>(n / 2) * n + n / 2 - 3] = { 0.0f, -k * amplitude * 0.5f };
		const auto fillSpec{ [&](const std::vector<std::complex<float>>& spec) {
			return CreateFilled(n, rhi::TextureFormat::R32G32_Float, 8, 1,
				[&](uint32_t x, uint32_t y, uint8_t* dst)
				{
					const float v[2]{ spec[y * n + x].real(), spec[y * n + x].imag() };
					std::memcpy(dst, v, sizeof(v));
				});
		} };
		const rhi::TextureHandle spectrum0{ fillSpec(spec0) };
		const rhi::TextureHandle spectrum2{ fillSpec(spec2) };
		const auto zero{ [](uint32_t, uint32_t, uint8_t*) {} };
		const rhi::TextureHandle spectrum1{ CreateFilled(n, rhi::TextureFormat::R32G32_Float, 8, 1, zero) };
		const rhi::TextureHandle spectrum3{ CreateFilled(n, rhi::TextureFormat::R32G32_Float, 8, 1, zero) };
		const rhi::TextureHandle scratch{ CreateFilled(n, rhi::TextureFormat::R32G32_Float, 8, 1, zero) };
		const rhi::TextureHandle displacement{ CreateFilled(n, rhi::TextureFormat::R16G16B16A16_Float, 8, 1, zero) };
		const rhi::TextureHandle derivs{ CreateFilled(n, rhi::TextureFormat::R16G16B16A16_Float, 8, 1, zero) };
		{
			OceanSimulation simulation{ *_device, *_shaders, *_psoCache };
			RenderGraph graph{ *_device, *_pool };
			const auto import{ [&](const char8_t* name, rhi::TextureHandle t, rhi::PipelineAccess final) {
				return graph.ImportTexture(name, t, _device->GetTextureDesc(t), rhi::PipelineAccess::SrvCompute, final);
			} };
			const RGTextureHandle rgSpec0{ import(u8"Spec0", spectrum0, rhi::PipelineAccess::SrvCompute) };
			const RGTextureHandle rgSpec1{ import(u8"Spec1", spectrum1, rhi::PipelineAccess::SrvCompute) };
			const RGTextureHandle rgSpec2{ import(u8"Spec2", spectrum2, rhi::PipelineAccess::SrvCompute) };
			const RGTextureHandle rgSpec3{ import(u8"Spec3", spectrum3, rhi::PipelineAccess::SrvCompute) };
			const RGTextureHandle rgScratch{ import(u8"Scratch", scratch, rhi::PipelineAccess::SrvCompute) };
			const RGTextureHandle rgDisp{ import(u8"Disp", displacement, rhi::PipelineAccess::CopySrc) };
			const RGTextureHandle rgDerivs{ import(u8"Derivs", derivs, rhi::PipelineAccess::CopySrc) };
			simulation.AddIfft2DPasses(graph, rgSpec0, rgScratch, n);
			simulation.AddIfft2DPasses(graph, rgSpec1, rgScratch, n);
			simulation.AddIfft2DPasses(graph, rgSpec2, rgScratch, n);
			simulation.AddIfft2DPasses(graph, rgSpec3, rgScratch, n);
			simulation.AddFinalizePasses(graph, rgSpec0, rgSpec1, rgSpec2, rgSpec3, rgDisp, rgDerivs, n, 1.0f, 1.0f);
			graph.Compile();
			graph.Execute();
			_device->WaitIdle();
		}
		const std::vector<uint8_t> disp{ Readback(displacement, n, 8) };
		const std::vector<uint8_t> dv{ Readback(derivs, n, 8) };
		const auto texel{ [&](const std::vector<uint8_t>& bytes, uint32_t x, uint32_t y, uint32_t channel) {
			uint16_t h{};
			std::memcpy(&h, bytes.data() + (static_cast<size_t>(y) * n + x) * 8 + channel * 2, sizeof(h));
			return HalfToFloat(h);
		} };
		for (const uint32_t y : { 0u, 17u, n - 1 })
		{
			for (uint32_t x = 0; x < n; x += 7)
			{
				const float expectedH{ amplitude * std::cos(k * static_cast<float>(x) * texelSize) };
				EXPECT_NEAR(texel(disp, x, y, 1), expectedH, 0.01f) << "h at " << x << "," << y;
				EXPECT_NEAR(texel(disp, x, y, 0), 0.0f, 0.01f) << "dx at " << x;
				EXPECT_NEAR(texel(disp, x, y, 2), 0.0f, 0.01f) << "dz at " << x;
				EXPECT_NEAR(texel(disp, x, y, 3), 0.0f, 0.01f) << "dxz at " << x;
				const float expectedSlope{ -amplitude * k * std::sin(k * static_cast<float>(x) * texelSize) };
				EXPECT_NEAR(texel(dv, x, y, 0), expectedSlope, 0.01f) << "hx at " << x;
				EXPECT_NEAR(texel(dv, x, y, 1), 0.0f, 0.01f) << "hz at " << x;
				EXPECT_NEAR(texel(dv, x, y, 2), 0.0f, 0.01f) << "dxx at " << x;
				EXPECT_NEAR(texel(dv, x, y, 3), 0.0f, 0.01f) << "dzz at " << x;
			}
		}
		for (const rhi::TextureHandle t : { spectrum0, spectrum1, spectrum2, spectrum3, scratch, displacement, derivs })
		{
			_device->DestroyTexture(t);
		}
	}

	TEST_F(OceanFftGpuTest, WavesTravelDownwindAndCrestsArePinched)
	{
		// 符号規約の回帰テスト(2026-09-04 監査): (1) 波は風下(+X)へ進む = 2 時刻の高さ場の相互相関が +x 側で大きい、
		// (2) choppiness は Gerstner 型 = 波頭で J < 1(高さと Jacobian の共分散が負)= 泡が波頭に出る。
		constexpr uint32_t n{ 128 };
		OceanSimulation simulation{ *_device, *_shaders, *_psoCache };
		OceanSimulationSettings settings{};
		settings.spectrum.resolution = n;
		settings.spectrum.patchLength = 256.0f;
		settings.spectrum.windSpeed = 8.0f;
		settings.spectrum.windDirX = 1.0f;
		settings.spectrum.windDirZ = 0.0f;
		settings.spectrum.fetch = 100000.0f;
		settings.amplitude = 1.0f;
		settings.choppiness = 1.0f;
		simulation.SetSettings(settings);

		const auto channel{ [](const std::vector<uint8_t>& bytes, const uint32_t x, const uint32_t y, const uint32_t c) {
			uint16_t h{};
			std::memcpy(&h, bytes.data() + (static_cast<size_t>(y) * n + x) * 8 + c * 2, sizeof(h));
			return HalfToFloat(h);
		} };

		RunSimulationFrame(simulation, 0.0f);
		const std::vector<uint8_t> disp0{ ReadbackSteady(simulation.DisplacementTexture(0), n, 8) };
		const std::vector<uint8_t> derivs0{ ReadbackSteady(simulation.DerivsTexture(0), n, 8) };
		RunSimulationFrame(simulation, 0.5f);
		const std::vector<uint8_t> disp1{ ReadbackSteady(simulation.DisplacementTexture(0), n, 8) };

		// (1) 相互相関: h0(x) と h1(x+s) の内積を s = ±1..±6 テクセルで比べる(位相速度 ≈ 9m/s × 0.5s ≈ 2 テクセル)。
		double forward{ 0.0 };
		double backward{ 0.0 };
		for (int s = 1; s <= 6; ++s)
		{
			for (uint32_t y = 0; y < n; ++y)
			{
				for (uint32_t x = 0; x < n; ++x)
				{
					const float h0{ channel(disp0, x, y, 1) };
					forward += h0 * channel(disp1, (x + s) % n, y, 1);
					backward += h0 * channel(disp1, (x + n - s) % n, y, 1);
				}
			}
		}
		EXPECT_GT(forward, backward) << "波が風上へ進んでいる(時間発展の符号)";

		// (2) 波頭で J < 1: cov(h, J) < 0(J = (1+dxx)(1+dzz) - dxz²)。
		double sumH{ 0.0 };
		double sumJ{ 0.0 };
		double sumHJ{ 0.0 };
		for (uint32_t y = 0; y < n; ++y)
		{
			for (uint32_t x = 0; x < n; ++x)
			{
				const double h{ channel(disp0, x, y, 1) };
				const double dxz{ channel(disp0, x, y, 3) };
				const double dxx{ channel(derivs0, x, y, 2) };
				const double dzz{ channel(derivs0, x, y, 3) };
				const double j{ (1.0 + dxx) * (1.0 + dzz) - dxz * dxz };
				sumH += h;
				sumJ += j;
				sumHJ += h * j;
			}
		}
		const double count{ static_cast<double>(n) * n };
		const double covariance{ sumHJ / count - (sumH / count) * (sumJ / count) };
		EXPECT_LT(covariance, 0.0) << "choppiness の符号が逆(谷が尖り泡が谷に出る)";
	}
}
