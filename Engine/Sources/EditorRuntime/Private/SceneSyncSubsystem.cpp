#include <ZnEditorRuntime/SceneSyncSubsystem.h>

#include "SceneSyncWorldApplier.h"

#include <ZnCore/Console/Console.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnEditorRuntime/EditorCameraSpeed.h>               // camera.speed の変化検出(エディタへ通知)
#include <ZnEditorRuntime/EditorEngine.h>
#include <ZnEditorRuntime/EditorLinkMessages.h>              // 型付き IPC ペイロード宣言(単一真実)
#include <ZnEditorRuntime/EditorLinkSubsystem.h>
#include <ZnEditorRuntime/EditorRuntime.products.generated.h> // ProductTraits(バージョンハッシュ)
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResTerrain.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Components/TerrainComponent.h>
#include <ZnEngine/Foliage/FoliageScatter.h> // TerrainHeightSampler(クエリ層が無いヘッドレス時の AABB 退避用)
#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h> // 床スナップの問い合わせ先(編集中も立っている静的ボディ。Collision.md §3-8)
#include <ZnEngine/Debug/ComponentVisualizer.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/Gameplay/WorldGameSettings.h> // 起動構成(SceneGameSettingsMsg の書き先)
#include <ZnRenderCore/TransformGizmo.h>
#include <ZnRenderIntegration/RenderSceneBinder.h>

