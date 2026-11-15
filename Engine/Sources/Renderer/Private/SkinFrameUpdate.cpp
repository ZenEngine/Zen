#include <ZnRenderer/SkinFrameUpdate.h>
#include <ZnRenderer/MeshFeature.h>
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
			// ID → メッシュとスキニングのインスタンス(scene の更新が先に適用されている = 今フレームに作られた物も引ける)。
			MeshHandle meshHandle{};
			SkinningHandle skinningHandle{};
			if (!skinning.TryGetObject(entry.object, meshHandle, skinningHandle))
			{
				continue; // まだ作られていない / もう外れた描画物宛て
			}
			const SkinnedInstance* const instance{ skinning.GetInstance(skinningHandle) };
			if (instance == nullptr || instance->source == nullptr)
			{
				continue;
			}
			// LOD: 入力は今フレームの値。今の LOD と違うときだけ、表示ジオメトリ(頂点/インデックス/メッシュレット/submesh)と
			// スキニングを同時に切り替える。マテリアルの結線は全 LOD で共有なので、メッシュのインスタンスが持つ物を使い回す。
			const uint32_t lodCount{ instance->source->LodCount() };
			const uint32_t lod{ entry.lod < lodCount ? entry.lod : lodCount - 1 };
			if (lod != instance->lodIndex)
			{
				if (const MeshInstance* const meshInstance{ meshes.TryGetInstance(meshHandle) })
				{
					std::vector<MeshMaterialBinding> slotMaterials{ meshInstance->slotMaterials };
					meshes.SetMesh(meshHandle, instance->source->LodBase(lod), std::move(slotMaterials));
				}
				skinning.SetLod(skinningHandle, lod);
			}
			// パレット: ポーズがあれば設定。無ければ「変形なし」へ戻す(前のフレームまでポーズがあったときだけ書く)。
			if (entry.posed)
			{
				skinning.SetPalette(skinningHandle,
					Span<const SkinningPaletteRecord>{ update.palettes.data() + entry.paletteOffset, entry.paletteCount });
			}
			else
			{
				skinning.ClearPalette(skinningHandle);
			}
			skinning.SetFrameBounds(skinningHandle, entry.windowCenter, entry.windowRadius);
			const SkinningFeature::FrameState frameState{ skinning.GetFrameState(skinningHandle) };
			meshes.SetSkinnedFrameState(meshHandle, frameState.curSrv, frameState.prevSrv, entry.boundsCenter, entry.boundsRadius, skinningHandle);
		}
		return true;
	}
}
