#include <ZnRenderer/RenderScene.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderer/RenderSystem.h>
#include "VisBuffer/MeshletScene.h"

namespace zen
{
	RenderScene::RenderScene(RenderSystem& system)
		: _meshFeature{ std::make_unique<MeshFeature>(system.GetDevice()) }
		, _skinning{ std::make_unique<SkinningFeature>(
			system.GetDevice(), system.GetUploads(), system.GetShaderLibrary(), system.GetPsoCache()) }
		, _pointLights{ std::make_unique<PointLightFeature>(system.GetDevice()) }
		, _spotLights{ std::make_unique<SpotLightFeature>(system.GetDevice()) }
		, _directionalLights{ std::make_unique<DirectionalLightFeature>(system.GetDevice()) }
		, _skyAtmosphere{ std::make_unique<SkyAtmosphereFeature>(system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache()) }
		, _skyLight{ std::make_unique<SkyLightFeature>(system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache()) }
	, _reflectionProbe{ std::make_unique<ReflectionProbeFeature>(system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache()) }
		, _decals{ std::make_unique<DecalFeature>() }
		, _editorIcons{ std::make_unique<EditorIconFeature>(
			system.GetDevice(), system.GetUploads(), system.GetShaderLibrary(), system.GetPsoCache()) }
		, _rayTracing{ std::make_unique<RayTracingScene>(system.GetDevice(), system.GetRenderMeshSystem()) }
		, _meshletScene{ std::make_unique<MeshletScene>(system.GetDevice()) }
		, _materials{ system.GetMaterialSystem() }
		, _materialShaders{ system.GetMaterialShaderCache() }
	{
		// 組み込みの draw-packet feature を列挙対象へ(light features は draw packet を出さないので載せない)。
		// EditorIconFeature は **必ず MeshFeature の後**: Picking/SelectionMask リストでアイコン packet
		// (専用 PSO 持ち)がメッシュ packet(PSO 無効 = パス側 set-once)の後に並ぶ前提のため。
		_features.push_back(_meshFeature.get());
		_features.push_back(_editorIcons.get());
		// 共有マテリアルバッファは参照で結線(SRV index は feature が record 時に毎フレーム pull する。
		// index をキャッシュするとバッファ再生成=SRV 変化で stale になるため、キャッシュ API は持たない)。
		_meshFeature->SetMaterialSystem(&system.GetMaterialSystem());
	}

	RenderScene::~RenderScene() = default;

	void RenderScene::AddFeature(IRenderFeature* feature)
	{
		if (feature != nullptr)
		{
			_features.push_back(feature);
		}
	}
}
