// スワップチェーンの出力色空間の切り替え(Docs/Design/HdrOutput.md §2)。
//  - scRGB(R16G16B16A16_Float + G10_NONE_P709)は DXGI がどのディスプレイでも受け付ける組 = 切り替わり、形式が変わる。
//  - HDR10(R10G10B10A2 + G2084)は受け付けるかが環境依存 = 受け付けたら形式が変わり、受け付けなければ sRGB の形式へ戻る
//    (中途半端な状態を残さない)。
//  - 切り替えた後も描いて Present できる(バックバッファの作り直しが正しい)。sRGB へ戻すと元の形式に戻る。
//  - ディスプレイ情報: 窓が載っているモニタが特定できる。
//  - SDR の形式(SetSdrFormat): 8 bit(B8G8R8A8)/ 10 bit(R10G10B10A2)を切り替えられ、HDR を挟んでも SDR へ戻ると保たれる。
//    10 bit のバックバッファの画素の並び(R = 下位 10 bit)は撮影の変換(ConvertRgb10A2ToBgra8)の前提 = 読み戻して確かめる。
#include "RhiTestFixture.h"

#if defined(ZEN_RHI_D3D12)
#include <Windows.h>
#include <cstring>

namespace zen::test
{
	namespace
	{
		// 表示しない窓(スワップチェーンの生成に HWND が要る。WS_OVERLAPPEDWINDOW だが ShowWindow しない)。
		class HiddenWindow final
		{
		public:
			HiddenWindow()
			{
				WNDCLASSEXW windowClass{};
				windowClass.cbSize = sizeof(windowClass);
				windowClass.lpfnWndProc = ::DefWindowProcW;
				windowClass.hInstance = ::GetModuleHandleW(nullptr);
				windowClass.lpszClassName = kClassName;
				(void)::RegisterClassExW(&windowClass); // 2 回目以降は既に登録済み(失敗しても CreateWindow は通る)
				_window = ::CreateWindowExW(0, kClassName, L"ZenSwapChainColorSpaceTest", WS_OVERLAPPEDWINDOW,
					0, 0, 256, 128, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
			}
			~HiddenWindow()
			{
				if (_window != nullptr)
				{
					::DestroyWindow(_window);
				}
			}
			HiddenWindow(const HiddenWindow&) = delete;
			HiddenWindow& operator=(const HiddenWindow&) = delete;

			[[nodiscard]] HWND Get() const noexcept { return _window; }

		private:
			static constexpr const wchar_t* kClassName{ L"ZenSwapChainColorSpaceTestWindow" };
			HWND _window{ nullptr };
		};

		// バックバッファをクリアして Present する(作り直したバッファで 1 フレーム回せることの確認)。
		void ClearAndPresent(rhi::Device& device, rhi::SwapChain& swapChain)
		{
			const rhi::TextureHandle backBuffer{ swapChain.GetCurrentBackBuffer() };
			ASSERT_TRUE(backBuffer.IsValid());
			rhi::CommandContext* context{ device.AcquireContext(rhi::CommandQueueType::Graphics) };
			context->TextureLayoutBarrier({ .texture = backBuffer, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv });
			rhi::RenderingInfo info{};
			info.numColorAttachments = 1;
			info.colorAttachments[0] = { .texture = backBuffer, .action = rhi::RenderTargetAction::Clear_Store,
				.clearColor = LinearColor{ 0.25f, 0.5f, 0.75f, 1.0f } };
			context->BeginRendering(info);
			context->EndRendering();
			context->TextureLayoutBarrier({ .texture = backBuffer, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::Present });
			rhi::CommandContext* contexts[]{ context };
			device.WaitCpu(device.GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
			swapChain.Present(0);
		}
	}

