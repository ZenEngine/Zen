#include <ZnEngine/Assets/StaticMeshAsset.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnAsset/AssetFile.h>
#include <ZnRhi/Rhi.h>

namespace zen
{
	std::optional<StaticMeshAsset> StaticMeshAsset::Load(rhi::Device& device, const char8_t* path)
	{
		RenderMeshData data{};
		if (!ReadMeshAssetFile(path, data) || data.vertices.empty())
		{
			return std::nullopt;
		}

		// identity(Guid)はヘッダから取得(高速パス)。未取得でも描画は可能。
		Guid guid{};
		if (const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path) })
		{
			guid = header->assetGuid;
		}
		return FromData(device, data, guid);
	}

	StaticMeshAsset StaticMeshAsset::FromData(rhi::Device& device, const RenderMeshData& data, const Guid& sourceGuid)
	{
		StaticMeshAsset asset{};
		asset._sourceGuid = sourceGuid;
		asset._boundsMin = data.boundsMin;
		asset._boundsMax = data.boundsMax;
		asset._renderResource = StaticMeshRenderResource::Create(device, data, u8"StaticMesh");
		return asset;
	}

	void StaticMeshAsset::Destroy(rhi::Device& device)
	{
		_renderResource.Destroy(device);
	}
}
