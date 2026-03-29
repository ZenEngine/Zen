#pragma once
#include <ZnRhi/Rhi.h>

namespace zen
{
	/**
	* FrameGraph に使用するテクスチャリソース型。
	* ITexture を FrameGraph の Virtualizable コンセプトに適合させるためのラッパーです。
	*/
	struct FrameGraphTexture2D
	{
		struct Desc
		{
			uint32_t width{};
			uint32_t height{};
			TextureFormat format{ TextureFormat::RGBA8Unorm };
			TextureUsage usage{ TextureUsage::RenderTarget };
		};

		FrameGraphTexture2D() = default;
		FrameGraphTexture2D(const FrameGraphTexture2D&) = delete;
		FrameGraphTexture2D& operator=(const FrameGraphTexture2D&) = delete;
		FrameGraphTexture2D(FrameGraphTexture2D&&) noexcept = default;
		FrameGraphTexture2D& operator=(FrameGraphTexture2D&&) noexcept = default;

		/// FrameGraph によって呼び出されます。
		void create(const Desc& desc, void* allocator);
		/// FrameGraph によって呼び出されます。
		void destroy(const Desc& desc, void* allocator);

		/// テクスチャがレンダーターゲットとして書き込まれる直前に呼び出されます。
		void preWrite(const Desc& desc, uint32_t flags, void* ctx);
		/// テクスチャが読み込まれる直前に呼び出されます。
		void preRead(const Desc& desc, uint32_t flags, void* ctx);

		ITexture* texture{ nullptr };
	};
}
