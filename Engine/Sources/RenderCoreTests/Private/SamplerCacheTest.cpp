#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRenderCore/SamplerCache.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>
#include <memory>

// SamplerCache: 記述ごとの重複排除と「index 0 = 既定 LinearWrap」の不変条件(ZenMaterial.slang が前提にする)。
namespace zen::test
{
	namespace
	{
		class SamplerCacheTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI device is not available.";
				}
			}
			void TearDown() override
			{
				if (_device)
				{
					_device->WaitIdle();
				}
			}
			[[nodiscard]] rhi::Device& Device() { return *_device; }

		private:
			std::unique_ptr<rhi::Device> _device{};
		};
	}

	TEST_F(SamplerCacheTest, DefaultSamplerOccupiesIndexZero)
	{
		SamplerCache cache{ Device() };
		EXPECT_EQ(cache.Count(), 1u);
		EXPECT_EQ(cache.GetOrCreate(SamplerCache::DefaultDesc()), SamplerCache::kDefaultSamplerIndex);
		EXPECT_EQ(cache.Count(), 1u);
	}

	TEST_F(SamplerCacheTest, SameDescriptionSharesSlot)
	{
		SamplerCache cache{ Device() };
		rhi::SamplerDesc clamp{ SamplerCache::DefaultDesc() };
		clamp.addressU = clamp.addressV = clamp.addressW = rhi::SamplerAddressMode::Clamp;
		clamp.debugName = u8"A";
		const uint32_t first{ cache.GetOrCreate(clamp) };
		EXPECT_NE(first, SamplerCache::kDefaultSamplerIndex);

		clamp.debugName = u8"B"; // 名前は同一性に含めない
		EXPECT_EQ(cache.GetOrCreate(clamp), first);
		EXPECT_EQ(cache.Count(), 2u);

		rhi::SamplerDesc aniso{ clamp };
		aniso.maxAnisotropy = 8;
		const uint32_t anisoIndex{ cache.GetOrCreate(aniso) };
		EXPECT_NE(anisoIndex, first);
		EXPECT_EQ(cache.Count(), 3u);
	}
}
