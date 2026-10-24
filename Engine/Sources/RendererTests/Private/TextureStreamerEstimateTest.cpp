// テクスチャストリーミングの見積もり(TextureStreamer::AccumulateView。Docs/Design/VideoMemoryBudget.md §8.7)の契約:
//  - 既定の経路(r.Streaming.EstimateMode 1 = 密な番号の表 + チャンク並列 + テクスチャごとに ppu の最大から mip を 1 回)は、
//    従来の逐次(0 = 要求ごとに表を引いて mip を求め、最小を取る)と同じ要求を出す。分け方(TaskSystem の有無)にも依らない。
//  - その前提 = MipForPixelsPerUv は ppu について単調(ppu が大きいほど細かい mip)で、下限・非有限の扱いが丸めと一致する。
#include <ZnRenderer/TextureStreamer.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderer/TextureRenderResource.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/ShaderConstantSlot.h> // MakeGlobalRootSignatureDesc
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Tasks/TaskSystem.h>
#include <ZnRhi/Rhi.h>
#include "TestCVars.h"
#include <gtest/gtest.h>

#include <algorithm>
#include <bit>
#include <cinttypes>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <limits>
#include <memory>
#include <random>
#include <set>
#include <vector>

namespace zen::test
{
	namespace
	{
		[[nodiscard]] uint8_t Mip(const uint32_t size, const uint32_t mipCount, const float pixelsPerUvUnit, const float bias)
		{
			return TextureStreamer::MipForPixelsPerUv(size, size, mipCount, pixelsPerUvUnit, bias);
		}
	}

	// MipForPixelsPerUv は ppu について単調(大きいほど細かい = 番号が小さい)。境目(log2(size/ppu) + bias が整数になる ppu)の
	// 前後 ±1024 ulp を全て調べる(log2 の丸めで floor が逆戻りすると、「ppu の最大の mip = 要求ごとの mip の最小」が崩れる)。
	// 全域(1e-3 〜 +∞)も粗く調べる。下限(1e-3 以下は全て同じ)と、NaN の mip が NaN の符号・中身に依らないこと(見積もりは
	// NaN の要求を印だけで数え、合わせた後に MipForPixelsPerUv(NaN) を 1 回使う)も、見積もりの集約の前提。
	TEST(TextureStreamerEstimate, MipForPixelsPerUvIsMonotoneAroundEveryStep)
	{
		const uint32_t sizes[]{ 1u, 2u, 3u, 5u, 64u, 100u, 255u, 256u, 384u, 640u, 1000u, 1024u, 4096u, 6000u, 16384u };
		const float biases[]{ -0.5f, 0.0f, -1.0f, 0.25f, -0.37f, 0.6f };
		constexpr uint32_t kMipCount{ 15 };
		constexpr int32_t kWindowUlps{ 1024 };
		uint32_t windows{ 0 };
		uint32_t windowsWithStep{ 0 };
		for (const uint32_t size : sizes)
		{
			for (const float bias : biases)
			{
				for (uint32_t step{ 1 }; step < kMipCount; ++step)
				{
					// log2(size / x) + bias = step の x(倍精度で求めた境目の近く)。
					const double edge{ static_cast<double>(size) * std::exp2(static_cast<double>(bias) - static_cast<double>(step)) };
					if (edge < 1.0e-2 || edge > 1.0e30)
					{
						continue; // 下限(1e-3)で丸まる側 = 境目が無い
					}
					const int64_t centerBits{ static_cast<int64_t>(std::bit_cast<uint32_t>(static_cast<float>(edge))) };
					uint8_t previous{ Mip(size, kMipCount, std::bit_cast<float>(static_cast<uint32_t>(centerBits - kWindowUlps)), bias) };
					const uint8_t first{ previous };
					for (int32_t offset{ -kWindowUlps + 1 }; offset <= kWindowUlps; ++offset)
					{
						const float x{ std::bit_cast<float>(static_cast<uint32_t>(centerBits + offset)) };
						const uint8_t mip{ Mip(size, kMipCount, x, bias) };
						ASSERT_LE(mip, previous) << "ppu が増えたのに粗い mip へ戻った: size " << size << " bias " << bias << " step " << step
							<< " ppu " << x;
						previous = mip;
					}
					++windows;
					windowsWithStep += previous != first ? 1u : 0u;
				}
			}
		}
		// 窓が境目を含んでいる(検査が空振りしていない)。
		EXPECT_GT(windows, 500u);
		EXPECT_EQ(windowsWithStep, windows) << "境目を含まない窓がある(境目の位置の計算がずれている)";

		const float infinity{ std::numeric_limits<float>::infinity() };
		// 実行時に作る NaN(0 × ∞。x86 では符号付きの既定 NaN)と、符号・中身の違う NaN。
		volatile float zero{ 0.0f };
		const float computedNan{ zero * infinity };
		const float negativeNan{ std::bit_cast<float>(0xFFC00000u) };
		const float payloadNan{ std::bit_cast<float>(0x7FC12345u) };
		ASSERT_GT(std::bit_cast<uint32_t>(computedNan) & 0x7FFFFFFFu, 0x7F800000u); // NaN(/fp:fast なので isnan ではなくビットで見る)
		for (const uint32_t size : sizes)
		{
			for (const float bias : biases)
			{
				const uint8_t floor{ Mip(size, kMipCount, 1.0e-3f, bias) };
				EXPECT_EQ(Mip(size, kMipCount, 0.0f, bias), floor);
				EXPECT_EQ(Mip(size, kMipCount, -0.0f, bias), floor);
				EXPECT_EQ(Mip(size, kMipCount, 5.0e-4f, bias), floor);
				EXPECT_EQ(Mip(size, kMipCount, -7.0f, bias), floor);
				EXPECT_EQ(Mip(size, kMipCount, -infinity, bias), floor);
				const uint8_t nanMip{ Mip(size, kMipCount, std::numeric_limits<float>::quiet_NaN(), bias) };
				EXPECT_EQ(Mip(size, kMipCount, computedNan, bias), nanMip);
				EXPECT_EQ(Mip(size, kMipCount, negativeNan, bias), nanMip);
				EXPECT_EQ(Mip(size, kMipCount, payloadNan, bias), nanMip);

				// 全域を粗く(1/8 オクターブごと)たどって +∞ まで単調。
				uint8_t previous{ floor };
				for (float x{ 1.0e-3f }; x < 3.0e38f; x *= 1.0905077f)
				{
					const uint8_t mip{ Mip(size, kMipCount, x, bias) };
					ASSERT_LE(mip, previous) << "size " << size << " bias " << bias << " ppu " << x;
					previous = mip;
				}
				EXPECT_LE(Mip(size, kMipCount, infinity, bias), previous);
			}
		}
	}

