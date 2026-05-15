
// Based on filament
// https://github.com/google/filament/tree/main

#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphResourceConcepts.h>
#include <string>

namespace zen
{
	namespace rhi
	{
		class Device;
	}
	class PassNode;

	/**
	* RenderGraph内の仮想的なリソース。
	*/
	class VirtualResource
	{
	public:

		PassNode* firstUse{ nullptr }; /// 最初にこのリソースを使用するPassNodeへのポインタ。Compileの際に計算される。
		PassNode* lastUse{ nullptr }; /// 最後にこのリソースを使用するPassNodeへのポインタ。Compileの際に計算される。

		explicit VirtualResource(const char* name) 
			: _name(name)
		{
		}

		VirtualResource(const VirtualResource&) = delete;
		VirtualResource& operator=(const VirtualResource&) = delete;

		/** 仮想的なリソースを実際のRHIリソースとして生成します。 */
		virtual void Devirtualize(rhi::Device& device) = 0;

	private:
		// @TODO : SmallStringなり寿命管理。
		std::string _name;
	};

	template<RenderGraphResource T>
	class Resource : public VirtualResource
	{
	public:
		using Desc = typename T::Desc;

		Resource(const char* name)
			: VirtualResource{ name }
		{
		}

		/** devirtualize後に有効です。 */
		T resource{};

		void Devirtualize(rhi::Device& device) override
		{
			
		}
	};

	template<RenderGraphResource T>
	class ImportedResource : public Resource<T>
	{
	public:
		using Desc = typename T::Desc;

		ImportedResource(const char* name, const Desc& desc)
			: Resource<T>{ name }
		{
		}

	protected:
		void Devirtualize(rhi::Device&) override
		{
			// インポートされたリソースはDevirtualizeの際に実際のRHIリソースを生成しない。
			// 代わりに、外部から提供されたRHIリソースを使用する。
		}
	};
}