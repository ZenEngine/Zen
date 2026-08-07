#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnEngine/Assets/ResMaterial.h> // SourceGuid(Resolve のキー)
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResSkinnedMesh.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include "MaterialBindingCache.h"
#include "TextureResidency.h"
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderMeshSystem.h>
#include <ZnRenderer/RenderTextureSystem.h>

namespace zen
{
	RenderResourceBridge::RenderResourceBridge(ResourceManager& resources, RenderScene& scene,
		RenderTextureSystem& renderTextures, RenderMeshSystem& renderMeshes)
		: _resources{ resources }
		, _renderTextures{ renderTextures }
		, _renderMeshes{ renderMeshes }
		, _textures{ std::make_unique<TextureResidency>(renderTextures) }
		, _materials{ std::make_unique<MaterialBindingCache>(
			resources, *_textures, scene.GetMaterialSystem(), scene.GetMaterialShaderCache()) }
	{
	}

	RenderResourceBridge::~RenderResourceBridge() = default;

	const StaticMeshRenderResource* RenderResourceBridge::ResolveMesh(const ResStaticMesh& mesh)
	{
		const RenderMeshView* data{ mesh.MeshData() };
		if (data == nullptr)
		{
			return nullptr; // 未ロード/復号失敗 = 未解決
		}
		const StaticMeshRenderResource* resource{
			_renderMeshes.Resolve(RenderAssetKey{ mesh.SourceGuid(), mesh.Generation() }, *data) };
		if (resource != nullptr)
		{
			// GPU 化済み = レンダー CPU bulk は不要(upload は staging へ同期 memcpy 済み)。
			// GPU 実体はグローバル共有(Guid+世代キー)なので evict は無条件で安全。payload
			// (subMeshes/凸包)と complex コリジョンは常駐のまま=物理/可視化は動き続ける。
			_resources.EvictCpuBulk(AssetId{ mesh.SourceGuid() });
		}
		return resource;
	}

	const SkinnedMeshRenderResource* RenderResourceBridge::ResolveSkinnedMesh(const ResSkinnedMesh& mesh)
	{
		const SkinnedRenderMeshView* data{ mesh.MeshData() };
		if (data == nullptr)
		{
			return nullptr;
		}
		return _renderMeshes.ResolveSkinned(
			RenderAssetKey{ mesh.SourceGuid(), mesh.Generation() }, *data, mesh.Lods());
	}

	uint32_t RenderResourceBridge::ResolveTexture(const ResTexture& texture)
	{
		return _textures->Ensure(texture);
	}

	uint32_t RenderResourceBridge::ResolveTextureCube(const ResTextureCube& texture)
	{
		return _textures->EnsureCube(texture);
	}

	MeshMaterialBinding RenderResourceBridge::ResolveMaterial(const ResMaterial& material)
	{
		return _materials->Resolve(material.SourceGuid(), material);
	}

	MeshMaterialBinding RenderResourceBridge::FallbackMaterial() const
	{
		return _materials->Fallback();
	}

	bool RenderResourceBridge::InvalidateMesh(const Guid& guid)
	{
		// static/skinned 共通の全世代 retire(所有者=RenderMeshSystem)。skinned 専用口は互換のため残す。
		return _renderMeshes.Invalidate(guid);
	}

	bool RenderResourceBridge::InvalidateSkinnedMesh(const Guid& guid)
	{
		return _renderMeshes.Invalidate(guid);
	}

	bool RenderResourceBridge::InvalidateMaterialBinding(const Guid& guid)
	{
		return _materials->Invalidate(guid);
	}

	void RenderResourceBridge::InvalidateTexture(const Guid& guid)
	{
		_renderTextures.Invalidate(guid);
	}

	void RenderResourceBridge::EndFrame()
	{
		// retire 済み旧世代の実破棄。所有者はグローバル(RenderSystem 配下)なので
		// 複数シーンの bridge が呼んでも安全(2 回目以降は空)。
		_renderMeshes.DrainRetired();
		_renderTextures.DrainRetired();
	}
}