	// 単調性の根 = log2(float) が単調であること(この CRT の実装の性質)。範囲 = size(≤ 16384)/ ppu(≥ 1e-3)のうち、
	// mip の境目が来うる 2^-4 .. 2^26 の全 float(約 2.5 億個。Debug で約 1 秒)。ループをベクトル化させない(ベクトル版の log2 は
	// 別の実装 = MipForPixelsPerUv が使うスカラーの log2 を調べたことにならない)。
	TEST(TextureStreamerEstimate, Log2fIsMonotoneOverStreamingRange)
	{
		const uint32_t beginBits{ std::bit_cast<uint32_t>(0.0625f) };
		const uint32_t endBits{ std::bit_cast<uint32_t>(67108864.0f) };
		float previous{ std::log2(std::bit_cast<float>(beginBits)) };
		uint64_t violations{ 0 };
#if defined(_MSC_VER) && !defined(__clang__)
#pragma loop(no_vector)
#endif
		for (uint32_t bits{ beginBits + 1 }; bits <= endBits; ++bits)
		{
			const float x{ std::bit_cast<float>(bits) };
			const float value{ std::log2(x) };
			if (value < previous)
			{
				if (++violations <= 8)
				{
					ADD_FAILURE() << "log2 が逆戻り: x " << x << " → " << value << " < " << previous;
				}
			}
			previous = value;
		}
		EXPECT_EQ(violations, 0u);
		std::printf("[Log2fMonotone] %u 個の float を調べた(違反 %" PRIu64 ")\n", endBits - beginBits + 1u, violations);
	}

	namespace
	{
		struct TextureSpec final
		{
			uint32_t width{ 0 };
			uint32_t height{ 0 };
		};

		[[nodiscard]] uint32_t FullMipCount(const uint32_t width, const uint32_t height)
		{
			uint32_t mips{ 1 };
			uint32_t size{ (std::max)(width, height) };
			while (size > 1u)
			{
				size /= 2u;
				++mips;
			}
			return mips;
		}

