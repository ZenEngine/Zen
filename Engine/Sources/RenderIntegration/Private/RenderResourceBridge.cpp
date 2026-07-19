#include <ZnRenderIntegration/RenderResourceBridge.h>
#include "MaterialBindingCache.h"
#include "MeshRenderCache.h"
#include "SkinnedMeshRenderCache.h"
#include "TextureRenderCache.h"
#include <ZnRenderer/RenderScene.h>

namespace zen
{
	RenderResourceBridge::RenderResourceBridge(ResourceManager& resources, RenderScene& scene,
		rhi::Device& device, GpuUploadManager& uploads)
		: _meshes{ std::make_unique<MeshRenderCache>(device, uploads) }
		, _skinnedMeshes{ std::make_unique<SkinnedMeshRenderCache>(device, uploads) }
		, _textures{ std::make_unique<TextureRenderCache>(device, uploads) }
		, _materials{ std::make_unique<MaterialBindingCache>(
			resources, *_textures, scene.GetMaterialSystem(), scene.GetMaterialShaderCache()) }
	{
	}

	RenderResourceBridge::~RenderResourceBridge() = default;

	const StaticMeshRenderResource* RenderResourceBridge::ResolveMesh(const ResStaticMesh& mesh)
	{
		return _meshes->Resolve(mesh);
	}

	const TextureRenderResource* RenderResourceBridge::ResolveTexture(const ResTexture& texture)
	{
		return _textures->Resolve(texture);
	}

	MeshMaterialBinding RenderResourceBridge::ResolveMaterial(const Guid& guid, const ResMaterial& material)
	{
		return _materials->Resolve(guid, material);
	}

	MeshMaterialBinding RenderResourceBridge::FallbackMaterial() const
	{
		return _materials->Fallback();
	}

	const SkinnedMeshRenderResource* RenderResourceBridge::ResolveSkinnedMesh(const ResSkinnedMesh& mesh)
	{
		return _skinnedMeshes->Resolve(mesh);
	}

	bool RenderResourceBridge::InvalidateMesh(const Guid& guid)
	{
		return _meshes->Invalidate(guid);
	}

	bool RenderResourceBridge::InvalidateSkinnedMesh(const Guid& guid)
	{
		return _skinnedMeshes->Invalidate(guid);
	}

	bool RenderResourceBridge::InvalidateTexture(const Guid& guid)
	{
		return _textures->Invalidate(guid);
	}

	bool RenderResourceBridge::InvalidateMaterialBinding(const Guid& guid)
	{
		return _materials->Invalidate(guid);
	}

	void RenderResourceBridge::EndFrame()
	{
		_meshes->DrainRetired();
		_skinnedMeshes->DrainRetired();
		_textures->DrainRetired();
	}
}
