#include <ZnRenderer/MaterialShaderCache.h>
#include "../GBuffer/GBufferPass.h" // G-Buffer MRT フォーマットの単一定義(ターゲットとの不一致防止)
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Containers/StringView.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Containers/InlineString.h>
#include <cstddef>
#include <string_view>
#include <utility>

namespace zen
{
	namespace
	{
		/** 頂点経路 → 共有 VS エントリ(package, entry)。経路を足すときはここに 1 行足す。 */
		struct VertexEntry final
		{
			const char* package;
			const char* entry;
		};
		[[nodiscard]] VertexEntry VertexEntryOf(MaterialVertexPath path) noexcept
		{
			switch (path)
			{
			case MaterialVertexPath::VisBufferResolve:
				return VertexEntry{ "Passes.VisBufferResolve", "VsVisBufferResolve" };
			case MaterialVertexPath::Standard:
			default:
				return VertexEntry{ "Passes.MeshGBuffer", "VsMeshGBufferMaterial" };
			}
		}
	}

	MaterialShaderCache::MaterialShaderCache(rhi::Device& device, ShaderLibrary& shaders)
		: _device{ device }
		, _shaders{ shaders }
	{
		// 既定マテリアル(固定 PBR)。エンジン組み込みの PS を頂点経路ごとの共有 VS と組む。
		_defaultPipelines[static_cast<size_t>(MaterialVertexPath::Standard)] = CreateGBufferPipeline(
			MaterialVertexPath::Standard,
			shaders.GetBytecode("Passes.MeshGBuffer", "PsMeshGBufferDefault"), u8"MeshGBufferDefaultPipeline");
		_defaultPipelines[static_cast<size_t>(MaterialVertexPath::VisBufferResolve)] = CreateGBufferPipeline(
			MaterialVertexPath::VisBufferResolve,
			shaders.GetBytecode("Passes.VisBufferResolve", "PsVisBufferResolveDefault"),
			u8"VisBufferResolveDefaultPipeline");
	}

	MaterialShaderCache::~MaterialShaderCache()
	{
		for (auto& [key, pipeline] : _pipelines)
		{
			if (pipeline.IsValid()) { _device.DestroyPipeline(pipeline); }
		}
		for (rhi::PipelineHandle& pipeline : _defaultPipelines)
		{
			if (pipeline.IsValid()) { _device.DestroyPipeline(pipeline); }
		}
	}

	rhi::PipelineHandle MaterialShaderCache::GetOrCreate(
		std::string_view sourceHash, Span<const std::byte> psBytecode, MaterialVertexPath path)
	{
		if (sourceHash.empty() || psBytecode.empty())
		{
			return DefaultPipeline(path);
		}

		PipelineKey key{ std::string{ sourceHash }, path };
		const auto it{ _pipelines.find(key) };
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

		const rhi::PipelineHandle pipeline{ CreateGBufferPipeline(path, psBytecode, debugName.c_str()) };
		if (!pipeline.IsValid())
		{
			return DefaultPipeline(path); // 生成失敗はフォールバックで描画継続(エディタを止めない)
		}
		_pipelines.emplace(std::move(key), pipeline);
		return pipeline;
	}

	rhi::PipelineHandle MaterialShaderCache::CreateGBufferPipeline(
		MaterialVertexPath path, Span<const std::byte> psBytecode, const char8_t* debugName) const
	{
		// G-Buffer パス固定のステート(MRT 3 枚 + reverse-Z 深度)。パス/ステートの次元を足すときは
		// キーと一緒にここをパラメータ化する。
		const VertexEntry vertex{ VertexEntryOf(path) };
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = _shaders.GetBytecode(vertex.package, vertex.entry);
		desc.pixelShader = psBytecode;
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		if (path == MaterialVertexPath::VisBufferResolve)
		{
			// フルスクリーンのマテリアルリゾルブ: 可視性は VisBuffer ラスタで確定済み(深度不使用)。
			desc.raster.cullMode = rhi::CullMode::None;
			desc.depthStencil.depthTestEnable = false;
			desc.depthStencil.depthWriteEnable = false;
		}
		else
		{
			desc.raster.cullMode = rhi::CullMode::Back;
			desc.depthStencil.depthTestEnable = true;
			desc.depthStencil.depthWriteEnable = true;
			desc.depthStencil.depthCompareOp = rhi::CompareOp::Greater; // reverse-Z
		}
		desc.numColorTargets = 3;
		desc.colorFormats[0] = kGBufferBaseColorFormat;        // baseColor
		desc.colorFormats[1] = kGBufferNormalFormat;           // 法線(octahedral)
		desc.colorFormats[2] = kGBufferRoughnessMetallicFormat; // roughness, metallic
		if (path != MaterialVertexPath::VisBufferResolve)
		{
			desc.depthFormat = kGBufferDepthFormat;
		}
		desc.debugName = debugName;
		return _device.CreateGraphicsPipeline(desc);
	}
}