		[[nodiscard]] std::vector<std::byte> MakeChain(const uint32_t width, const uint32_t height, const uint32_t mips)
		{
			size_t bytes{ 0 };
			uint32_t w{ width };
			uint32_t h{ height };
			for (uint32_t mip{ 0 }; mip < mips; ++mip)
			{
				bytes += TextureMipByteSize(rhi::TextureFormat::R8G8B8A8_Unorm, w, h);
				w = (std::max)(1u, w / 2u);
				h = (std::max)(1u, h / 2u);
			}
			return std::vector<std::byte>(bytes, std::byte{ 0x40 });
		}

		/** バウンズ(2 頂点の AABB)とサブメッシュ(スロット・UV 密度)だけを持つメッシュ(見積もりが読むのはこれだけ)。 */
		struct MeshSpec final
		{
			Vector3f boundsMin{};
			Vector3f boundsMax{};
			std::vector<SubMesh> subMeshes{};
		};

		class TextureStreamerEstimateTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::DebugLayer,
					.rootSignature = MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				_device->ClearValidationMessages();
				_uploads = std::make_unique<GpuUploadManager>(*_device);
				_streamer = std::make_unique<TextureStreamer>(*_device, *_uploads);
				_meshes = std::make_unique<MeshFeature>(*_device);
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				_meshes.reset();
				for (StaticMeshRenderResource& resource : _meshResources)
				{
					resource.Destroy(*_device);
				}
				_meshResources.clear();
				_streamer.reset();
				_uploads->Flush();
				_device->WaitIdle();
				_uploads.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ reinterpret_cast<const char*>(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			/** 描画フレーム 1 回ぶん(RenderSystem::BeginRenderFrame と同じ順)。BeginFrame が要求を wantedTop へ移す。 */
			void Frame()
			{
				_device->BeginFrame();
				_uploads->RetireCompleted();
				_streamer->BeginFrame();
				_uploads->Flush();
				_device->EndFrame();
			}

			/** ストリーミング対象のテクスチャを作る(作れたら SRV を _srvs に足す)。 */
			void CreateTexture(const TextureSpec& spec)
			{
				const uint32_t mips{ FullMipCount(spec.width, spec.height) };
				const std::vector<std::byte> pixels{ MakeChain(spec.width, spec.height, mips) };
				const TextureStreamer::Created created{ _streamer->TryCreate(TextureStreamer::CreateDesc{ .width = spec.width,
					.height = spec.height, .mipCount = mips, .format = rhi::TextureFormat::R8G8B8A8_Unorm, .pixels = pixels,
					.debugName = u8"EstimateTest" }) };
				if (created.texture.IsValid())
				{
					_textures.push_back(created.texture);
					_srvs.push_back(created.srvIndex);
				}
			}

			void CreateMesh(const MeshSpec& spec)
			{
				const float positions[6]{ spec.boundsMin.GetX(), spec.boundsMin.GetY(), spec.boundsMin.GetZ(),
					spec.boundsMax.GetX(), spec.boundsMax.GetY(), spec.boundsMax.GetZ() };
				const uint32_t indices[3]{ 0u, 1u, 0u };
				_meshResources.push_back(StaticMeshRenderResource::Create(*_device, *_uploads,
					Span<const std::byte>{ reinterpret_cast<const std::byte*>(positions), sizeof(positions) }, 12u,
					Span<const std::byte>{ reinterpret_cast<const std::byte*>(indices), sizeof(indices) }, rhi::IndexFormat::Uint32,
					Span<const SubMesh>{ spec.subMeshes.data(), spec.subMeshes.size() }, u8"EstimateTestMesh"));
			}

			/** 全テクスチャの直近の要求(BeginFrame が移した wantedTop。0xFF = 要求なし)。 */
			[[nodiscard]] std::vector<uint8_t> WantedMips() const
			{
				std::vector<uint8_t> wanted{};
				for (const uint32_t srv : _srvs)
				{
					wanted.push_back(_streamer->GetTextureState(srv).wantedTopMip);
				}
				return wanted;
			}

			/** views を mode の実装で見積もり、1 フレーム進めて要求を返す。 */
			[[nodiscard]] std::vector<uint8_t> Estimate(const char8_t* mode, const std::vector<RenderView>& views)
			{
				ScopedCVars cvars{};
				EXPECT_TRUE(cvars.Set(u8"r.Streaming.EstimateMode", mode));
				for (const RenderView& view : views)
				{
					_streamer->AccumulateView(view, *_meshes);
				}
				Frame();
				return WantedMips();
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<GpuUploadManager> _uploads{};
			std::unique_ptr<TextureStreamer> _streamer{};
			std::unique_ptr<MeshFeature> _meshes{};
			std::vector<StaticMeshRenderResource> _meshResources{};
			std::vector<rhi::TextureHandle> _textures{};
			std::vector<uint32_t> _srvs{};
		};

		[[nodiscard]] float Uniform(std::mt19937& random, const float low, const float high)
		{
			return std::uniform_real_distribution<float>{ low, high }(random);
		}

		[[nodiscard]] Vector3f RandomUnit(std::mt19937& random)
		{
			for (;;)
			{
				const Vector3f v{ Uniform(random, -1.0f, 1.0f), Uniform(random, -1.0f, 1.0f), Uniform(random, -1.0f, 1.0f) };
				const float length{ v.Length() };
				if (length > 0.1f && length <= 1.0f)
				{
					return v * (1.0f / length);
				}
			}
		}

		/** 乱数の view(透視・正射影・内部解像度 ≠ 出力解像度を混ぜる)。 */
		[[nodiscard]] RenderView MakeRandomView(std::mt19937& random, const uint32_t index)
		{
			struct Size final { uint32_t width; uint32_t height; };
			const Size outputs[]{ { 1920u, 1080u }, { 640u, 360u }, { 3840u, 2160u }, { 1278u, 684u } };
			const Size output{ outputs[std::uniform_int_distribution<uint32_t>{ 0u, 3u }(random)] };
			RenderView view{};
			const float renderScale{ (index % 3u) == 0u ? 0.5f : 1.0f };
			view.SetDimensions(static_cast<uint32_t>(static_cast<float>(output.width) * renderScale),
				static_cast<uint32_t>(static_cast<float>(output.height) * renderScale));
			view.SetOutputDimensions(output.width, output.height);
			const Vector3f position{ Uniform(random, -200.0f, 200.0f), Uniform(random, -50.0f, 80.0f), Uniform(random, -200.0f, 200.0f) };
			const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f },
				Quaternion::FromAxisAngle(RandomUnit(random), Uniform(random, -3.1f, 3.1f)), position) };
			const float aspect{ static_cast<float>(output.width) / static_cast<float>(output.height) };
			const Matrix44f viewToClip{ (index % 4u) == 3u
				? Matrix44f::OrthographicReverseRh(Uniform(random, 2.0f, 400.0f) * aspect, Uniform(random, 2.0f, 400.0f), 0.1f, 5000.0f)
				: Matrix44f::PerspectiveInfiniteReverseRh(Uniform(random, 0.2f, 1.9f), aspect, 0.1f) };
			view.SetViewTransforms(cameraToWorld.InverseFast(), viewToClip);
			return view;
		}
	}

	// 既定の経路(密な番号の表 + チャンク並列)は従来の逐次と同じ要求を出す。乱数のシーン(非一様・鏡映・大きさ 0・NaN の変換、
	// UV 密度あり/なし、範囲外のスロット、ストリーミング対象外・無効な SRV)と乱数の view(複数 view の合算を含む)で、全テクスチャの
	// 要求 mip を比べる。テクスチャごとに要る mip が散らばるよう、材質の組(グループ)ごとに専用のメッシュ(UV 密度を 10^-2〜10^3 に
	// 散らす)と専用のテクスチャを持たせる。TaskSystem あり(4 チャンク)・なし(逐次)の両方。途中でテクスチャを解放・追加して
	// 密な番号の入れ替え(末尾との交換)も通す。
	TEST_F(TextureStreamerEstimateTest, DenseParallelEstimateMatchesSequentialReference)
	{
		std::mt19937 random{ 20261013u };
		const TextureSpec specs[]{ { 256u, 256u }, { 512u, 256u }, { 256u, 1024u }, { 384u, 384u }, { 640u, 360u },
			{ 1024u, 1024u }, { 300u, 700u }, { 2048u, 512u }, { 1000u, 1000u }, { 257u, 129u }, { 512u, 512u }, { 768u, 256u },
			{ 256u, 512u }, { 2048u, 2048u }, { 600u, 600u }, { 1024u, 256u }, { 333u, 999u }, { 512u, 1024u }, { 4096u, 256u },
			{ 300u, 300u }, { 1536u, 768u }, { 256u, 2048u }, { 700u, 300u }, { 1024u, 512u } };
		for (const TextureSpec& spec : specs)
		{
			CreateTexture(spec);
		}
		ASSERT_GE(_srvs.size(), 20u) << "ストリーミング対象として作れたテクスチャが少ない";
		Frame(); // mip tail を書き終えて表示できる状態にする(要求の記録とは無関係だが通常の状態にそろえる)

		// グループ g = 専用のメッシュ g(UV 密度 d_g)+ 専用のテクスチャ g(偶数はもう 1 枚)。最後のテクスチャは大きさ 0 の
		// インスタンスにしか結ばない = 要求の無いテクスチャ。
		const size_t groupCount{ _srvs.size() - 1u };
		for (size_t group{ 0 }; group < groupCount; ++group)
		{
			const float density{ std::pow(10.0f, Uniform(random, -2.0f, 3.0f)) };
			const float half{ Uniform(random, 0.05f, 40.0f) };
			MeshSpec spec{ Vector3f{ -half, -half * 0.3f, -half }, Vector3f{ half, half * 0.7f, half * 0.5f }, {} };
			spec.subMeshes.push_back(SubMesh{ 3u, 0u, 0, 0u, density });
			if (group % 3u == 1u)
			{
				spec.subMeshes.push_back(SubMesh{ 3u, 0u, 0, 1u, density * 7.0f });
			}
			if (group % 4u == 2u)
			{
				spec.subMeshes.push_back(SubMesh{ 3u, 0u, 0, 1u, 0.0f }); // UV 密度不明 = メッシュ全体の近似
			}
			if (group % 5u == 4u)
			{
				spec.subMeshes.push_back(SubMesh{ 3u, 0u, 0, 3u, density }); // 範囲外のスロット(結線 3 個)= 飛ばす
			}
			CreateMesh(spec);
		}
		_uploads->Flush();

		// 対象外(固定番号・未使用)と範囲外・無効の SRV。
		const uint32_t notStreamed[]{ 0u, 1u, 3u, 12345u, rhi::BindlessResourceCapacity - 1u, rhi::BindlessResourceCapacity,
			rhi::InvalidBindlessIndex };
		const auto pickNotStreamed = [&]
		{
			return notStreamed[std::uniform_int_distribution<size_t>{ 0u, std::size(notStreamed) - 1u }(random)];
		};
		const auto randomTransform = [&](const uint32_t index)
		{
			const float s{ Uniform(random, 0.2f, 5.0f) };
			Vector3f scale{ s * Uniform(random, 0.5f, 2.0f), s * Uniform(random, 0.5f, 2.0f), s * Uniform(random, 0.5f, 2.0f) };
			if (index % 10u == 3u)
			{
				scale = Vector3f{ -scale.GetX(), scale.GetY(), scale.GetZ() }; // 鏡映
			}
			if (index % 61u == 7u)
			{
				scale = Vector3f{ 0.0f, 0.0f, 0.0f }; // 大きさ 0 = 要求しない
			}
			Vector3f translation{ Uniform(random, -1500.0f, 1500.0f), Uniform(random, -100.0f, 100.0f), Uniform(random, -1500.0f, 1500.0f) };
			if (index % 211u == 11u)
			{
				translation = Vector3f{ std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f }; // NaN の要求
			}
			return Matrix44f::FromScaleRotationTranslation(scale,
				Quaternion::FromAxisAngle(RandomUnit(random), Uniform(random, -3.1f, 3.1f)), translation);
		};

		uint32_t instanceIndex{ 0 };
		for (size_t group{ 0 }; group < groupCount; ++group)
		{
			for (uint32_t copy{ 0 }; copy < 120u; ++copy)
			{
				MeshMaterialBinding slot0{};
				slot0.streamingTextureSrvs[slot0.streamingTextureCount++] = _srvs[group];
				if (group % 2u == 0u)
				{
					slot0.streamingTextureSrvs[slot0.streamingTextureCount++] = _srvs[(group + 1u) % groupCount];
				}
				slot0.streamingTextureSrvs[slot0.streamingTextureCount++] = pickNotStreamed();
				MeshMaterialBinding slot1{};
				slot1.streamingTextureSrvs[slot1.streamingTextureCount++] = _srvs[(group + 3u) % groupCount];
				MeshMaterialBinding slot2{};
				slot2.streamingTextureSrvs[slot2.streamingTextureCount++] = pickNotStreamed();
				(void)_meshes->AcquireMesh(_meshResources[group], { slot0, slot1, slot2 }, randomTransform(instanceIndex++));
			}
		}
		// 要求の無いテクスチャ: 大きさ 0 のインスタンスだけが結ぶ。
		{
			MeshMaterialBinding binding{};
			binding.streamingTextureSrvs[binding.streamingTextureCount++] = _srvs.back();
			(void)_meshes->AcquireMesh(_meshResources[0], { binding, binding, binding },
				Matrix44f::FromScaleRotationTranslation(Vector3f{ 0.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 2.0f, 3.0f }));
		}
		// 雑音: 要求の無いテクスチャ以外から乱数で最大 8 枚を結ぶインスタンス(少数)。
		std::vector<uint32_t> srvPool{ _srvs.begin(), _srvs.end() - 1 };
		srvPool.insert(srvPool.end(), std::begin(notStreamed), std::end(notStreamed));
		for (uint32_t noise{ 0 }; noise < 40u; ++noise)
		{
			MeshMaterialBinding binding{};
			binding.streamingTextureCount = static_cast<uint8_t>(std::uniform_int_distribution<uint32_t>{ 0u,
				MeshMaterialBinding::kMaxStreamingTextures }(random));
			for (uint32_t index{ 0 }; index < binding.streamingTextureCount; ++index)
			{
				binding.streamingTextureSrvs[index] = srvPool[std::uniform_int_distribution<size_t>{ 0u, srvPool.size() - 1u }(random)];
			}
			(void)_meshes->AcquireMesh(_meshResources[noise % _meshResources.size()], { binding, binding, binding },
				randomTransform(instanceIndex++));
		}

		std::set<uint8_t> distinctMips{};
		uint32_t requested{ 0 };
		uint32_t compared{ 0 };
		const auto compareTrials = [&](const uint32_t trials, const uint32_t seedOffset)
		{
			for (uint32_t trial{ 0 }; trial < trials; ++trial)
			{
				std::vector<RenderView> views{};
				const uint32_t viewCount{ 1u + (trial % 3u) }; // 1〜3 view の合算(view をまたぐ最小)
				for (uint32_t viewIndex{ 0 }; viewIndex < viewCount; ++viewIndex)
				{
					views.push_back(MakeRandomView(random, trial * 7u + viewIndex + seedOffset));
				}
				const std::vector<uint8_t> reference{ Estimate(u8"0", views) };
				const std::vector<uint8_t> dense{ Estimate(u8"1", views) };
				ASSERT_EQ(reference.size(), dense.size());
				for (size_t texture{ 0 }; texture < reference.size(); ++texture)
				{
					EXPECT_EQ(dense[texture], reference[texture]) << "テクスチャ " << texture << "(srv " << _srvs[texture] << ")・試行 "
						<< trial;
					distinctMips.insert(reference[texture]);
					requested += reference[texture] != 0xFFu ? 1u : 0u;
					++compared;
				}
			}
		};

		// 逐次(TaskSystem なし)。
		compareTrials(8, 0u);
		// チャンク並列(約 2800 件 / 64 → ワーカー数 4 で 4 チャンク)。
		TaskSystem taskSystem{ TaskSystemDesc{ .workerCount = 4, .debugName = u8"TextureStreamerEstimateTest" } };
		_streamer->SetTaskSystem(&taskSystem);
		compareTrials(12, 100u);

		// 密な番号の入れ替え: 途中のテクスチャを解放(末尾と交換)し、新しく作る(SRV が再利用されうる = 古い結線の要求が
		// 新しいテクスチャへ届くが、両方の経路で同じ)。
		_streamer->Release(_textures[2]);
		_streamer->Release(_textures[0]);
		_textures.erase(_textures.begin() + 2);
		_srvs.erase(_srvs.begin() + 2);
		_textures.erase(_textures.begin());
		_srvs.erase(_srvs.begin());
		CreateTexture(TextureSpec{ 512u, 512u });
		CreateTexture(TextureSpec{ 128u, 2048u });
		Frame();
		compareTrials(8, 200u);
		_streamer->SetTaskSystem(nullptr);

		// 比較が空振りしていない: 要求のあるテクスチャがあり、mip が散らばっている。
		EXPECT_GT(compared, 500u);
		EXPECT_GT(requested, compared / 4u);
		EXPECT_GE(distinctMips.size(), 6u);
		std::printf("[EstimateMatch] 比較 %u 件・要求あり %u 件・異なる mip %zu 種\n", compared, requested, distinctMips.size());
	}
}
