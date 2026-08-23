#include <ZnRenderIntegration/RenderSceneBinder.h>
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Components/SkinnedMeshComponent.h>
#include <ZnEngine/Components/LightComponent.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnEngine/Components/SpotLightComponent.h>
#include <ZnEngine/Components/DirectionalLightComponent.h>
#include <ZnEngine/Components/SkyAtmosphereComponent.h>
#include <ZnEngine/Components/ReflectionProbeComponent.h>
#include <ZnEngine/Components/DecalComponent.h>
#include <ZnEngine/Debug/EditorIconRegistry.h> // 型 → アイコンの宣言的登録(可視化層と同居)
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResSkinnedMesh.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnMeshCook/SkinnedMesh.h> // SkinnedRenderMeshData(境界の読み)
#include <ZnRenderer/SkinnedMeshRenderResource.h>
#include <ZnEngine/Animation/SkinnedPoseSource.h>
#include <ZnEngine/Animation/WorldAnimationAttachment.h>
#include <ZnRenderer/LightUnits.h> // kLightPreExposure(物理光量 → FP16 内部レンジ)
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderer/TextureRenderResource.h> // デカール直参照テクスチャの SRV 解決
#include <ZnEngine/Assets/ResTexture.h>
#include <ZnCore/Console/Console.h> // r.SkinnedMesh.ForceLod
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Profiling/Profiler.h> // FlushChangedEntities の計装(ZEN_PROFILE_ZONE_NAMED)
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/MathUtility.h> // Math::DegreesToRadians(正典)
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
		, _skinningFeature{ scene.GetSkinningFeature() }
		, _pointLights{ scene.GetPointLightFeature() }
		, _spotLights{ scene.GetSpotLightFeature() }
		, _directionalLights{ scene.GetDirectionalLightFeature() }
		, _skyAtmosphere{ scene.GetSkyAtmosphereFeature() }
		, _reflectionProbe{ scene.GetReflectionProbeFeature() }
		, _decals{ scene.GetDecalFeature() }
		, _editorIcons{ scene.GetEditorIconFeature() }
		, _resources{ resources }
		, _bridge{ bridge }
	{
		_world.AddObserver(*this); // 直接操作(destroy/detach)の自動後始末(解除は dtor=RAII)
		// 非同期ロードの完了(ReadyWithHardDeps 昇格)で消費側を再解決する(fallback → 完成の遷移)。
		_resourceReadyToken = _resources.AddReadyListener(
			[this](const AssetId& id, uint32_t typeId) { OnResourceReady(id.value, typeId); });
	}

	RenderSceneBinder::~RenderSceneBinder()
	{
		_resources.RemoveReadyListener(_resourceReadyToken);
		_world.RemoveObserver(*this);
		Reset(); // features より先に破棄される前提(EngineLoop の Shutdown 順)で handle を返しておく
	}

	void RenderSceneBinder::OnResourceReady(const Guid& id, uint32_t typeId)
	{
		// Hard 閉包込みの Ready なので、ここで再解決すれば参照(material→texture 等)は必ずヒットする。
		// **通知は資産 1 個ごとに届く**ため、ここでの再同期は必ず「その guid を参照する entity」へ絞る
		// (全再同期は初期ロードで O(資産数×エンティティ数×子孫) のストーム=メインスレッドが固まる)。
		if (typeId == ResMaterial::kTypeId)
		{
			InvalidateMaterial(id);                 // reload なら結線を引き直す(初回は結線なし=no-op)
			ResyncUnresolvedReferencingMaterial(id); // 初回解決待ちの slot を、参照 entity 限定で完成させる
		}
		else if (typeId == ResStaticMesh::kTypeId || typeId == ResSkinnedMesh::kTypeId)
		{
			ResyncEntitiesReferencingMesh(id); // staleness 規則が新世代へ差し替える(参照 entity 限定)
		}
		else if (typeId == ResTexture::kTypeId)
		{
			// デカール直参照テクスチャの初回解決待ち**のみ**を再同期する。mesh 側は material の Ready が
			// 別途届く設計なのでここでは触らない(全 mesh 再同期はテクスチャ枚数ぶんのストームになる)。
			RetryUnresolvedDecals();
		}
	}

	void RenderSceneBinder::OnEntityDestroyed(EntityId id, Entity& /*entity*/)
	{
		RemoveEntity(id); // 未登録は no-op(SceneSync 経由の破棄でも二重解放にならない=冪等)
	}

	void RenderSceneBinder::OnEntityReady(EntityId id, Entity& entity)
	{
		// Engine 内で組み立てられた entity(Prefab の実体化など)を描画へ乗せる(同フレーム即時)。
		// コンポーネント追加のマーク経由でも flush で同期されるが、Ready は「全構築済み」の確定点なので
		// ここで直ちに同期する(二重になっても SyncEntity は冪等)。
		SyncEntity(entity, id);
	}

	void RenderSceneBinder::OnComponentRemoving(EntityId /*id*/, Entity& /*entity*/, EntityComponent& component)
	{
		// 対象 component の binding だけを解放する(非追跡 component は no-op)。_entities 索引に残る
		// ComponentID は冪等な ReleaseComponent と次の SyncEntity の diff が吸収する。
		ReleaseComponent(component.GetComponentID().value);
	}

	void RenderSceneBinder::FlushChangedEntities()
	{
		ZEN_PROFILE_ZONE_NAMED("FlushChangedEntities");
		// 引き取り(swap)→ tick 前進の順。前進を先にすると「引き取り後〜前進まで」のマークが
		// 旧 tick で dedup され取り零すため、必ずこの順で行う。以後のマーク(flush 中の解決書き戻し=
		// SetMesh 等や PostRender の書き込み)は新 tick で積まれ、次フレームの flush が拾う。
		_world.TakeChangedEntities(_changedFlushScratch);
		_world.AdvanceChangeTick();
		if (_changedFlushScratch.empty())
		{
			return;
		}
		// 重複除去(同一 entity の複数コンポーネントが別々にマークした場合など)。順序は SyncEntity が
		// 冪等かつ per-entity 再導出なので意味を持たない=raw でソートしてよい。
		std::sort(_changedFlushScratch.begin(), _changedFlushScratch.end(),
			[](const EntityId a, const EntityId b)
			{ return static_cast<uint64_t>(a) < static_cast<uint64_t>(b); });
		_changedFlushScratch.erase(
			std::unique(_changedFlushScratch.begin(), _changedFlushScratch.end()),
			_changedFlushScratch.end());
		for (const EntityId id : _changedFlushScratch)
		{
			// 破棄済み entity はスキップ(破棄の後始末は WorldObserver 経由で完了している)。
			if (Entity* entity{ _world.GetEntity(id) })
			{
				SyncEntity(*entity, id);
			}
		}
		_changedFlushScratch.clear();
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
			// アイコンは kind 非依存の側面データ(無効ハンドルは no-op)。
			_editorIcons.ReleaseIcon(binding.icon);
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
				_reflectionProbe.ReleaseProbe(binding.reflectionProbe);
				break;
			case ComponentBinding::Kind::Decal:
				_decals.ReleaseDecal(binding.decal);
				break;
			case ComponentBinding::Kind::EditorIcon:
				break; // アイコンのみ(上の共通解放で完了)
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
			if ((binding.kind == ComponentBinding::Kind::StaticMesh
					|| binding.kind == ComponentBinding::Kind::SkinnedMesh
					|| binding.kind == ComponentBinding::Kind::Decal) && binding.unresolvedRefs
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

	void RenderSceneBinder::RetryUnresolvedDecals()
	{
		// Decal binding のみ(texture Ready 通知の再同期対象。mesh をここで再同期してはならない —
		// ヘッダのコメント参照)。デカール数は少ない前提なので毎 Ready で回してよい。
		std::vector<uint64_t> entityRaws{};
		for (const auto& [componentId, binding] : _components)
		{
			if (binding.kind == ComponentBinding::Kind::Decal && binding.unresolvedRefs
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

	void RenderSceneBinder::ResyncEntitiesReferencingMesh(const Guid& id)
	{
		std::vector<uint64_t> entityRaws{};
		for (const auto& [componentId, binding] : _components)
		{
			if ((binding.kind != ComponentBinding::Kind::StaticMesh
					&& binding.kind != ComponentBinding::Kind::SkinnedMesh)
				|| std::find(entityRaws.begin(), entityRaws.end(), binding.entityRaw) != entityRaws.end())
			{
				continue;
			}
			Entity* entity{ _world.GetEntity(EntityId{ binding.entityRaw }) };
			if (entity == nullptr)
			{
				continue;
			}
			bool references{ false };
			entity->ForEachComponent([&](EntityComponent& component)
			{
				if (const StaticMeshComponent* staticMesh{ Cast<StaticMeshComponent>(&component) })
				{
					references |= staticMesh->Mesh().AssetId() == id;
				}
				else if (const SkinnedMeshComponent* skinnedMesh{ Cast<SkinnedMeshComponent>(&component) })
				{
					references |= skinnedMesh->Mesh().AssetId() == id;
				}
			});
			if (references)
			{
				entityRaws.push_back(binding.entityRaw);
			}
		}
		for (const uint64_t raw : entityRaws)
		{
			const EntityId entityId{ raw };
			if (Entity* entity{ _world.GetEntity(entityId) })
			{
				SyncEntity(*entity, entityId);
			}
		}
	}

	void RenderSceneBinder::ResyncUnresolvedReferencingMaterial(const Guid& id)
	{
		std::vector<uint64_t> entityRaws{};
		for (const auto& [componentId, binding] : _components)
		{
			if ((binding.kind != ComponentBinding::Kind::StaticMesh
					&& binding.kind != ComponentBinding::Kind::SkinnedMesh)
				|| !binding.unresolvedRefs
				|| std::find(entityRaws.begin(), entityRaws.end(), binding.entityRaw) != entityRaws.end())
			{
				continue;
			}
			Entity* entity{ _world.GetEntity(EntityId{ binding.entityRaw }) };
			if (entity == nullptr)
			{
				continue;
			}
			bool references{ false };
			entity->ForEachComponent([&](EntityComponent& component)
			{
				// override 列(StaticMesh/SkinnedMesh 共通の MeshComponent 基底)。
				if (const MeshComponent* meshComponent{ Cast<MeshComponent>(&component) })
				{
					const TArray<TResourcePtr<ResMaterial>>& overrides{ meshComponent->OverrideMaterials() };
					for (int32_t i{ 0 }; i < overrides.Num(); ++i)
					{
						references |= overrides[i].AssetId() == id;
					}
				}
				// メッシュ既定列(メッシュが解決済みのときだけ判定できる。メッシュ未解決の entity は
				// mesh の Ready 側=ResyncEntitiesReferencingMesh が拾う)。
				if (const StaticMeshComponent* staticMesh{ Cast<StaticMeshComponent>(&component) })
				{
					if (const ResStaticMesh* mesh{ staticMesh->Mesh().Get() })
					{
						for (const AssetId& defaultId : mesh->DefaultMaterials())
						{
							references |= defaultId.value == id;
						}
					}
				}
				else if (const SkinnedMeshComponent* skinnedMesh{ Cast<SkinnedMeshComponent>(&component) })
				{
					if (const ResSkinnedMesh* mesh{ skinnedMesh->Mesh().Get() })
					{
						for (const AssetId& defaultId : mesh->DefaultMaterials())
						{
							references |= defaultId.value == id;
						}
					}
				}
			});
			if (references)
			{
				entityRaws.push_back(binding.entityRaw);
			}
		}
		for (const uint64_t raw : entityRaws)
		{
			const EntityId entityId{ raw };
			if (Entity* entity{ _world.GetEntity(entityId) })
			{
				SyncEntity(*entity, entityId);
			}
		}
	}

	bool RenderSceneBinder::SyncComponent(EntityComponent& component,
		const Matrix44f& transform, const Vector3f& translation, const Quaternion& rotation, uint64_t entityRaw)
	{
		bool tracked{ false };
		if (StaticMeshComponent* meshComponent{ Cast<StaticMeshComponent>(&component) })
		{
			tracked = SyncMesh(*meshComponent, transform, entityRaw);
		}
		else if (SkinnedMeshComponent* skinnedComponent{ Cast<SkinnedMeshComponent>(&component) })
		{
			tracked = SyncSkinnedMesh(*skinnedComponent, transform, entityRaw);
		}
		else if (LightComponent* light{ Cast<LightComponent>(&component) })
		{
			SyncLight(*light, translation, rotation, entityRaw);
			tracked = true;
		}
		else if (SkyAtmosphereComponent* skyAtmosphere{ Cast<SkyAtmosphereComponent>(&component) })
		{
			SyncSkyAtmosphere(*skyAtmosphere, rotation, entityRaw);
			tracked = true;
		}
		else if (ReflectionProbeComponent* reflectionProbe{ Cast<ReflectionProbeComponent>(&component) })
		{
			SyncReflectionProbe(*reflectionProbe, translation, rotation, entityRaw);
			tracked = true;
		}
		else if (DecalComponent* decal{ Cast<DecalComponent>(&component) })
		{
			SyncDecal(*decal, translation, rotation, entityRaw);
			tracked = true;
		}

		// エディタ開発アイコン(型 → グリフの宣言的登録)。上の型別結線とは独立の側面データで、
		// 登録の無い型はここで終わり(TransformComponent 等は従来どおり非追跡)。
		if (const EditorIconRegistration* icon{ EditorIconRegistry::Get().Find(component.GetTypeInfo()) })
		{
			SyncEditorIcon(component, *icon, translation, entityRaw, tracked);
			return true;
		}
		return tracked;
	}

	void RenderSceneBinder::SyncEditorIcon(EntityComponent& component, const EditorIconRegistration& registration,
		const Vector3f& translation, const uint64_t entityRaw, const bool trackedByKind)
	{
		const uint64_t componentId{ component.GetComponentID().value };
		ComponentBinding& binding{ _components[componentId] }; // 既存(型別結線が作成済み)or 新規
		if (!trackedByKind)
		{
			binding.kind = ComponentBinding::Kind::EditorIcon; // アイコンだけの component(カメラ等)
		}
		binding.entityRaw = entityRaw;

		const EditorIconDesc desc{ translation, registration.icon, registration.tint };
		if (binding.icon == EditorIconHandle{})
		{
			binding.icon = _editorIcons.AcquireIcon(desc);
			// アイコンにも GPU ピッキング ID を採番して entity と対応づける(クリック = entity 選択。
			// メッシュの pickingId とは別採番 = ID の解決先はどちらも同じ entity)。
			binding.iconPickingId = _nextPickingId++;
			_pickingEntities.emplace(binding.iconPickingId, entityRaw);
			_editorIcons.SetPickingId(binding.icon, binding.iconPickingId);
		}
		else
		{
			_editorIcons.UpdateIcon(binding.icon, desc); // transform 変更等の全部を上書きで吸収
		}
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
			// SelfOnly: ジオメトリは先行表示する(マテリアル閉包の合流は slot 側が fallback で吸収)。
			TResourcePtr<ResStaticMesh> fresh{
				_resources.TryGet<ResStaticMesh>(AssetId{ mesh.AssetId() }, LoadPolicy::SelfOnly) };
			if (fresh && fresh.Get() != mesh.Get())
			{
				const bool firstResolve{ !mesh.IsValid() };
				mesh = std::move(fresh);
				component.SetMesh(mesh);
				ZEN_LOG(LogRenderSceneBinder, Info,
					u8"StaticMesh を{Action}しました: guid={Guid} defaults={DefaultCount}",
					firstResolve ? u8"解決" : u8"差し替え(reload)", mesh.AssetId().ToString().GetData(),
					static_cast<uint32_t>(mesh->DefaultMaterials().size()));
			}
			else if (!fresh)
			{
				// 未ロード: ロード要求はしない(ルート要求は参照代入の境界=applier/spawn 側。閉包は
				// ImportMap の fan-out)。Ready 通知の再同期で解決し、手持ちがあれば keep-old で描き続ける。
				unresolved = true;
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

		// per-slot 解決順: コンポーネント上書き(_overrideMaterials[slot])→ メッシュ自身の既定
		// (ResStaticMesh::DefaultMaterials=ヘッダ MaterialSlots 由来)→ MaterialSystem の fallback。
		std::vector<MeshMaterialBinding> slotMaterials(slotCount, _bridge.FallbackMaterial());
		TArray<TResourcePtr<ResMaterial>>& overrides{ component.OverrideMaterials() };
		const uint32_t overrideCount{ static_cast<uint32_t>(overrides.Num()) };
		const std::vector<AssetId>& defaults{ mesh->DefaultMaterials() };
		for (uint32_t slot{ 0 }; slot < slotCount; ++slot)
		{
			if (slot < overrideCount && overrides[slot].AssetId().IsValid())
			{
				// TryGet は Hard 閉包(参照テクスチャ)込み Ready のみ返す。未達(reload 中の旧 pin 含む)は
				// この slot を fallback のままにし、ReadyWithHardDeps 昇格通知(OnResourceReady)で完成させる
				// (部分状態で結線するとテクスチャ未解決 SRV が結線キャッシュへ焼き込まれるため)。
				const AssetId overrideId{ overrides[slot].AssetId() };
				TResourcePtr<ResMaterial> fresh{ _resources.TryGet<ResMaterial>(overrideId) };
				if (!fresh)
				{
					unresolved = true; // ロード要求はルート側の責務(Ready 通知の再同期で完成)
					continue;
				}
				// mesh と同じ staleness 規則: 常に正本を引き、差し替わっていれば書き戻す(reload 追従)。
				if (fresh.Get() != overrides[slot].Get())
				{
					const bool firstResolve{ !overrides[slot].IsValid() };
					overrides[slot] = fresh;
					// slotCount(メッシュの materialSlot 総数)を併記: override は該当 slot の submesh にだけ効く。
					ZEN_LOG(LogRenderSceneBinder, Info,
						u8"Material を{Action}しました: slot={Slot}/{SlotCount} guid={Guid}",
						firstResolve ? u8"解決" : u8"差し替え(reload)",
						slot, slotCount, fresh.AssetId().ToString().GetData());
				}
				slotMaterials[slot] = _bridge.ResolveMaterial(*fresh);
				continue;
			}

			// 上書きなし: メッシュ既定。参照先のロードはヘッダ Hard import の fan-out が行う
			// (未着の間この slot は fallback。Ready 通知の再同期で完成する)。
			if (slot < defaults.size() && defaults[slot].IsValid())
			{
				// TryGet は Hard 閉包込み Ready のみ返す(override 側と同じ理由で部分状態は結線しない)。
				TResourcePtr<ResMaterial> material{ _resources.TryGet<ResMaterial>(defaults[slot]) };
				if (material)
				{
					// Debug: この分岐は毎 Sync(transform 移動含む)で通る=Info だとロード時に
					// O(メッシュ数×slot) 行のログ洪水になる(未 Ready 側のログと同格でよい)。
					ZEN_LOG(LogRenderSceneBinder, Debug,
						u8"Material を解決しました(メッシュ既定): slot={Slot}/{SlotCount} guid={Guid}",
						slot, slotCount, defaults[slot].value.ToString().GetData());
					slotMaterials[slot] = _bridge.ResolveMaterial(*material);
				}
				else
				{
					// メッシュ既定 material はメッシュ product の Hard import=ロードは fan-out 済み。
					// ここで要求を重ねない(ImportMap 欠落の cook バグを隠さない)。
					ZEN_LOG(LogRenderSceneBinder, Debug,
						u8"メッシュ既定 Material 未 Ready: slot={Slot} guid={Guid}",
						slot, defaults[slot].value.ToString().GetData());
					unresolved = true;
				}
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

	bool RenderSceneBinder::SyncSkinnedMesh(SkinnedMeshComponent& component, const Matrix44f& transform, uint64_t entityRaw)
	{
		const uint64_t componentId{ component.GetComponentID().value };
		bool unresolved{ false };

		// SyncMesh と同じ staleness 規則(常に正本を引く/keep-old/未ロードは Ready 通知で再同期)。
		TResourcePtr<ResSkinnedMesh> mesh{ component.Mesh() };
		if (mesh.AssetId().IsValid())
		{
			// SelfOnly: ジオメトリは先行表示する(SyncMesh と同じ理由)。
			TResourcePtr<ResSkinnedMesh> fresh{
				_resources.TryGet<ResSkinnedMesh>(AssetId{ mesh.AssetId() }, LoadPolicy::SelfOnly) };
			if (fresh && fresh.Get() != mesh.Get())
			{
				const bool firstResolve{ !mesh.IsValid() };
				mesh = std::move(fresh);
				component.SetMesh(mesh);
				ZEN_LOG(LogRenderSceneBinder, Info, u8"SkinnedMesh を{Action}しました: guid={Guid}",
					firstResolve ? u8"解決" : u8"差し替え(reload)", mesh.AssetId().ToString().GetData());
			}
			else if (!fresh)
			{
				unresolved = true; // ロード要求はルート側の責務(SyncMesh と同じ)
			}
		}

		const auto found{ _components.find(componentId) };
		if (!mesh && !mesh.AssetId().IsValid())
		{
			if (found != _components.end())
			{
				ReleaseComponent(componentId);
			}
			return false;
		}

		const SkinnedMeshRenderResource* resourcePtr{ mesh ? _bridge.ResolveSkinnedMesh(*mesh) : nullptr };
		if (resourcePtr == nullptr)
		{
			// 未解決(参照はあるがロード/GPU 化未完)。取得済みの handle は外して再試行を待つ。
			if (found != _components.end())
			{
				_meshFeature.ReleaseMesh(found->second.mesh);
				_skinningFeature.Release(found->second.skinning);
			}
			ComponentBinding& binding{ _components[componentId] };
			binding.kind = ComponentBinding::Kind::SkinnedMesh;
			binding.mesh = MeshHandle{};
			binding.skinning = SkinningHandle{};
			binding.unresolvedRefs = true;
			binding.entityRaw = entityRaw;
			return true;
		}
		const SkinnedMeshRenderResource& resource{ *resourcePtr };

		// slot 別マテリアル(SyncMesh と同じ規則: override → メッシュ既定 → fallback)。
		// slot 数は**全 LOD の submesh**を跨いだ最大(LOD 切替でも同じ結線を使い回す)。
		uint32_t slotCount{ 1 };
		for (uint32_t lod = 0; lod < resource.LodCount(); ++lod)
		{
			for (const SubMesh& subMesh : resource.LodBase(lod).SubMeshes())
			{
				slotCount = (subMesh.materialSlot + 1 > slotCount) ? (subMesh.materialSlot + 1) : slotCount;
			}
		}
		std::vector<MeshMaterialBinding> slotMaterials(slotCount, _bridge.FallbackMaterial());
		TArray<TResourcePtr<ResMaterial>>& overrides{ component.OverrideMaterials() };
		const uint32_t overrideCount{ static_cast<uint32_t>(overrides.Num()) };
		const std::vector<AssetId>& defaults{ mesh->DefaultMaterials() };
		for (uint32_t slot{ 0 }; slot < slotCount; ++slot)
		{
			if (slot < overrideCount && overrides[slot].AssetId().IsValid())
			{
				// SyncMesh と同じ規則(TryGet=Hard 閉包込み Ready のみ。未達は fallback+Ready 通知で完成)。
				const AssetId overrideId{ overrides[slot].AssetId() };
				TResourcePtr<ResMaterial> fresh{ _resources.TryGet<ResMaterial>(overrideId) };
				if (!fresh)
				{
					unresolved = true; // ロード要求はルート側の責務
					continue;
				}
				if (fresh.Get() != overrides[slot].Get())
				{
					overrides[slot] = fresh;
				}
				slotMaterials[slot] = _bridge.ResolveMaterial(*fresh);
				continue;
			}

			// 上書きなし: メッシュ既定(product の defaultMaterials=永続 Materials 順)。
			if (slot < defaults.size() && defaults[slot].IsValid())
			{
				TResourcePtr<ResMaterial> material{ _resources.TryGet<ResMaterial>(defaults[slot]) };
				if (material)
				{
					slotMaterials[slot] = _bridge.ResolveMaterial(*material);
				}
				else
				{
					unresolved = true; // メッシュ product の Hard import=fan-out がロード中
				}
			}
		}

		ComponentBinding& binding{ _components[componentId] };
		binding.kind = ComponentBinding::Kind::SkinnedMesh;
		binding.unresolvedRefs = unresolved;
		binding.entityRaw = entityRaw;
		// LOD 切替(UpdateSkinnedFrames)の SetMesh 用に slot 結線を保持し、Sync 直後は LOD0 に戻す
		// (選択は次の UpdateSkinnedFrames が視点からやり直す)。
		binding.skinnedSlotMaterials = slotMaterials;
		binding.skinnedLod = 0;
		if (binding.mesh == MeshHandle{})
		{
			// MeshFeature には base(頂点/メッシュレット)を登録し、スキン済み SRV は毎フレーム
			// UpdateSkinnedFrames が差し込む(vertexBufferSrv 差し替えの一点接続)。
			binding.mesh = _meshFeature.AcquireMesh(resource.Base(), std::move(slotMaterials), transform);
			binding.skinning = _skinningFeature.Acquire(&resource);
			binding.pickingId = _nextPickingId++;
			_pickingEntities.emplace(binding.pickingId, entityRaw);
			_meshFeature.SetPickingId(binding.mesh, binding.pickingId);
		}
		else
		{
			_meshFeature.SetMesh(binding.mesh, resource.Base(), std::move(slotMaterials));
			_meshFeature.SetTransform(binding.mesh, transform);
			// メッシュ差し替え(Skinned→Skinned・hot-reload の新世代)は SkinningFeature の source ごと
			// 作り直す — weight/inverseBind/頂点容量は source 所有で、SetLod だけでは旧メッシュの
			// スキン定義で新ジオメトリを変形してしまう。Acquire は palette=identity で初期化される。
			const SkinnedInstance* instance{ _skinningFeature.GetInstance(binding.skinning) };
			if (instance == nullptr || instance->source != &resource)
			{
				_skinningFeature.Release(binding.skinning);
				binding.skinning = _skinningFeature.Acquire(&resource);
				binding.skinnedPaletteDriven = false; // 新インスタンス=identity から
			}
			else
			{
				_skinningFeature.SetLod(binding.skinning, 0); // 表示(LOD0)とスキニングの整合
			}
		}
		return true;
	}

	namespace
	{
		// 離散 LOD の強制(-1 = 画面被覆率で自動。0.. = 固定。SkinnedMeshLod.md)。
		static CVarInt GCVarSkinnedForceLod(u8"r.SkinnedMesh.ForceLod", -1,
			u8"スキンメッシュ離散LOD強制: -1=自動(画面被覆率) 0..=固定");
	}

	void RenderSceneBinder::UpdateSkinnedFrames(const uint64_t frameIndex,
		const ISkinnedPoseSource* animation, const SkinnedLodView& lodView)
	{
		_skinningFeature.BeginFrame(frameIndex);
		std::vector<SkinningPaletteRecord> palette{};
		for (auto& [componentId, binding] : _components)
		{
			if (binding.kind != ComponentBinding::Kind::SkinnedMesh
				|| binding.skinning == SkinningHandle{} || binding.mesh == MeshHandle{})
			{
				continue;
			}
			const SkinnedInstance* instance{ _skinningFeature.GetInstance(binding.skinning) };
			if (instance == nullptr || instance->source == nullptr)
			{
				continue;
			}
			const SkinnedMeshRenderResource& source{ *instance->source };

			// 境界: swept(前∪現ポーズ)を優先。ポーズ未評価は cook の量子化 AABB(常に保守的)。
			// LOD 選択にも使うため palette より先に確定する。joint 集合は LOD0(全 LOD で安定)。
			Vector3f cookCenter{};
			float cookRadius{ 0.0f };
			{
				const Vector3f boundsMin{ source.QuantBoundsMin() };
				const Vector3f boundsMax{ source.QuantBoundsMax() };
				cookCenter = (boundsMin + boundsMax) * 0.5f;
				cookRadius = ((boundsMax - boundsMin) * 0.5f).Length();
			}
			Vector3f center{ cookCenter };
			float radius{ cookRadius };
			const bool haveSwept{ animation != nullptr && animation->BuildSweptBounds(
				binding.entityRaw, source.SkinJointPathHashes(), source.JointBounds(), center, radius) };
			if (!haveSwept)
			{
				center = cookCenter;
				radius = cookRadius;
			}

			// 離散 LOD の選択(SkinnedMeshLod.md): 画面被覆率 = 半径 / (距離 × tan(fovY/2))。
			// しきい値は降順(0.5, 0.25, ...)なので、被覆率を下回った最後の段を採る。
			const uint32_t lodCount{ source.LodCount() };
			uint32_t desiredLod{ 0 };
			if (lodCount > 1)
			{
				if (const int32_t force{ GCVarSkinnedForceLod.Get() }; force >= 0)
				{
					desiredLod = (std::min)(static_cast<uint32_t>(force), lodCount - 1);
				}
				else if (lodView.forceLod >= 0)
				{
					// 視点別の強制(プレビュー窓の preview.lod 等)。グローバルデバッグ CVar の次点。
					desiredLod = (std::min)(static_cast<uint32_t>(lodView.forceLod), lodCount - 1);
				}
				else if (lodView.valid)
				{
					const Vector3f toCenter{ center - lodView.position };
					const float distance{ (std::max)(toCenter.Length(), 1.0e-3f) };
					const float coverage{ radius / (distance * (std::max)(lodView.tanHalfFovY, 1.0e-3f)) };
					for (uint32_t lod = 1; lod < lodCount; ++lod)
					{
						if (coverage < source.LodScreenSize(lod))
						{
							desiredLod = lod;
						}
					}
				}
			}
			if (desiredLod != binding.skinnedLod)
			{
				binding.skinnedLod = desiredLod;
				// 表示ジオメトリ(頂点/インデックス/メッシュレット/submesh)とスキニングを同時に切替。
				_meshFeature.SetMesh(binding.mesh, source.LodBase(desiredLod),
					std::vector<MeshMaterialBinding>{ binding.skinnedSlotMaterials });
				_skinningFeature.SetLod(binding.skinning, desiredLod);
			}
			const uint32_t activeLod{ binding.skinnedLod };

			// palette: アニメ評価済みならポーズから(生 float API)。
			// joint 集合は**現 LOD の palette**(影響 joint が LOD で異なる)。
			// 供給が**止まった**とき(コンポーネント除去/プレビューのコントローラ切替)は identity へ
			// 明示的に戻す — SetPalette は永続なので、戻さないと最後のアニメポーズで固まったままになる。
			{
				const Span<const uint64_t> paletteHashes{ source.LodSkinJointPathHashes(activeLod) };
				palette.resize(paletteHashes.size());
				static_assert(sizeof(SkinningPaletteRecord) == 12 * sizeof(float));
				const bool driven{ animation != nullptr && animation->BuildPalette(binding.entityRaw,
					paletteHashes, source.LodInverseBind(activeLod), reinterpret_cast<float*>(palette.data())) };
				if (driven)
				{
					_skinningFeature.SetPalette(binding.skinning,
						Span<const SkinningPaletteRecord>{ palette.data(), palette.size() });
					binding.skinnedPaletteDriven = true;
				}
				else if (binding.skinnedPaletteDriven)
				{
					for (SkinningPaletteRecord& record : palette)
					{
						for (int i = 0; i < 12; ++i) { record.rows[i] = 0.0f; }
						record.rows[0] = record.rows[5] = record.rows[10] = 1.0f;
					}
					_skinningFeature.SetPalette(binding.skinning,
						Span<const SkinningPaletteRecord>{ palette.data(), palette.size() });
					binding.skinnedPaletteDriven = false;
				}

				// dst 量子化窓をポーズ境界へ追従(cook AABB は自 FBX のクリップしか sweep していない —
				// 別 FBX のクリップ/root 移動で外へ出ると clamp=メッシュが境界面に張り付いて潰れる)。
				// ただし **palette が駆動されているときだけ**: BuildSweptBounds(LOD0 の joint 集合)が境界を返しても
				// BuildPalette(現 LOD の joint 集合)が拒否 = identity(bind pose 頂点)なら、ポーズ窓は
				// bind 位置を包まないので cook AABB(bind+自クリップ sweep 済み)へ戻す。
				const bool poseWindow{ haveSwept && driven };
				_skinningFeature.SetFrameBounds(binding.skinning,
					poseWindow ? center : cookCenter, poseWindow ? radius : cookRadius);
			}

			const SkinningFeature::FrameState state{ _skinningFeature.GetFrameState(binding.skinning) };
			_meshFeature.SetSkinnedFrameState(binding.mesh, state.curSrv, state.prevSrv, center, radius);
		}
	}

	void RenderSceneBinder::OnAssetPathRegistered(const Guid& guid)
	{
		// 再登録(エディタの保存→再 cook →パス再送)はホットリロード: `Reload` 1 トランザクション
		// (対象+それを import する全ロード済み Resource を detach し、新世代の再ロードをキューへ積む)。
		// 旧世代は残った参照が生かし、Ready 通知(OnResourceReady)の再バインドで自然死する。
		const std::vector<ResourceManager::ReloadedEntry> reloaded{ _resources.Reload(AssetId{ guid }) };
		if (!reloaded.empty())
		{
			ZEN_LOG(LogRenderSceneBinder, Info,
				u8"Reload {GuidLow}: {Count} 件 detach(新世代を非同期ロード中)",
				guid.low, static_cast<uint64_t>(reloaded.size()));
		}

		// GPU 実体キャッシュの retire と、detach された型別の即時後始末(新結線は Ready 通知で完成する)。
		// テクスチャは全世代 retire(新世代は Guid+世代キーで次の Resolve が再常駐する。VRAM 即時回収)。
		_bridge.InvalidateTexture(guid);
		bool meshDetached{ _bridge.InvalidateMesh(guid) };
		meshDetached = _bridge.InvalidateSkinnedMesh(guid) || meshDetached;
		for (const ResourceManager::ReloadedEntry& entry : reloaded)
		{
			if (entry.typeId == ResMaterial::kTypeId)
			{
				InvalidateMaterial(entry.id.value); // 結線(PSO/パラメータ)を引き直す
			}
			else if (entry.typeId == ResStaticMesh::kTypeId || entry.typeId == ResSkinnedMesh::kTypeId)
			{
				meshDetached = true; // 下の再同期にまとめる
			}
		}
		if (meshDetached)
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
			if ((binding.kind == ComponentBinding::Kind::StaticMesh
					|| binding.kind == ComponentBinding::Kind::SkinnedMesh)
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
		// スカイ・直接光・パストレーサは全てこの GpuLight 値を読むため、係数は LightUnits.h の 1 箇所で
		// 全経路(自動露出の物理 EV100 換算を含む)と整合する。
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
			record.cosInner = std::cos(Math::DegreesToRadians(spot->GetInnerConeAngle()));
			record.cosOuter = std::cos(Math::DegreesToRadians(spot->GetOuterConeAngle()));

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
		// SunIntensity は物理値(lux)。useDirectionalLightAsSun 経路が渡す GpuLight 値
		// (SyncLight でプリ露出済み)と同じ空間に揃える=ここでもプリ露出を掛ける。
		const float sunIntensity{ component.GetSunIntensity() * kLightPreExposure };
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

	void RenderSceneBinder::SyncReflectionProbe(ReflectionProbeComponent& component,
		const Vector3f& translation, const Quaternion& rotation, uint64_t entityRaw)
	{
		const uint64_t componentId{ component.GetComponentID().value };
		const auto found{ _components.find(componentId) };

		// component + transform → feature の純データ記述(shape は生値。Renderer は Engine の enum を知らない)。
		ReflectionProbeDesc desc{};
		desc.position = translation;
		desc.rotation = rotation;
		desc.shape = static_cast<uint8_t>(component.GetShape());
		desc.influenceRadius = component.GetInfluenceRadius();
		desc.boxHalfExtents = component.GetBoxExtents();
		desc.transitionDistance = component.GetTransitionDistance();
		desc.brightness = component.GetBrightness();
		desc.captureOffset = component.GetCaptureOffset();

		// 再キャプチャは**位置が変わったときだけ**(焼きは高コスト)。形状/範囲/回転の変更は映り込みの
		// 中身を変えないので Update(影響ブレンド)だけでよい。
		const bool isNew{ found == _components.end() };
		if (isNew)
		{
			ComponentBinding& binding{ _components[componentId] };
			binding.kind = ComponentBinding::Kind::ReflectionProbe;
			binding.reflectionProbe = _reflectionProbe.AcquireProbe(desc); // 上限超過は無効ハンドル(以後 no-op)
			binding.probePosition = translation;
			binding.entityRaw = entityRaw;
			return;
		}

		ComponentBinding& binding{ found->second };
		const Vector3f delta{ translation - binding.probePosition };
		const bool moved{ delta.LengthSquared() > 1e-6f };
		_reflectionProbe.UpdateProbe(binding.reflectionProbe, desc, /*requestCapture*/ moved);
		binding.probePosition = translation;
		binding.entityRaw = entityRaw;
	}

	void RenderSceneBinder::SyncDecal(DecalComponent& component,
		const Vector3f& translation, const Quaternion& rotation, uint64_t entityRaw)
	{
		const uint64_t componentId{ component.GetComponentID().value };
		bool unresolved{ false };

		// テクスチャ直参照 → bindless SRV。staleness 規則は SyncMesh と同じ(正本を引いて component へ
		// 書き戻し=reload 追従、未ロードは unresolved マーク=Ready 通知で再同期)。
		// 未解決チャンネルは InvalidBindlessIndex のまま=シェーダがそのチャンネルを書かない。
		const auto resolveTexture = [&](TResourcePtr<ResTexture> texture, auto&& writeBack) -> uint32_t
		{
			if (!texture.AssetId().IsValid())
			{
				return rhi::InvalidBindlessIndex; // 参照なし(チャンネル未使用)
			}
			TResourcePtr<ResTexture> fresh{ _resources.TryGet<ResTexture>(AssetId{ texture.AssetId() }) };
			if (fresh && fresh.Get() != texture.Get())
			{
				texture = std::move(fresh);
				writeBack(texture);
			}
			else if (!fresh && !texture)
			{
				unresolved = true; // ロード要求はルート側の責務(Ready 通知の再同期で完成)
				return rhi::InvalidBindlessIndex;
			}
			const uint32_t srv{ texture ? _bridge.ResolveTexture(*texture) : rhi::InvalidBindlessIndex };
			if (srv == rhi::InvalidBindlessIndex)
			{
				unresolved = true; // CPU ピクセル未着/GPU 化失敗 → Ready 通知/再登録で再試行
			}
			return srv;
		};

		DecalDesc desc{};
		desc.position = translation;
		desc.rotation = rotation;
		desc.halfExtents = component.GetExtents();
		desc.opacity = component.GetOpacity();
		desc.edgeFade = component.GetEdgeFade();
		desc.angleFadeStartDeg = component.GetAngleFadeStart();
		desc.angleFadeEndDeg = component.GetAngleFadeEnd();
		const LinearColor& tint{ component.GetTint() };
		desc.tint[0] = tint.GetR();
		desc.tint[1] = tint.GetG();
		desc.tint[2] = tint.GetB();
		desc.tint[3] = tint.GetA();
		desc.sortOrder = component.GetSortOrder();
		desc.albedoSrv = resolveTexture(component.GetAlbedo(),
			[&](const TResourcePtr<ResTexture>& texture) { component.SetAlbedo(texture); });
		desc.normalSrv = resolveTexture(component.GetNormal(),
			[&](const TResourcePtr<ResTexture>& texture) { component.SetNormal(texture); });
		desc.ormSrv = resolveTexture(component.GetOrm(),
			[&](const TResourcePtr<ResTexture>& texture) { component.SetOrm(texture); });

		const auto found{ _components.find(componentId) };
		if (found == _components.end())
		{
			ComponentBinding& binding{ _components[componentId] };
			binding.kind = ComponentBinding::Kind::Decal;
			binding.decal = _decals.AcquireDecal(desc);
			binding.unresolvedRefs = unresolved;
			binding.entityRaw = entityRaw;
			return;
		}
		ComponentBinding& binding{ found->second };
		_decals.UpdateDecal(binding.decal, desc);
		binding.unresolvedRefs = unresolved;
		binding.entityRaw = entityRaw;
	}

	void RenderSceneBinder::ReleaseComponent(uint64_t componentId)
	{
		const auto it{ _components.find(componentId) };
		if (it == _components.end())
		{
			return; // 未登録は no-op(冪等)
		}
		// エディタ開発アイコンは kind 非依存の側面データ(全 kind が持ち得る)なので先に外す。
		if (it->second.icon != EditorIconHandle{})
		{
			_editorIcons.ReleaseIcon(it->second.icon);
			_pickingEntities.erase(it->second.iconPickingId);
		}
		switch (it->second.kind)
		{
		case ComponentBinding::Kind::StaticMesh:
			_meshFeature.ReleaseMesh(it->second.mesh); // 無効ハンドル(未取得)は no-op(冪等)
			_pickingEntities.erase(it->second.pickingId); // ピッキング ID の対応も外す(0 は no-op)
			break;
		case ComponentBinding::Kind::SkinnedMesh:
			_meshFeature.ReleaseMesh(it->second.mesh);
			_skinningFeature.Release(it->second.skinning);
			_pickingEntities.erase(it->second.pickingId);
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
			_reflectionProbe.ReleaseProbe(it->second.reflectionProbe);
			break;
		case ComponentBinding::Kind::Decal:
			_decals.ReleaseDecal(it->second.decal);
			break;
		case ComponentBinding::Kind::EditorIcon:
			break; // アイコンのみ(上の共通解放で完了)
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
		// 選択セットの差し替え(複数選択)。全解除 → 指定 entity のメッシュ/アイコン binding へフラグを立てる。
		// (コンポーネントギズモの選択強調は WorldDebugVisualizer(Engine)側 = ここでは扱わない)
		_meshFeature.ClearSelection();
		_editorIcons.ClearSelection();
		uint32_t flagged{ 0 };
		for (const uint64_t raw : entityRaws)
		{
			const auto entityIt{ _entities.find(raw) };
			if (entityIt == _entities.end())
			{
				continue; // 描画結線の無い entity は選択表示なし
			}
			for (const uint64_t componentId : entityIt->second)
			{
				const auto it{ _components.find(componentId) };
				if (it == _components.end())
				{
					continue;
				}
				if (it->second.kind == ComponentBinding::Kind::StaticMesh)
				{
					_meshFeature.SetSelected(it->second.mesh, true);
					++flagged;
				}
				if (it->second.icon != EditorIconHandle{})
				{
					_editorIcons.SetSelected(it->second.icon, true); // アイコンも選択アウトライン対象
					++flagged;
				}
			}
		}
		ZEN_LOG(LogRenderSceneBinder, Info, u8"[Selection] {In} 件中 {Flagged} 件のメッシュへ選択フラグ",
			entityRaws.size(), flagged);
	}
}
