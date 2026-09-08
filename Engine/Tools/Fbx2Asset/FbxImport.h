#pragma once
#include <ZnMesh/MeshDescriptor.h>
#include <ZnMesh/MeshTypes.h>
#include <ZnMesh/MeshAttributeChannel.h>
#include <cstdint>

namespace fbxsdk
{
	class FbxMesh;
	class FbxAMatrix;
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
		/** ブレンドシェイプ(FbxBlendShape)を MeshDescriptor のモーフターゲットとして取り込む。 */
		bool importMorphTargets{ true };
		bool flipTexCoordV{ false };
		uint32_t maxTexCoordChannels{ kMaxMeshTexCoordChannels };
		uint32_t maxColorChannels{ kMaxMeshColorChannels };
	};

	/**
	* 1つの FbxMesh を MeshDescriptor へ追記する(FBX SDK 有効時のみ実処理)。
	* - polygon group は **FbxSurfaceMaterial 単位に統合**する(同一マテリアルの polygon は同一 group=
	*   materialSlot。ノード内でマテリアルが重複していても slot は増えない)。
	* - `bakeTransform` を渡すと頂点(と法線/接線=方向)へ焼き込む。ノード分割では **geometric offset
	*   (ピボット補正)のみ**を渡す(メッシュはローカル空間の再利用可能な資産。配置は焼かない)。
	*   統合(互換)モードのみ global まで焼く。非一様スケールの法線は線形部+正規化の近似
	*   (厳密な inverse-transpose は必要になったら)。
	*/
	FbxMeshImportResult AppendFbxMeshToMeshDescriptor(
		const fbxsdk::FbxMesh& fbxMesh, MeshDescriptor& outMesh, const FbxMeshImportOptions& options,
		const fbxsdk::FbxAMatrix* bakeTransform = nullptr);
}
