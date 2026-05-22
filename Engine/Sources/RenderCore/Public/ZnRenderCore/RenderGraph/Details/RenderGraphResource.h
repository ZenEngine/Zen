
// Based on filament
// https://github.com/google/filament/tree/main

#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphResourceConcepts.h>
#include <ZnRenderCore/RenderGraph/RenderGraphTexture.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Memory/RefCountPtr.h>

namespace zen
{
	/**
	* RenderGraph内の仮想的なリソース。
	*/
	class RenderGraphVirtualResource
	{
	public:
		RenderGraphVirtualResource(const RenderGraphVirtualResource&) = delete;
		RenderGraphVirtualResource& operator=(const RenderGraphVirtualResource&) = delete;

	protected:
		explicit RenderGraphVirtualResource(const char* name)
			: _name(name)
		{}

	private:
		const char* const _name;
		rhi::PipelineAccess _currentAccess{ rhi::PipelineAccess::Undefined }; // パイプラインアクセスフラグ。リソースの使用方法に応じて更新される。
		// RHIのリソースはこのクラス。
	};

	template<RenderGraphResourceConcept T>
	class RenderGraphResource : public RenderGraphVirtualResource
	{
	public:
		using Desc = typename T::Desc;

		RenderGraphResource(const char* name)
			: RenderGraphVirtualResource{ name }
		{
		}
	};

	template<RenderGraphResourceConcept T>
	class ImportedResource : public RenderGraphResource<T>
	{
	public:
		using Desc = typename T::Desc;

		ImportedResource(const char* name, const Desc& desc)
			: RenderGraphResource<T>{ name }
		{
		}
	};

	class ImportedRenderTarget final : public ImportedResource<RenderGraphTexture>
	{
	public:
		ImportedRenderTarget(const char* name, const Desc& desc, TRefCountPtr<rhi::Texture>& texture)
			: ImportedResource<RenderGraphTexture>{ name, desc }
		{
		}
	};
}