// RenderSceneUpdate の種類ごとの節を、その種類の Feature が自分の表(RenderObjectId → 内部ハンドル)へ適用する
// (Docs/Design/RenderThread_WorldPartition_FastGeo_Review.md §7-6)。適用の入口は RenderScene::ApplyUpdate。
// **Engine(World / Component / ResourceManager)を include しない** = 適用に要る物は全部 packet の中にある、をコンパイルで保証する。
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/RenderMeshSystem.h>
#include <ZnRenderer/RenderSceneUpdate.h>
#include <ZnRenderer/SkinnedMeshRenderResource.h>
#include <ZnRenderer/SkinningFeature.h>
#include <ZnRenderer/SpotLightFeature.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRenderObjectChanges, Info, All);

	namespace
	{
		/** ライトの節の適用(3 種類とも同じ形: 外す → 無ければ作り、あれば置き換える)。 */
		template<class Feature, class Handle, class State>
		void ApplyLightChanges(Feature& feature, RenderObjectTable<Handle>& objects, const RenderObjectChanges<State>& changes)
		{
			const auto release = [&feature](Handle& handle) { feature.ReleaseLight(handle); };
			for (const RenderObjectId id : changes.removes)
			{
				(void)objects.Remove(id, release); // 遅着 / 二重の「外す」は何もしない
			}
			for (const State& state : changes.states)
			{
				bool acquire{ false };
				if (Handle* const handle{ objects.Prepare(state.object, acquire, release) })
				{
					if (acquire)
					{
						*handle = feature.AcquireLight(state.light, state.castShadows);
					}
					else
					{
						feature.UpdateLight(*handle, state.light, state.castShadows);
					}
				}
			}
		}
	}

	void PointLightFeature::ApplyChanges(const RenderObjectChanges<PointLightState>& changes)
	{
		ApplyLightChanges(*this, _objects, changes);
	}

	void SpotLightFeature::ApplyChanges(const RenderObjectChanges<SpotLightState>& changes)
	{
		ApplyLightChanges(*this, _objects, changes);
	}

	void DirectionalLightFeature::ApplyChanges(const RenderObjectChanges<DirectionalLightState>& changes)
	{
		ApplyLightChanges(*this, _objects, changes);
	}

	void MeshFeature::ApplyChanges(const StaticMeshChanges& changes, const RenderMeshSystem& meshSystem)
	{
		const auto release = [this](MeshHandle& handle) { ReleaseMesh(handle); };
		for (const RenderObjectId id : changes.removes)
		{
			(void)_staticObjects.Remove(id, release);
		}
		for (const StaticMeshState& state : changes.states)
		{
			bool acquire{ false };
			MeshHandle* const handle{ _staticObjects.Prepare(state.object, acquire, release) };
			if (handle == nullptr)
			{
				continue; // 無効な ID / 旧世代宛ての遅着
			}
			// 資産はキーで引く。準備済みの物だけが送られてくる約束なので、引けないのは結線層の契約違反。
			const StaticMeshRenderResource* const resource{ meshSystem.Find(state.mesh) };
			if (resource == nullptr)
			{
				ZEN_LOG(LogRenderObjectChanges, Error,
					u8"静的メッシュの状態が、準備されていない資産を指しています(描きません): {Guid} 世代 {Generation}",
					state.mesh.id.ToString(), state.mesh.generation);
				ZEN_ASSERT_MSG(false, u8"MeshFeature::ApplyChanges: StaticMeshState が準備済みでないメッシュを指している(結線層は準備済みの資産だけを送る)");
				if (acquire)
				{
					_staticObjects.Abandon(state.object); // 作らない。既存の描画物があれば、そのまま(前の資産で)残す
				}
				continue;
			}
			if (acquire)
			{
				*handle = AcquireMesh(*resource, state.materials, state.transform);
				SetPickingId(*handle, state.pickingId);
				SetInstanceRandomSeed(*handle, state.randomSeed);
			}
			else
			{
				// 参照の差し替え・姿勢・材質の変更の全部を上書きで吸収する(同じメッシュ・同じ結線なら SetMesh は何もしない)。
				SetMesh(*handle, *resource, state.materials);
				SetTransform(*handle, state.transform);
			}
		}
		for (const RenderObjectTransform& transform : changes.transforms)
		{
			if (const MeshHandle* const handle{ _staticObjects.Find(transform.object) })
			{
				SetTransform(*handle, transform.transform);
			}
		}
		if (changes.hasSelection)
		{
			// 一覧は差分ではなく「今の選択」そのもの。ID をハンドルへ引いて、この組の前の一覧と入れ替える。
			std::vector<MeshHandle> handles{};
			handles.reserve(changes.selection.size());
			for (const RenderObjectId id : changes.selection)
			{
				if (const MeshHandle* const handle{ _staticObjects.Find(id) })
				{
					handles.push_back(*handle);
				}
			}
			SetSelectionList(SelectionGroup::StaticMesh, Span<const MeshHandle>{ handles.data(), handles.size() });
		}
	}

	void SkinningFeature::ApplyChanges(const SkinnedMeshChanges& changes, MeshFeature& meshes, const RenderMeshSystem& meshSystem)
	{
		const auto release = [this, &meshes](SkinnedObject& object)
		{
			meshes.ReleaseMesh(object.mesh);
			Release(object.skinning);
		};
		for (const RenderObjectId id : changes.removes)
		{
			(void)_objects.Remove(id, release);
		}
		for (const SkinnedMeshState& state : changes.states)
		{
			bool acquire{ false };
			SkinnedObject* const object{ _objects.Prepare(state.object, acquire, release) };
			if (object == nullptr)
			{
				continue;
			}
			const SkinnedMeshRenderResource* const resource{ meshSystem.FindSkinned(state.mesh) };
			if (resource == nullptr)
			{
				ZEN_LOG(LogRenderObjectChanges, Error,
					u8"スキンメッシュの状態が、GPU 実体の無い資産を指しています(描きません): {Guid} 世代 {Generation}",
					state.mesh.id.ToString(), state.mesh.generation);
				ZEN_ASSERT_MSG(false, u8"SkinningFeature::ApplyChanges: SkinnedMeshState が解決済みでないメッシュを指している");
				if (acquire)
				{
					_objects.Abandon(state.object);
				}
				continue;
			}
			if (acquire)
			{
				// MeshFeature には base(頂点 / メッシュレット)を登録する。スキン済みの頂点は毎フレームの入力(ApplySkinFrame)が差し込む。
				object->mesh = meshes.AcquireMesh(resource->Base(), state.materials, state.transform);
				object->skinning = Acquire(resource);
				meshes.SetPickingId(object->mesh, state.pickingId);
				meshes.SetInstanceRandomSeed(object->mesh, state.randomSeed);
			}
			else
			{
				meshes.SetMesh(object->mesh, resource->Base(), state.materials);
				meshes.SetTransform(object->mesh, state.transform);
				// メッシュの差し替え(再読み込みの新しい世代)は、スキニングの source ごと作り直す: weight / inverseBind / 頂点の容量は
				// source の物で、LOD を戻すだけでは古いメッシュのスキン定義で新しいジオメトリを変形してしまう。
				const SkinnedInstance* const instance{ GetInstance(object->skinning) };
				if (instance == nullptr || instance->source != resource)
				{
					Release(object->skinning);
					object->skinning = Acquire(resource);
				}
				else
				{
					SetLod(object->skinning, 0); // 表示(LOD0)とスキニングを揃える
				}
			}
		}
		if (changes.hasSelection)
		{
			std::vector<MeshHandle> handles{};
			handles.reserve(changes.selection.size());
			for (const RenderObjectId id : changes.selection)
			{
				if (const SkinnedObject* const object{ _objects.Find(id) })
				{
					handles.push_back(object->mesh);
				}
			}
			meshes.SetSelectionList(MeshFeature::SelectionGroup::SkinnedMesh, Span<const MeshHandle>{ handles.data(), handles.size() });
		}
	}

	bool SkinningFeature::TryGetObject(const RenderObjectId id, MeshHandle& outMesh, SkinningHandle& outSkinning) const noexcept
	{
		const SkinnedObject* const object{ _objects.Find(id) };
		if (object == nullptr)
		{
			return false;
		}
		outMesh = object->mesh;
		outSkinning = object->skinning;
		return true;
	}
}
