#include <ZnRenderer/SkinFrameUpdate.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/SkinnedMeshRenderResource.h>
#include <ZnCore/Containers/Span.h>

namespace zen
{
	bool ApplySkinFrame(RenderScene& scene, const SkinFrameUpdate& update)
	{
		if (!update.valid || update.sceneEpoch != scene.Epoch())
		{
			return false;
		}
		SkinningFeature& skinning{ scene.GetSkinningFeature() };
		MeshFeature& meshes{ scene.GetMeshFeature() };
		skinning.BeginFrame(update.frameIndex); // ping-pong の入れ替え(スキンメッシュが無くても毎フレーム)
		for (const SkinFrameEntry& entry : update.entries)
		{
			const SkinnedInstance* const instance{ skinning.GetInstance(entry.skinning) };
			if (instance == nullptr || instance->source == nullptr)
			{
				continue; // 入力を作った後に外れた(同じ同期点の中では起きない。防御)
			}
			if (entry.lodChanged)
			{
				// 表示ジオメトリ(頂点/インデックス/メッシュレット/submesh)とスキニングを同時に切替。
				meshes.SetMesh(entry.mesh, instance->source->LodBase(entry.lod),
					std::vector<MeshMaterialBinding>(update.materials.begin() + entry.materialOffset,
						update.materials.begin() + entry.materialOffset + entry.materialCount));
				skinning.SetLod(entry.skinning, entry.lod);
			}
			if (entry.setPalette)
			{
				skinning.SetPalette(entry.skinning,
					Span<const SkinningPaletteRecord>{ update.palettes.data() + entry.paletteOffset, entry.paletteCount });
			}
			skinning.SetFrameBounds(entry.skinning, entry.windowCenter, entry.windowRadius);
			const SkinningFeature::FrameState frameState{ skinning.GetFrameState(entry.skinning) };
			meshes.SetSkinnedFrameState(entry.mesh, frameState.curSrv, frameState.prevSrv, entry.boundsCenter, entry.boundsRadius, entry.skinning);
		}
		return true;
	}
}