#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogSceneSync, Info, All);

		// blob 内 UTF-8(非所有 view)→ applier が取る std::string。
		[[nodiscard]] std::string ToStdString(const std::u8string_view text)
		{
			return std::string{ reinterpret_cast<const char*>(text.data()), text.size() };
		}
	}

	SceneSyncSubsystem::SceneSyncSubsystem(EditorEngine& editor, World& world, ResourceManager& resources,
		RenderSceneBinder& renderBinding, TickScheduler& tickScheduler)
		: EditorSubsystem{ editor }
		, _world{ world }
		, _resources{ resources }
		, _renderBinding{ renderBinding }
		, _tickScheduler{ tickScheduler }
	{
	}

	SceneSyncSubsystem::~SceneSyncSubsystem() = default;

	void SceneSyncSubsystem::DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const
	{
		builder.Required<EditorLinkSubsystem>(); // 受信ポンプの供給元
	}

	void SceneSyncSubsystem::Initialize(EditorSubsystemCollection& collection)
	{
		_link = &collection.GetRequired<EditorLinkSubsystem>();
		_applier = std::make_unique<SceneSyncWorldApplier>(_world, _resources, &_renderBinding);
		RegisterMessageHandlers();

		_pumpTick.BindLambda([this](const TickInfo&)
		{
			// 配置ギズモ(コンポーネント可視化)はエディタが繋がって編集しているときだけ出す。
			WorldDebugVisualizer::Get().SetEditorAttached(
				_link != nullptr && _link->IsConnected() && _link->ReceivesSceneFromEditor());
			PumpMessages();
		});
		_pumpTick.SetGroup(TickGroup::FrameBegin);
		_pumpTick.SetDebugName(u8"SceneSync.Pump");
		_tickScheduler.Register(_pumpTick);

		_gizmoFollowTick.BindLambda([this](const TickInfo&) { FollowSelection(); });
		_gizmoFollowTick.SetGroup(TickGroup::PreRender);
		_gizmoFollowTick.SetDebugName(u8"SceneSync.GizmoFollow");
		_tickScheduler.Register(_gizmoFollowTick);

		_gizmoWriteBackTick.BindLambda([this](const TickInfo& tick) { WriteBackGizmoDrag(tick.deltaSeconds); });
		_gizmoWriteBackTick.SetGroup(TickGroup::PostRender);
		_gizmoWriteBackTick.SetDebugName(u8"SceneSync.GizmoWriteBack");
		_tickScheduler.Register(_gizmoWriteBackTick);
	}

	void SceneSyncSubsystem::Deinitialize()
	{
		_tickScheduler.Unregister(_gizmoWriteBackTick);
		_tickScheduler.Unregister(_gizmoFollowTick);
		_tickScheduler.Unregister(_pumpTick);
		_applier.reset();
		_link = nullptr;
	}

	uint64_t SceneSyncSubsystem::ToEditorId(uint64_t nativeRaw) const
	{
		return _applier != nullptr ? _applier->ToEditorId(nativeRaw) : 0;
	}

	uint64_t SceneSyncSubsystem::ToEditorComponentId(const ComponentHandle component) const
	{
		return _applier != nullptr ? _applier->ToEditorComponentId(component) : 0;
	}

	namespace
	{
		// ワールド AABB の合成(min/max は Windows マクロと衝突するため std:: を使わず素の比較)。
		struct WorldAabb final
		{
			bool any{ false };
			Vector3f mn{ 0.0f, 0.0f, 0.0f };
			Vector3f mx{ 0.0f, 0.0f, 0.0f };

			void Include(const Vector3f& p)
			{
				if (!any)
				{
					mn = p;
					mx = p;
					any = true;
					return;
				}
				const auto minf{ [](float a, float b) { return a < b ? a : b; } };
				const auto maxf{ [](float a, float b) { return a > b ? a : b; } };
				mn = Vector3f{ minf(mn.GetX(), p.GetX()), minf(mn.GetY(), p.GetY()), minf(mn.GetZ(), p.GetZ()) };
				mx = Vector3f{ maxf(mx.GetX(), p.GetX()), maxf(mx.GetY(), p.GetY()), maxf(mx.GetZ(), p.GetZ()) };
			}
		};

		/**
		* meshComponent(nullptr 可)のワールド AABB を out へ合成する。静的メッシュはローカル AABB の 8 隅をワールドへ変換
		* (WorldTransform の点変換規則: t + R*(S⊙p))、メッシュ未解決/非メッシュは位置だけ含める。
		* メッシュの箱を含めたら true(点だけなら false)。
		*/
		bool IncludeMeshWorldAabb(const StaticMeshComponent* meshComponent, const WorldTransform& xf, WorldAabb& out)
		{
			const ResStaticMesh* mesh{
				(meshComponent != nullptr && meshComponent->Mesh()) ? meshComponent->Mesh().Get() : nullptr };
			if (mesh == nullptr)
			{
				out.Include(xf.translation);
				return false;
			}
			const Vector3f lo{ mesh->BoundsMin() };
			const Vector3f hi{ mesh->BoundsMax() };
			for (int corner{ 0 }; corner < 8; ++corner)
			{
				const Vector3f local{
					(corner & 1) ? hi.GetX() : lo.GetX(),
					(corner & 2) ? hi.GetY() : lo.GetY(),
					(corner & 4) ? hi.GetZ() : lo.GetZ() };
				const Vector3f scaled{
					local.GetX() * xf.scale.GetX(), local.GetY() * xf.scale.GetY(), local.GetZ() * xf.scale.GetZ() };
				out.Include(xf.translation + xf.rotation.RotateVector(scaled));
			}
			return true;
		}

		/** entity の最初の StaticMeshComponent で <see cref="IncludeMeshWorldAabb"/>(無ければ位置だけ)。 */
		bool IncludeEntityWorldAabb(Entity& entity, const WorldTransform& xf, WorldAabb& out)
		{
			return IncludeMeshWorldAabb(entity.FindComponentByType<StaticMeshComponent>(), xf, out);
		}
	}

	bool SceneSyncSubsystem::ComputeSelectionBounds(Vector3f& outCenter, float& outRadius) const
	{
		WorldAabb box{};
		for (const uint64_t raw : _selectedNatives)
		{
			if (raw == 0)
			{
				continue;
			}
			Entity* entity{ _world.GetEntity(EntityHandle{ raw }) };
			if (entity == nullptr)
			{
				continue;
			}
			const WorldTransform xf{ ComputeWorldTransform(_world, EntityHandle{ raw }) };
			IncludeEntityWorldAabb(*entity, xf, box);
		}

		if (!box.any)
		{
			return false;
		}
		outCenter = (box.mn + box.mx) * 0.5f;
		const Vector3f extent{ (box.mx - box.mn) * 0.5f };
		outRadius = std::sqrt(
			extent.GetX() * extent.GetX() + extent.GetY() * extent.GetY() + extent.GetZ() * extent.GetZ());
		return true;
	}

	bool SceneSyncSubsystem::HasSelectedAncestor(const Entity& entity) const
	{
		for (EntityHandle parent{ entity.GetParent() }; !(parent == EntityHandle{});)
		{
			const uint64_t parentRaw{ static_cast<uint64_t>(parent) };
			for (const uint64_t selected : _selectedNatives)
			{
				if (selected == parentRaw)
				{
					return true;
				}
			}
			const Entity* parentEntity{ _world.GetEntity(parent) };
			if (parentEntity == nullptr)
			{
				break;
			}
			parent = parentEntity->GetParent();
		}
		return false;
	}

	uint32_t SceneSyncSubsystem::SnapSelectionToFloor()
	{
		const auto isSelected{ [this](const uint64_t raw)
			{
				for (const uint64_t selected : _selectedNatives)
				{
					if (selected == raw)
					{
						return true;
					}
				}
				return false;
			} };

		// 床の問い合わせ先 = World の物理(編集中も静的ボディは立っている。Collision.md §3-8。地形/メッシュ/プリミティブに三角形精度で
		// 当たる)。結線を同期点まで進めてから問い合わせる(編集直後の姿勢を反映)。無い(ヘッドレス)場合は AABB 近似へ退避する。
		WorldPhysicsAttachment* query{ _world.Subsystems().Get<WorldPhysicsAttachment>() };
		if (query != nullptr)
		{
			query->SyncBindings();
		}

		// 除外 = 選択とその子孫(一緒に動くので床にならない)。選択 Entity から子孫を再帰列挙する
		// (選択済みの子孫は自分の番で列挙するので飛ばす = 1 Entity 1 回)。
		std::vector<uint64_t> excluded{};
		const auto addDescendants{ [&](const Entity& entity, const auto& self) -> void
			{
				for (const EntityHandle child : entity.GetChildren())
				{
					const uint64_t childRaw{ static_cast<uint64_t>(child) };
					const Entity* childEntity{ _world.GetEntity(child) };
					if (childEntity == nullptr || isSelected(childRaw))
					{
						continue;
					}
					excluded.push_back(childRaw);
					self(*childEntity, self);
				}
			} };
		for (const uint64_t raw : _selectedNatives)
		{
			const Entity* entity{ raw != 0 ? _world.GetEntity(EntityHandle{ raw }) : nullptr };
			if (entity == nullptr)
			{
				continue;
			}
			excluded.push_back(raw);
			addDescendants(*entity, addDescendants);
		}

		// AABB 退避の床候補(クエリ層があるなら不要: 表示状態はレイヤで絞る)。型索引で地形 / 静的メッシュを引き、
		// owner が除外(選択とその子孫)か非表示なら外す。Entity 単位(その Entity の最初の個体だけ。元の全走査と同じ集合)。
		struct TerrainCandidate final
		{
			const ResTerrain* terrain{ nullptr };
			Vector3f translation{};
		};
		std::vector<WorldAabb> meshes{};
		std::vector<TerrainCandidate> terrains{};
		if (query == nullptr)
		{
			const auto isFloorCandidate{ [&](const Entity& owner)
				{
					return owner.IsVisibleInHierarchy()
						&& !isSelected(static_cast<uint64_t>(owner.GetId())) && !HasSelectedAncestor(owner);
				} };
			for (TerrainComponent* terrainComponent : _world.ComponentsOf<TerrainComponent>())
			{
				Entity* owner{ _world.GetEntity(terrainComponent->GetOwner()) };
				if (owner == nullptr || terrainComponent != owner->FindComponentByType<TerrainComponent>()
					|| !isFloorCandidate(*owner))
				{
					continue;
				}
				const ResTerrain* terrain{ terrainComponent->Terrain() ? terrainComponent->Terrain().Get() : nullptr };
				if (terrain != nullptr && terrain->IsLoaded())
				{
					terrains.push_back(TerrainCandidate{
						terrain, ComputeWorldTransform(_world, owner->GetId()).translation });
				}
			}
			for (StaticMeshComponent* meshComponent : _world.ComponentsOf<StaticMeshComponent>())
			{
				Entity* owner{ _world.GetEntity(meshComponent->GetOwner()) };
				if (owner == nullptr || meshComponent != owner->FindComponentByType<StaticMeshComponent>()
					|| !isFloorCandidate(*owner))
				{
					continue;
				}
				if (owner->FindComponentByType<TerrainComponent>() != nullptr)
				{
					continue; // 地形を持つ Entity は地形として扱う(メッシュの箱は床にしない)
				}
				WorldAabb box{};
				if (IncludeMeshWorldAabb(meshComponent, ComputeWorldTransform(_world, owner->GetId()), box))
				{
					meshes.push_back(box);
				}
			}
		}

		constexpr float kEpsilon{ 1.0e-4f };

		// クエリ層: 対象の上端から真下へレイを落とす(中心 + 底面 4 隅 + 4 辺中点)。レイは形状スイープと
		// 違い「開始時点で壁にめり込んでいる」誤ヒットが無く(裏面は無視される)、複数本で段差の縁にも耐える。
		// 対象の上端より上の面(天井/屋根)は開始点より上なので当たらない=「上端以下の面」の規則と同じ。
		const auto findFloorByQuery{ [&](const WorldAabb& target, float& outFloorY)
			{
				const WorldPhysicsAttachment::QueryFilter filter{ .includeVisible = true, .includeHidden = false,
					.excludeEntities = Span<const uint64_t>{ excluded.data(), excluded.size() }, .surfaces = true };
				constexpr float kStartLift{ 0.01f };   // 上端ぴったりだと上端に接する面を取りこぼす
				constexpr float kMaxDrop{ 10000.0f };  // これより下に床が無ければ「床なし」
				const float startY{ target.mx.GetY() + kStartLift };
				const float maxDistance{ (target.mx.GetY() - target.mn.GetY()) + kStartLift + kMaxDrop };
				const float cx{ (target.mn.GetX() + target.mx.GetX()) * 0.5f };
				const float cz{ (target.mn.GetZ() + target.mx.GetZ()) * 0.5f };
				const float points[9][2]{
					{ cx, cz },
					{ target.mn.GetX(), target.mn.GetZ() }, { target.mx.GetX(), target.mn.GetZ() },
					{ target.mn.GetX(), target.mx.GetZ() }, { target.mx.GetX(), target.mx.GetZ() },
					{ cx, target.mn.GetZ() }, { cx, target.mx.GetZ() },
					{ target.mn.GetX(), cz }, { target.mx.GetX(), cz } };
				bool found{ false };
				for (const auto& point : points)
				{
					WorldPhysicsAttachment::QueryHit hit{};
					if (query->CastRay(Vector3f{ point[0], startY, point[1] }, Vector3f{ 0.0f, -1.0f, 0.0f },
						maxDistance, filter, hit))
					{
						const float y{ hit.position.GetY() };
						if (!found || y > outFloorY)
						{
							outFloorY = y;
							found = true;
						}
					}
				}
				return found;
			} };

		// AABB 退避: 「対象の上端以下」の面だけ候補にし、最も高い面を採る(精度は AABB 止まり)。
		const auto findFloorByAabb{ [&](const WorldAabb& target, float& outFloorY)
			{
				bool found{ false };
				const auto consider{ [&](const float y)
					{
						if (y <= target.mx.GetY() + kEpsilon && (!found || y > outFloorY))
						{
							outFloorY = y;
							found = true;
						}
					} };
				for (const WorldAabb& b : meshes)
				{
					const bool overlapXz{
						b.mn.GetX() <= target.mx.GetX() && b.mx.GetX() >= target.mn.GetX()
						&& b.mn.GetZ() <= target.mx.GetZ() && b.mx.GetZ() >= target.mn.GetZ() };
					if (overlapXz)
					{
						consider(b.mx.GetY());
					}
				}
				for (const TerrainCandidate& candidate : terrains)
				{
					const TerrainHeightSampler sampler{ *candidate.terrain, candidate.translation };
					if (!sampler.IsValid())
					{
						continue;
					}
					const float cx{ (target.mn.GetX() + target.mx.GetX()) * 0.5f };
					const float cz{ (target.mn.GetZ() + target.mx.GetZ()) * 0.5f };
					const float points[5][2]{
						{ cx, cz },
						{ target.mn.GetX(), target.mn.GetZ() },
						{ target.mx.GetX(), target.mn.GetZ() },
						{ target.mn.GetX(), target.mx.GetZ() },
						{ target.mx.GetX(), target.mx.GetZ() } };
					for (const auto& point : points)
					{
						float y{ 0.0f };
						if (sampler.Height(point[0], point[1], y))
						{
							consider(y);
						}
					}
				}
				return found;
			} };

		uint32_t moved{ 0 };
		for (const uint64_t raw : _selectedNatives)
		{
			if (raw == 0)
			{
				continue;
			}
			Entity* entity{ _world.GetEntity(EntityHandle{ raw }) };
			TransformComponent* transform{
				entity != nullptr ? entity->FindComponentByType<TransformComponent>() : nullptr };
			if (transform == nullptr || HasSelectedAncestor(*entity))
			{
				continue; // ギズモのドラッグ対象と同じ集合(選択済み祖先が動けば子は追従する)
			}
			const WorldTransform world{ ComputeWorldTransform(_world, EntityHandle{ raw }) };
			WorldAabb target{};
			IncludeEntityWorldAabb(*entity, world, target);

			float floorY{ 0.0f };
			const bool found{ query != nullptr ? findFloorByQuery(target, floorY) : findFloorByAabb(target, floorY) };
			if (!found)
			{
				ZEN_LOG(LogSceneSync, Info, u8"[SnapToFloor] entity {Id}: 直下に床が無い — 移動しない", raw);
				continue;
			}
			const float delta{ floorY - target.mn.GetY() };
			if (delta > -kEpsilon && delta < kEpsilon)
			{
				continue; // 既に接地
			}

			// ギズモ操作と同じ Begin(移動前)→書き戻し→Commit の順。エディタ側は同フレームの Commit 群を
			// 1 Undo にまとめる(GizmoTransformSyncContribution)。
			SendGizmoTransform(raw, *transform, GizmoTransformPhase::Begin);
			WorldTransform next{ world };
			next.translation = Vector3f{
				world.translation.GetX(), world.translation.GetY() + delta, world.translation.GetZ() };
			const WorldTransform parentWorld{ ComputeWorldTransform(_world, entity->GetParent()) };
			const WorldTransform local{ ToLocalTransform(parentWorld, next) };
			transform->SetLocalTransform(local.translation, local.rotation, local.scale);
			SendGizmoTransform(raw, *transform, GizmoTransformPhase::Commit);
			++moved;
		}
		return moved;
	}

	bool SceneSyncSubsystem::IsReadyForPlay() const noexcept
	{
		// シーンを受け取らない立場(Standalone 等のゲーム実行)は待たない — エディタは編集ビューポートにしか
		// スナップショットを流さないので、待つと永久に Play が始まらない。
		return _link == nullptr || !_link->IsConnected() || !_link->ReceivesSceneFromEditor() || _snapshotComplete;
	}

	bool SceneSyncSubsystem::ReceivesSceneFromEditor() const noexcept
	{
		return _link != nullptr && _link->IsConnected() && _link->ReceivesSceneFromEditor();
	}

	void SceneSyncSubsystem::RegisterMessageHandlers()
	{
		// 自分が扱うメッセージ型だけを登録する(中央 switch は無い)。ハンドラは Open 済みの
		// 型付き root を受け取る = version 不一致/破損は dispatcher 側で弾かれている。
		EditorMessageDispatcher& messages{ _link->Messages() };

		//--- シーン同期 op(エディタが唯一の書き手。順序は TCP+受信キューが保証)---
		messages.Register<SceneBeginLoadMsg>([this](const SceneBeginLoadMsg&, const ProductView<SceneBeginLoadMsg>&)
			{
				_snapshotComplete = false; // 受け終えるまで Play を始めない(起動構成もこの中で届く)
				_applier->BeginLoad(); // level guid は現状スナップショット単位のため未使用
			});
		messages.Register<SceneEndLoadMsg>([this](const SceneEndLoadMsg&, const ProductView<SceneEndLoadMsg>&)
			{
				_applier->EndLoad();
				_snapshotComplete = true;
			});
		messages.Register<SceneGameSettingsMsg>(
			[this](const SceneGameSettingsMsg& msg, const ProductView<SceneGameSettingsMsg>& view)
			{
				// 起動構成はエディタの World に置く(Play 開始時に game world へ写る)。
				if (WorldGameSettings* const settings{ _world.Subsystems().Get<WorldGameSettings>() })
				{
					settings->levelChoice = msg.levelExperienceChoice <= static_cast<uint8_t>(ExperienceChoice::None)
						? static_cast<ExperienceChoice>(msg.levelExperienceChoice)
						: ExperienceChoice::Inherit;
					settings->levelExperience = msg.levelExperience;
					settings->projectExperience = msg.projectExperience;
					const std::u8string_view rules{ view.ResolveOr(msg.projectDefaultRules) };
					settings->projectDefaultRules = String{ StringView{ rules.data(), rules.size() } };
					// 衝突チャネル/プリセット(CollisionChannels.md)。結線済みのボディには効かない(次の結線から)。
					settings->collisionChannels.clear();
					for (const SceneCollisionChannelEntry& channel : view.ResolveOr(msg.collisionChannels))
					{
						const std::u8string_view name{ view.ResolveOr(channel.name) };
						settings->collisionChannels.push_back(CollisionChannelDefinition{
							channel.bit, String{ StringView{ name.data(), name.size() } }, channel.defaultResponse });
					}
					settings->collisionPresets.clear();
					for (const SceneCollisionPresetEntry& preset : view.ResolveOr(msg.collisionPresets))
					{
						const std::u8string_view name{ view.ResolveOr(preset.name) };
						settings->collisionPresets.push_back(CollisionPresetDefinition{
							String{ StringView{ name.data(), name.size() } }, preset.objectChannel, preset.responses });
					}
					ZEN_LOG(LogSceneSync, Info, u8"[GameSettings] 起動構成を受信: 衝突チャネル {Channels} 件 / プリセット {Presets} 件",
						settings->collisionChannels.size(), settings->collisionPresets.size());
				}
			});
		messages.Register<SceneSpawnMsg>([this](const SceneSpawnMsg& msg, const ProductView<SceneSpawnMsg>& view)
			{
				_applier->Spawn(msg.entityId, msg.parentId, msg.index, ToStdString(view.ResolveOr(msg.name)), msg.visible != 0);
			});
		messages.Register<SceneDestroyMsg>([this](const SceneDestroyMsg& msg, const ProductView<SceneDestroyMsg>&)
			{
				_applier->Destroy(msg.entityId);
			});
		messages.Register<SceneRenameMsg>([this](const SceneRenameMsg& msg, const ProductView<SceneRenameMsg>& view)
			{
				_applier->Rename(msg.entityId, ToStdString(view.ResolveOr(msg.name)));
			});
		messages.Register<SceneReparentMsg>([this](const SceneReparentMsg& msg, const ProductView<SceneReparentMsg>&)
			{
				_applier->Reparent(msg.entityId, msg.parentId, msg.index);
			});
		messages.Register<SceneSetVisibilityMsg>([this](const SceneSetVisibilityMsg& msg, const ProductView<SceneSetVisibilityMsg>&)
			{
				_applier->SetVisibility(msg.entityId, msg.visible != 0, msg.editorHidden != 0);
			});
		messages.Register<SceneAttachComponentMsg>(
			[this](const SceneAttachComponentMsg& msg, const ProductView<SceneAttachComponentMsg>& view)
			{
				const Span<const uint8_t> fields{ view.ResolveOr(msg.fields) };
				_applier->AttachComponent(msg.entityId, ToStdString(view.ResolveOr(msg.componentTypeName)),
					Span<const std::byte>{ reinterpret_cast<const std::byte*>(fields.data()), fields.size() }, msg.componentId);
			});
		messages.Register<SceneDetachComponentMsg>(
			[this](const SceneDetachComponentMsg& msg, const ProductView<SceneDetachComponentMsg>& view)
			{
				_applier->DetachComponent(msg.entityId, ToStdString(view.ResolveOr(msg.componentTypeName)), msg.componentId);
			});
		messages.Register<SceneEntityReadyMsg>([this](const SceneEntityReadyMsg& msg, const ProductView<SceneEntityReadyMsg>&)
			{
				_applier->EntityReady(msg.entityId);
			});
		messages.Register<SceneRegisterAssetPathMsg>(
			[this](const SceneRegisterAssetPathMsg& msg, const ProductView<SceneRegisterAssetPathMsg>& view)
			{
				_applier->RegisterAssetPath(msg.asset, view.ResolveOr(msg.absolutePath));
			});

		//--- コンソール実行(結果はログ転送でエディタへ戻る)---
		messages.Register<ConsoleCommandMsg>(
			[this](const ConsoleCommandMsg& msg, const ProductView<ConsoleCommandMsg>& view)
			{
				const std::u8string_view commandLine{ view.ResolveOr(msg.commandLine) };
				const String result{ ConsoleRegistry::Get().Execute(
					StringView{ commandLine.data(), commandLine.size() }) };
				ZEN_LOG(LogSceneSync, Info, u8"[Console] {Result}", result.GetData());
				// requestId 付き(console.exec)には結果を同じ id で返す(ログ差分に頼らない相関)。
				if (msg.requestId != 0 && _link != nullptr)
				{
					const uint64_t requestId{ msg.requestId };
					_link->Send<ConsoleCommandResultMsg>([&](ProductBlobBuilder<ConsoleCommandResultMsg>& builder)
						{
							builder.Root().requestId = requestId;
							builder.Root().ok = 1;
							const StringView view{ result };
							builder.Root().text = builder.AppendString(std::u8string_view{ view.GetData(), view.Len() });
						});
				}
			});

		//--- 選択セット(アウトライン+ギズモのアンカー)---
		messages.Register<SetSelectionMsg>([this](const SetSelectionMsg& msg, const ProductView<SetSelectionMsg>& view)
			{
				ApplySelection(view.ResolveOr(msg.entityIds));
			});

		//--- ギズモ共有状態(双方向 LWW のエディタ → ランタイム便)---
		messages.Register<SetGizmoStateMsg>([this](const SetGizmoStateMsg& msg, const ProductView<SetGizmoStateMsg>&)
			{
				if (TransformGizmo::Get().IsDragging())
				{
					// 操作中は TransformGizmo が変更を拒否する — 保留してドラッグ終了後に適用(SyncGizmoState)。
					_hasPendingGizmoState = true;
					_pendingGizmoMode = msg.mode;
					_pendingGizmoSpace = msg.space;
					return;
				}
				TransformGizmo::Get().SetMode(static_cast<GizmoMode>(msg.mode));
				TransformGizmo::Get().SetSpace(static_cast<GizmoSpace>(msg.space));
				// 適用値を「送受済み」として記録=watcher がエコーバックしない。
				_lastGizmoMode = msg.mode;
				_lastGizmoSpace = msg.space;
			});
	}

	void SceneSyncSubsystem::ApplySelection(const Span<const uint64_t> editorIds)
	{
		// wire はエディタ採番 id。World/binder はネイティブ EntityHandle なので越境変換する
		// (未知 id = 0 は SetSelectedEntities 側で自然にスキップされる)。
		std::vector<uint64_t> entityRaws{ editorIds.begin(), editorIds.end() };
		for (uint64_t& raw : entityRaws)
		{
			raw = _applier->ToNativeRaw(raw);
		}
		_renderBinding.SetSelectedEntities(Span<const uint64_t>{ entityRaws.data(), entityRaws.size() });
		// コンポーネント可視化(範囲の表示は選択中だけ)の選択セットも同じ場所で差し替える。
		WorldDebugVisualizer::Get().SetSelectedEntities(
			Span<const uint64_t>{ entityRaws.data(), entityRaws.size() });
		ZEN_LOG(LogSceneSync, Info, u8"[Selection] エディタから選択セットを受信: {Count} 件",
			static_cast<int32_t>(entityRaws.size()));
		_selectedNatives = std::move(entityRaws); // 複数選択ドラッグの対象セット

		// ギズモ連動: 末尾(=最後に選択された)から Transform を持つ entity をアンカーにする。
		_gizmoTargetNative = 0;
		for (auto it = _selectedNatives.rbegin(); it != _selectedNatives.rend(); ++it)
		{
			if (*it == 0)
			{
				continue;
			}
			Entity* entity{ _world.GetEntity(EntityHandle{ *it }) };
			TransformComponent* transform{
				entity != nullptr ? entity->FindComponentByType<TransformComponent>() : nullptr };
			if (transform != nullptr)
			{
				_gizmoTargetNative = *it;
				// ギズモは**ワールド空間**で表示する(子エンティティは親の transform が乗る)。
				const WorldTransform world{ ComputeWorldTransform(_world, EntityHandle{ *it }) };
				TransformGizmo::Get().SetPosition(world.translation);
				TransformGizmo::Get().SetRotation(world.rotation);
				TransformGizmo::Get().SetScale(world.scale);
				break;
			}
		}
		TransformGizmo::Get().SetVisible(_gizmoTargetNative != 0);
	}

	void SceneSyncSubsystem::PumpMessages()
	{
		// 受信キューを drain し、登録済みハンドラへ配送するだけ(型ごとの分岐は dispatcher が持つ)。
		EditorRuntimeMessage message{};
		while (_link->TryDequeue(message))
		{
			const Span<const std::byte> payload{ message.payload.data(), message.payload.size() };
			if (!_link->Messages().Dispatch(message.typeKey, payload))
			{
				// 受け手なし = 送り手が新しい(未実装メッセージ)/ レイアウト不一致 = 破損扱いで破棄。
				ZEN_LOG(LogSceneSync, Warning,
					u8"メッセージを破棄しました(typeKey={Key} 未登録またはレイアウト不一致)",
					static_cast<uint32_t>(message.typeKey));
			}
		}
	}

	void SceneSyncSubsystem::SyncGizmoState()
	{
		TransformGizmo& gizmo{ TransformGizmo::Get() };

		// エディタからの保留状態(ドラッグ中に届いた分)をドラッグ終了後に適用する。
		if (_hasPendingGizmoState && !gizmo.IsDragging())
		{
			gizmo.SetMode(static_cast<GizmoMode>(_pendingGizmoMode));
			gizmo.SetSpace(static_cast<GizmoSpace>(_pendingGizmoSpace));
			_lastGizmoMode = _pendingGizmoMode;
			_lastGizmoSpace = _pendingGizmoSpace;
			_hasPendingGizmoState = false;
		}

		// ローカル変更(W/E/R/X キー・コンソール gizmo.space)の検出 → エディタへ送信。
		// エディタから適用した値は上で _last* に記録済みなのでエコーしない。
		const auto mode{ static_cast<uint8_t>(gizmo.Mode()) };
		const auto space{ static_cast<uint8_t>(gizmo.Space()) };
		if (mode != _lastGizmoMode || space != _lastGizmoSpace)
		{
			_lastGizmoMode = mode;
			_lastGizmoSpace = space;
			GizmoStateChangedMsg state{};
			state.mode = mode;
			state.space = space;
			_link->Send(state);
		}

		// カメラ速度段階(RMB+ホイール・コンソール camera.speed)。エディタ発の変更も CVar 経由で入り、
		// ここで検出して送り返すが、エディタ側は同値なら無視する(エコーは 1 往復で止まる)。
		const uint8_t cameraSpeed{ GetCameraSpeedLevel() };
		if (cameraSpeed != _lastCameraSpeed)
		{
			_lastCameraSpeed = cameraSpeed;
			CameraSpeedChangedMsg changed{};
			changed.level = cameraSpeed;
			_link->Send(changed);
		}
	}

	void SceneSyncSubsystem::FollowSelection()
	{
		// 共有状態の同期は選択の有無に関係なく毎フレーム(このティックがギズモ Update の前で最適)。
		SyncGizmoState();

		// ギズモ対象の差し替え(スプラインの点など): 持っている間は entity への追従をやめて差し替え側へ回す。
		// 手放した瞬間だけ、表示を選択 entity の有無へ戻す(毎フレーム書くと gizmo.show の単体確認を潰す)。
		const bool overrideOwns{ _gizmoOverride != nullptr && _gizmoOverride->OwnsGizmo() };
		const bool overrideReleased{ _overrideOwnedGizmo && !overrideOwns };
		_overrideOwnedGizmo = overrideOwns;
		if (overrideOwns)
		{
			if (!TransformGizmo::Get().IsDragging())
			{
				_gizmoOverride->FollowGizmo(TransformGizmo::Get());
			}
			TransformGizmo::Get().SetVisible(true);
			return;
		}
		if (overrideReleased)
		{
			TransformGizmo::Get().SetVisible(_gizmoTargetNative != 0);
		}

		// ギズモ⇔選択エンティティの連動(描画=ギズモ Update の前): 非ドラッグ中はエンティティへ追従
		// (エディタ側の transform 編集にも追随)。対象が消えていたら隠す。
		if (_gizmoTargetNative == 0)
		{
			return;
		}
		Entity* entity{ _world.GetEntity(EntityHandle{ _gizmoTargetNative }) };
		TransformComponent* transform{
			entity != nullptr ? entity->FindComponentByType<TransformComponent>() : nullptr };
		if (transform == nullptr)
		{
			_gizmoTargetNative = 0;
			TransformGizmo::Get().SetVisible(false); // 選択対象が破棄された
		}
		else if (!TransformGizmo::Get().IsDragging())
		{
			// ワールド空間で追従(子エンティティは親の transform 合成込み)。
			const WorldTransform world{ ComputeWorldTransform(_world, EntityHandle{ _gizmoTargetNative }) };
			TransformGizmo::Get().SetPosition(world.translation);
			TransformGizmo::Get().SetRotation(world.rotation);
			TransformGizmo::Get().SetScale(world.scale);
		}
	}

	void SceneSyncSubsystem::WriteBackGizmoDrag(const float deltaSeconds)
	{
		// ギズモのドラッグ書き戻し(描画=ギズモ Update の後): ギズモ姿勢を**選択セット全員**へ反映して
		// 描画側(メッシュ/アウトライン)を追従させ、**エディタへも書き戻す**(TransformChanged フレーム)。
		// 複数選択は「ドラッグ開始時のギズモ空間相対」を保持し、毎フレーム現在のギズモ姿勢へ合成する
		// (回転/スケールはアンカー=ギズモ位置をピボットに群全体が回る/伸びる)。
		//
		// ギズモにはドラッグ開始/終了の通知が無いので、前フレームとの比較でエッジを見る:
		//   立ち上がり = Begin(ドラッグ**前**の値。Undo の基準)/ ドラッグ中 = Live(間引き)/ 立ち下がり = Commit。
		// ドラッグの持ち主(entity / 差し替え側)は立ち上がりで決める。
		const bool gizmoDragging{ TransformGizmo::Get().IsDragging() };
		const bool wasDragging{ _wasGizmoDragging };
		const bool overrideOwns{ _gizmoOverride != nullptr && _gizmoOverride->OwnsGizmo() };
		const bool dragging{ !gizmoDragging ? false
			: wasDragging ? (_overrideDragging || _gizmoTargetNative != 0)
			: (overrideOwns || _gizmoTargetNative != 0) };
		_wasGizmoDragging = dragging;

		if (wasDragging && !dragging)
		{
			if (_overrideDragging)
			{
				_overrideDragging = false;
				if (_gizmoOverride != nullptr)
				{
					_gizmoOverride->CommitGizmoDrag();
				}
				return;
			}
			CommitGizmoDrag();
			return;
		}
		if (!dragging)
		{
			return;
		}
		if (!wasDragging)
		{
			_overrideDragging = overrideOwns;
			if (_overrideDragging)
			{
				_gizmoOverride->BeginGizmoDrag(TransformGizmo::Get());
			}
			else
			{
				BeginGizmoDrag();
			}
			_liveSendAccumulator = 0.0f;
		}

		// ドラッグ中のライブ反映は間引く(毎フレーム送るとエディタ側の詳細パネル再構築が重い)。
		constexpr float kLiveSendInterval{ 1.0f / 30.0f };
		_liveSendAccumulator += deltaSeconds;
		const bool sendLive{ _liveSendAccumulator >= kLiveSendInterval };
		if (sendLive)
		{
			_liveSendAccumulator = 0.0f;
		}

		if (_overrideDragging)
		{
			if (_gizmoOverride != nullptr)
			{
				_gizmoOverride->UpdateGizmoDrag(TransformGizmo::Get(), sendLive);
			}
			return;
		}

		// ギズモは**ワールド空間**。各対象は「現在のギズモ姿勢 × 開始時の相対」でワールドを求め、
		// 親のワールド TRS で逆合成してローカルへ書き戻す(アンカーは相対=identity で従来と同じ)。
		const WorldTransform gizmoWorld{
			TransformGizmo::Get().Position(), TransformGizmo::Get().Rotation(), TransformGizmo::Get().Scale() };
		for (const GizmoDragEntry& entry : _dragEntries)
		{
			Entity* entity{ _world.GetEntity(EntityHandle{ entry.native }) };
			TransformComponent* transform{
				entity != nullptr ? entity->FindComponentByType<TransformComponent>() : nullptr };
			if (transform == nullptr)
			{
				continue; // ドラッグ中に破棄された対象はスキップ
			}
			const WorldTransform world{ CombineTransforms(gizmoWorld, entry.relativeToGizmo) };
			const WorldTransform parentWorld{ ComputeWorldTransform(_world, entity->GetParent()) };
			const WorldTransform local{ ToLocalTransform(parentWorld, world) };
			// SetLocalTransform が MarkChanged する → binder の PreRender flush(次フレーム)が同期する
			// (本 tick は PostRender=今フレームの描画発行後なので、直呼び時代も反映は次フレームだった)。
			transform->SetLocalTransform(local.translation, local.rotation, local.scale);
			if (sendLive)
			{
				SendGizmoTransform(entry.native, *transform, GizmoTransformPhase::Live);
			}
		}
	}

	void SceneSyncSubsystem::BeginGizmoDrag()
	{
		_dragEntries.clear();
		Entity* target{ _world.GetEntity(EntityHandle{ _gizmoTargetNative }) };
		if (target == nullptr)
		{
			return;
		}
		// ギズモの開始姿勢 = アンカーのワールド TRS(まだ書き戻していないので FollowSelection と一致)。
		const WorldTransform gizmoStart{ ComputeWorldTransform(_world, EntityHandle{ _gizmoTargetNative }) };

		for (const uint64_t raw : _selectedNatives)
		{
			if (raw == 0)
			{
				continue;
			}
			Entity* entity{ _world.GetEntity(EntityHandle{ raw }) };
			TransformComponent* transform{
				entity != nullptr ? entity->FindComponentByType<TransformComponent>() : nullptr };
			// 選択済み祖先を持つ entity は除外する(親が動けば子はワールドで追従する=二重適用の防止)。
			if (transform == nullptr || HasSelectedAncestor(*entity))
			{
				continue;
			}
			const WorldTransform world{ ComputeWorldTransform(_world, EntityHandle{ raw }) };
			_dragEntries.push_back(GizmoDragEntry{ raw, ToLocalTransform(gizmoStart, world) });
			// 立ち上がり: **書き戻す前**の現在値(=ドラッグ開始前のローカル TRS)を送る。
			// 書き戻した後に読むと 1 フレームぶん動いた値になり、Undo が開始前へ戻らなくなる。
			SendGizmoTransform(raw, *transform, GizmoTransformPhase::Begin);
		}

		// 保険: 選択セットが空/全滅でもアンカーだけは動かせるようにする(単独選択と等価)。
		if (_dragEntries.empty())
		{
			if (TransformComponent* transform{ target->FindComponentByType<TransformComponent>() })
			{
				_dragEntries.push_back(GizmoDragEntry{ _gizmoTargetNative, WorldTransform{} });
				SendGizmoTransform(_gizmoTargetNative, *transform, GizmoTransformPhase::Begin);
			}
		}
	}

	void SceneSyncSubsystem::CommitGizmoDrag()
	{
		// 確定。EndPress は _dragging を即座に落とすので、このフレームのギズモは既に非ドラッグ。
		// エンティティには前フレームの書き戻し(=最終値)が入っているので、そこから読む。
		for (const GizmoDragEntry& entry : _dragEntries)
		{
			Entity* entity{ _world.GetEntity(EntityHandle{ entry.native }) };
			TransformComponent* transform{
				entity != nullptr ? entity->FindComponentByType<TransformComponent>() : nullptr };
			if (transform != nullptr)
			{
				SendGizmoTransform(entry.native, *transform, GizmoTransformPhase::Commit);
			}
		}
		_dragEntries.clear();
	}

	void SceneSyncSubsystem::SendGizmoTransform(
		const uint64_t nativeRaw, const TransformComponent& transform, const GizmoTransformPhase phase) const
	{
		// エディタが持つ id はエディタ採番。native raw をそのまま送ってはいけない。
		const uint64_t editorId{ ToEditorId(nativeRaw) };
		if (_link == nullptr || editorId == 0)
		{
			return; // エディタ由来でない entity(スクリプト生成等)は書き戻し先が無い
		}
		// TransformChangedMsg(宣言 = EditorLinkMessages.h)。値は **ローカル TRS**。
		const Quaternion rotation{ transform.GetLocalRotation() };
		TransformChangedMsg msg{};
		msg.entityId = editorId;
		msg.phase = static_cast<uint8_t>(phase);
		msg.translation = transform.GetLocalTranslation();
		msg.qx = rotation.GetX();
		msg.qy = rotation.GetY();
		msg.qz = rotation.GetZ();
		msg.qw = rotation.GetW();
		msg.scale = transform.GetLocalScale();
		_link->Send(msg);
	}
}
