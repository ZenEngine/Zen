#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Containers/InlineString.h>

namespace zen
{
	MaterialShaderCache::MaterialShaderCache(rhi::Device& device, ShaderLibrary& shaders)
		: _device{ device }
		, _shaders{ shaders }
	{
		// 既定マテリアル(固定 PBR)。エンジン組み込みの PS を使う。
		_defaultPipeline = CreateGBufferPipeline(
			shaders.GetBytecode("MeshGBufferMaterial", "PsMeshGBufferDefault"), u8"MeshGBufferDefaultPipeline");
	}

	MaterialShaderCache::~MaterialShaderCache()
	{
		for (auto& [hash, pipeline] : _pipelines)
		{
			if (pipeline.IsValid()) { _device.DestroyPipeline(pipeline); }
		}
		if (_defaultPipeline.IsValid()) { _device.DestroyPipeline(_defaultPipeline); }
	}

	rhi::PipelineHandle MaterialShaderCache::GetOrCreate(std::string_view sourceHash, Span<const std::byte> psBytecode)
	{
		if (sourceHash.empty() || psBytecode.empty())
		{
			return _defaultPipeline;
		}

		const auto it{ _pipelines.find(std::string{ sourceHash }) };
		if (it != _pipelines.end())
		{
			return it->second;
		}

		// PSO は同一ソース(=同一グラフ構造)のマテリアル間で共有されるため、デバッグ名は特定の
		// マテリアル名ではなくソースハッシュ(先頭16桁)で識別する。PIX/RenderDoc のキャプチャから
		// cook 生成物(znasset の SourceHash)へ突き合わせるための帯域外アイデンティティ。
		TInlineString<char8_t, 64> debugName{ u8"MeshGBufferMaterial_" };
		debugName.Append(TStringView<char8_t>{ reinterpret_cast<const char8_t*>(sourceHash.data()),
			sourceHash.size() < 16 ? sourceHash.size() : 16 });

		const rhi::PipelineHandle pipeline{ CreateGBufferPipeline(psBytecode, debugName.c_str()) };
		if (!pipeline.IsValid())
		{
			return _defaultPipeline; // 生成失敗はフォールバックで描画継続(エディタを止めない)
		}
		_pipelines.emplace(std::string{ sourceHash }, pipeline);
		return pipeline;
	}

	rhi::PipelineHandle MaterialShaderCache::CreateGBufferPipeline(
		Span<const std::byte> psBytecode, const char8_t* debugName) const
	{
		// G-Buffer パス固定のステート(MRT 3 枚 + reverse-Z 深度)。パス/ステートの次元を足すときは
		// キーと一緒にここをパラメータ化する。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = _shaders.GetBytecode("MeshGBufferMaterial", "VsMeshGBufferMaterial");
		desc.pixelShader = psBytecode;
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::Back;
		desc.depthStencil.depthTestEnable = true;
		desc.depthStencil.depthWriteEnable = true;
		desc.depthStencil.depthCompareOp = rhi::CompareOp::Greater; // reverse-Z
		desc.numColorTargets = 3;
		desc.colorFormats[0] = rhi::TextureFormat::B8G8R8A8_Unorm; // baseColor
		desc.colorFormats[1] = rhi::TextureFormat::R16G16_Float;   // 法線(octahedral)
		desc.colorFormats[2] = rhi::TextureFormat::R8G8_Unorm;     // roughness, metallic
		desc.depthFormat = rhi::TextureFormat::D32_Float;
		desc.debugName = debugName;
		return _device.CreateGraphicsPipeline(desc);
	}
}
