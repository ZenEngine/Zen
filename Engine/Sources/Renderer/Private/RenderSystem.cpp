#include <ZnRenderer/RenderSystem.h>
#include <ZnRhi/Rhi.h>

#include <utility>

namespace zen
{
	RenderSystem::RenderSystem(std::unique_ptr<rhi::Device> device)
		: _device{ std::move(device) }
		, _uploads{ *_device }
		, _shaders{}
		, _materials{ *_device }
		, _materialShaders{ *_device, _shaders }
		, _pipeline{ *_device, _shaders }
	{
	}

	RenderSystem::~RenderSystem() = default; // メンバ逆順: サービス群 → device の順で破棄される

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
