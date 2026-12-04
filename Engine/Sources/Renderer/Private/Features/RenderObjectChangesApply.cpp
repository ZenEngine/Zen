// ゲーム側(結線層)からのコマンド(RenderCommandList。§7-7)を、その種類の Feature が自分の表(RenderObjectId → 内部ハンドル)へ
// 適用する(Docs/Design/RenderThread_WorldPartition_FastGeo_Review.md §7-6 / §7-7)。コマンド 1 件 = ここのメソッド 1 つの呼び出し。
// 規則は全種類で同じ: Set = その ID の描画物が無ければ作り、あれば置き換える。Remove = 外す(無い ID・旧世代宛ては何もしない)。
// **Engine(World / Component / ResourceManager)を include しない** = 適用に要る物は全部コマンドの引数にある、をコンパイルで保証する。
#include <ZnRenderer/DecalFeature.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/EffectFeature.h>
#include <ZnRenderer/FoliageFeature.h>
#include <ZnRenderer/HairFeature.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/OceanFeature.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/RenderMeshSystem.h>
#include <ZnRenderer/RiverFeature.h>
#include <ZnRenderer/SkinnedMeshRenderResource.h>
#include <ZnRenderer/SkinningFeature.h>
#include <ZnRenderer/SplineMeshFeature.h>
#include <ZnRenderer/SpotLightFeature.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderer/TerrainFeature.h>
#include <ZnRenderer/VolumetricFogFeature.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRenderObjectChanges, Info, All);

	namespace
	{
		/** ライトのコマンドの適用(3 種類とも同じ形): 無ければ作り、あれば置き換える。extra = その種類だけが持つ値(平行光源の影の範囲)。 */
		template<class Feature, class Id, class Handle, class Record, class... Extra>
		void SetLightObject(Feature& feature, RenderObjectTable<Id, Handle>& objects, const Id id, const Record& record, const bool castShadows,
			const Extra&... extra)
		{
			const auto release = [&feature](Handle& handle) { feature.ReleaseLight(handle); };
			bool acquire{ false };
			if (Handle* const handle{ objects.Prepare(id, acquire, release) })
			{
				if (acquire)
				{
					*handle = feature.AcquireLight(record, castShadows, extra...);
				}
				else
				{
					feature.UpdateLight(*handle, record, castShadows, extra...);
				}
			}
		}

		template<class Feature, class Id, class Handle>
		void RemoveLightObject(Feature& feature, RenderObjectTable<Id, Handle>& objects, const Id id)
		{
			(void)objects.Remove(id, [&feature](Handle& handle) { feature.ReleaseLight(handle); }); // 遅着 / 二重の「外す」は何もしない
		}

		/** 選択できる種類の「選択」の適用。描画物ごとに「選択中か」を覚える = 作り直した時に付け直せる。 */
		template<class Table, class Id, class SelectFn>
		void SetObjectSelected(Table& objects, const Id id, const bool selected, SelectFn&& select)
		{
			if (auto* const entry{ objects.Find(id) })
			{
				entry->selected = selected;
				select(entry->handle, selected);
			}
		}
	}

	void PointLightFeature::Set(const PointLightObjectId id, const GpuPointLight& record, const bool castShadows)
	{
		SetLightObject(*this, _objects, id, record, castShadows);
	}

	void PointLightFeature::Remove(const PointLightObjectId id)
	{
		RemoveLightObject(*this, _objects, id);
	}

	void SpotLightFeature::Set(const SpotLightObjectId id, const GpuSpotLight& record, const bool castShadows)
	{
		SetLightObject(*this, _objects, id, record, castShadows);
	}

	void SpotLightFeature::Remove(const SpotLightObjectId id)
	{
		RemoveLightObject(*this, _objects, id);
	}

	void DirectionalLightFeature::Set(const DirectionalLightObjectId id, const GpuDirectionalLight& record, const bool castShadows,
		const DirectionalLightShadowSettings& shadow)
	{
		SetLightObject(*this, _objects, id, record, castShadows, shadow);
	}

	void DirectionalLightFeature::Remove(const DirectionalLightObjectId id)
	{
		RemoveLightObject(*this, _objects, id);
	}

	void MeshFeature::SetStaticMesh(const StaticMeshObjectId id, const RenderAssetKey& mesh, std::vector<MeshMaterialBinding> materials,
		const Matrix44f& transform, const uint32_t pickingId, const uint32_t randomSeed)
	{
		const auto release = [this](MeshHandle& handle) { ReleaseMesh(handle); };
		bool acquire{ false };
		MeshHandle* const handle{ _staticObjects.Prepare(id, acquire, release) };
		if (handle == nullptr)
		{
			return; // 無効な ID / 旧世代宛ての遅着
		}
		// 資産はキーで引く。準備済みの物だけが送られてくる約束なので、引けないのは結線層の契約違反。
		const StaticMeshRenderResource* const resource{ _meshSystem != nullptr ? _meshSystem->Find(mesh) : nullptr };
		if (resource == nullptr)
		{
			ZEN_LOG(LogRenderObjectChanges, Error,
				u8"静的メッシュのコマンドが、準備されていない資産を指しています(描きません): {Guid} 世代 {Generation}",
				mesh.id.ToString(), mesh.generation);
			ZEN_ASSERT_MSG(false, u8"MeshFeature::SetStaticMesh: 準備済みでないメッシュを指している(結線層は準備済みの資産だけを送る)");
			if (acquire)
			{
				_staticObjects.Abandon(id); // 作らない。既存の描画物があれば、そのまま(前の資産で)残す
			}
			return;
		}
		if (acquire)
		{
			*handle = AcquireMesh(*resource, std::move(materials), transform);
			SetPickingId(*handle, pickingId);
			SetInstanceRandomSeed(*handle, randomSeed);
		}
		else
		{
			// 参照の差し替え・姿勢・材質の変更の全部を上書きで吸収する(同じメッシュ・同じ結線なら SetMesh は何もしない)。
			SetMesh(*handle, *resource, std::move(materials));
			SetTransform(*handle, transform);
		}
	}

	void MeshFeature::SetStaticMeshTransform(const StaticMeshObjectId id, const Matrix44f& transform)
	{
		if (const MeshHandle* const handle{ _staticObjects.Find(id) })
		{
			SetTransform(*handle, transform);
		}
	}

	void MeshFeature::RemoveStaticMesh(const StaticMeshObjectId id)
	{
		(void)_staticObjects.Remove(id, [this](MeshHandle& handle) { ReleaseMesh(handle); });
	}

	void MeshFeature::SetStaticMeshSelected(const StaticMeshObjectId id, const bool selected)
	{
		if (const MeshHandle* const handle{ _staticObjects.Find(id) })
		{
			SetSelected(*handle, selected);
		}
	}

	// ---- スキンメッシュ: 描画物 1 つ = MeshFeature のインスタンス(表示ジオメトリ)+ この Feature のインスタンス(スキン済みの頂点)----

	void SkinningFeature::SetSkinnedMesh(const SkinnedMeshObjectId id, const RenderAssetKey& mesh, std::vector<MeshMaterialBinding> materials,
		const Matrix44f& transform, const uint32_t pickingId, const uint32_t randomSeed)
	{
		ZEN_ASSERT_MSG(_meshes != nullptr && _meshSystem != nullptr, u8"SkinningFeature::SetSkinnedMesh: BindScene が呼ばれていない");
		if (_meshes == nullptr || _meshSystem == nullptr)
		{
			return;
		}
		MeshFeature& meshes{ *_meshes };
		const auto release = [this, &meshes](SkinnedObject& object)
		{
			meshes.ReleaseMesh(object.mesh);
			Release(object.skinning);
		};
		bool acquire{ false };
		SkinnedObject* const object{ _objects.Prepare(id, acquire, release) };
		if (object == nullptr)
		{
			return;
		}
		const SkinnedMeshRenderResource* const resource{ _meshSystem->FindSkinned(mesh) };
		if (resource == nullptr)
		{
			ZEN_LOG(LogRenderObjectChanges, Error,
				u8"スキンメッシュのコマンドが、GPU 実体の無い資産を指しています(描きません): {Guid} 世代 {Generation}",
				mesh.id.ToString(), mesh.generation);
			ZEN_ASSERT_MSG(false, u8"SkinningFeature::SetSkinnedMesh: 解決済みでないメッシュを指している");
			if (acquire)
			{
				_objects.Abandon(id);
			}
			return;
		}
		if (acquire)
		{
			// MeshFeature には base(頂点 / メッシュレット)を登録する。スキン済みの頂点は毎フレームの入力(ApplySkinFrame)が差し込む。
			object->mesh = meshes.AcquireMesh(resource->Base(), std::move(materials), transform);
			object->skinning = Acquire(resource);
			meshes.SetPickingId(object->mesh, pickingId);
			meshes.SetInstanceRandomSeed(object->mesh, randomSeed);
		}
		else
		{
			meshes.SetMesh(object->mesh, resource->Base(), std::move(materials));
			meshes.SetTransform(object->mesh, transform);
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

	void SkinningFeature::RemoveSkinnedMesh(const SkinnedMeshObjectId id)
	{
		(void)_objects.Remove(id, [this](SkinnedObject& object)
		{
			if (_meshes != nullptr)
			{
				_meshes->ReleaseMesh(object.mesh);
			}
			Release(object.skinning);
		});
	}

	void SkinningFeature::SetSkinnedMeshSelection(std::vector<SkinnedMeshObjectId> selection)
	{
		if (_meshes == nullptr)
		{
			return;
		}
		std::vector<MeshHandle> handles{};
		handles.reserve(selection.size());
		for (const SkinnedMeshObjectId id : selection)
		{
			if (const SkinnedObject* const object{ _objects.Find(id) })
			{
				handles.push_back(object->mesh);
			}
		}
		_meshes->SetSelectionList(MeshFeature::SelectionGroup::SkinnedMesh, Span<const MeshHandle>{ handles.data(), handles.size() });
	}

	bool SkinningFeature::TryGetObject(const SkinnedMeshObjectId id, MeshHandle& outMesh, SkinningHandle& outSkinning) const noexcept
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

	// ---- 値だけの描画物(局所の霧・反射プローブ・デカール)----

	void VolumetricFogFeature::SetFogVolume(const FogVolumeObjectId id, const FogVolumeDesc& desc)
	{
		bool acquire{ false };
		uint32_t* const volume{ _sceneObjects.Prepare(id, acquire, [this](uint32_t& handle) { ReleaseVolume(handle); }) };
		if (volume == nullptr)
		{
			return;
		}
		if (*volume != 0)
		{
			UpdateVolume(*volume, desc);
			return;
		}
		// 上限超過で取れていない物は、コマンドが来るたびに取り直しを試す(ほかの霧が外れて空いたかもしれない)。
		*volume = AcquireVolume(desc);
		if (*volume == 0)
		{
			ZEN_LOG(LogRenderObjectChanges, Warning, u8"FogVolume の上限({Max})を超えました。無視します", kMaxVolumes);
		}
	}

	void VolumetricFogFeature::RemoveFogVolume(const FogVolumeObjectId id)
	{
		(void)_sceneObjects.Remove(id, [this](uint32_t& handle) { ReleaseVolume(handle); });
	}

	void ReflectionProbeFeature::SetProbe(const ReflectionProbeObjectId id, const ReflectionProbeDesc& desc, const bool requestCapture)
	{
		bool acquire{ false };
		ReflectionProbeHandle* const probe{
			_sceneObjects.Prepare(id, acquire, [this](ReflectionProbeHandle& handle) { ReleaseProbe(handle); }) };
		if (probe == nullptr)
		{
			return;
		}
		if (acquire)
		{
			*probe = AcquireProbe(desc); // 上限超過は無効ハンドル(以後の更新 / 解放は no-op)
		}
		else
		{
			UpdateProbe(*probe, desc, requestCapture);
		}
	}

	void ReflectionProbeFeature::RemoveProbe(const ReflectionProbeObjectId id)
	{
		(void)_sceneObjects.Remove(id, [this](ReflectionProbeHandle& handle) { ReleaseProbe(handle); });
	}

	void DecalFeature::SetDecal(const DecalObjectId id, const DecalDesc& desc)
	{
		bool acquire{ false };
		DecalHandle* const decal{ _sceneObjects.Prepare(id, acquire, [this](DecalHandle& handle) { ReleaseDecal(handle); }) };
		if (decal == nullptr)
		{
			return;
		}
		if (acquire)
		{
			*decal = AcquireDecal(desc);
		}
		else
		{
			UpdateDecal(*decal, desc);
		}
	}

	void DecalFeature::RemoveDecal(const DecalObjectId id)
	{
		(void)_sceneObjects.Remove(id, [this](DecalHandle& handle) { ReleaseDecal(handle); });
	}

	// ---- 大域のジオメトリ(海・地形・川・道路)。選択できる種類 = 描画物ごとに「選択中か」を覚えて、作り直した時に付け直す ----

	void OceanFeature::SetOcean(const OceanObjectId id, const OceanSettings& settings, const Matrix44f& transform, const uint32_t pickingId)
	{
		using Entry = TSelectableRenderObject<OceanHandle>;
		bool acquire{ false };
		Entry* const entry{ _sceneObjects.Prepare(id, acquire, [this](Entry& object) { Release(object.handle); }) };
		if (entry == nullptr)
		{
			return;
		}
		if (GetInstance(entry->handle) == nullptr)
		{
			entry->handle = Acquire(settings, transform, pickingId);
			if (entry->selected)
			{
				SetSelected(entry->handle, true);
			}
		}
		else
		{
			SetSettings(entry->handle, settings);
			SetTransform(entry->handle, transform);
		}
	}

	void OceanFeature::RemoveOcean(const OceanObjectId id)
	{
		(void)_sceneObjects.Remove(id, [this](TSelectableRenderObject<OceanHandle>& object) { Release(object.handle); });
	}

	void OceanFeature::SetOceanSelected(const OceanObjectId id, const bool selected)
	{
		SetObjectSelected(_sceneObjects, id, selected, [this](const OceanHandle handle, const bool value) { SetSelected(handle, value); });
	}

	void TerrainFeature::SetTerrain(const TerrainObjectId id, TerrainGenerationRef terrain, const Matrix44f& transform,
		const uint32_t pickingId, const float lodDistanceScale)
	{
		using Entry = TSelectableRenderObject<TerrainHandle>;
		bool acquire{ false };
		Entry* const entry{ _sceneObjects.Prepare(id, acquire, [this](Entry& object) { Release(object.handle); }) };
		if (entry == nullptr)
		{
			return;
		}
		const TerrainInstance* const current{ GetInstance(entry->handle) };
		if (current == nullptr || current->terrain != terrain.Get())
		{
			// 新規 / 世代の差し替え(再読み込み): インスタンスを作り直す(ノード群は UpdateLod が cut で積む)。
			if (current != nullptr)
			{
				Release(entry->handle);
			}
			entry->handle = Acquire(terrain, transform, pickingId, lodDistanceScale);
			if (entry->selected)
			{
				SetSelected(entry->handle, true);
			}
		}
		else
		{
			SetTransform(entry->handle, transform);
			SetLodDistanceScale(entry->handle, lodDistanceScale);
		}
	}

	void TerrainFeature::RemoveTerrain(const TerrainObjectId id)
	{
		(void)_sceneObjects.Remove(id, [this](TSelectableRenderObject<TerrainHandle>& object) { Release(object.handle); });
	}

	void TerrainFeature::SetTerrainSelected(const TerrainObjectId id, const bool selected)
	{
		SetObjectSelected(_sceneObjects, id, selected, [this](const TerrainHandle handle, const bool value) { SetSelected(handle, value); });
	}

	void RiverFeature::SetRiver(const RiverObjectId id, const RiverSettings& settings, std::vector<RiverRibbonSample> samples,
		RiverFlowDomain flowDomain, const uint32_t pickingId)
	{
		using Entry = TSelectableRenderObject<RiverHandle>;
		bool acquire{ false };
		Entry* const entry{ _sceneObjects.Prepare(id, acquire, [this](Entry& object) { Release(object.handle); }) };
		if (entry == nullptr)
		{
			return;
		}
		const Span<const RiverRibbonSample> ribbon{ samples.data(), samples.size() };
		if (GetInstance(entry->handle) == nullptr)
		{
			entry->handle = Acquire(settings, ribbon, pickingId, flowDomain);
			if (entry->selected)
			{
				SetSelected(entry->handle, true);
			}
		}
		else
		{
			SetSettings(entry->handle, settings);
			SetRibbon(entry->handle, ribbon, flowDomain);
		}
	}

	void RiverFeature::RemoveRiver(const RiverObjectId id)
	{
		(void)_sceneObjects.Remove(id, [this](TSelectableRenderObject<RiverHandle>& object) { Release(object.handle); });
	}

	void RiverFeature::SetRiverSelected(const RiverObjectId id, const bool selected)
	{
		SetObjectSelected(_sceneObjects, id, selected, [this](const RiverHandle handle, const bool value) { SetSelected(handle, value); });
	}

	void SplineMeshFeature::SetSplineMesh(const SplineMeshObjectId id, std::vector<SplineMeshSample> samples, const float uvTileMeters,
		const MeshMaterialBinding& material, const uint32_t pickingId)
	{
		using Entry = TSelectableRenderObject<SplineMeshHandle>;
		bool acquire{ false };
		Entry* const entry{ _sceneObjects.Prepare(id, acquire, [this](Entry& object) { Release(object.handle); }) };
		if (entry == nullptr)
		{
			return;
		}
		const Span<const SplineMeshSample> ribbon{ samples.data(), samples.size() };
		if (GetInstance(entry->handle) == nullptr)
		{
			entry->handle = Acquire(ribbon, uvTileMeters, material, pickingId);
			if (entry->selected)
			{
				SetSelected(entry->handle, true);
			}
		}
		else
		{
			SetRibbon(entry->handle, ribbon, uvTileMeters);
			SetMaterial(entry->handle, material);
		}
	}

	void SplineMeshFeature::RemoveSplineMesh(const SplineMeshObjectId id)
	{
		(void)_sceneObjects.Remove(id, [this](TSelectableRenderObject<SplineMeshHandle>& object) { Release(object.handle); });
	}

	void SplineMeshFeature::SetSplineMeshSelected(const SplineMeshObjectId id, const bool selected)
	{
		SetObjectSelected(_sceneObjects, id, selected, [this](const SplineMeshHandle handle, const bool value) { SetSelected(handle, value); });
	}

	// ---- 髪 ----

	void HairFeature::CreateGroom(const HairGroomObjectId id, HairGroomData data)
	{
		bool acquire{ false };
		uint32_t* const groom{ _groomObjects.Prepare(id, acquire, [this](uint32_t& handle) { ReleaseGroom(handle); }) };
		if (groom == nullptr || !acquire)
		{
			return; // 中身は不変 = 同じ ID の 2 回目は無視する
		}
		HairGroomDesc desc{};
		desc.points = Span<const HairPackedPoint>{ data.points.data(), data.points.size() };
		desc.strands = Span<const HairStrandGpu>{ data.strands.data(), data.strands.size() };
		desc.clusters = Span<const HairClusterBoundsGpu>{ data.clusters.data(), data.clusters.size() };
		desc.maxRadius = data.maxRadius;
		*groom = AcquireGroom(desc);
		if (*groom == 0)
		{
			// 枠は残す(0 = 作れなかった)。このグルームを使うインスタンスは作らない。
			ZEN_LOG(LogRenderObjectChanges, Error, u8"グルームの中身が不正で、GPU へ写せませんでした(このグルームの髪は描きません)");
		}
	}

	void HairFeature::RemoveGroom(const HairGroomObjectId id)
	{
		(void)_groomObjects.Remove(id, [this](uint32_t& handle) { ReleaseGroom(handle); });
	}

	void HairFeature::SetInstance(const HairInstanceObjectId id, const HairGroomObjectId groom, const HairInstanceDesc& desc)
	{
		bool acquire{ false };
		uint32_t* const instance{ _instanceObjects.Prepare(id, acquire, [this](uint32_t& handle) { ReleaseInstance(handle); }) };
		if (instance == nullptr)
		{
			return;
		}
		if (!acquire)
		{
			UpdateInstance(*instance, desc);
			return;
		}
		const uint32_t* const groomHandle{ _groomObjects.Find(groom) };
		if (groomHandle == nullptr || *groomHandle == 0)
		{
			_instanceObjects.Abandon(id); // グルームが無い / 作れなかった = 描かない
			return;
		}
		*instance = AcquireInstance(*groomHandle, desc);
	}

	void HairFeature::RemoveInstance(const HairInstanceObjectId id)
	{
		(void)_instanceObjects.Remove(id, [this](uint32_t& handle) { ReleaseInstance(handle); });
	}

	// ---- エフェクト ----

	void EffectFeature::SetEffect(EffectState state)
	{
		const auto release = [this](EffectHandle& handle) { Release(handle); };
		bool acquire{ false };
		EffectHandle* const handle{ _sceneObjects.Prepare(state.object, acquire, release) };
		if (handle == nullptr)
		{
			return;
		}
		if (state.hasDefinition)
		{
			// 定義は所有データで届く。Feature の記述(Span)へ張り直して渡す(Acquire / Rebuild の間だけ有効であればよい)。
			const EffectDefinitionState& definition{ state.definition };
			std::vector<EffectPartDesc> parts{};
			parts.reserve(definition.parts.size());
			for (const EffectPartState& part : definition.parts)
			{
				EffectPartDesc desc{ part.desc };
				desc.params = Span<const std::byte>{ part.params.data(), part.params.size() };
				desc.updateKernel = Span<const std::byte>{ part.updateKernel.data(), part.updateKernel.size() };
				desc.initKernel = Span<const std::byte>{ part.initKernel.data(), part.initKernel.size() };
				desc.evaluateKernel = Span<const std::byte>{ part.evaluateKernel.data(), part.evaluateKernel.size() };
				parts.push_back(desc);
			}
			EffectDesc desc{};
			desc.parts = Span<const EffectPartDesc>{ parts.data(), parts.size() };
			desc.renderers = Span<const EffectRendererDesc>{ definition.renderers.data(), definition.renderers.size() };
			desc.inputBlockBytes = definition.inputBlockBytes;
			desc.inputDefaults = Span<const std::byte>{ definition.inputDefaults.data(), definition.inputDefaults.size() };
			desc.boundsMin = definition.boundsMin;
			desc.boundsMax = definition.boundsMax;
			desc.channelCount = definition.channelCount;
			desc.channelCapacity = definition.channelCapacity;
			desc.maxGeneration = definition.maxGeneration;
			if (acquire)
			{
				*handle = Acquire(desc, state.instance);
			}
			else
			{
				Rebuild(*handle, desc); // 資産の差し替え = 最初から再生
				UpdateState(*handle, state.instance);
			}
		}
		else if (acquire)
		{
			ZEN_LOG(LogRenderObjectChanges, Error, u8"エフェクトのコマンドが、定義なしで新しい描画物を指しています(作りません)");
			ZEN_ASSERT_MSG(false, u8"EffectFeature::SetEffect: 新しい ID の EffectState に定義が無い(結線層は作る時に定義を送る)");
			_sceneObjects.Abandon(state.object);
			return;
		}
		else
		{
			UpdateState(*handle, state.instance);
		}
		for (const EffectRendererMaterialState& material : state.materials)
		{
			SetRendererMaterial(*handle, material.renderer, material.pipeline, material.paramOffset, material.afterDof);
		}
		for (const EffectRendererMeshState& mesh : state.meshes)
		{
			const StaticMeshRenderResource* const resource{
				mesh.mesh.id.IsValid() && _meshSystem != nullptr ? _meshSystem->Find(mesh.mesh) : nullptr };
			if (resource == nullptr && mesh.mesh.id.IsValid())
			{
				ZEN_LOG(LogRenderObjectChanges, Error,
					u8"エフェクトの Mesh Renderer が、準備されていないメッシュを指しています(描きません): {Guid} 世代 {Generation}",
					mesh.mesh.id.ToString(), mesh.mesh.generation);
			}
			SetRendererMesh(*handle, mesh.renderer, resource);
		}
		for (const EffectInputWrite& input : state.inputs)
		{
			SetInput(*handle, input.offset, input.value);
		}
	}

	void EffectFeature::RemoveEffect(const EffectObjectId id)
	{
		(void)_sceneObjects.Remove(id, [this](EffectHandle& handle) { Release(handle); });
	}

	// ---- 植生(散布 / ペイント / 焼き込み配置 / 実行時生成。どれも範囲 1 つ)----

	void FoliageFeature::SetScatter(FoliageScatterState state)
	{
		using Entry = TSelectableRenderObject<FoliageScatterHandle>;
		ZEN_ASSERT_MSG(_meshletScene != nullptr && _meshSystem != nullptr, u8"FoliageFeature::SetScatter: BindScene が呼ばれていない");
		if (_meshletScene == nullptr || _meshSystem == nullptr)
		{
			return;
		}
		MeshletScene& scene{ *_meshletScene };
		bool acquire{ false };
		Entry* const entry{ _sceneObjects.Prepare(state.object, acquire, [this, &scene](Entry& object) { Release(scene, object.handle); }) };
		if (entry == nullptr)
		{
			return;
		}
		const StaticMeshRenderResource* const mesh{ _meshSystem->Find(state.mesh) };
		if (mesh == nullptr)
		{
			ZEN_LOG(LogRenderObjectChanges, Error,
				u8"植生の範囲が、準備されていないメッシュを指しています(描きません): {Guid} 世代 {Generation}",
				state.mesh.id.ToString(), state.mesh.generation);
			ZEN_ASSERT_MSG(false, u8"FoliageFeature::SetScatter: FoliageScatterState が準備済みでないメッシュを指している");
			Release(scene, entry->handle); // 古い GPU 実体を指したままにしない
			entry->handle = FoliageScatterHandle{};
			return;
		}
		// 形が同じなら、範囲を取り直さずに定数だけ差し替える(姿勢の変更などで毎回 Release → Acquire しない)。
		if (entry->handle.IsValid() && !state.forceReacquire
			&& TryUpdateInPlaceWithMesh(entry->handle, state.desc, mesh, state.sourceUnchanged))
		{
			return;
		}
		if (state.sourceUnchanged)
		{
			// 元データを運んでいない更新は取り直せない。送る側が「形は変わっていない」と確かめてから送る約束。
			ZEN_LOG(LogRenderObjectChanges, Error, u8"植生の範囲の定数だけの更新が、その場で適用できませんでした(範囲は前の状態のままです)");
			ZEN_ASSERT_MSG(false, u8"FoliageFeature::SetScatter: sourceUnchanged の状態がその場更新できない(範囲が無い / 形が違う)");
			return;
		}
		Release(scene, entry->handle);
		entry->handle = AcquireWithMesh(scene, state.desc, mesh);
		if (entry->selected)
		{
			SetSelected(entry->handle, true);
		}
	}

	void FoliageFeature::RemoveScatter(const FoliageScatterObjectId id)
	{
		(void)_sceneObjects.Remove(id, [this](TSelectableRenderObject<FoliageScatterHandle>& object)
		{
			if (_meshletScene != nullptr)
			{
				Release(*_meshletScene, object.handle);
			}
		});
	}

	void FoliageFeature::SetScatterSelected(const FoliageScatterObjectId id, const bool selected)
	{
		SetObjectSelected(_sceneObjects, id, selected,
			[this](const FoliageScatterHandle handle, const bool value) { SetSelected(handle, value); });
	}
}
