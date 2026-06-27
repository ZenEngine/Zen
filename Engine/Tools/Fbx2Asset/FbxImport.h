#pragma once
#include <ZnMesh/MeshDescriptor.h>
#include <ZnMesh/MeshTypes.h>
#include <ZnMesh/MeshAttributeChannel.h>
#include <cstdint>

namespace fbxsdk
{
	class FbxMesh;
}

namespace zen
{
	enum class FbxMeshImportResult
	{
		Succeeded,
		NullMesh,
		InvalidPolygon,
		FbxSdkNotEnabled,
	};

	struct FbxMeshImportOptions final
	{
		bool importNormals{ true };
		bool importTangents{ true };
		bool importBitangents{ true };
		bool importTexCoords{ true };
		bool importVertexColors{ true };
		bool importMaterials{ true };
		bool flipTexCoordV{ false };
		uint32_t maxTexCoordChannels{ kMaxMeshTexCoordChannels };
		uint32_t maxColorChannels{ kMaxMeshColorChannels };
	};

	/** 1つの FbxMesh を MeshDescriptor へ追記する(FBX SDK 有効時のみ実処理)。 */
	FbxMeshImportResult AppendFbxMeshToMeshDescriptor(
		const fbxsdk::FbxMesh& fbxMesh, MeshDescriptor& outMesh, const FbxMeshImportOptions& options);
}
