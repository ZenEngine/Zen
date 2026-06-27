#pragma once
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Misc/Guid.h>
#include <cstdint>
#include <vector>

namespace zen
{
	class MeshDescriptor;

	/** 描画用頂点(インターリーブ, 32B)。bindless vertex-pulling で読む。 */
	struct StaticMeshVertex final
	{
		float position[3];
		float normal[3];
		float uv[2];
	};
	static_assert(sizeof(StaticMeshVertex) == 32);

	/** マテリアルスロット単位の描画範囲。 */
	struct StaticMeshSubMesh final
	{
		uint32_t firstIndex{ 0 };
		uint32_t indexCount{ 0 };
		uint32_t materialSlot{ 0 };

		template<typename Ar>
		void Serialize(Ar& ar) { ar(firstIndex, indexCount, materialSlot); }
	};

	/** ランタイム描画に必要な最小メッシュ(MeshDescriptor を flatten したもの)。 */
	struct RenderMeshData final
	{
		std::vector<StaticMeshVertex> vertices;
		std::vector<uint32_t> indices;
		std::vector<StaticMeshSubMesh> subMeshes;
		Vector3f boundsMin{ 0.0f, 0.0f, 0.0f };
		Vector3f boundsMax{ 0.0f, 0.0f, 0.0f };
	};

	/** mesh アセットの型 ID(payload ルート型キー)。 */
	inline constexpr uint32_t kStaticMeshAssetTypeId{ 0x4853544Du }; // 'MTSH'

	/**
	* MeshDescriptor → 描画用メッシュへ変換する。
	* faceVertex を頂点とし(法線/UV の分割を保持)、polygon を fan 三角形化、polygon group を submesh にする。
	*/
	[[nodiscard]] RenderMeshData BuildRenderMesh(const MeshDescriptor& mesh);

	/** RenderMeshData を .znasset へ書く(meta=Payload, 頂点/index=Bulk チャンク)。 */
	[[nodiscard]] bool WriteMeshAssetFile(const char8_t* path, const Guid& assetGuid, const RenderMeshData& mesh);

	/** .znasset から RenderMeshData を読む(頂点/index は Bulk から)。 */
	[[nodiscard]] bool ReadMeshAssetFile(const char8_t* path, RenderMeshData& outMesh);
}
