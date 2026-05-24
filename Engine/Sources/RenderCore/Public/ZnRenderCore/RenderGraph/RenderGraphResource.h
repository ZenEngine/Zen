
// Based on filament
// https://github.com/google/filament/tree/main

#pragma once
#include "RenderGraphHandle.h"
#include <ZnRhi/Rhi.h>
#include <ZnCore/Memory/RefCountPtr.h>

namespace zen
{
	/**
	* RenderGraph内の仮想的なリソース。
	*/
	class RenderGraphResource
	{
	public:
		RenderGraphResource(const RenderGraphResource&) = delete;
		RenderGraphResource& operator=(const RenderGraphResource&) = delete;

	protected:
		explicit RenderGraphResource(const char* name)
			: _name(name)
		{}

	private:
		const char* const _name;

		/** 最初に使用するパスノード */
		/** 最後に使用するパスノード */

		rhi::PipelineAccess _currentAccess{ rhi::PipelineAccess::Undefined }; // パイプラインアクセスフラグ。リソースの使用方法に応じて更新される。
		// RHIのリソースはこのクラス。
	};

	struct RenderGraphTextureDesc
	{
		uint32_t width{ 1 };
		uint32_t height{ 1 };
		uint16_t depthOrArraySize{ 1 };
		uint8_t mipLevels{ 1 };
		rhi::TextureFormat format{ rhi::TextureFormat::Undefined };
	};

	class RenderGraphTexture : public RenderGraphResource
	{
	public:
		RenderGraphTexture(const char* name, const RenderGraphTextureDesc& desc)
			: RenderGraphResource(name)
			, _desc{ desc }
		{
		}

		const RenderGraphTextureDesc& GetDesc() const { return _desc; }
	private:
		RenderGraphTextureDesc _desc;
	};

	class ImportedRenderTarget : public RenderGraphTexture
	{
	public:
		ImportedRenderTarget(const char* name, const RenderGraphTextureDesc& desc, TRefCountPtr<rhi::Texture>& texture)
			: RenderGraphTexture(name, desc)
		{}
	};
	using RenderGraphTextureHandle = RenderGraphHandle<RenderGraphTexture>;

	inline constexpr RenderGraphTextureDesc Translate(const rhi::TextureDesc& desc)
	{
		return RenderGraphTextureDesc
		{
			.width = desc.width,
			.height = desc.height
		};
	}
}