	TEST_F(RhiTest, SwapChainSwitchesColorSpaceAndBackBufferFormat)
	{
		const HiddenWindow window{};
		ASSERT_NE(window.Get(), nullptr);
		const std::unique_ptr<rhi::SwapChain> swapChain{ Device().CreateSwapChain(rhi::SwapChainDesc{
			.width = 256, .height = 128, .format = rhi::TextureFormat::B8G8R8A8_Unorm, .windowHandle = window.Get(), .waitable = false }) };
		ASSERT_NE(swapChain, nullptr);
		EXPECT_EQ(swapChain->GetColorSpace(), rhi::SwapChainColorSpace::Srgb);

		// scRGB: 受け付けられ、形式が FP16 になる。
		ASSERT_TRUE(swapChain->SetColorSpace(rhi::SwapChainColorSpace::ScRgb));
		EXPECT_EQ(swapChain->GetColorSpace(), rhi::SwapChainColorSpace::ScRgb);
		EXPECT_EQ(swapChain->GetDesc().format, rhi::TextureFormat::R16G16B16A16_Float);
		EXPECT_EQ(Device().GetTextureDesc(swapChain->GetCurrentBackBuffer()).format, rhi::TextureFormat::R16G16B16A16_Float);
		ClearAndPresent(Device(), *swapChain);

		// HDR10: 受け付けるかは環境次第。どちらでも状態と形式が一致していること。
		const bool hdr10Accepted{ swapChain->SetColorSpace(rhi::SwapChainColorSpace::Hdr10) };
		const rhi::TextureFormat hdr10Format{ Device().GetTextureDesc(swapChain->GetCurrentBackBuffer()).format };
		if (hdr10Accepted)
		{
			EXPECT_EQ(swapChain->GetColorSpace(), rhi::SwapChainColorSpace::Hdr10);
			EXPECT_EQ(hdr10Format, rhi::TextureFormat::R10G10B10A2_Unorm);
		}
		else
		{
			EXPECT_EQ(swapChain->GetColorSpace(), rhi::SwapChainColorSpace::Srgb) << "受け付けなかったのに sRGB へ戻っていない";
			EXPECT_EQ(hdr10Format, rhi::TextureFormat::B8G8R8A8_Unorm);
		}
		std::printf("[SwapChain] HDR10 (G2084_NONE_P2020) %s\n", hdr10Accepted ? "accepted" : "rejected -> sRGB");
		ClearAndPresent(Device(), *swapChain);

		// sRGB へ戻すと生成時の形式に戻る。サイズ変更後も形式と色空間を保つ。
		ASSERT_TRUE(swapChain->SetColorSpace(rhi::SwapChainColorSpace::ScRgb));
		ASSERT_TRUE(swapChain->Resize(200, 100));
		EXPECT_EQ(swapChain->GetColorSpace(), rhi::SwapChainColorSpace::ScRgb);
		EXPECT_EQ(Device().GetTextureDesc(swapChain->GetCurrentBackBuffer()).format, rhi::TextureFormat::R16G16B16A16_Float);
		ASSERT_TRUE(swapChain->SetColorSpace(rhi::SwapChainColorSpace::Srgb));
		EXPECT_EQ(swapChain->GetDesc().format, rhi::TextureFormat::B8G8R8A8_Unorm);
		EXPECT_EQ(Device().GetTextureDesc(swapChain->GetCurrentBackBuffer()).format, rhi::TextureFormat::B8G8R8A8_Unorm);
		ClearAndPresent(Device(), *swapChain);
	}

