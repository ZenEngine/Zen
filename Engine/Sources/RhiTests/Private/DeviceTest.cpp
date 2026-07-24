#include "RhiTestFixture.h"
#include <ZnRhi/RhiTypes.h>
#include <ZnRhi/RhiFwd.h>

namespace zen::test
{
	// デバイス生成と基本的なリソース生成/破棄が成立すること。
	TEST_F(RhiTest, CreateDevice)
	{
		// SetUpでデバイスが生成されている(できなければSKIP済み)。
		SUCCEED();
	}

	TEST_F(RhiTest, CreateAndDestroyTexture)
	{
		rhi::TextureCreateDesc desc{};
		desc.width = 64;
		desc.height = 64;
		desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		desc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::CopySource;
		desc.debugName = u8"DeviceTest.Texture";

		const rhi::TextureHandle texture{ Device().CreateTexture(desc) };
		ASSERT_TRUE(texture.IsValid());

		const rhi::TextureDesc& stored{ Device().GetTextureDesc(texture) };
		EXPECT_EQ(stored.width, 64u);
		EXPECT_EQ(stored.height, 64u);

		Device().DestroyTexture(texture);
	}

	TEST_F(RhiTest, EmptySubmit)
	{
		// 空のコマンドコンテキストのサブミットが正常に完了すること。
		SubmitAndWait(rhi::CommandQueueType::Graphics, [](rhi::CommandContext&) {});
		SUCCEED();
	}
}
