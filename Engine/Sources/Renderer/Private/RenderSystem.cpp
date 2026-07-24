#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderViewState.h>
#include <ZnRenderer/GpuMaterial.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRhi/Rhi.h>

#include <memory>
#include <cstdint>
#include <utility>

namespace zen
{
	RenderSystem::RenderSystem(std::unique_ptr<rhi::Device> device)
		: _device{ std::move(device) }
		, _uploads{ *_device }
		, _renderTextures{ *_device, _uploads }
		, _renderMeshes{ *_device, _uploads }
		, _shaders{}
		, _materials{ *_device }
		, _materialShaders{ *_device, _shaders }
		, _psoCache{ *_device }
	{
	}

	RenderSystem::~RenderSystem() = default; // メンバ逆順: pipeline 群 → サービス群 → device の順で破棄される

	RenderPipeline& RenderSystem::GetOrCreateViewportPipeline(
		const uint64_t viewportId, const RenderPipelineDesc& desc)
	{
		const auto it{ _viewportPipelines.find(viewportId) };
		if (it != _viewportPipelines.end())
		{
			return *it->second;
		}
		return *_viewportPipelines.emplace(viewportId,
			std::make_unique<RenderPipeline>(*_device, _shaders, _psoCache, desc)).first->second;
	}

	RenderPipeline* RenderSystem::FindViewportPipeline(const uint64_t viewportId) noexcept
	{
		const auto it{ _viewportPipelines.find(viewportId) };
		return it != _viewportPipelines.end() ? it->second.get() : nullptr;
	}

	void RenderSystem::DestroyViewportPipeline(const uint64_t viewportId)
	{
		_viewportPipelines.erase(viewportId);
	}

	RenderViewState& RenderSystem::GetOrCreateViewState(const uint64_t viewportId)
	{
		const auto it{ _viewStates.find(viewportId) };
		if (it != _viewStates.end())
		{
			return *it->second;
		}
		return *_viewStates.emplace(viewportId, std::make_unique<RenderViewState>(*_device)).first->second;
	}

	RenderViewState* RenderSystem::FindViewState(const uint64_t viewportId) noexcept
	{
		const auto it{ _viewStates.find(viewportId) };
		return it != _viewStates.end() ? it->second.get() : nullptr;
	}

	void RenderSystem::DestroyViewState(const uint64_t viewportId)
	{
		_viewStates.erase(viewportId);
	}

	GpuMaterial RenderSystem::RegisterDevFallbackMaterial(uint32_t albedoSrvIndex)
	{
		// 中立グレー(GpuMaterial 既定の baseColor=0.8)。彩度のある既定色は白ライトでも色被りして見えるため
		// 使わない(以前パレット先頭の赤が「既定で赤い」の原因になっていた)。
		GpuMaterial record{};
		record.albedoTextureIndex = albedoSrvIndex;
		const uint32_t paramOffset{ _materials.Register(record) };
		// 既定(fallback)マテリアルとして宣言する。上書きマテリアルを持たない slot は結線層
		// (RenderSceneBinder)がこれで描く(使用時に MaterialSystem から読む)。
		_materials.SetFallbackParamOffset(paramOffset);
		_materials.Upload();
		return record;
	}
}
