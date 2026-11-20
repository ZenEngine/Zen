#include <ZnRenderIntegration/RenderSceneBinder.h>
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderIntegration/ComponentRenderBinderRegistry.h>
#include "Binders/BinderCommon.h" // LogRenderSceneBinder(extern 宣言)
#include <ZnRenderer/MaterialShaderCache.h> // 同期点の内訳の計測(stats.SyncPoint)
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSceneWriteGate.h>
#include <ZnRenderer/RenderSystem.h> // コマンドの置き場(PendingCommands)と、その場の適用
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/Debug/EditorIconRegistry.h> // 型 → アイコンの宣言的登録(可視化層と同居)
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResSkinnedMesh.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResTexture.h>
#include <ZnEngine/Assets/ResTextureCube.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Hal/PlatformInstant.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Profiling/Profiler.h> // FlushChangedEntities の計装(ZEN_PROFILE_ZONE_NAMED)
#include <ZnCore/Reflection/TypeInfo.h>
#include <algorithm>
#include <utility>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY(LogRenderSceneBinder);

	namespace
	{
		// 同期点(World → 描画)の内訳を測る(Docs/Design/RenderThread_WorldPartition_FastGeo_Review.md §7-6 の段 0)。
		// 0 = 出さない。正の値 = 所要時間がその値(ミリ秒)以上だった同期点について、内訳を 1 行ログに出す。
		// 資産の GPU への準備(メッシュ・マテリアルの PSO)を同期点の外へ出すか(§7-6)。0 = フレーム駆動でも、その場で作る
		// (切り分け用: 準備を外へ出した事が原因かを確かめる)。プレビュー・テスト・ツールは、この値に依らずその場で作る。
		CVarInt GCVarAssetPrepDeferred{ u8"r.AssetPrep.Deferred", 1,
			u8"資産の GPU への準備を同期点の外(描画フレームの頭)で行う(1 = 既定 / 0 = 同期点の中で作る。切り分け用)" };

		CVarFloat GCVarStatsSyncPoint{ u8"stats.SyncPoint", 0.0f,
			u8"同期点(FlushChangedEntities)の所要時間がこの値(ms)以上なら内訳をログに出す(0 = 出さない)" };
	}

	RenderSceneBinder::RenderSceneBinder(World& world, RenderScene& scene, ResourceManager& resources,
		RenderResourceBridge& bridge)
		: _world{ world }
		, _scene{ scene }
		, _resources{ resources }
		, _bridge{ bridge }
		, _editorIcons{ scene.GetEditorIconFeature() }
		, _context{ world, scene, resources, bridge, _picking, _objectIds,
			RenderSceneCommands{ scene.GetRenderSystem().PendingCommands(), scene, scene.Epoch() } }
	{
		// 登録済み binder を自分用に生成する(登録は起動時の RegisterEngineComponentRenderBinders)。
		// 後着の登録は FindBinder が registry 世代で検知して取り込む。
		(void)FindBinder(EntityComponent::StaticTypeInfo());
		if (_binders.empty())
		{
			ZEN_LOG(LogRenderSceneBinder, Warning,
				u8"描画 binder が 1 つも登録されていません(RegisterEngineComponentRenderBinders 未呼び出し?)。描画 component は同期されません");
		}
		_world.AddObserver(*this); // 直接操作(destroy/detach)の自動後始末(解除は dtor=RAII)
		_world.SubscribeChanges(*this); // 変更の購読(自分宛ての未消費表。引き取りは FlushChangedEntities。解除は dtor=RAII)
		// 非同期ロードの完了(ReadyWithHardDeps 昇格)で消費側を再解決する(fallback → 完成の遷移)。
		_resourceReadyToken = _resources.AddReadyListener(
			[this](const ResourceId& id, AssetTypeId typeId) { OnResourceReady(id.value, typeId); });
		// ロード失敗の確定で、読み込み中の既定値で描いていた消費側を欠落の表示へ引き直す。
		_resourceFailedToken = _resources.AddFailedListener(
			[this](const ResourceId& id, AssetTypeId typeId) { OnResourceFailed(id.value, typeId); });
		// 使われていない資産が外れた(World Partition のセル単位の解放)= GPU 実体を退役させる(同期点まで繰り延べる)。
		_resourceUnloadToken = _resources.AddUnloadListener([this](const ResourceId& id, AssetTypeId typeId)
		{
			PendingAssetEvent event{};
			event.kind = PendingAssetEvent::Kind::Unloaded;
			event.guid = id.value;
			event.typeId = typeId;
			_pendingAssetEvents.push_back(std::move(event));
		});
		// 資産の 1 世代が消えた = その世代の GPU 実体を退役させる(同期点で bridge に積む。§7-6)。
		_resourceDestroyedToken = _resources.AddDestroyedListener(
			[this](const ResourceId& id, AssetTypeId typeId, uint32_t generation)
		{
			if (typeId != ResStaticMesh::kTypeId && typeId != ResSkinnedMesh::kTypeId)
			{
				return; // 資産の寿命に GPU 実体を合わせているのはメッシュ(静的・スキン)
			}
			PendingAssetEvent event{};
			event.kind = PendingAssetEvent::Kind::Destroyed;
			event.guid = id.value;
			event.typeId = typeId;
			event.generation = generation;
			_pendingAssetEvents.push_back(std::move(event));
		});
	}

	RenderSceneBinder::~RenderSceneBinder()
	{
		_resources.RemoveReadyListener(_resourceReadyToken);
		_resources.RemoveFailedListener(_resourceFailedToken);
		_resources.RemoveUnloadListener(_resourceUnloadToken);
		_resources.RemoveDestroyedListener(_resourceDestroyedToken);
		_world.UnsubscribeChanges(*this);
		_world.RemoveObserver(*this);
		const RenderSceneBarrierScope barrier{}; // 結線の破棄 = 描画側の所有物の寿命操作(描画の連鎖が終わってから)
		Reset(); // features より先に破棄される前提(EngineLoop の Shutdown 順)で handle を返しておく
		_binders.clear(); // binder の dtor は ReleaseAll 済み(冪等)
		ApplyPendingCommands(); // binder の dtor が積んだ Remove を流す(binder は自分で feature を呼ばない)
	}

	void RenderSceneBinder::ApplyPendingCommands()
	{
		// 適用は描画側の仕事(その場の適用 = プレビュー・テスト・ツール・バリア)。描画の連鎖が別にある時にここを通ると、ゲートが数える。
		const RenderChainWorkScope renderSideWork{ u8"RenderSceneBinder::ApplyPendingCommands" };
		// コマンド(全 scene で 1 本の列)を、積んだ順にその場で適用する。ほかの scene 宛てに積まれていた分も、ここで先に適用される
		// (順序は変わらない)。資産の退役より前に適用する順は、呼び手(FlushChangedEntities)が保つ。
		(void)_scene.GetRenderSystem().ApplyPendingCommandsNow();
	}

	IComponentRenderBinder* RenderSceneBinder::FindBinder(const TypeInfo& type)
	{
		const ComponentRenderBinderRegistry& registry{ ComponentRenderBinderRegistry::Get() };
		if (_registryGeneration != registry.Generation())
		{
			// 後着登録の取り込み: 登録は append-only(同型の再登録は上書き)なので、未生成の index だけ生成する。
			// 既存 index の factory 差し替えは反映しない(起動後の再登録はテスト専用の運用)。
			const std::vector<ComponentRenderBinderRegistration>& registrations{ registry.Registrations() };
			if (registrations.size() < _binders.size())
			{
				_binders.clear(); // Clear 後の再登録(テスト): 作り直す
			}
			for (size_t i{ _binders.size() }; i < registrations.size(); ++i)
			{
				_binders.push_back(registrations[i].factory != nullptr ? registrations[i].factory(_context) : nullptr);
			}
			_binderByType.clear();
			_registryGeneration = registry.Generation();
		}
		if (const auto it{ _binderByType.find(&type) }; it != _binderByType.end())
		{
			return it->second;
		}
		const int32_t index{ registry.FindIndex(type) };
		IComponentRenderBinder* binder{ index >= 0 && static_cast<size_t>(index) < _binders.size()
			? _binders[static_cast<size_t>(index)].get() : nullptr };
		_binderByType.emplace(&type, binder);
		return binder;
	}

	void RenderSceneBinder::OnResourceReady(const Guid& id, const AssetTypeId typeId)
	{
		// 通知は PumpLoads(フレーム先頭)から届く。描画シーンへの反映は同期点(FlushChangedEntities)まで
		// 繰り延べる = ゲーム側の書き込みを 1 か所へ集める(RenderSceneWriteGate)。描画はその後なので
		// 見え方は即時反映と同じ。
		PendingAssetEvent event{};
		event.kind = PendingAssetEvent::Kind::Ready;
		event.guid = id;
		event.typeId = typeId;
		_pendingAssetEvents.push_back(std::move(event));
	}

	void RenderSceneBinder::OnMeshPreparationResults(const Span<const RenderMeshSystem::PrepareResult> results)
	{
		_preparedMeshScratch.clear();
		std::vector<Guid> skinnedReady{};
		_bridge.CompleteMeshPreparations(results, _preparedMeshScratch, skinnedReady);
		for (const Guid& guid : _preparedMeshScratch)
		{
			PendingAssetEvent event{};
			event.kind = PendingAssetEvent::Kind::RenderReady;
			event.guid = guid;
			event.typeId = ResStaticMesh::kTypeId;
			_pendingAssetEvents.push_back(std::move(event));
		}
		for (const Guid& guid : skinnedReady)
		{
			PendingAssetEvent event{};
			event.kind = PendingAssetEvent::Kind::RenderReady;
			event.guid = guid;
			event.typeId = ResSkinnedMesh::kTypeId;
			_pendingAssetEvents.push_back(std::move(event));
		}
	}

	void RenderSceneBinder::OnResourceFailed(const Guid& id, const AssetTypeId typeId)
	{
		// RequestRoots の中(カタログ未登録の即確定)からも届く = 結線の途中でも積むだけ(適用は同期点)。
		PendingAssetEvent event{};
		event.kind = PendingAssetEvent::Kind::Failed;
		event.guid = id;
		event.typeId = typeId;
		_pendingAssetEvents.push_back(std::move(event));
	}

	void RenderSceneBinder::OnTextureStateChanged(const Guid& textureId, std::vector<RenderAssetChange>& outChanges)
	{
		_waitingMaterialsScratch.clear();
		_bridge.TakeMaterialsWaitingOnTexture(textureId, _waitingMaterialsScratch);
		for (const Guid& materialId : _waitingMaterialsScratch)
		{
			if (_bridge.InvalidateMaterialBinding(materialId))
			{
				outChanges.push_back(RenderAssetChange{ RenderAssetChange::Kind::Reloaded, materialId, ResMaterial::kTypeId });
			}
		}
		_bridge.MarkDynamicMaterialsUsingTexture(textureId); // 焼き直しは BeginFrame の SyncDynamicMaterials
	}

	void RenderSceneBinder::ApplyResourceReady(const Guid& id, const AssetTypeId typeId)
	{
		// Hard 閉包込みの Ready なので、ここで再解決すれば参照(material→texture 等)は必ずヒットする。
		// **通知は資産 1 個ごとに届く**ため、再同期は必ず「その guid を参照する entity」へ絞る
		// (全再同期は初期ロードで O(資産数×エンティティ数×子孫) のストーム=メインスレッドが固まる)。
		// 絞り込みは各 binder が自分の binding の参照で判定する(CollectAffectedEntities)。
		std::vector<RenderAssetChange>& changes{ _textureChangeScratch };
		changes.clear();
		if (typeId == ResMaterial::kTypeId && _bridge.InvalidateMaterialBinding(id))
		{
			// 生きた結線(PSO/パラメータ)を retire した = 新世代で引き直す必要がある。通常は Reloaded
			// (OnAssetPathRegistered)側で既に fallback へ戻っており結線は無いが、結線が残っていた場合も
			// 参照 entity を漏れなく引き直す(retire 済み offset を使い続けない)。
			changes.push_back(RenderAssetChange{ RenderAssetChange::Kind::Reloaded, id, typeId });
		}
		changes.push_back(RenderAssetChange{ RenderAssetChange::Kind::Ready, id, typeId });
		// 依存解決で使われ方が宣言されたテクスチャ(例: 植生の密度マップ = 全 mip)は、結線より先に要求を出す。
		if (typeId == ResTexture::kTypeId)
		{
			PrepareDeclaredTexture(id);
			// 資源が未ロードで既定値のまま結線した材質(上書きテクスチャ・パス後着)を引き直す / 個体に印を立てる。
			OnTextureStateChanged(id, changes);
		}
		else if (typeId == ResTextureCube::kTypeId)
		{
			// マテリアルのキューブ欄(TextureCube Sample)も、既定のキューブで結線した材質を引き直す。
			OnTextureStateChanged(id, changes);
		}
		ResyncAffectedEntities(Span<const RenderAssetChange>{ changes.data(), changes.size() });
	}

	void RenderSceneBinder::PrepareDeclaredTexture(const Guid& id)
	{
		const ResourceId resourceId{ id };
		const AssetRefUsage usage{ _resources.GetDeclaredUsage(resourceId) };
		if (usage == AssetRefUsage::None)
		{
			return;
		}
		if (const TResourcePtr<ResTexture> texture{ _resources.TryGet<ResTexture>(resourceId, LoadPolicy::SelfOnly) })
		{
			_bridge.PrepareDeclaredTexture(*texture, usage);
		}
	}

	void RenderSceneBinder::OnAssetPathRegistered(const Guid& guid)
	{
		// 再登録(エディタの保存→再 cook →パス再送)はホットリロード: `Reload` 1 トランザクション
		// (対象+それを import する全ロード済み Resource を detach し、新世代の再ロードをキューへ積む)。
		// 旧世代は残った参照が生かし、Ready 通知(OnResourceReady)の再バインドで自然死する。
		//
		// Resource 側の detach だけ即時に行い(以後の Resolve が新世代を引く)、描画シーン側(GPU 実体の
		// retire と影響 entity の再同期)は同期点(FlushChangedEntities)まで繰り延べる。
		PendingAssetEvent event{};
		event.kind = PendingAssetEvent::Kind::PathRegistered;
		event.guid = guid;
		const std::vector<ResourceManager::ReloadedEntry> reloaded{ _resources.Reload(ResourceId{ guid }) };
		if (!reloaded.empty())
		{
			ZEN_LOG(LogRenderSceneBinder, Info,
				u8"Reload {GuidLow}: {Count} 件 detach(新世代を非同期ロード中)",
				guid.low, static_cast<uint64_t>(reloaded.size()));
		}
		event.reloaded.reserve(reloaded.size());
		for (const ResourceManager::ReloadedEntry& entry : reloaded)
		{
			event.reloaded.push_back(RenderAssetChange{ RenderAssetChange::Kind::Reloaded, entry.id.value, entry.typeId });
		}
		_pendingAssetEvents.push_back(std::move(event));
	}

	void RenderSceneBinder::ApplyAssetPathRegistered(const Guid& guid, const std::vector<RenderAssetChange>& reloaded)
	{
		// GPU 実体キャッシュの retire(新結線は Ready 通知で完成する)。
		// テクスチャは全世代 retire(新世代は Guid+世代キーで次の Resolve が再常駐する。VRAM 即時回収)。
		_bridge.InvalidateTexture(guid);
		// メッシュ(静的・スキン)はここで捨てない: GPU 実体は世代ごとで、新しい世代が使えるようになるまで古い世代で描き続ける。
		// 古い世代は、使う側がピンを放して資産が消えた時に退役する(Kind::Destroyed。§7-6)。
		// 地形は「置き換え予定」にするだけ(ResourceGenerationSwap.md §2.6): 旧世代は保持者(インスタンス / 編集セッション /
		// 植生の結線)が新世代へ付け替えるまで描画・編集に使い続け、保持 0 になった世代からフレーム末に退役する。
		// 即時 retire(旧 InvalidateTerrain)は新世代の Ready まで地形が消える = ちらつきの原因だった(2026-09-27)。
		(void)_bridge.SupersedeTerrain(guid);

		// detach された Resource ごとに Reloaded を配り(結線の引き直し)、最後に PathRegistered
		// (attach 時に解決できなかった参照の再試行。wire 順は path→attach だが、別コンポーネントの
		// 後着 path や再接続の順序ずれに寛容にする)。
		std::vector<RenderAssetChange> changes{};
		changes.reserve(reloaded.size() + 1);
		for (const RenderAssetChange& entry : reloaded)
		{
			// 材質の結線はここでは捨てない: 新しい世代が Hard 閉包ごと Ready になるまで ResourceManager が旧世代を返し、
			// 結線も旧い組のまま描く(既定のマテリアルへ一時的に落とさない)。新しい世代の Ready で ApplyResourceReady が
			// 引き直し、新しい結線が完全(テクスチャが表示できる)になるまで MaterialBindingCache が旧い組を返す。
			changes.push_back(entry);
		}
		changes.push_back(RenderAssetChange{ RenderAssetChange::Kind::PathRegistered, guid, AssetTypeId{} });
		ResyncAffectedEntities(Span<const RenderAssetChange>{ changes.data(), changes.size() });
	}

	void RenderSceneBinder::ResyncAffectedEntities(const Span<const RenderAssetChange> changes)
	{
		// SyncEntity は binding 群を書き換えるので、先に対象 entity を集めてから同期し直す。
		std::vector<uint64_t>& affected{ _affectedScratch };
		affected.clear();
		for (const RenderAssetChange& change : changes)
		{
			for (const std::unique_ptr<IComponentRenderBinder>& binder : _binders)
			{
				if (binder)
				{
					binder->CollectAffectedEntities(change, affected);
				}
			}
		}
		if (affected.empty())
		{
			return;
		}
		std::sort(affected.begin(), affected.end());
		affected.erase(std::unique(affected.begin(), affected.end()), affected.end());
		for (const uint64_t raw : affected)
		{
			const EntityHandle id{ raw };
			if (Entity* entity{ _world.GetEntity(id) })
			{
				// 資産の Ready / 差し替え / パス登録 = 構造の変更(ComponentBinding.md §2.1)。binder は作り直してよい。
				SyncEntity(*entity, id, EntityChangeRecord::EntityWide(id, ChangeKind::Structure, true), true);
			}
		}
	}

	void RenderSceneBinder::OnEntityDestroyed(EntityHandle id, Entity& /*entity*/)
	{
		// 遅延破棄の通知は同期点(FlushPendingDestroys)から届く。*Immediate 経由(オーケストレーション層)は
		// 窓の外になり得る: そのときは描画シーンへ書かず、解放を次の同期点へ繰り延べる(RemoveEntity)。binder は component の
		// ポインタを持たない(解放は ComponentHandle だけで引く)ので、entity が先に消えていても解放できる。
		// 所有 packet 経路(ライト)の「外す」は積んだまま残り、次の同期点の packet に載る(その場では適用しない)。
		RemoveEntity(id); // 未登録は no-op(SceneSync 経由の破棄でも二重解放にならない=冪等)
		// 他の entity の結果に効いていた entity(川の障害物の岩など)の破棄 = 影響先を次の同期点で再同期する。
		const uint64_t destroyedRaw{ static_cast<uint64_t>(id) };
		std::vector<uint64_t> affected{};
		for (const std::unique_ptr<IComponentRenderBinder>& binder : _binders)
		{
			if (binder)
			{
				binder->CollectAffectedByEntityChanges(Span<const uint64_t>{}, Span<const uint64_t>{ &destroyedRaw, 1 }, affected);
			}
		}
		for (const uint64_t raw : affected)
		{
			if (raw != destroyedRaw)
			{
				_world.AddChangedEntity(EntityHandle{ raw });
			}
		}
	}

	void RenderSceneBinder::OnEntityReady(EntityHandle id, Entity& /*entity*/)
	{
		// Engine 内で組み立てられた entity(Prefab の実体化など)を描画へ乗せる。Ready は Update 位相の
		// 任意の点から届くので、ここでは**マークだけ**して同期点(FlushChangedEntities)に任せる
		// (描画シーンへの書き込みを 1 か所へ集める。flush は描画より前なので同フレームで載る)。
		// Subtree = 旧来の即時 SyncEntity(propagate=true)と同じ範囲。
		_world.AddChangedEntity(id);
	}

	void RenderSceneBinder::OnComponentRemoving(EntityHandle /*id*/, Entity& /*entity*/, EntityComponent& component)
	{
		// 対象 component の binding だけを解放する(非追跡 component は no-op)。_entities 索引に残る
		// ComponentHandle は冪等な ReleaseComponent と次の SyncEntity の diff が吸収する。
		// 窓の外なら描画シーンへ書かず、次の同期点へ繰り延べる(OnEntityDestroyed と同じ)。
		const uint64_t componentHandle{ component.GetComponentHandle().serial };
		if (CanWriteSceneNow())
		{
			ReleaseComponent(componentHandle);
		}
		else if (_components.find(componentHandle) != _components.end())
		{
			_pendingReleases.push_back(componentHandle);
		}
	}

	bool RenderSceneBinder::CanWriteSceneNow() noexcept
	{
		return RenderSceneWriteGate::IsInSyncWindow() || RenderSceneWriteGate::IsInBarrier();
	}

	void RenderSceneBinder::FlushPendingReleases()
	{
		if (_pendingReleases.empty())
		{
			return;
		}
		// 解放中に積まれることは無い(binder の Release は World を触らない)が、引き取ってから回す。
		std::vector<uint64_t> releases{};
		releases.swap(_pendingReleases);
		for (const uint64_t componentHandle : releases)
		{
			ReleaseComponent(componentHandle); // 既に外れていれば no-op(SyncEntity の diff が先に外した等)
		}
		releases.clear();
		_pendingReleases.swap(releases); // 容量を使い回す
	}

	void RenderSceneBinder::ApplyPendingAssetEvents()
	{
		// 既にロード済みの資産へ後から使われ方の宣言が来た(別のレベル/プレハブが同じテクスチャを全 mip で参照した)。
		// まだロードされていない資産は Ready の時点で ApplyResourceReady が拾う。
		_usageDeclarationScratch.clear();
		_usageDeclarationSequence = _resources.CollectUsageDeclarationsSince(_usageDeclarationSequence, _usageDeclarationScratch);
		for (const Guid& id : _usageDeclarationScratch)
		{
			PrepareDeclaredTexture(id);
		}

		// テクスチャの状態が変わった(表示できるようになった / 失敗が確定した / 全 mip の常駐要求が Ready・Failed)
		// = 待っていた結線を引き直す。表示待ちで既定値のまま結線した材質は結線を捨てて引き直し(Reloaded と同じ)、
		// テクスチャを直接参照する binder へは Ready と同じ扱いで配る(自分の参照で絞り込む)。まとめて 1 回で再同期する。
		_fullResidencyScratch.clear();
		_fullResidencySequence = _bridge.CollectTextureResidencyChangesSince(_fullResidencySequence, _fullResidencyScratch);
		if (!_fullResidencyScratch.empty())
		{
			std::vector<RenderAssetChange>& changes{ _textureChangeScratch };
			changes.clear();
			for (const Guid& textureId : _fullResidencyScratch)
			{
				OnTextureStateChanged(textureId, changes);
				changes.push_back(RenderAssetChange{ RenderAssetChange::Kind::Ready, textureId, ResTexture::kTypeId });
				_bridge.RefreshTerrainLayerTextures(textureId); // 地形の層テーブル(結線ではなく GPU 実体の行)
			}
			ResyncAffectedEntities(Span<const RenderAssetChange>{ changes.data(), changes.size() });
		}

		// PSO の生成が進んだ = PSO を待って既定の結線のままだった slot を結び直す(資産の Ready と同じ扱い。§7-6 の段 3a)。
		_preparedMaterialScratch.clear();
		_bridge.CollectPreparedMaterials(_preparedMaterialScratch);
		if (!_preparedMaterialScratch.empty())
		{
			std::vector<RenderAssetChange>& changes{ _textureChangeScratch };
			changes.clear();
			for (const Guid& materialId : _preparedMaterialScratch)
			{
				changes.push_back(RenderAssetChange{ RenderAssetChange::Kind::Ready, materialId, ResMaterial::kTypeId });
			}
			ResyncAffectedEntities(Span<const RenderAssetChange>{ changes.data(), changes.size() });
		}

		if (_pendingAssetEvents.empty())
		{
			return;
		}
		// 適用中の再入(Resolve がロードを起こし、同期完了の Ready が積まれる等)に備えて引き取ってから回す。
		// 適用中に積まれた分は次の flush が拾う。
		std::vector<PendingAssetEvent> events{};
		events.swap(_pendingAssetEvents);
		for (const PendingAssetEvent& event : events)
		{
			if (event.kind == PendingAssetEvent::Kind::Ready)
			{
				ApplyResourceReady(event.guid, event.typeId);
			}
			else if (event.kind == PendingAssetEvent::Kind::Failed)
			{
				// 失敗は型に依らず Guid で引く(カタログ未登録の即失敗は型が分からない)。読み込み中の既定値 → 欠落の既定値。
				std::vector<RenderAssetChange>& changes{ _textureChangeScratch };
				changes.clear();
				OnTextureStateChanged(event.guid, changes);
				if (!changes.empty())
				{
					ResyncAffectedEntities(Span<const RenderAssetChange>{ changes.data(), changes.size() });
				}
			}
			else if (event.kind == PendingAssetEvent::Kind::RenderReady)
			{
				// GPU への準備ができた = その資産を待っていた結線を結び直す(binder からは資産の Ready と同じに見える)。
				const RenderAssetChange change{ RenderAssetChange::Kind::Ready, event.guid, event.typeId };
				ResyncAffectedEntities(Span<const RenderAssetChange>{ &change, 1 });
			}
			else if (event.kind == PendingAssetEvent::Kind::Destroyed)
			{
				// 消えた世代の GPU 実体の退役を積む(退役させるのは、描画物の差し替え / 取り外しが描画側へ適用された後)。
				if (event.typeId == ResSkinnedMesh::kTypeId)
				{
					_bridge.QueueSkinnedMeshRetire(RenderAssetKey{ event.guid, event.generation });
				}
				else
				{
					_bridge.QueueMeshRetire(RenderAssetKey{ event.guid, event.generation });
				}
			}
			else if (event.kind == PendingAssetEvent::Kind::Unloaded)
			{
				// 外れた資産は誰も使っていない(参照 0・依存元なし)。GPU 実体を退役させ、念のため参照している結線を引き直す
				// (残っていれば未解決 = 読み込み待ちの既定値へ。Reloaded と同じ経路)。
				_bridge.EvictUnloaded(event.guid);
				const RenderAssetChange change{ RenderAssetChange::Kind::Reloaded, event.guid, event.typeId };
				ResyncAffectedEntities(Span<const RenderAssetChange>{ &change, 1 });
			}
			else
			{
				ApplyAssetPathRegistered(event.guid, event.reloaded);
			}
		}
	}

	void RenderSceneBinder::FlushChangedEntities(const SyncPointApply apply)
	{
		ZEN_PROFILE_ZONE_NAMED("FlushChangedEntities");
		// ここが World → 描画の同期点そのもの(所有側が外側で窓を開いていれば入れ子になるだけ)。
		const RenderSceneSyncWindowScope syncWindow{};
		// 内訳の計測(stats.SyncPoint)。段の境目の時刻と、資産の解決 / PSO の累計の前後の差を取る。
		const float statsThresholdMs{ GCVarStatsSyncPoint.Get() };
		const bool measure{ statsThresholdMs > 0.0f };
		const PlatformInstant flushStart{ PlatformInstant::Now() };
		const RenderResourceBridge::ResolveCost costBefore{ measure ? _bridge.GetResolveCost() : RenderResourceBridge::ResolveCost{} };
		const double pipelineSecondsBefore{ measure ? _scene.GetMaterialShaderCache().LookupSeconds() : 0.0 };
		const uint64_t pipelinesBefore{ measure ? _scene.GetMaterialShaderCache().CreatedPipelineCount() : 0 };
		double assetEventsMs{ 0.0 };
		double entitiesMs{ 0.0 };
		// GPU への準備のしかたも適用のしかたに合わせる: フレーム駆動(Deferred)は要求を積んで描画側の準備の段で作り、
		// それ以外(プレビュー・テスト・ツール)はその場で作る(§7-6)。
		_bridge.SetMeshPreparation(apply == SyncPointApply::Deferred && GCVarAssetPrepDeferred.Get() != 0
			? RenderResourceBridge::MeshPreparation::Deferred : RenderResourceBridge::MeshPreparation::Immediate);

		// 窓の外で起きた破棄 / component の取り外しの解放を先に行う(以後の再同期が、消えた物の結線を見ない)。
		FlushPendingReleases();
		// 繰り延べた資産イベント(Ready / パス登録)を先に適用する: GPU 実体の retire が先、その後の
		// SyncEntity(下の変更リスト分も含む)が新世代を引く。
		ApplyPendingAssetEvents();
		assetEventsMs = flushStart.ElapsedAsSeconds() * 1000.0;
		FlushChangedEntityList();
		entitiesMs = flushStart.ElapsedAsSeconds() * 1000.0 - assetEventsMs;
		ApplyPendingSelection();
		if (apply == SyncPointApply::Immediate)
		{
			ApplyPendingCommands(); // binder が積んだコマンドをまとめて適用(同期点の末尾)
			const RenderChainWorkScope renderSideWork{ u8"RenderSceneBinder::ApplyPendingMeshRetires" };
			_bridge.ApplyPendingMeshRetires(); // 消えた世代の GPU 実体の退役(scene の更新の後)
		}
		// Deferred: コマンドは列(RenderSystem::PendingCommands)に積んだまま残す。フレーム駆動側が PublishRenderCommands →
		// フレームパケット → ApplyRenderCommands。
		if (measure)
		{
			const double totalMs{ flushStart.ElapsedAsSeconds() * 1000.0 };
			if (totalMs >= static_cast<double>(statsThresholdMs))
			{
				const RenderResourceBridge::ResolveCost& cost{ _bridge.GetResolveCost() };
				const MaterialShaderCache& shaders{ _scene.GetMaterialShaderCache() };
				ZEN_LOG(LogRenderSceneBinder, Info,
					u8"[SyncPoint] {Total} ms = 資産の通知 {Events} + entity の結線 {Entities} + 残り {Rest} | 資産の解決: "
					u8"マテリアル {MaterialMs} ms / {MaterialCalls} 回(うち PSO {PipelineMs} ms / 新規 {Pipelines} 本)・"
					u8"メッシュ {MeshMs} ms / {MeshCalls} 回・テクスチャ {TextureMs} ms / {TextureCalls} 回",
					totalMs, assetEventsMs, entitiesMs, totalMs - assetEventsMs - entitiesMs,
					(cost.materialSeconds - costBefore.materialSeconds) * 1000.0, cost.materialCalls - costBefore.materialCalls,
					(shaders.LookupSeconds() - pipelineSecondsBefore) * 1000.0, shaders.CreatedPipelineCount() - pipelinesBefore,
					(cost.meshSeconds - costBefore.meshSeconds) * 1000.0, cost.meshCalls - costBefore.meshCalls,
					(cost.textureSeconds - costBefore.textureSeconds) * 1000.0, cost.textureCalls - costBefore.textureCalls);
			}
		}
	}

	void RenderSceneBinder::FlushChangedEntityList()
	{
		// 自分宛ての未消費表を丸ごと引き取る(entity ごとに 1 件。Kind は OR 済み・subtree は立っていれば残る)。
		// 以後のマーク(flush 中の解決書き戻し = SetMesh 等や PostRender の書き込み)は空になった表へ再び入り、
		// 次フレームの flush が拾う。tick の前進はフレームの区切り(GetChangedTick の「今フレーム」判定用)。
		std::vector<EntityChangeRecord>& records{ _changeRecordsScratch };
		_world.TakeChanges(*this, records);
		_world.AdvanceChangeTick();
		if (records.empty())
		{
			return;
		}
		// 順序は SyncEntity が冪等かつ per-entity 再導出なので意味を持たない = raw でソートして二分探索できるようにする。
		const auto byRaw{ [](const EntityChangeRecord& a, const EntityChangeRecord& b)
			{ return static_cast<uint64_t>(a.entity) < static_cast<uint64_t>(b.entity); } };
		std::sort(records.begin(), records.end(), byRaw);
		// 他の entity の変更に依存する binder(川の焼きの障害物など)の影響先を同じ同期点で足す。
		{
			std::vector<uint64_t>& changedRaw{ _affectedScratch };
			changedRaw.clear();
			for (const EntityChangeRecord& record : records)
			{
				changedRaw.push_back(static_cast<uint64_t>(record.entity));
			}
			std::vector<uint64_t> extra{};
			for (const std::unique_ptr<IComponentRenderBinder>& binder : _binders)
			{
				if (binder)
				{
					binder->CollectAffectedByEntityChanges(Span<const uint64_t>{ changedRaw.data(), changedRaw.size() },
						Span<const uint64_t>{}, extra);
				}
			}
			changedRaw.clear();
			if (!extra.empty())
			{
				// 影響先は値の再導出(Fields)。自分の記録が既にあれば OR、無ければ追加する。
				std::sort(extra.begin(), extra.end());
				extra.erase(std::unique(extra.begin(), extra.end()), extra.end());
				bool appended{ false };
				for (const uint64_t raw : extra)
				{
					// 他の entity の変更の影響 = 部品を特定できない値の再導出(entity 丸ごと Fields)。
					const EntityChangeRecord probe{ EntityChangeRecord::EntityWide(EntityHandle{ raw }, ChangeKind::Fields, false) };
					const auto it{ std::lower_bound(records.begin(), records.end(), probe, byRaw) };
					if (it != records.end() && it->entity == probe.entity)
					{
						it->Merge(probe);
					}
					else
					{
						records.push_back(probe); // 末尾へ足す(ソートは後でまとめて。二分探索は追加前の区間に対して行う)
						appended = true;
					}
				}
				if (appended)
				{
					std::sort(records.begin(), records.end(), byRaw);
				}
			}
		}
		for (const EntityChangeRecord& record : records)
		{
			// 破棄済み entity はスキップ(破棄の後始末は WorldObserver 経由で完了している)。
			if (Entity* entity{ _world.GetEntity(record.entity) })
			{
				// 子孫まで再導出するのは subtree の印が立った entity だけ。それ以外(component に閉じた
				// 値の変更)は当該 entity で止める = 兄弟 mesh の結線再導出とサブツリー走査が丸ごと減る。
				SyncEntity(*entity, record.entity, record, record.subtree);
			}
		}
		records.clear();
	}

	void RenderSceneBinder::SyncEntity(Entity& entity, EntityHandle id, const EntityChangeRecord& change, const bool propagateToDescendants)
	{
		const uint64_t entityRaw{ static_cast<uint64_t>(id) };

		// 可視性の漏斗: 階層合成済みの可視性(World が導出)が偽なら「描画 component を持たない entity」と
		// 同一に扱う=binding を解放し、binder には届かない。子孫も同じ規則で落ちる(子の合成値も偽)。
		// 再表示は通常の upsert で戻る(RemoveEntity は冪等)。
		if (!entity.IsVisibleInHierarchy())
		{
			RemoveEntity(id);
			const std::vector<EntityHandle> hiddenChildren{ entity.GetChildren() };
			for (const EntityHandle child : hiddenChildren)
			{
				if (Entity* childEntity{ _world.GetEntity(child) })
				{
					// 解放は scope に関わらずサブツリー全体で行う(子孫の binding を残さない)。
					SyncEntity(*childEntity, child, EntityChangeRecord::EntityWide(child, change.kind, true), true);
				}
			}
			return;
		}

		// transform は**エンティティ階層のワールド合成**(親チェーンの TRS 合成)。親の移動/回転/スケールが
		// 子へ伝播するため、本関数は末尾で子孫も再帰同期する(push 粒度=サブツリー)。
		const WorldTransform world{ ComputeWorldTransform(_world, id) };
		EntityRenderState state{};
		state.entityRaw = entityRaw;
		state.transform = world.ToMatrix();
		state.translation = world.translation;
		state.rotation = world.rotation;

		// 現況 component を upsert し、追跡中の ComponentHandle を集める。作業領域は使い回しのスタックで、
		// 自分の区間は [presentBase, size())。入れ子の SyncEntity は自分より上へ積んで戻すので区間は不動
		// (再確保に備えて、区間の指定は常に添字 presentBase から取り直す)。
		const size_t presentBase{ _presentScratch.size() };
		entity.ForEachComponent([&](EntityComponent& component)
		{
			const uint64_t componentHandle{ component.GetComponentHandle().serial };
			// 部品ごとの種類(記録は部品ごと。ComponentBinding.md R3)。None = この部品は触られていない(他の部品の Fields だけ)
			// = binder を呼ばず、追跡中ならそのまま追跡を保つ(下の diff で解放しない)。
			const ChangeKind componentKind{ change.KindFor(componentHandle) };
			if (componentKind == ChangeKind::None)
			{
				if (_components.contains(componentHandle))
				{
					_presentScratch.push_back(componentHandle);
				}
				return;
			}
			if (SyncComponent(component, state, componentKind))
			{
				_presentScratch.push_back(componentHandle);
			}
		});
		const auto presentBegin{ [this, presentBase]
			{ return _presentScratch.begin() + static_cast<std::ptrdiff_t>(presentBase); } };

		// 消えた component の binding を解放する(diff)。ReleaseComponent は _entities / _presentScratch を
		// 触らないので、走査中のイテレータは有効なまま。
		if (const auto it{ _entities.find(entityRaw) }; it != _entities.end())
		{
			for (const uint64_t componentHandle : it->second)
			{
				if (std::find(presentBegin(), _presentScratch.end(), componentHandle) == _presentScratch.end())
				{
					ReleaseComponent(componentHandle);
				}
			}
		}

		if (_presentScratch.size() == presentBase)
		{
			_entities.erase(entityRaw);
		}
		else
		{
			// 既存エントリへ assign する(vector ごと差し替えると毎フレーム解放+確保になる)。
			_entities[entityRaw].assign(presentBegin(), _presentScratch.end());
		}
		_presentScratch.resize(presentBase); // 自分の区間を必ず戻してから先へ進む(以降に return がある)

		// 子孫へ伝播する(親の transform 変更が子の world transform を変えるため)。子の binding が
		// 無ければ各 SyncComponent が改めて upsert するだけ(冪等)。階層はツリー=循環しない。
		// 子孫に渡す Kind は **Transform**(親の変更で変わるのは子孫のワールド姿勢だけ。子孫自身の Fields / Structure は
		// 子孫自身の記録が運ぶ。伝播範囲と Kind は独立の軸 = ComponentBinding.md R2)。
		if (!propagateToDescendants)
		{
			return;
		}
		const std::vector<EntityHandle> children{ entity.GetChildren() }; // 途中の変更に備えてコピー
		for (const EntityHandle child : children)
		{
			if (Entity* childEntity{ _world.GetEntity(child) })
			{
				SyncEntity(*childEntity, child, EntityChangeRecord::EntityWide(child, ChangeKind::Transform, true), true);
			}
		}
	}

	bool RenderSceneBinder::SyncComponent(EntityComponent& component, const EntityRenderState& state, const ChangeKind kind)
	{
		const uint64_t componentHandle{ component.GetComponentHandle().serial };
		IComponentRenderBinder* binder{ FindBinder(component.GetTypeInfo()) };
		bool tracked{ false };
		if (binder != nullptr)
		{
			tracked = binder->Sync(component, state, kind) == ComponentSyncResult::Tracked;
			if (!tracked)
			{
				binder->Release(component.GetComponentHandle()); // 参照なし等で結線が外れた(冪等)
			}
		}

		// エディタ開発アイコン(型 → グリフの宣言的登録)。上の型別結線とは独立の側面データで、
		// 登録の無い型はここで終わり(TransformComponent 等は従来どおり非追跡)。
		const EditorIconRegistration* icon{ EditorIconRegistry::Get().Find(component.GetTypeInfo()) };
		if (!tracked && icon == nullptr)
		{
			ReleaseComponent(componentHandle); // 追跡していたが外れた(既存なら側面データも解放)
			return false;
		}

		ComponentRecord& record{ _components[componentHandle] }; // 既存 or 新規
		record.binder = tracked ? binder : nullptr;
		record.entityRaw = state.entityRaw;
		if (icon != nullptr)
		{
			SyncEditorIcon(record, *icon, state);
		}
		return true;
	}

	void RenderSceneBinder::SyncEditorIcon(ComponentRecord& record, const EditorIconRegistration& registration,
		const EntityRenderState& state)
	{
		const EditorIconDesc desc{ state.translation, registration.icon, registration.tint };
		if (record.icon == EditorIconHandle{})
		{
			record.icon = _editorIcons.AcquireIcon(desc);
			// アイコンにも GPU ピッキング ID を採番して entity と対応づける(クリック = entity 選択。
			// メッシュの pickingId とは別採番 = ID の解決先はどちらも同じ entity)。
			record.iconPickingId = _picking.Allocate(state.entityRaw);
			_editorIcons.SetPickingId(record.icon, record.iconPickingId);
		}
		else
		{
			_editorIcons.UpdateIcon(record.icon, desc); // transform 変更等の全部を上書きで吸収
		}
	}

	void RenderSceneBinder::ReleaseComponent(const uint64_t componentHandle)
	{
		const auto it{ _components.find(componentHandle) };
		if (it == _components.end())
		{
			return; // 未登録は no-op(冪等)
		}
		if (it->second.icon != EditorIconHandle{})
		{
			_editorIcons.ReleaseIcon(it->second.icon);
			_picking.Free(it->second.iconPickingId);
		}
		if (it->second.binder != nullptr)
		{
			it->second.binder->Release(ComponentHandle{ componentHandle });
		}
		_components.erase(it);
	}

	void RenderSceneBinder::RemoveEntity(EntityHandle id)
	{
		const auto it{ _entities.find(static_cast<uint64_t>(id)) };
		if (it == _entities.end())
		{
			return; // 未登録(描画対象を持たない entity / Reset 済み)は no-op(冪等)
		}
		if (CanWriteSceneNow())
		{
			RenderSceneWriteGate::NoteWrite(u8"RenderSceneBinder::RemoveEntity");
			for (const uint64_t componentHandle : it->second)
			{
				ReleaseComponent(componentHandle);
			}
		}
		else
		{
			// 同期点の窓の外: 描画シーンへは書かない。解放は次の同期点(FlushChangedEntities の先頭)。
			_pendingReleases.insert(_pendingReleases.end(), it->second.begin(), it->second.end());
		}
		_entities.erase(it); // 以後この entity は結線を持たない扱い(IsEntityBound = false)
	}

	void RenderSceneBinder::Reset()
	{
		// 全消し = 描画側の所有物の寿命操作。即時に行う(レベルロードの前提)代わりに、バリアの中で行う。
		const RenderSceneBarrierScope barrier{};
		RenderSceneWriteGate::NoteWrite(u8"RenderSceneBinder::Reset");
		_pendingReleases.clear(); // 下の ReleaseAll が全部外す
		// 繰り延べ中の選択は対象 entity ごと消える。資産イベントは**捨てない**(GPU 実体キャッシュの retire を
		// 含む = 捨てると旧世代が bridge に残る。次の flush で影響 entity 0 件として適用される)。
		_pendingSelection.clear();
		_hasPendingSelection = false;
		for (auto& [componentHandle, record] : _components)
		{
			if (record.icon != EditorIconHandle{})
			{
				_editorIcons.ReleaseIcon(record.icon);
			}
		}
		for (const std::unique_ptr<IComponentRenderBinder>& binder : _binders)
		{
			if (binder)
			{
				binder->ReleaseAll();
			}
		}
		_components.clear();
		_entities.clear();
		_picking.Clear(); // 採番カウンタは進めたまま(ID 再利用による誤ピックを避ける)
		ApplyPendingCommands(); // ReleaseAll が積んだ Remove を流す(全消しは即時 = レベルロードの前提)
	}

	bool RenderSceneBinder::IsEntityBound(EntityHandle id) const
	{
		return _entities.find(static_cast<uint64_t>(id)) != _entities.end();
	}

	void RenderSceneBinder::BeginFrame(const uint64_t frameIndex, const ISkinnedPoseSource* animation,
		const SkinnedLodView& lodView, const SyncPointApply apply)
	{
		// フレーム駆動側が描画より前に呼ぶ同期点の一部(FlushChangedEntities と同じ窓)。
		const RenderSceneSyncWindowScope syncWindow{};

		// サンプラ設定(r.Material.MaxAnisotropy)の変更: 破棄された結線を使う entity を Reloaded と同じ経路で
		// 引き直す(ホットリロードと同形。結線を捨てるだけで済み、アセットの再ロードは無い)。
		std::vector<Guid>& invalidated{ _invalidatedMaterialsScratch };
		invalidated.clear();
		_bridge.CollectMaterialSamplerChanges(invalidated);
		if (!invalidated.empty())
		{
			std::vector<RenderAssetChange> changes;
			changes.reserve(invalidated.size());
			for (const Guid& guid : invalidated)
			{
				changes.push_back(RenderAssetChange{ RenderAssetChange::Kind::Reloaded, guid, ResMaterial::kTypeId });
			}
			ResyncAffectedEntities(Span<const RenderAssetChange>{ changes.data(), changes.size() });
		}

		// Material Parameter Collection の値(スクリプトの書き換え)を GPU 側の正本へ写す(コピーは CollectNode の Flush)。
		_bridge.SyncMaterialParameterCollections();
		// Dynamic Material Instance の値(スクリプトの Set*ParameterValue)と、使っているテクスチャが使えるようになった個体
		// (印)を登録済みブロックへその場で写す。描画側の写しが変わった材質は Reloaded と同じ経路で entity を引き直す
		// (結線は捨てない = Resolve はキャッシュの新しい値を返す。DynamicMaterialInstance.md §5)。
		std::vector<Guid>& dynamicChanged{ _invalidatedMaterialsScratch };
		dynamicChanged.clear();
		_bridge.SyncDynamicMaterials(dynamicChanged);
		if (!dynamicChanged.empty())
		{
			std::vector<RenderAssetChange> changes;
			changes.reserve(dynamicChanged.size());
			for (const Guid& guid : dynamicChanged)
			{
				changes.push_back(RenderAssetChange{ RenderAssetChange::Kind::Reloaded, guid, ResMaterial::kTypeId });
			}
			ResyncAffectedEntities(Span<const RenderAssetChange>{ changes.data(), changes.size() });
		}

		RenderFrameContext frame{};
		frame.frameIndex = frameIndex;
		frame.animation = animation;
		frame.lodView = lodView;
		// スキニングの入力: binder は描画シーンへ書かず、求めた値をここへ積む。
		_pendingSkinFrame.Clear();
		_pendingSkinFrame.sceneEpoch = _scene.Epoch();
		frame.skinFrame = &_pendingSkinFrame;
		for (const std::unique_ptr<IComponentRenderBinder>& binder : _binders)
		{
			if (binder)
			{
				binder->BeginFrame(frame);
			}
		}
		if (apply == SyncPointApply::Immediate)
		{
			// プレビュー・テスト・ツール: その場で書く(同じ窓の中)。
			const RenderChainWorkScope renderSideWork{ u8"RenderSceneBinder::ApplySkinFrame" };
			(void)ApplySkinFrame(_scene, _pendingSkinFrame);
			_pendingSkinFrame.Clear();
		}
		// Deferred: 積んだまま残す。フレーム駆動側が TakePendingSkinFrame → フレームパケット → ApplySkinFrame。
	}

	bool RenderSceneBinder::TakePendingSkinFrame(SkinFrameUpdate& out)
	{
		if (!_pendingSkinFrame.valid)
		{
			return false;
		}
		out = std::move(_pendingSkinFrame);
		_pendingSkinFrame = SkinFrameUpdate{};
		return true;
	}

	uint64_t RenderSceneBinder::ResolvePickingId(const uint32_t pickingId) const
	{
		return _picking.Resolve(pickingId);
	}

	void RenderSceneBinder::SetSelectedEntities(Span<const uint64_t> entityRaws)
	{
		// 要求は FrameBegin(エディタメッセージの pump)から届く。フラグの書き込みは同期点まで繰り延べる
		// (後勝ち。同フレームの flush が変更リストの後に適用する = 同フレームに生成された entity にも効く)。
		_pendingSelection.assign(entityRaws.begin(), entityRaws.end());
		_hasPendingSelection = true;
	}

	void RenderSceneBinder::ApplyPendingSelection()
	{
		if (!_hasPendingSelection)
		{
			return;
		}
		_hasPendingSelection = false;
		const Span<const uint64_t> entityRaws{ _pendingSelection.data(), _pendingSelection.size() };

		// 選択セットの差し替え(複数選択)。全解除 → 指定 entity の binding/アイコンへフラグを立てる。
		// (コンポーネントギズモの選択強調は WorldDebugVisualizer(Engine)側 = ここでは扱わない)
		_editorIcons.ClearSelection();
		for (const std::unique_ptr<IComponentRenderBinder>& binder : _binders)
		{
			if (binder)
			{
				binder->ClearSelection();
			}
		}
		uint32_t flagged{ 0 };
		for (const uint64_t raw : entityRaws)
		{
			const auto entityIt{ _entities.find(raw) };
			if (entityIt == _entities.end())
			{
				continue; // 描画結線の無い entity は選択表示なし
			}
			for (const uint64_t componentHandle : entityIt->second)
			{
				const auto it{ _components.find(componentHandle) };
				if (it == _components.end())
				{
					continue;
				}
				if (it->second.binder != nullptr)
				{
					it->second.binder->SetSelected(ComponentHandle{ componentHandle }, true);
					++flagged;
				}
				if (it->second.icon != EditorIconHandle{})
				{
					_editorIcons.SetSelected(it->second.icon, true); // アイコンも選択アウトライン対象
					++flagged;
				}
			}
		}
		ZEN_LOG(LogRenderSceneBinder, Info, u8"[Selection] {In} 件中 {Flagged} 件の binding へ選択フラグ",
			entityRaws.size(), flagged);
	}
}
