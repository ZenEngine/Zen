// テクスチャストリーミングの見積もり(TextureStreamer::AccumulateView。Docs/Design/VideoMemoryBudget.md §8.7)の契約:
//  - 既定の経路(r.Streaming.EstimateMode 1 = 密な番号の表 + チャンク並列 + テクスチャごとに ppu の最大から mip を 1 回)は、
//    従来の逐次(0 = 要求ごとに表を引いて mip を求め、最小を取る)と同じ要求を出す。分け方(TaskSystem の有無)にも依らない。
//  - その前提 = MipForPixelsPerUv は ppu について単調(ppu が大きいほど細かい mip)で、下限・非有限の扱いが丸めと一致する。
#include <ZnRenderer/TextureStreamer.h>
#include <ZnRenderer/DecalFeature.h>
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
				// 見積もりの式を見るテストは、1 フレームで全インスタンスを見積もる(分ける動きは専用のテストが見る)。
				EXPECT_TRUE(_fixtureCVars.Set(u8"r.Streaming.FramesForFullUpdate", u8"1"));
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

			ScopedCVars _fixtureCVars{};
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

	// 距離は箱(メッシュのローカルの箱をインスタンスの行列で置いたもの)の一番近い点まで。細長いメッシュ(壁)の正面に立っても、
	// 包む球の内側だからといって最高解像度を要求しない。球で測る実装(中心までの距離 − 半径)なら、この配置は距離 0 = mip 0 になる。
	TEST_F(TextureStreamerEstimateTest, DistanceUsesTheBoxSoAThinWallIsNotTreatedAsInside)
	{
		CreateTexture(TextureSpec{ 1024u, 1024u });
		ASSERT_EQ(_srvs.size(), 1u);
		Frame();
		// 幅 20 m・高さ 4 m・厚さ 0.2 m の壁(包む球の半径は約 10.2 m)。UV 密度 1(UV 1 単位 = 1 m)。
		MeshSpec wall{ Vector3f{ -10.0f, 0.0f, -0.1f }, Vector3f{ 10.0f, 4.0f, 0.1f }, {} };
		wall.subMeshes.push_back(SubMesh{ 3u, 0u, 0, 0u, 1.0f });
		CreateMesh(wall);
		_uploads->Flush();
		MeshMaterialBinding binding{};
		binding.streamingTextureSrvs[binding.streamingTextureCount++] = _srvs[0];

		// 壁を 90 度回して置く(ローカルの箱をそのまま軸平行と見なす実装では合わない)。ワールドでは X = 30 の面に立つ壁(Z ±10)。
		const Matrix44f wallTransform{ Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f },
			Quaternion::FromAxisAngle(Vector3f{ 0.0f, 1.0f, 0.0f }, Math::Pi * 0.5f), Vector3f{ 30.0f, 0.0f, 0.0f }) };
		(void)_meshes->AcquireMesh(_meshResources[0], { binding }, wallTransform);

		// カメラは壁の正面 5 m(表面まで 4.9 m)・壁の中央の高さ。向きは見積もりに関係しない(距離だけを使う)。
		RenderView view{};
		view.SetDimensions(1920u, 1080u);
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0f, 1920.0f / 1080.0f, 0.1f) };
		view.SetViewTransforms(Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity,
			Vector3f{ 35.0f, 2.0f, 0.0f }).InverseFast(), viewToClip);

		// 期待値: 画面上の UV 1 単位 = 距離 1 での 1 m のピクセル数 ÷ 4.9 m(UV 密度 1・拡大 1)。
		const float pixelsPerUv{ 0.5f * 1080.0f * view.GetProjectionScaleY() / 4.9f };
		ScopedCVars cvars{};
		ASSERT_TRUE(cvars.Set(u8"r.Streaming.MipBias", u8"-0.5"));
		const uint8_t expected{ TextureStreamer::MipForPixelsPerUv(1024u, 1024u, 11u, pixelsPerUv, -0.5f) };
		ASSERT_GE(expected, 1u) << "テストの前提: 4.9 m 離れた 1024² は mip 0 を要らない";
		std::vector<RenderView> views{};
		views.push_back(std::move(view)); // RenderView はコピーできない
		EXPECT_EQ(Estimate(u8"1", views), std::vector<uint8_t>{ expected }) << "並列の見積もり";
		EXPECT_EQ(Estimate(u8"0", views), std::vector<uint8_t>{ expected }) << "逐次の見積もり";
	}

	// 視錐台の外のインスタンスは、同じ距離でも 1 段粗く要求する(r.Streaming.HiddenScale = 0.5)。切り捨てはしない。
	// 1 にすると見えているかを見ない(向きによらず同じ mip)。
	TEST_F(TextureStreamerEstimateTest, InstancesOutsideTheFrustumRequestOneMipCoarser)
	{
		CreateTexture(TextureSpec{ 1024u, 1024u });
		ASSERT_EQ(_srvs.size(), 1u);
		Frame();
		// 1 辺 2 m の箱。UV 密度 1。原点に置く。
		MeshSpec box{ Vector3f{ -1.0f, -1.0f, -1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f }, {} };
		box.subMeshes.push_back(SubMesh{ 3u, 0u, 0, 0u, 1.0f });
		CreateMesh(box);
		_uploads->Flush();
		MeshMaterialBinding binding{};
		binding.streamingTextureSrvs[binding.streamingTextureCount++] = _srvs[0];
		(void)_meshes->AcquireMesh(_meshResources[0], { binding }, Matrix44f::Identity);

		// カメラは箱から +Z へ 9 m(表面まで 8 m)。回転なし = −Z を向く = 箱が正面。Y 軸まわり 180 度 = 箱が真後ろ。
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0f, 1920.0f / 1080.0f, 0.1f) };
		const auto makeViews = [&viewToClip](const float yaw)
		{
			std::vector<RenderView> views{};
			RenderView view{};
			view.SetDimensions(1920u, 1080u);
			view.SetViewTransforms(Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f },
				Quaternion::FromAxisAngle(Vector3f{ 0.0f, 1.0f, 0.0f }, yaw), Vector3f{ 0.0f, 0.0f, 9.0f }).InverseFast(), viewToClip);
			views.push_back(std::move(view)); // RenderView はコピーできない
			return views;
		};
		const float pixelsPerUv{ 0.5f * 1080.0f * ProjectionScaleY(viewToClip) / 8.0f };
		ScopedCVars cvars{};
		ASSERT_TRUE(cvars.Set(u8"r.Streaming.MipBias", u8"0"));
		const uint8_t visible{ TextureStreamer::MipForPixelsPerUv(1024u, 1024u, 11u, pixelsPerUv, 0.0f) };
		const uint8_t hidden{ TextureStreamer::MipForPixelsPerUv(1024u, 1024u, 11u, pixelsPerUv * 0.5f, 0.0f) };
		ASSERT_EQ(hidden, visible + 1u) << "テストの前提: 半分の大きさは 1 段粗い";

		const std::vector<RenderView> front{ makeViews(0.0f) };
		const std::vector<RenderView> back{ makeViews(Math::Pi) };
		for (const char8_t* const parallel : { u8"1", u8"0" })
		{
			EXPECT_EQ(Estimate(parallel, front), std::vector<uint8_t>{ visible }) << "正面は距離どおり";
			EXPECT_EQ(Estimate(parallel, back), std::vector<uint8_t>{ hidden }) << "真後ろは 1 段粗い(要求は残る)";
		}
		// 正面のビューと真後ろのビューが両方あれば、細かい側が残る(テクスチャごとに最大)。
		std::vector<RenderView> both{ makeViews(Math::Pi) };
		both.push_back(std::move(makeViews(0.0f)[0]));
		EXPECT_EQ(Estimate(u8"1", both), std::vector<uint8_t>{ visible });

		// 診断(r.Streaming.TrackRequesters): 一番細かい要求を出したインスタンスと、見積もりの入力が読める。既定(0)では集めない。
		for (const TextureStreamer::TextureInfo& info : _streamer->CollectTextureInfos())
		{
			EXPECT_FALSE(info.requester.valid);
		}
		ASSERT_TRUE(cvars.Set(u8"r.Streaming.TrackRequesters", u8"1"));
		(void)Estimate(u8"1", back);
		{
			const std::vector<TextureStreamer::TextureInfo> infos{ _streamer->CollectTextureInfos() };
			ASSERT_EQ(infos.size(), 1u);
			const TextureStreamer::RequesterInfo& requester{ infos[0].requester };
			ASSERT_TRUE(requester.valid);
			EXPECT_FALSE(requester.inFrustum);
			EXPECT_EQ(requester.requestCount, 1u);
			EXPECT_EQ(requester.inFrustumCount, 0u);
			EXPECT_NEAR(requester.distance, 8.0f, 1.0e-3f);
			EXPECT_FLOAT_EQ(requester.uvDensity, 1.0f);
			EXPECT_FLOAT_EQ(requester.boxSizeX, 2.0f);
			EXPECT_NEAR(requester.pixelsPerUvUnit, pixelsPerUv * 0.5f, pixelsPerUv * 1.0e-4f);
		}
		ASSERT_TRUE(cvars.Set(u8"r.Streaming.TrackRequesters", u8"0"));

		ASSERT_TRUE(cvars.Set(u8"r.Streaming.HiddenScale", u8"1"));
		EXPECT_EQ(Estimate(u8"1", back), std::vector<uint8_t>{ visible }) << "1 = 見えているかを見ない";
		ASSERT_TRUE(cvars.Set(u8"r.Streaming.HiddenScale", u8"0.25"));
		EXPECT_EQ(Estimate(u8"1", back), std::vector<uint8_t>{ static_cast<uint8_t>(visible + 2u) }) << "0.25 = 2 段粗い";
	}

	// テクスチャを読む UV ごとに密度を選ぶ: UV0 だけで読むテクスチャは UV0 の密度、UV1 だけなら UV1 の密度、それ以外(両方 / 不明)は
	// 低い方。UV1 がライトマップ用で潰れた面を持つメッシュ(UV1 の密度が極端に低い)でも、UV0 で読むテクスチャは最高解像度を要求しない。
	TEST_F(TextureStreamerEstimateTest, DensityFollowsTheUvSetEachTextureIsSampledWith)
	{
		for (uint32_t index{ 0 }; index < 3u; ++index)
		{
			CreateTexture(TextureSpec{ 1024u, 1024u });
		}
		ASSERT_EQ(_srvs.size(), 3u);
		Frame();
		MeshSpec box{ Vector3f{ -1.0f, -1.0f, -1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f }, {} };
		SubMesh subMesh{ 3u, 0u, 0, 0u, 1.0f };
		subMesh.uv1Density = 1.0e-4f; // 潰れた UV1
		box.subMeshes.push_back(subMesh);
		CreateMesh(box);
		_uploads->Flush();
		MeshMaterialBinding binding{};
		const uint8_t masks[3]{ 1u, 2u, 0u }; // UV0 だけ・UV1 だけ・不明
		for (uint32_t index{ 0 }; index < 3u; ++index)
		{
			binding.streamingTextureUvMasks[binding.streamingTextureCount] = masks[index];
			binding.streamingTextureSrvs[binding.streamingTextureCount++] = _srvs[index];
		}
		(void)_meshes->AcquireMesh(_meshResources[0], { binding }, Matrix44f::Identity);

		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0f, 1920.0f / 1080.0f, 0.1f) };
		std::vector<RenderView> views{};
		RenderView view{};
		view.SetDimensions(1920u, 1080u);
		view.SetViewTransforms(Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity,
			Vector3f{ 0.0f, 0.0f, 9.0f }).InverseFast(), viewToClip);
		views.push_back(std::move(view));
		const float pixelsPerUv{ 0.5f * 1080.0f * ProjectionScaleY(viewToClip) / 8.0f };
		ScopedCVars cvars{};
		ASSERT_TRUE(cvars.Set(u8"r.Streaming.MipBias", u8"0"));
		const uint8_t byUv0{ TextureStreamer::MipForPixelsPerUv(1024u, 1024u, 11u, pixelsPerUv, 0.0f) };
		ASSERT_GE(byUv0, 2u) << "テストの前提: UV0 の密度なら mip 0 は要らない";
		const std::vector<uint8_t> expected{ byUv0, 0u, 0u };
		EXPECT_EQ(Estimate(u8"1", views), expected) << "並列の見積もり";
		EXPECT_EQ(Estimate(u8"0", views), expected) << "逐次の見積もり";
	}

	// サブメッシュが自分の箱を持てば、距離はその箱まで: 1 つのメッシュの遠い部分のテクスチャは、近い部分に引っ張られない。
	TEST_F(TextureStreamerEstimateTest, DistanceUsesTheSubMeshBoxWhenItHasOne)
	{
		CreateTexture(TextureSpec{ 1024u, 1024u });
		CreateTexture(TextureSpec{ 1024u, 1024u });
		ASSERT_EQ(_srvs.size(), 2u);
		Frame();
		// Z 方向に 62 m のメッシュ。サブメッシュ 0 = 手前の 2 m(Z −1..1)、サブメッシュ 1 = 奥の 2 m(Z −61..−59)。
		MeshSpec mesh{ Vector3f{ -1.0f, -1.0f, -61.0f }, Vector3f{ 1.0f, 1.0f, 1.0f }, {} };
		SubMesh nearPart{ 3u, 0u, 0, 0u, 1.0f };
		nearPart.hasBounds = true;
		nearPart.bounds = BoxSphereBounds::FromMinMax(Vector3f{ -1.0f, -1.0f, -1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
		SubMesh farPart{ 3u, 0u, 0, 1u, 1.0f };
		farPart.hasBounds = true;
		farPart.bounds = BoxSphereBounds::FromMinMax(Vector3f{ -1.0f, -1.0f, -61.0f }, Vector3f{ 1.0f, 1.0f, -59.0f });
		mesh.subMeshes.push_back(nearPart);
		mesh.subMeshes.push_back(farPart);
		CreateMesh(mesh);
		_uploads->Flush();
		MeshMaterialBinding nearBinding{};
		nearBinding.streamingTextureSrvs[nearBinding.streamingTextureCount++] = _srvs[0];
		MeshMaterialBinding farBinding{};
		farBinding.streamingTextureSrvs[farBinding.streamingTextureCount++] = _srvs[1];
		(void)_meshes->AcquireMesh(_meshResources[0], { nearBinding, farBinding }, Matrix44f::Identity);

		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0f, 1920.0f / 1080.0f, 0.1f) };
		std::vector<RenderView> views{};
		RenderView view{};
		view.SetDimensions(1920u, 1080u);
		view.SetViewTransforms(Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity,
			Vector3f{ 0.0f, 0.0f, 5.0f }).InverseFast(), viewToClip); // 手前の部分まで 4 m・奥の部分まで 64 m
		views.push_back(std::move(view));
		const float pixelsPerUvAt1{ 0.5f * 1080.0f * ProjectionScaleY(viewToClip) };
		ScopedCVars cvars{};
		ASSERT_TRUE(cvars.Set(u8"r.Streaming.MipBias", u8"0"));
		const uint8_t nearMip{ TextureStreamer::MipForPixelsPerUv(1024u, 1024u, 11u, pixelsPerUvAt1 / 4.0f, 0.0f) };
		const uint8_t farMip{ TextureStreamer::MipForPixelsPerUv(1024u, 1024u, 11u, pixelsPerUvAt1 / 64.0f, 0.0f) };
		ASSERT_EQ(farMip, nearMip + 4u) << "テストの前提: 16 倍遠い = 4 段粗い";
		const std::vector<uint8_t> expected{ nearMip, farMip };
		EXPECT_EQ(Estimate(u8"1", views), expected) << "並列の見積もり";
		EXPECT_EQ(Estimate(u8"0", views), expected) << "逐次の見積もり";
	}

	// 遮蔽: 視錐台の内側でも、渡したビット(bit = MeshHandle の index。箱が Hi-Z に隠れているインスタンス)が立っていれば、
	// 視錐台の外と同じく 1 段粗く要求する。視錐台の外で、かつ遮蔽でも、倍率は 1 回だけ。
	TEST_F(TextureStreamerEstimateTest, OccludedInstancesRequestOneMipCoarser)
	{
		CreateTexture(TextureSpec{ 1024u, 1024u });
		ASSERT_EQ(_srvs.size(), 1u);
		Frame();
		MeshSpec box{ Vector3f{ -1.0f, -1.0f, -1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f }, {} };
		box.subMeshes.push_back(SubMesh{ 3u, 0u, 0, 0u, 1.0f });
		CreateMesh(box);
		_uploads->Flush();
		MeshMaterialBinding binding{};
		binding.streamingTextureSrvs[binding.streamingTextureCount++] = _srvs[0];
		const MeshHandle handle{ _meshes->AcquireMesh(_meshResources[0], { binding }, Matrix44f::Identity) };

		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0f, 1920.0f / 1080.0f, 0.1f) };
		const auto makeView = [&viewToClip](const float yaw)
		{
			RenderView view{};
			view.SetDimensions(1920u, 1080u);
			view.SetViewTransforms(Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f },
				Quaternion::FromAxisAngle(Vector3f{ 0.0f, 1.0f, 0.0f }, yaw), Vector3f{ 0.0f, 0.0f, 9.0f }).InverseFast(), viewToClip);
			return view;
		};
		const float pixelsPerUv{ 0.5f * 1080.0f * ProjectionScaleY(viewToClip) / 8.0f };
		ScopedCVars cvars{};
		ASSERT_TRUE(cvars.Set(u8"r.Streaming.MipBias", u8"0"));
		const uint8_t visible{ TextureStreamer::MipForPixelsPerUv(1024u, 1024u, 11u, pixelsPerUv, 0.0f) };
		const uint8_t hidden{ static_cast<uint8_t>(visible + 1u) };

		const uint32_t index{ MeshHandle::toIndex(handle) };
		std::vector<uint64_t> occluded((index >> 6) + 1u, 0ull);
		const std::vector<uint64_t> none(occluded.size(), 0ull);
		occluded[index >> 6] |= 1ull << (index & 63u);
		const auto estimate = [&](const char8_t* mode, const RenderView& view, const std::vector<uint64_t>& bits)
		{
			ScopedCVars estimateMode{};
			EXPECT_TRUE(estimateMode.Set(u8"r.Streaming.EstimateMode", mode));
			_streamer->AccumulateView(view, *_meshes, Span<const uint64_t>{ bits.data(), bits.size() });
			Frame();
			return WantedMips();
		};
		const RenderView front{ makeView(0.0f) };
		const RenderView back{ makeView(Math::Pi) };
		for (const char8_t* const mode : { u8"1", u8"0" })
		{
			EXPECT_EQ(estimate(mode, front, none), std::vector<uint8_t>{ visible }) << "正面・見えている";
			EXPECT_EQ(estimate(mode, front, occluded), std::vector<uint8_t>{ hidden }) << "正面だが遮蔽 = 1 段粗い";
			EXPECT_EQ(estimate(mode, back, occluded), std::vector<uint8_t>{ hidden }) << "視錐台の外で遮蔽でも、倍率は 1 回だけ";
		}
		// 範囲の外のビット列(短い・空)は「見えている」扱い。
		EXPECT_EQ(estimate(u8"1", front, std::vector<uint64_t>{}), std::vector<uint8_t>{ visible });
	}

	// UV の倍率(タイリング): マテリアルが UV を 4 倍にして読むテクスチャは画面上で 1/4 の大きさに写る = 2 段粗い mip で足りる。
	// 1/4 倍(引き伸ばし)は逆に 2 段細かい。並列と逐次で同じ。
	TEST_F(TextureStreamerEstimateTest, MaterialUvScaleShiftsTheRequestedMip)
	{
		for (uint32_t index{ 0 }; index < 3u; ++index)
		{
			CreateTexture(TextureSpec{ 4096u, 4096u });
		}
		ASSERT_EQ(_srvs.size(), 3u);
		Frame();
		MeshSpec box{ Vector3f{ -1.0f, -1.0f, -1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f }, {} };
		box.subMeshes.push_back(SubMesh{ 3u, 0u, 0, 0u, 1.0f });
		CreateMesh(box);
		_uploads->Flush();
		MeshMaterialBinding binding{};
		const float invScales[3]{ 1.0f, 0.25f, 4.0f }; // 倍率なし・4 倍のタイリング・1/4 倍
		for (uint32_t index{ 0 }; index < 3u; ++index)
		{
			binding.streamingTextureInvUvScales[binding.streamingTextureCount] = invScales[index];
			binding.streamingTextureSrvs[binding.streamingTextureCount++] = _srvs[index];
		}
		(void)_meshes->AcquireMesh(_meshResources[0], { binding }, Matrix44f::Identity);

		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0f, 1920.0f / 1080.0f, 0.1f) };
		std::vector<RenderView> views{};
		RenderView view{};
		view.SetDimensions(1920u, 1080u);
		view.SetViewTransforms(Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity,
			Vector3f{ 0.0f, 0.0f, 33.0f }).InverseFast(), viewToClip); // 箱の手前の面まで 32 m
		views.push_back(std::move(view));
		ScopedCVars cvars{};
		ASSERT_TRUE(cvars.Set(u8"r.Streaming.MipBias", u8"0"));
		const float pixelsPerUv{ 0.5f * 1080.0f * ProjectionScaleY(viewToClip) / 32.0f };
		const uint8_t plain{ TextureStreamer::MipForPixelsPerUv(4096u, 4096u, 13u, pixelsPerUv, 0.0f) };
		ASSERT_GE(plain, 2u) << "テストの前提: 2 段細かくしても mip 0 で頭打ちにならない";
		const std::vector<uint8_t> expected{ plain, static_cast<uint8_t>(plain + 2u), static_cast<uint8_t>(plain - 2u) };
		EXPECT_EQ(Estimate(u8"1", views), expected) << "並列の見積もり";
		EXPECT_EQ(Estimate(u8"0", views), expected) << "逐次の見積もり";
	}

	// カメラを飛ばしたときの追従(場面の形で): A の前にいた視点を B の前へ飛ばすと、
	//  - B のテクスチャは決まったフレーム数で要る mip まで読まれる(1 フレームに 1 段 + 数フレームの遅れ。読み込みが止まらない・遅すぎない)。
	//  - キャッシュあり(既定): A のテクスチャは落ちない。A へ戻っても読み直しは 0。
	//  - キャッシュなし(r.Streaming.DropCachedMips 1): A のテクスチャは要求まで落ち、常駐量は飛ぶ前と同じへ戻る(離れた分が解放される)。
	//    A へ戻ると同じ量へ戻る(行き来で増え続けない)。
	// 実測の対応(Venice c01 → c02。2026-11-29): 8〜18 フレーム・0.1〜0.2 秒で落ち着く(VideoMemoryBudget.md §8.6)。
	TEST_F(TextureStreamerEstimateTest, CameraJumpStreamsInQuicklyAndReleasesWhatIsNoLongerNeeded)
	{
		// 1 組 16 枚(箱 2 つ × マテリアル 1 つに 8 枚)。全部が mip 0 を要求する = 読む量が多く、読み込みが絞られると差がはっきり出る。
		constexpr uint32_t kPerGroup{ 16 };
		for (uint32_t index{ 0 }; index < kPerGroup * 2u; ++index)
		{
			CreateTexture(TextureSpec{ 512u, 512u });
		}
		ASSERT_EQ(_srvs.size(), kPerGroup * 2u);
		Frame();
		MeshSpec box{ Vector3f{ -1.0f, -1.0f, -1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f }, {} };
		box.subMeshes.push_back(SubMesh{ 3u, 0u, 0, 0u, 1.0f });
		CreateMesh(box);
		_uploads->Flush();
		// A の箱は原点の周り、B の箱は X = +200 m の周り(それぞれ別のテクスチャ)。
		const float groupX[2]{ 0.0f, 200.0f };
		for (uint32_t group{ 0 }; group < 2u; ++group)
		{
			for (uint32_t boxIndex{ 0 }; boxIndex < kPerGroup / MeshMaterialBinding::kMaxStreamingTextures; ++boxIndex)
			{
				MeshMaterialBinding binding{};
				for (uint32_t index{ 0 }; index < MeshMaterialBinding::kMaxStreamingTextures; ++index)
				{
					binding.streamingTextureSrvs[binding.streamingTextureCount++] =
						_srvs[group * kPerGroup + boxIndex * MeshMaterialBinding::kMaxStreamingTextures + index];
				}
				(void)_meshes->AcquireMesh(_meshResources[0], { binding }, Matrix44f::FromScaleRotationTranslation(
					Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ groupX[group], 0.0f, 0.0f }));
			}
		}
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0f, 1920.0f / 1080.0f, 0.1f) };
		const auto makeView = [&viewToClip](const float x)
		{
			RenderView view{};
			view.SetDimensions(1920u, 1080u);
			// 箱の面(z = 1)まで 1 m。−Z を向く = 自分の組は視錐台の中、もう一方の組は真横 200 m(視錐台の外)。
			view.SetViewTransforms(Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity,
				Vector3f{ x, 0.0f, 2.0f }).InverseFast(), viewToClip);
			return view;
		};
		const RenderView viewA{ makeView(groupX[0]) };
		const RenderView viewB{ makeView(groupX[1]) };
		const auto state = [&](const uint32_t index) { return _streamer->GetTextureState(_srvs[index]); };
		// 要求(mip tail より粗い要求は tail で頭打ち)。
		const auto target = [&](const uint32_t index)
		{
			const TextureStreamer::TextureState s{ state(index) };
			return (std::min)(s.wantedTopMip, s.firstPackedMip);
		};
		const auto satisfied = [&](const uint32_t group)
		{
			for (uint32_t index{ group * kPerGroup }; index < (group + 1u) * kPerGroup; ++index)
			{
				if (state(index).residentTopMip > target(index)) { return false; }
			}
			return true;
		};
		const auto released = [&](const uint32_t group)
		{
			for (uint32_t index{ group * kPerGroup }; index < (group + 1u) * kPerGroup; ++index)
			{
				if (state(index).residentTopMip != target(index)) { return false; }
			}
			return true;
		};
		struct Run final
		{
			uint32_t frames{ 0 };      // 条件を満たすまでのフレーム数(上限に達したら上限)
			uint32_t streamedIn{ 0 };  // その間に読んだ mip
		};
		const auto runUntil = [&](const RenderView& view, const uint32_t maxFrames, const auto& done)
		{
			Run run{};
			for (; run.frames < maxFrames; ++run.frames)
			{
				_streamer->AccumulateView(view, *_meshes);
				Frame();
				run.streamedIn += _streamer->GetStats().mipsStreamedInLastFrame;
				if (done()) { break; }
			}
			return run;
		};
		constexpr uint32_t kDropDelay{ 8 };
		for (const bool keepCache : { true, false })
		{
			SCOPED_TRACE(keepCache ? "キャッシュあり(既定)" : "キャッシュなし(r.Streaming.DropCachedMips 1)");
			ScopedCVars cvars{};
			ASSERT_TRUE(cvars.Set(u8"r.Streaming.MipBias", u8"0"));
			ASSERT_TRUE(cvars.Set(u8"r.Streaming.EstimateMode", u8"1"));
			ASSERT_TRUE(cvars.Set(u8"r.Streaming.DropCachedMips", keepCache ? u8"0" : u8"1"));
			ASSERT_TRUE(cvars.Set(u8"r.Streaming.DropDelayFrames", u8"8"));
			// 始まりを揃える: A の前で、A は満たされ B は要求まで落ちた状態(前の回の残りを消すため、いったんキャッシュなしで落とす)。
			{
				ScopedCVars reset{};
				ASSERT_TRUE(reset.Set(u8"r.Streaming.DropCachedMips", u8"1"));
				const Run settle{ runUntil(viewA, 400u, [&] { return released(0u) && released(1u); }) };
				ASSERT_LT(settle.frames, 400u) << "前提: A の前で落ち着く";
			}
			const uint8_t tail{ state(0).firstPackedMip };
			ASSERT_GE(tail, 2u) << "テストの前提: 読み込む mip が 2 段以上ある";
			for (uint32_t index{ 0 }; index < kPerGroup; ++index)
			{
				ASSERT_EQ(state(index).residentTopMip, 0u) << "前提: 目の前の組は mip 0";
				ASSERT_EQ(state(kPerGroup + index).residentTopMip, tail) << "前提: 遠い組は mip tail";
			}
			const uint64_t bytesAtA{ _streamer->GetStats().residentBytes };

			// A → B: B が要る mip まで読まれるまでのフレーム数。1 フレームに 1 段(tail 段)+ 見積もりから決定・転送の完了までの遅れ
			// (転送は非同期 = 数フレーム揺れる。実測 6〜12)。読み込みが 1 フレーム 1 MB に絞られると 512² の mip 0(1 MB)が
			// 1 フレームに 1 枚しか進まず、16 枚で 20 フレームを超える(= この上限で落ちる)。
			const Run jump{ runUntil(viewB, 200u, [&] { return satisfied(1u); }) };
			EXPECT_LE(jump.frames, static_cast<uint32_t>(tail) + 12u) << "飛んだ先のテクスチャが読まれるのが遅い(" << jump.frames << " フレーム)";
			std::printf("[CameraJump] %s: 飛んだ先が読まれるまで %u フレーム(読んだ mip %u・上限 %u)\n", keepCache ? "cache" : "drop",
				jump.frames, jump.streamedIn, static_cast<uint32_t>(tail) + 12u);
			EXPECT_GT(jump.streamedIn, 0u);
			EXPECT_EQ(state(kPerGroup).residentTopMip, 0u) << "飛んだ先は mip 0";

			if (keepCache)
			{
				// しばらく居ても A は落ちない(上限に空きがある)。A へ戻っても読み直さない。
				(void)runUntil(viewB, kDropDelay * 4u, [] { return false; });
				EXPECT_EQ(state(0).residentTopMip, 0u) << "キャッシュ: 離れた組は落とさない";
				EXPECT_TRUE(_streamer->GetStats().keepCachedMips);
				EXPECT_GT(_streamer->GetStats().cachedBytes, 0u);
				const Run back{ runUntil(viewA, 30u, [] { return false; }) };
				EXPECT_EQ(back.streamedIn, 0u) << "キャッシュ: 戻ったときに読み直した";
				EXPECT_TRUE(satisfied(0u));
			}
			else
			{
				// A は要求まで落ちる(離れた分が解放される)。場面が対称なので、常駐量は飛ぶ前と同じへ戻る。
				const Run release{ runUntil(viewB, 400u, [&] { return released(0u) && released(1u); }) };
				EXPECT_LE(release.frames, kDropDelay + static_cast<uint32_t>(tail) * (kDropDelay + 1u) + 8u)
					<< "離れた組が解放されるのが遅い(" << release.frames << " フレーム)";
				EXPECT_EQ(state(0).residentTopMip, tail) << "離れた組は mip tail まで落ちる";
				EXPECT_EQ(_streamer->GetStats().residentBytes, bytesAtA) << "離れた分が解放されていない(常駐量が飛ぶ前と違う)";
				// A へ戻る: また読み、B は落ち、同じ量へ戻る(行き来で増え続けない)。
				const Run back{ runUntil(viewA, 400u, [&] { return released(0u) && released(1u); }) };
				EXPECT_LT(back.frames, 400u);
				EXPECT_GT(back.streamedIn, 0u);
				EXPECT_EQ(_streamer->GetStats().residentBytes, bytesAtA) << "行き来の後で常駐量が変わった";
			}
		}
	}

	// 見積もりを何フレームかに分ける(r.Streaming.FramesForFullUpdate): N なら 1 フレームにインスタンスの 1/N だけを見積もる。
	//  - 一巡(N フレーム)した後の要求は、分けないときと同じ。
	//  - 見積もらないフレームの間も、各インスタンスの要求は残る(要求が点いたり消えたりしない)。
	//  - 1 フレーム目は一部のインスタンスのぶんしか要求が無い(= 本当に分けている)。
	TEST_F(TextureStreamerEstimateTest, EstimateIsSpreadOverFramesAndKeepsEachRequestUntilRevisited)
	{
		constexpr uint32_t kCount{ 12 };
		for (uint32_t index{ 0 }; index < kCount; ++index)
		{
			CreateTexture(TextureSpec{ 1024u, 1024u });
		}
		ASSERT_EQ(_srvs.size(), kCount);
		Frame();
		MeshSpec box{ Vector3f{ -1.0f, -1.0f, -1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f }, {} };
		box.subMeshes.push_back(SubMesh{ 3u, 0u, 0, 0u, 1.0f });
		CreateMesh(box);
		_uploads->Flush();
		// インスタンスごとに別のテクスチャ。奥へ並べる = 距離が違う = 要求する mip が違う。
		for (uint32_t index{ 0 }; index < kCount; ++index)
		{
			MeshMaterialBinding binding{};
			binding.streamingTextureSrvs[binding.streamingTextureCount++] = _srvs[index];
			(void)_meshes->AcquireMesh(_meshResources[0], { binding }, Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, -6.0f * static_cast<float>(index) }));
		}
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0f, 1920.0f / 1080.0f, 0.1f) };
		RenderView view{};
		view.SetDimensions(1920u, 1080u);
		view.SetViewTransforms(Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity,
			Vector3f{ 0.0f, 0.0f, 3.0f }).InverseFast(), viewToClip);
		ScopedCVars cvars{};
		ASSERT_TRUE(cvars.Set(u8"r.Streaming.MipBias", u8"0"));
		const auto step = [&]
		{
			_streamer->AccumulateView(view, *_meshes);
			Frame();
			return WantedMips();
		};
		const auto requested = [](const std::vector<uint8_t>& wanted)
		{
			return static_cast<uint32_t>(std::count_if(wanted.begin(), wanted.end(), [](const uint8_t mip) { return mip != 0xFFu; }));
		};
		// 基準: 分けない(毎フレーム全部)。
		ASSERT_TRUE(cvars.Set(u8"r.Streaming.FramesForFullUpdate", u8"1"));
		(void)step();
		const std::vector<uint8_t> reference{ step() };
		ASSERT_EQ(requested(reference), kCount) << "前提: 全部のテクスチャに要求がある";

		for (const char8_t* const mode : { u8"1", u8"0" })
		{
			SCOPED_TRACE(mode[0] == u8'1' ? "並列の見積もり" : "逐次の見積もり");
			ASSERT_TRUE(cvars.Set(u8"r.Streaming.EstimateMode", mode));
			// いったん分けない設定で 1 フレーム回してから 4 つに分ける(区画数が変わると全区画を消して最初からになる)。
			ASSERT_TRUE(cvars.Set(u8"r.Streaming.FramesForFullUpdate", u8"1"));
			(void)step();
			ASSERT_TRUE(cvars.Set(u8"r.Streaming.FramesForFullUpdate", u8"4"));
			(void)step(); // 切り替えを決定が見るフレーム(前の設定で見積もった要求を使い、区画を消す)
			const std::vector<uint8_t> first{ step() };
			EXPECT_GT(requested(first), 0u) << "1 つ目の区画の要求がある";
			EXPECT_LT(requested(first), kCount) << "1 フレームで全部を見積もっている(分けていない)";
			(void)step();
			(void)step();
			const std::vector<uint8_t> afterFullCycle{ step() };
			EXPECT_EQ(afterFullCycle, reference) << "一巡した後の要求が、分けないときと違う";
			// その後は毎フレーム同じ(見積もらないフレームの間も要求が残る)。
			for (uint32_t frame{ 0 }; frame < 9u; ++frame)
			{
				EXPECT_EQ(step(), reference) << "一巡の後で要求が変わった(フレーム " << frame << ")";
			}
		}
	}

	// 区画ごとのインスタンスの一覧は使い回す(インスタンスの増減か MeshFeature の入れ替わりで作り直す)。
	//  - 見積もりを始めた後に足したインスタンスにも、一巡以内に要求が付く。
	//  - 外したインスタンスの要求は、一巡以内に消える(解放済みのインスタンスを読まない)。
	//  - 別の MeshFeature を交互に渡しても、それぞれのインスタンスが見積もられる。
	TEST_F(TextureStreamerEstimateTest, EstimateFollowsInstancesAddedAndRemovedAfterTheFirstEstimate)
	{
		constexpr uint32_t kCount{ 8 };
		for (uint32_t index{ 0 }; index < kCount; ++index)
		{
			CreateTexture(TextureSpec{ 1024u, 1024u });
		}
		ASSERT_EQ(_srvs.size(), kCount);
		Frame();
		MeshSpec box{ Vector3f{ -1.0f, -1.0f, -1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f }, {} };
		box.subMeshes.push_back(SubMesh{ 3u, 0u, 0, 0u, 1.0f });
		CreateMesh(box);
		_uploads->Flush();
		const auto acquire = [this](MeshFeature& meshes, const uint32_t index)
		{
			MeshMaterialBinding binding{};
			binding.streamingTextureSrvs[binding.streamingTextureCount++] = _srvs[index];
			return meshes.AcquireMesh(_meshResources[0], { binding }, Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ 0.0f, 0.0f, -6.0f * static_cast<float>(index) }));
		};
		RenderView view{};
		view.SetDimensions(1920u, 1080u);
		view.SetViewTransforms(Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity,
			Vector3f{ 0.0f, 0.0f, 3.0f }).InverseFast(), Matrix44f::PerspectiveInfiniteReverseRh(1.0f, 1920.0f / 1080.0f, 0.1f));
		for (const char8_t* const slices : { u8"1", u8"4" })
		{
			SCOPED_TRACE(slices[0] == u8'1' ? "分けない" : "4 フレームに分ける");
			ScopedCVars cvars{};
			ASSERT_TRUE(cvars.Set(u8"r.Streaming.MipBias", u8"0"));
			ASSERT_TRUE(cvars.Set(u8"r.Streaming.FramesForFullUpdate", slices));
			MeshFeature other{ *_device };
			const auto cycle = [&](const bool alternate)
			{
				// 一巡(4 フレーム)+ 設定の切り替えを決定が見るフレームのぶん。交互に渡すときは 1 フレームに両方。
				for (uint32_t frame{ 0 }; frame < 6u; ++frame)
				{
					_streamer->AccumulateView(view, *_meshes);
					if (alternate)
					{
						_streamer->AccumulateView(view, other);
					}
					Frame();
				}
				return WantedMips();
			};
			std::vector<MeshHandle> handles{};
			for (uint32_t index{ 0 }; index < 3u; ++index)
			{
				handles.push_back(acquire(*_meshes, index));
			}
			std::vector<uint8_t> wanted{ cycle(false) };
			for (uint32_t index{ 0 }; index < kCount; ++index)
			{
				EXPECT_EQ(wanted[index] != 0xFFu, index < 3u) << "テクスチャ " << index;
			}
			// 足す(一覧を作った後)。
			for (uint32_t index{ 3 }; index < 6u; ++index)
			{
				handles.push_back(acquire(*_meshes, index));
			}
			wanted = cycle(false);
			for (uint32_t index{ 0 }; index < kCount; ++index)
			{
				EXPECT_EQ(wanted[index] != 0xFFu, index < 6u) << "足した後: テクスチャ " << index;
			}
			// 外す(真ん中と端)。
			_meshes->ReleaseMesh(handles[1]);
			_meshes->ReleaseMesh(handles[5]);
			wanted = cycle(false);
			for (uint32_t index{ 0 }; index < kCount; ++index)
			{
				EXPECT_EQ(wanted[index] != 0xFFu, index < 6u && index != 1u && index != 5u) << "外した後: テクスチャ " << index;
			}
			// 別の MeshFeature を交互に(一覧はどちらか一方のものしか持てない = 毎回作り直す)。
			const MeshHandle otherA{ acquire(other, 6u) };
			const MeshHandle otherB{ acquire(other, 7u) };
			wanted = cycle(true);
			for (uint32_t index{ 0 }; index < kCount; ++index)
			{
				EXPECT_EQ(wanted[index] != 0xFFu, index != 1u && index != 5u) << "2 つの MeshFeature: テクスチャ " << index;
			}
			// 後片付け(次の周へ持ち越さない)。
			other.ReleaseMesh(otherA);
			other.ReleaseMesh(otherB);
			for (const uint32_t index : { 0u, 2u, 3u, 4u })
			{
				_meshes->ReleaseMesh(handles[index]);
			}
			wanted = cycle(false);
			for (uint32_t index{ 0 }; index < kCount; ++index)
			{
				EXPECT_EQ(wanted[index], 0xFFu) << "全部外した後: テクスチャ " << index;
			}
		}
	}

	// デカール: メッシュのインスタンスではないので、箱の画面上の大きさから要求する。UV の 1 単位 = 箱の幅と高さの大きい方。
	// 視錐台の外は 1 段粗い。テクスチャを持たない・描かれない(PSO 無効)デカールは要求しない。
	TEST_F(TextureStreamerEstimateTest, DecalsRequestByTheScreenSizeOfTheirBox)
	{
		CreateTexture(TextureSpec{ 1024u, 1024u });
		CreateTexture(TextureSpec{ 1024u, 1024u });
		ASSERT_EQ(_srvs.size(), 2u);
		Frame();
		DecalFeature decals{};
		DecalDesc desc{};
		desc.position = Vector3f{ 0.0f, 0.0f, 0.0f };
		desc.halfExtents = Vector3f{ 2.0f, 1.0f, 1.0f }; // 幅 4 m・高さ 2 m・奥行き 2 m
		desc.outsidePipeline = rhi::PipelineHandle{ 1u };
		desc.streamingTextureSrvs[desc.streamingTextureCount++] = _srvs[0];
		const DecalHandle drawn{ decals.AcquireDecal(desc) };
		DecalDesc undrawn{ desc };
		undrawn.outsidePipeline = rhi::PipelineHandle{};
		undrawn.streamingTextureSrvs[0] = _srvs[1];
		(void)decals.AcquireDecal(undrawn);

		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0f, 1920.0f / 1080.0f, 0.1f) };
		const auto makeView = [&viewToClip](const float yaw)
		{
			RenderView view{};
			view.SetDimensions(1920u, 1080u);
			view.SetViewTransforms(Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f },
				Quaternion::FromAxisAngle(Vector3f{ 0.0f, 1.0f, 0.0f }, yaw), Vector3f{ 0.0f, 0.0f, 9.0f }).InverseFast(), viewToClip);
			return view;
		};
		ScopedCVars cvars{};
		ASSERT_TRUE(cvars.Set(u8"r.Streaming.MipBias", u8"0"));
		// カメラ (0, 0, 9) から箱の手前の面(z = 1)まで 8 m。UV 1 単位 = 幅 4 m。
		const float pixelsPerUv{ 0.5f * 1080.0f * ProjectionScaleY(viewToClip) / 8.0f * 4.0f };
		const uint8_t visible{ TextureStreamer::MipForPixelsPerUv(1024u, 1024u, 11u, pixelsPerUv, 0.0f) };
		const uint8_t tail{ _streamer->GetTextureState(_srvs[1]).wantedTopMip };
		ASSERT_LT(visible + 1u, tail) << "テストの前提: 要求が mip tail より 2 段以上細かい";
		const auto estimate = [&](const RenderView& view)
		{
			_streamer->AccumulateDecals(view, decals);
			Frame();
			return WantedMips();
		};
		EXPECT_EQ(estimate(makeView(0.0f)), (std::vector<uint8_t>{ visible, tail })) << "正面: 箱の大きさで要求・描かれないデカールは要求しない";
		EXPECT_EQ(estimate(makeView(Math::Pi)), (std::vector<uint8_t>{ static_cast<uint8_t>(visible + 1u), tail })) << "視錐台の外 = 1 段粗い";
		decals.ReleaseDecal(drawn);
		EXPECT_EQ(estimate(makeView(0.0f)), (std::vector<uint8_t>{ tail, tail })) << "外したデカールは要求しない";
	}

	// 診断(gpu.memdump の capture.views): 見積もりに使ったビューは、次の BeginFrame の後に LastFrameViews で読める
	// (wantedMip と同じ世代)。ビューを渡さなかったフレームの後は空になる。
	TEST_F(TextureStreamerEstimateTest, LastFrameViewsReportsTheEstimateInputs)
	{
		EXPECT_TRUE(_streamer->LastFrameViews().empty());

		RenderView perspective{};
		perspective.SetDimensions(960u, 540u);
		perspective.SetOutputDimensions(1920u, 1080u);
		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f },
			Quaternion::FromAxisAngle(Vector3f{ 0.0f, 1.0f, 0.0f }, 0.5f), Vector3f{ 10.0f, -20.0f, 30.0f }) };
		perspective.SetViewTransforms(cameraToWorld.InverseFast(), Matrix44f::PerspectiveInfiniteReverseRh(1.0f, 1920.0f / 1080.0f, 0.1f));

		RenderView orthographic{};
		orthographic.SetDimensions(640u, 360u);
		orthographic.SetViewTransforms(Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f },
			Quaternion::FromAxisAngle(Vector3f{ 0.0f, 1.0f, 0.0f }, 0.0f), Vector3f{ 0.0f, 5.0f, 0.0f }).InverseFast(),
			Matrix44f::OrthographicReverseRh(64.0f, 36.0f, 0.1f, 5000.0f));

		_streamer->AccumulateView(perspective, *_meshes);
		_streamer->AccumulateView(orthographic, *_meshes);
		EXPECT_TRUE(_streamer->LastFrameViews().empty()) << "決定(BeginFrame)より前に前フレーム分として見えている";
		Frame();

		const Span<const TextureStreamer::ViewInfo> views{ _streamer->LastFrameViews() };
		ASSERT_EQ(views.size(), 2u);
		EXPECT_EQ(views[0].width, 960u);
		EXPECT_EQ(views[0].height, 540u);
		EXPECT_EQ(views[0].outputWidth, 1920u);
		EXPECT_EQ(views[0].outputHeight, 1080u);
		EXPECT_NEAR(views[0].cameraX, 10.0f, 1.0e-3f);
		EXPECT_NEAR(views[0].cameraY, -20.0f, 1.0e-3f);
		EXPECT_NEAR(views[0].cameraZ, 30.0f, 1.0e-3f);
		EXPECT_FLOAT_EQ(views[0].projectionScaleY, perspective.GetProjectionScaleY());
		EXPECT_GT(views[0].projectionScaleY, 0.0f);
		EXPECT_FALSE(views[0].orthographic);
		EXPECT_EQ(views[1].width, 640u);
		EXPECT_EQ(views[1].outputWidth, 640u) << "出力解像度を指定しなければ内部解像度と同じ";
		EXPECT_NEAR(views[1].cameraY, 5.0f, 1.0e-3f);
		EXPECT_TRUE(views[1].orthographic);

		// ビューを渡さないフレームの後は空(古いビューを残さない)。
		Frame();
		EXPECT_TRUE(_streamer->LastFrameViews().empty());
	}
}