	TEST_F(RhiTest, SwapChainSwitchesSdrBackBufferBetween8And10Bit)
	{
		const HiddenWindow window{};
		ASSERT_NE(window.Get(), nullptr);
		const std::unique_ptr<rhi::SwapChain> swapChain{ Device().CreateSwapChain(rhi::SwapChainDesc{
			.width = 64, .height = 32, .format = rhi::TextureFormat::B8G8R8A8_Unorm, .windowHandle = window.Get(), .waitable = false }) };
		ASSERT_NE(swapChain, nullptr);
		EXPECT_EQ(swapChain->GetSdrFormat(), rhi::TextureFormat::B8G8R8A8_Unorm);

		// sRGB の形式でない・SDR に使えない形式は拒否し、何も変えない。
		EXPECT_FALSE(swapChain->SetSdrFormat(rhi::TextureFormat::R16G16B16A16_Float));
		EXPECT_EQ(swapChain->GetDesc().format, rhi::TextureFormat::B8G8R8A8_Unorm);

		// 10 bit: 形式が変わり、描いて Present できる。
		ASSERT_TRUE(swapChain->SetSdrFormat(rhi::TextureFormat::R10G10B10A2_Unorm));
		EXPECT_EQ(swapChain->GetColorSpace(), rhi::SwapChainColorSpace::Srgb);
		EXPECT_EQ(swapChain->GetDesc().format, rhi::TextureFormat::R10G10B10A2_Unorm);
		EXPECT_EQ(Device().GetTextureDesc(swapChain->GetCurrentBackBuffer()).format, rhi::TextureFormat::R10G10B10A2_Unorm);

		// 画素の並び: (0.25, 0.75, 1.0, 1.0) でクリアして読み戻す = R 256 / G 767 / B 1023 / A 3(R が下位 10 bit)。
		{
			const rhi::TextureHandle backBuffer{ swapChain->GetCurrentBackBuffer() };
			const rhi::TextureUploadLayout layout{ Device().GetTextureUploadLayout(backBuffer, 0) };
			const rhi::BufferHandle readback{ Device().CreateBuffer({ .sizeInBytes = layout.totalBytes, .usage = rhi::BufferUsage::CopyDst,
				.memory = rhi::MemoryAccess::Readback, .debugName = u8"SwapChain10BitReadback" }) };
			rhi::CommandContext* context{ Device().AcquireContext(rhi::CommandQueueType::Graphics) };
			context->TextureLayoutBarrier({ .texture = backBuffer, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv });
			rhi::RenderingInfo info{};
			info.numColorAttachments = 1;
			info.colorAttachments[0] = { .texture = backBuffer, .action = rhi::RenderTargetAction::Clear_Store,
				.clearColor = LinearColor{ 0.25f, 0.75f, 1.0f, 1.0f } };
			context->BeginRendering(info);
			context->EndRendering();
			context->TextureLayoutBarrier({ .texture = backBuffer, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc });
			context->CopyTextureToBuffer(readback, 0, backBuffer, 0, 0);
			context->TextureLayoutBarrier({ .texture = backBuffer, .before = rhi::PipelineAccess::CopySrc, .after = rhi::PipelineAccess::Present });
			rhi::CommandContext* contexts[]{ context };
			Device().WaitCpu(Device().GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
			uint32_t packed{ 0 };
			std::memcpy(&packed, Device().GetMappedAddress(readback), sizeof(packed));
			EXPECT_EQ(packed & 0x3FFu, 256u) << "R(下位 10 bit)";
			EXPECT_EQ((packed >> 10) & 0x3FFu, 767u) << "G";
			EXPECT_EQ((packed >> 20) & 0x3FFu, 1023u) << "B";
			EXPECT_EQ(packed >> 30, 3u) << "A(2 bit)";
			Device().DestroyBuffer(readback);
			swapChain->Present(0);
		}

		// HDR(scRGB)を挟んでも、SDR へ戻ると 10 bit のまま。HDR の間の SetSdrFormat は記録だけ(形式は FP16 のまま)。
		ASSERT_TRUE(swapChain->SetColorSpace(rhi::SwapChainColorSpace::ScRgb));
		EXPECT_EQ(swapChain->GetDesc().format, rhi::TextureFormat::R16G16B16A16_Float);
		ASSERT_TRUE(swapChain->SetColorSpace(rhi::SwapChainColorSpace::Srgb));
		EXPECT_EQ(swapChain->GetDesc().format, rhi::TextureFormat::R10G10B10A2_Unorm);
		ASSERT_TRUE(swapChain->SetColorSpace(rhi::SwapChainColorSpace::ScRgb));
		ASSERT_TRUE(swapChain->SetSdrFormat(rhi::TextureFormat::B8G8R8A8_Unorm));
		EXPECT_EQ(swapChain->GetDesc().format, rhi::TextureFormat::R16G16B16A16_Float);
		ASSERT_TRUE(swapChain->SetColorSpace(rhi::SwapChainColorSpace::Srgb));
		EXPECT_EQ(swapChain->GetDesc().format, rhi::TextureFormat::B8G8R8A8_Unorm);

		// サイズ変更後も 10 bit を保つ。
		ASSERT_TRUE(swapChain->SetSdrFormat(rhi::TextureFormat::R10G10B10A2_Unorm));
		ASSERT_TRUE(swapChain->Resize(48, 24));
		EXPECT_EQ(Device().GetTextureDesc(swapChain->GetCurrentBackBuffer()).format, rhi::TextureFormat::R10G10B10A2_Unorm);
		ClearAndPresent(Device(), *swapChain);
	}

	TEST_F(RhiTest, SwapChainReportsDisplayOfItsWindow)
	{
		if (::GetSystemMetrics(SM_CMONITORS) <= 0)
		{
			GTEST_SKIP() << "モニタが接続されていない環境(窓の載るディスプレイが無い)";
		}
		const HiddenWindow window{};
		ASSERT_NE(window.Get(), nullptr);
		const std::unique_ptr<rhi::SwapChain> swapChain{ Device().CreateSwapChain(rhi::SwapChainDesc{
			.width = 256, .height = 128, .format = rhi::TextureFormat::B8G8R8A8_Unorm, .windowHandle = window.Get(), .waitable = false }) };
		ASSERT_NE(swapChain, nullptr);

		EXPECT_TRUE(swapChain->RefreshDisplayInfo()) << "初回の更新で情報が埋まらない";
		const rhi::DisplayInfo& info{ swapChain->GetDisplayInfo() };
		EXPECT_TRUE(info.valid) << "窓のモニタに対応する DXGI 出力が見つからない";
		EXPECT_GE(info.maxLuminanceNits, info.minLuminanceNits);
		std::printf("[SwapChain] display: hdr=%d min=%.3f max=%.1f fullFrame=%.1f sdrWhite=%.1f nits\n",
			info.hdrEnabled ? 1 : 0, info.minLuminanceNits, info.maxLuminanceNits, info.maxFullFrameLuminanceNits, info.sdrWhiteNits);
		// 変化が無ければ 2 回目は false(毎フレーム呼んでも列挙し直さない)。
		EXPECT_FALSE(swapChain->RefreshDisplayInfo());
	}
}
#endif
