#include <ZnRenderIntegration/RenderSceneBinder.h>
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Components/LightComponent.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnEngine/Components/SpotLightComponent.h>
#include <ZnEngine/Components/DirectionalLightComponent.h>
#include <ZnEngine/Components/SkyAtmosphereComponent.h>
#include <ZnEngine/Components/ReflectionProbeComponent.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Reflection/Cast.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>
#include <vector>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRenderSceneBinder, Info, All);

	RenderSceneBinder::RenderSceneBinder(World& world, RenderScene& scene, ResourceManager& resources,
		RenderResourceBridge& bridge)
		: _world{ world }
		, _meshFeature{ scene.GetMeshFeature() }
		, _pointLights{ scene.GetPointLightFeature() }
		, _spotLights{ scene.GetSpotLightFeature() }
		, _directionalLights{ scene.GetDirectionalLightFeature() }
		, _skyAtmosphere{ scene.GetSkyAtmosphereFeature() }
		, _reflectionProbe{ scene.GetReflectionProbeFeature() }
		, _resources{ resources }
		, _bridge{ bridge }
	{
		_world.AddObserver(*this); // 直接操作(destroy/detach)の自動後始末(解除は dtor=RAII)
	}

	RenderSceneBinder::~RenderSceneBinder()
	{
		_world.RemoveObserver(*this);
		Reset(); // features より先に破棄される前提(EngineLoop の Shutdown 順)で handle を返しておく
	}

	void RenderSceneBinder::OnEntityDestroyed(EntityId id, Entity& /*entity*/)
	{
		RemoveEntity(id); // 未登録は no-op(SceneSync 経由の破棄でも二重解放にならない=冪等)
	}

	void RenderSceneBinder::OnEntityReady(EntityId id, Entity& entity)
	{
		// Engine 内で組み立てられた entity(Prefab の実体化など)を描画へ乗せる。
		// SceneSync は AttachComponent の適用後に自分で SyncEntity を呼ぶので、この通知は二重にならない
		// (SceneSync の経路は NotifyEntityReady を発火しない)。
		SyncEntity(entity, id);
	}

	void RenderSceneBinder::OnComponentRemoving(EntityId /*id*/, Entity& /*entity*/, EntityComponent& component)
	{
		// 対象 component の binding だけを解放する(非追跡 component は no-op)。_entities 索引に残る
		// ComponentID は冪等な ReleaseComponent と次の SyncEntity の diff が吸収する。
		ReleaseComponent(component.GetComponentID().value);
	}

	void RenderSceneBinder::SyncEntity(Entity& entity, EntityId id)
	{
		const uint64_t entityRaw{ static_cast<uint64_t>(id) };

		// transform は**エンティティ階層のワールド合成**(親チェーンの TRS 合成)。親の移動/回転/スケールが
		// 子へ伝播するため、本関数は末尾で子孫も再帰同期する(push 粒度=サブツリー)。
		const WorldTransform world{ ComputeWorldTransform(_world, id) };
		const Vector3f& translation{ world.translation };
		const Quaternion& rotation{ world.rotation };
		const Matrix44f transform{ world.ToMatrix() };

		// 現況 component を upsert し、追跡中の ComponentID を集める。
		std::vector<uint64_t> present{};
		entity.ForEachComponent([&](EntityComponent& component)
		{
			if (SyncComponent(component, transform, translation, rotation, entityRaw))
			{
				present.push_back(component.GetComponentID().value);
			}
		});

		// 消えた component の binding を解放する(diff)。
		if (const auto it{ _entities.find(entityRaw) }; it != _entities.end())
		{
			for (const uint64_t componentId : it->second)
			{
				if (std::find(present.begin(), present.end(), componentId) == present.end())
				{
					ReleaseComponent(componentId);
				}
			}
		}

		if (present.empty())
		{
			_entities.erase(entityRaw);
		}
		else
		{
			_entities[entityRaw] = std::move(present);
		}

		// 子孫へ伝播する(親の transform 変更が子の world transform を変えるため)。子の binding が
		// 無ければ各 SyncComponent が改めて upsert するだけ(冪等)。階層はツリー=循環しない。
		const std::vector<EntityId> children{ entity.GetChildren() }; // 途中の変更に備えてコピー
		for (const EntityId child : children)
		{
			if (Entity* childEntity{ _world.GetEntity(child) })
			{
				SyncEntity(*childEntity, child);
			}
		}
	}

	void RenderSceneBinder::RemoveEntity(EntityId id)
	{
		const auto it{ _entities.find(static_cast<uint64_t>(id)) };
		if (it == _entities.end())
		{
			return; // 未登録(描画対象を持たない entity / Reset 済み)は no-op(冪等)
		}
		for (const uint64_t componentId : it->second)
		{
			ReleaseComponent(componentId);
		}
		_entities.erase(it);
	}

	void RenderSceneBinder::Reset()
	{
		for (auto& [componentId, binding] : _components)
		{
			switch (binding.kind)
			{
			case ComponentBinding::Kind::StaticMesh:
				_meshFeature.ReleaseMesh(binding.mesh); // 無効ハンドル(未取得)は no-op(冪等)
				break;
			case ComponentBinding::Kind::PointLight:
				_pointLights.ReleaseLight(binding.pointLight);
				break;
			case ComponentBinding::Kind::SpotLight:
				_spotLights.ReleaseLight(binding.spotLight);
				break;
			case ComponentBinding::Kind::DirectionalLight:
				_directionalLights.ReleaseLight(binding.directionalLight);
				break;
			case ComponentBinding::Kind::SkyAtmosphere:
				_skyAtmosphere.ClearParameters();
				break;
			case ComponentBinding::Kind::ReflectionProbe:
				_reflectionProbe.Clear();
				break;
			}
		}
		_components.clear();
		_entities.clear();
		_pickingEntities.clear(); // 採番カウンタは進めたまま(ID 再利用による誤ピックを避ける)
	}

	void RenderSceneBinder::RetryUnresolvedMeshes()
	{
		// SyncEntity は binding 群を書き換えるので、先に対象 entity を集めてから同期し直す。
		std::vector<uint64_t> entityRaws{};
		for (const auto& [componentId, binding] : _components)
		{
			if (binding.kind == ComponentBinding::Kind::StaticMesh && binding.unresolvedRefs
				&& std::find(entityRaws.begin(), entityRaws.end(), binding.entityRaw) == entityRaws.end())
			{
				entityRaws.push_back(binding.entityRaw);
			}
		}
		for (const uint64_t raw : entityRaws)
		{
			const EntityId id{ raw };
			if (Entity* entity{ _world.GetEntity(id) })
			{
				SyncEntity(*entity, id);
			}
		}
	}

	bool RenderSceneBinder::SyncComponent(EntityComponent& component,
		const Matrix44f& transform, const Vector3f& translation, const Quaternion& rotation, uint64_t entityRaw)
	{
		if (StaticMeshComponent* meshComponent{ Cast<StaticMeshComponent>(&component) })
		{
			return SyncMesh(*meshComponent, transform, entityRaw);
		}
		if (LightComponent* light{ Cast<LightComponent>(&component) })
		{
			SyncLight(*light, translation, rotation, entityRaw);
			return true;
		}
		if (SkyAtmosphereComponent* skyAtmosphere{ Cast<SkyAtmosphereComponent>(&component) })
		{
			SyncSkyAtmosphere(*skyAtmosphere, rotation, entityRaw);
			return true;
		}
		if (ReflectionProbeComponent* reflectionProbe{ Cast<ReflectionProbeComponent>(&component) })
		{
			SyncReflectionProbe(*reflectionProbe, translation, entityRaw);
			return true;
		}
		return false; // 描画に関与しない component(TransformComponent 等)は追跡しない
	}

	bool RenderSceneBinder::SyncMesh(StaticMeshComponent& component, const Matrix44f& transform, uint64_t entityRaw)
	{
		const uint64_t componentId{ component.GetComponentID().value };
		bool unresolved{ false };

		// 参照 Guid → Resource の解決(attach/変更/再同期時のみここへ来る。解決結果は component へ書き戻し=キャッシュ)。
		// **staleness 規則**: 常に正本を引く(キャッシュ命中はハッシュ 1 回)。ホットリロード(Invalidate)後は
		// 新世代が返るので書き戻しで差し替わり、旧世代は参照が離れて自然死する。ロード失敗時は手持ちの
		// 旧世代を**維持**して描き続け(keep-old)、再試行だけ積む。
		TResourcePtr<ResStaticMesh> mesh{ component.Mesh() };
		if (mesh.AssetId().IsValid())
		{
			TResourcePtr<ResStaticMesh> fresh{ _resources.LoadByGuid<ResStaticMesh>(mesh.AssetId()) };
			if (fresh && fresh.Get() != mesh.Get())
			{
				const bool firstResolve{ !mesh.IsValid() };
				mesh = std::move(fresh);
				component.SetMesh(mesh);
				ZEN_LOG(LogRenderSceneBinder, Info, u8"StaticMesh を{Action}しました: guid={Guid}",
					firstResolve ? u8"解決" : u8"差し替え(reload)", mesh.AssetId().ToString().GetData());
			}
			else if (!fresh)
			{
				unresolved = true; // 未登録/ロード失敗。手持ちがあれば旧世代のまま描き続ける(keep-old)
			}
		}

		const auto found{ _components.find(componentId) };

		if (!mesh && !mesh.AssetId().IsValid())
		{
			// 参照なし(guid 未設定/クリア): binding があれば外し、追跡しない。
			if (found != _components.end())
			{
				ReleaseComponent(componentId);
			}
			return false;
		}

		if (!mesh)
		{
			// 参照はあるが未解決(パス未登録/ロード失敗): 未解決マークで RegisterAssetPath 到着を待つ。
			if (found != _components.end())
			{
				_meshFeature.ReleaseMesh(found->second.mesh); // 解決済みだった参照が差し替えで未解決化した場合(無効は no-op)
			}
			ComponentBinding& binding{ _components[componentId] };
			binding.kind = ComponentBinding::Kind::StaticMesh;
			binding.mesh = MeshHandle{};
			binding.unresolvedRefs = true;
			binding.entityRaw = entityRaw;
			return true;
		}

		// 解決済み: CPU データ → GPU 実体をブリッジキャッシュで解決(同一アセットは 1 実体を共有)。
		const StaticMeshRenderResource* resourcePtr{ _bridge.ResolveMesh(*mesh) };
		if (resourcePtr == nullptr)
		{
			// CPU データ欠落/GPU 生成失敗: 未解決として扱う(後着の RegisterAssetPath で再試行)。
			if (found != _components.end())
			{
				_meshFeature.ReleaseMesh(found->second.mesh);
			}
			ComponentBinding& binding{ _components[componentId] };
			binding.kind = ComponentBinding::Kind::StaticMesh;
			binding.mesh = MeshHandle{};
			binding.unresolvedRefs = true;
			binding.entityRaw = entityRaw;
			return true;
		}
		const StaticMeshRenderResource& resource{ *resourcePtr };

		// slot 数を算出し、slot ごとの上書きマテリアルを解決して acquire / 更新。
		uint32_t slotCount{ 1 };
		for (const SubMesh& subMesh : resource.SubMeshes())
		{
			slotCount = (subMesh.materialSlot + 1 > slotCount) ? (subMesh.materialSlot + 1) : slotCount;
		}

		// per-slot: _overrideMaterials[slot] を attach 時に解決(書き戻し=キャッシュ)。無効 Guid/範囲外/未解決 slot は
		// 既定(MaterialSystem の fallback を使用時に読む=EngineLoop の登録順序に依存しない)。
		std::vector<MeshMaterialBinding> slotMaterials(slotCount, _bridge.FallbackMaterial());
		TArray<TResourcePtr<ResMaterial>>& overrides{ component.OverrideMaterials() };
		const uint32_t overrideCount{ static_cast<uint32_t>(overrides.Num()) };
		for (uint32_t slot{ 0 }; slot < slotCount && slot < overrideCount; ++slot)
		{
			TResourcePtr<ResMaterial> material{ overrides[slot] };
			if (!material && material.AssetId().IsValid())
			{
				material = _resources.LoadByGuid<ResMaterial>(material.AssetId());
				if (material)
				{
					overrides[slot] = material;
					// slotCount(メッシュの materialSlot 総数)を併記: override は該当 slot の submesh にだけ効く。
					ZEN_LOG(LogRenderSceneBinder, Info,
						u8"Material を解決しました: slot={Slot}/{SlotCount} guid={Guid}",
						slot, slotCount, material.AssetId().ToString().GetData());
				}
				else
				{
					unresolved = true; // RegisterAssetPath 到着時に再同期(それまでこの slot は既定)
					continue;
				}
			}
			if (material)
			{
				slotMaterials[slot] = _bridge.ResolveMaterial(material.AssetId(), *material);
			}
		}

		ComponentBinding& binding{ _components[componentId] }; // 既存 or 新規(新規は mesh=無効)
		binding.kind = ComponentBinding::Kind::StaticMesh;
		binding.unresolvedRefs = unresolved;
		binding.entityRaw = entityRaw;
		if (binding.mesh == MeshHandle{})
		{
			binding.mesh = _meshFeature.AcquireMesh(resource, std::move(slotMaterials), transform);
			// GPU ピッキング ID を採番して entity と対応づける(PickingPass の結果はこの ID で返る)。
			binding.pickingId = _nextPickingId++;
			_pickingEntities.emplace(binding.pickingId, entityRaw);
			_meshFeature.SetPickingId(binding.mesh, binding.pickingId);
		}
		else
		{
			// 参照差し替え・transform/マテリアル変更の全部を吸収する(per-entity 再導出なので常に上書きで十分)。
			_meshFeature.SetMesh(binding.mesh, resource, std::move(slotMaterials));
			_meshFeature.SetTransform(binding.mesh, transform);
		}
		return true;
	}

	void RenderSceneBinder::OnAssetPathRegistered(const Guid& guid)
	{
		// 再登録(エディタの保存→再 cook →パス再送)はホットリロード: 正本を detach(型不問)し、
		// 次の解決が新インスタンスをロードする(旧世代は残った参照が生かし、再バインドで自然死)。
		const ResourceManager::InvalidateResult invalidated{ _resources.Invalidate(guid) };
		if (invalidated.detached && invalidated.typeId == ResMaterial::kTypeId)
		{
			InvalidateMaterial(guid); // 結線(PSO/パラメータ)を引き直す
		}

		// 被参照アセット(テクスチャ等)の後着/再 cook: GPU 実体キャッシュを retire し、これを imports で
		// 参照しているロード済み Resource を detach して再解決させる(結線は SRV をパラメータブロックへ
		// 焼き込むため、被参照が後から/新しく届いても自動では直らない)。逆引きは header imports 由来の
		// 型不問(ResourceManager::DetachDependents)なので、型別の後始末はここでルーティングする。
		(void)_bridge.InvalidateTexture(guid);
		const std::vector<ResourceManager::DetachedDependent> detachedDependents{ _resources.DetachDependents(guid) };
		if (!detachedDependents.empty())
		{
			ZEN_LOG(LogRenderSceneBinder, Info,
				u8"被参照後着 {GuidLow}: 依存 Resource {Count} 件を再解決",
				guid.low, static_cast<uint64_t>(detachedDependents.size()));
		}
		bool dependentMeshDetached{ false };
		for (const ResourceManager::DetachedDependent& dependent : detachedDependents)
		{
			if (dependent.typeId == ResMaterial::kTypeId)
			{
				InvalidateMaterial(dependent.guid); // 結線(PSO/パラメータ)を引き直す
			}
			else if (dependent.typeId == ResStaticMesh::kTypeId)
			{
				dependentMeshDetached = true; // 下の再同期にまとめる
			}
		}

		// メッシュの reload: GPU 実体キャッシュを retire し、参照する StaticMesh を再同期
		// (SyncMesh の staleness 規則が新世代 CPU データ → 新 GPU 実体へ差し替える)。
		const bool meshRetired{ _bridge.InvalidateMesh(guid) };
		if (meshRetired || dependentMeshDetached || (invalidated.detached && invalidated.typeId == ResStaticMesh::kTypeId))
		{
			ResyncAllStaticMeshEntities();
		}

		// attach 時に解決できなかった参照はここで再試行する(wire 順は path→attach だが、
		// 別コンポーネントの後着 path や再接続の順序ずれに寛容にする)。
		RetryUnresolvedMeshes();
	}

	void RenderSceneBinder::InvalidateMaterial(const Guid& guid)
	{
		if (!_bridge.InvalidateMaterialBinding(guid))
		{
			return; // 未使用のマテリアル(結線なし)は何もしない
		}
		// 対象マテリアルを参照する結線をやり直す。対象追跡は持たないため StaticMesh を全再同期する
		// (エディタのマテリアル保存時のみの低頻度操作。件数はシーンのメッシュ数)。
		ResyncAllStaticMeshEntities();
	}

	void RenderSceneBinder::ResyncAllStaticMeshEntities()
	{
		// SyncEntity は binding 群を書き換えるので、先に対象 entity を集めてから同期し直す。
		std::vector<uint64_t> entityRaws{};
		for (const auto& [componentId, binding] : _components)
		{
			if (binding.kind == ComponentBinding::Kind::StaticMesh
				&& std::find(entityRaws.begin(), entityRaws.end(), binding.entityRaw) == entityRaws.end())
			{
				entityRaws.push_back(binding.entityRaw);
			}
		}
		for (const uint64_t raw : entityRaws)
		{
			const EntityId id{ raw };
			if (Entity* entity{ _world.GetEntity(id) })
			{
				SyncEntity(*entity, id);
			}
		}
	}

	void RenderSceneBinder::SyncLight(LightComponent& component,
		const Vector3f& translation, const Quaternion& rotation, uint64_t entityRaw)
	{
		const uint64_t componentId{ component.GetComponentID().value };
		const LinearColor color{ component.GetColor() };
		const bool castShadows{ component.GetCastShadows() };
		const auto found{ _components.find(componentId) };

		// 物理光量(Directional=lux / Point・Spot=cd)を FP16 の HDR バッファ/スカイ LUT が扱える内部レンジへ
		// 落とすプリ露出。UE の pre-exposure と同じ狙い(晴天日中 ~10万 lux → 内部 ~1.5)。最終的な明るさは
		// 自動露出(既定 ON)が決めるので、ここは「桁を FP16 に収める」ための固定係数にすぎない。太陽ディスク・
		// スカイ・直接光・パストレーサは全てこの GpuLight 値を読むため、ここ 1 箇所で全経路のスケールが整合する。
		constexpr float kLightPreExposure{ 1.5e-5f };
		const float intensity{ component.GetIntensity() * kLightPreExposure };

		// kind はクラス型(実型)なので、同一 ComponentID の間は変わらない(upsert は同型再利用)。
		if (component.GetLightKind() == LightKind::Point)
		{
			GpuPointLight record{};
			record.color[0] = color.GetR();
			record.color[1] = color.GetG();
			record.color[2] = color.GetB();
			record.intensity = intensity;
			std::memcpy(record.position, &translation, sizeof(record.position));
			record.radius = Cast<PointLightComponent>(&component)->GetAttenuationRadius();

			if (found == _components.end())
			{
				ComponentBinding& binding{ _components[componentId] };
				binding.kind = ComponentBinding::Kind::PointLight;
				binding.pointLight = _pointLights.AcquireLight(record, castShadows);
				binding.entityRaw = entityRaw;
			}
			else
			{
				_pointLights.UpdateLight(found->second.pointLight, record, castShadows);
			}
		}
		else if (component.GetLightKind() == LightKind::Spot)
		{
			const SpotLightComponent* spot{ Cast<SpotLightComponent>(&component) };
			GpuSpotLight record{};
			record.color[0] = color.GetR();
			record.color[1] = color.GetG();
			record.color[2] = color.GetB();
			record.intensity = intensity;
			std::memcpy(record.position, &translation, sizeof(record.position));
			record.radius = spot->GetAttenuationRadius();
			// 円錐の進行方向 = 回転 × forward(-Z)(Directional と同じ規約)。
			const Vector3f direction{ rotation.RotateVector(Vector3f{ 0.0f, 0.0f, -1.0f }) };
			std::memcpy(record.direction, &direction, sizeof(record.direction));
			constexpr float kDegToRad{ 3.14159265358979323846f / 180.0f };
			record.cosInner = std::cos(spot->GetInnerConeAngle() * kDegToRad);
			record.cosOuter = std::cos(spot->GetOuterConeAngle() * kDegToRad);

			if (found == _components.end())
			{
				ComponentBinding& binding{ _components[componentId] };
				binding.kind = ComponentBinding::Kind::SpotLight;
				binding.spotLight = _spotLights.AcquireLight(record, castShadows);
				binding.entityRaw = entityRaw;
			}
			else
			{
				_spotLights.UpdateLight(found->second.spotLight, record, castShadows);
			}
		}
		else
		{
			GpuDirectionalLight record{};
			record.color[0] = color.GetR();
			record.color[1] = color.GetG();
			record.color[2] = color.GetB();
			record.intensity = intensity;
			// 進行方向 = 回転 × forward(-Z)。シェーダは normalize(-direction) を Ldir に使う。
			const Vector3f direction{ rotation.RotateVector(Vector3f{ 0.0f, 0.0f, -1.0f }) };
			std::memcpy(record.direction, &direction, sizeof(record.direction));

			if (found == _components.end())
			{
				ComponentBinding& binding{ _components[componentId] };
				binding.kind = ComponentBinding::Kind::DirectionalLight;
				binding.directionalLight = _directionalLights.AcquireLight(record, castShadows);
				binding.entityRaw = entityRaw;
			}
			else
			{
				_directionalLights.UpdateLight(found->second.directionalLight, record, castShadows);
			}
		}
	}

	void RenderSceneBinder::SyncSkyAtmosphere(SkyAtmosphereComponent& component, const Quaternion& rotation, uint64_t entityRaw)
	{
		const uint64_t componentId{ component.GetComponentID().value };

		// 単一レコード: 複数の SkyAtmosphereComponent があれば最後に同期されたものが勝つ。
		SkyAtmosphereParams params{};
		params.bottomRadiusKm = component.GetBottomRadiusKm();
		params.topRadiusKm = component.GetTopRadiusKm();
		const Vector3f rayleigh{ component.GetRayleighScattering() };
		const Vector3f mieScattering{ component.GetMieScattering() };
		const Vector3f mieExtinction{ component.GetMieExtinction() };
		const Vector3f absorption{ component.GetAbsorptionExtinction() };
		std::memcpy(params.rayleighScattering, &rayleigh, sizeof(params.rayleighScattering));
		std::memcpy(params.mieScattering, &mieScattering, sizeof(params.mieScattering));
		std::memcpy(params.mieExtinction, &mieExtinction, sizeof(params.mieExtinction));
		std::memcpy(params.absorptionExtinction, &absorption, sizeof(params.absorptionExtinction));
		params.rayleighScaleHeightKm = component.GetRayleighScaleHeightKm();
		params.mieScaleHeightKm = component.GetMieScaleHeightKm();
		params.miePhaseG = component.GetMiePhaseG();

		const LinearColor groundAlbedo{ component.GetGroundAlbedo() };
		params.groundAlbedo[0] = groundAlbedo.GetR();
		params.groundAlbedo[1] = groundAlbedo.GetG();
		params.groundAlbedo[2] = groundAlbedo.GetB();

		// 太陽方向 = 「太陽へ向かう」方向。DirectionalLight と同じ規約(forward(-Z) = 光の進行方向)
		// なので、その逆 = 回転 × (0,0,+1)。
		const Vector3f sunDirection{ rotation.RotateVector(Vector3f{ 0.0f, 0.0f, 1.0f }) };
		std::memcpy(params.sunDirection, &sunDirection, sizeof(params.sunDirection));

		const LinearColor sunColor{ component.GetSunColor() };
		const float sunIntensity{ component.GetSunIntensity() };
		params.sunIlluminance[0] = sunColor.GetR() * sunIntensity;
		params.sunIlluminance[1] = sunColor.GetG() * sunIntensity;
		params.sunIlluminance[2] = sunColor.GetB() * sunIntensity;

		params.multipleScatteringFactor = component.GetMultipleScatteringFactor();
		params.kilometersPerWorldUnit = component.GetKilometersPerWorldUnit();
		params.rayMarchMinSpp = component.GetRayMarchMinSpp();
		params.rayMarchMaxSpp = component.GetRayMarchMaxSpp();
		params.fastSky = component.GetFastSky();
		params.fastAerialPerspective = component.GetFastAerialPerspective();
		params.renderSunDisk = component.GetRenderSunDisk();
		params.useDirectionalLightAsSun = component.GetUseDirectionalLightAsSun();

		_skyAtmosphere.SetParameters(params);

		ComponentBinding& binding{ _components[componentId] }; // 既存 or 新規(upsert)
		binding.kind = ComponentBinding::Kind::SkyAtmosphere;
		binding.entityRaw = entityRaw;
	}

	void RenderSceneBinder::SyncReflectionProbe(ReflectionProbeComponent& component, const Vector3f& translation, uint64_t entityRaw)
	{
		const uint64_t componentId{ component.GetComponentID().value };
		const auto found{ _components.find(componentId) };

		// 配置(新規 binding)or 位置変更でのみ再キャプチャ要求を積む(焼きは高コスト=毎 sync では焼かない)。
		// 単一プローブ MVP: 複数の ReflectionProbeComponent があれば最後に要求されたものが勝つ。
		const bool isNew{ found == _components.end() };
		const Vector3f previous{ isNew ? Vector3f{} : found->second.probePosition };
		const Vector3f delta{ translation - previous };
		const bool moved{ delta.LengthSquared() > 1e-6f };
		if (isNew || moved)
		{
			_reflectionProbe.RequestCapture(translation);
		}

		ComponentBinding& binding{ _components[componentId] }; // 既存 or 新規(upsert)
		binding.kind = ComponentBinding::Kind::ReflectionProbe;
		binding.probePosition = translation;
		binding.entityRaw = entityRaw;
	}

	void RenderSceneBinder::ReleaseComponent(uint64_t componentId)
	{
		const auto it{ _components.find(componentId) };
		if (it == _components.end())
		{
			return; // 未登録は no-op(冪等)
		}
		switch (it->second.kind)
		{
		case ComponentBinding::Kind::StaticMesh:
			_meshFeature.ReleaseMesh(it->second.mesh); // 無効ハンドル(未取得)は no-op(冪等)
			_pickingEntities.erase(it->second.pickingId); // ピッキング ID の対応も外す(0 は no-op)
			break;
		case ComponentBinding::Kind::PointLight:
			_pointLights.ReleaseLight(it->second.pointLight);
			break;
		case ComponentBinding::Kind::SpotLight:
			_spotLights.ReleaseLight(it->second.spotLight);
			break;
		case ComponentBinding::Kind::DirectionalLight:
			_directionalLights.ReleaseLight(it->second.directionalLight);
			break;
		case ComponentBinding::Kind::SkyAtmosphere:
			_skyAtmosphere.ClearParameters();
			break;
		case ComponentBinding::Kind::ReflectionProbe:
			_reflectionProbe.Clear();
			break;
		}
		_components.erase(it);
	}

	uint64_t RenderSceneBinder::ResolvePickingId(uint32_t pickingId) const
	{
		if (pickingId == 0)
		{
			return 0; // 0 = 何もない(ID ターゲットのクリア値)
		}
		const auto it{ _pickingEntities.find(pickingId) };
		return it != _pickingEntities.end() ? it->second : 0;
	}

	void RenderSceneBinder::SetSelectedEntities(Span<const uint64_t> entityRaws)
	{
		// 選択セットの差し替え(複数選択)。全解除 → 指定 entity のメッシュ binding へフラグを立てる。
		_meshFeature.ClearSelection();
		uint32_t flagged{ 0 };
		for (const uint64_t raw : entityRaws)
		{
			const auto entityIt{ _entities.find(raw) };
			if (entityIt == _entities.end())
			{
				continue; // 描画結線の無い entity(ライトのみ等)は選択表示なし
			}
			for (const uint64_t componentId : entityIt->second)
			{
				const auto it{ _components.find(componentId) };
				if (it != _components.end() && it->second.kind == ComponentBinding::Kind::StaticMesh)
				{
					_meshFeature.SetSelected(it->second.mesh, true);
					++flagged;
				}
			}
		}
		ZEN_LOG(LogRenderSceneBinder, Info, u8"[Selection] {In} 件中 {Flagged} 件のメッシュへ選択フラグ",
			entityRaws.size(), flagged);
	}
}
