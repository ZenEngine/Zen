// TerrainSplineComponent の binder: 川の水面(Docs/Design/River.md §3。kind = River・_waterSurface → RiverFeature)と
// 道路メッシュ(ProceduralLandscape.md §13.14。kind = Road・_roadMesh → SplineMeshFeature)。どちらも同じ Entity の
// SplineComponent(形)と World の最初の有効な地形(高さの真実 = 物理高さ。TerrainLookup.h)から帯の断面列を作る。
// **feature を呼ばない**(コマンド。RenderThread_WorldPartition_FastGeo_Review.md §7-7): 作った断面列・流れの焼きの入力・設定を
// コマンドで積むだけ。描画シーンへ書くのは RiverFeature::SetRiver / SplineMeshFeature::SetSplineMesh(と、外す・選択)。
#include "BinderCommon.h"
#include "TerrainLookup.h" // FindFirstTerrain(World の最初の有効な地形)
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderer/RiverFeature.h> // RiverFeature::FlowBakeSettings(焼きの設定。値を読むだけ)
#include <ZnRenderer/RiverFlowBake.h>
#include <ZnRenderer/SplineMeshFeature.h>
#include <ZnEngine/Components/TerrainSplineComponent.h>
#include <ZnEngine/Components/SplineComponent.h>
#include <ZnEngine/Components/TerrainComponent.h>
#include <ZnEngine/Components/ColliderComponent.h>
#include <ZnEngine/Components/RigidBodyComponent.h>
#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h> // 流れの焼きの障害物(岩などのコライダー。編集中も立っている静的ボディ。River.md §12)
#include <ZnEngine/Assets/ResTerrain.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/Foliage/FoliageScatter.h> // TerrainHeightSampler(物理高さ = 編集で更新される場)
#include <ZnCore/Reflection/Cast.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <vector>

namespace zen
{
	namespace
	{
		class RiverRenderBinder final : public IComponentRenderBinder
		{
		public:
			explicit RiverRenderBinder(const RenderBindContext& context)
				: _context{ context }
			{
			}

			~RiverRenderBinder() override { ReleaseAll(); }

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return TerrainSplineComponent::StaticTypeInfo();
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state, ChangeKind /*kind*/) override
			{
				TerrainSplineComponent& component{ *Cast<TerrainSplineComponent>(&base) };
				const uint64_t componentHandle{ component.GetComponentHandle().serial };
				const bool river{ component.Kind() == TerrainSplineKind::River && component.HasWaterSurface() };
				const bool road{ component.Kind() == TerrainSplineKind::Road && component.HasRoadMesh() };
				if (!river && !road)
				{
					Release(component.GetComponentHandle());
					return ComponentSyncResult::NotTracked;
				}
				Entity* entity{ _context.world.GetEntity(component.GetOwner()) };
				const SplineComponent* spline{ entity != nullptr ? entity->FindComponentByType<SplineComponent>() : nullptr };
				if (spline == nullptr || spline->NumPoints() < 2)
				{
					Release(component.GetComponentHandle());
					return ComponentSyncResult::NotTracked;
				}

				State& binding{ _bindings[componentHandle] };
				binding.entityRaw = state.entityRaw;

				// 高さの真実 = World の最初の有効な地形(TerrainLookup.h)の物理高さ。無ければスプラインの Y(地形の無いレベルでも帯は出る)。
				const FirstTerrainLookup terrainLookup{ FindFirstTerrain(_context.world, _context.resources) };
				binding.terrainId = terrainLookup.terrainId;
				binding.terrainUnresolved = terrainLookup.unresolved;
				const ResTerrain* terrain{ terrainLookup.terrain };
				const Vector3f& terrainTranslation{ terrainLookup.translation };
				TerrainHeightSampler* sampler{ nullptr };
				TerrainHeightSampler samplerStorage{ terrain != nullptr ? *terrain : _dummyTerrain, terrainTranslation };
				if (terrain != nullptr && samplerStorage.IsValid())
				{
					sampler = &samplerStorage;
				}

				if (binding.pickingId == 0)
				{
					binding.pickingId = _context.picking.Allocate(state.entityRaw);
				}

				// ---- 川の水面 ----
				if (river)
				{
					std::vector<RiverRibbonSample> samples{ BuildSamples(component, *spline, sampler) };
					RiverFlowDomain flowDomain{ BuildFlowDomain(component, samples, sampler) };
					const uint32_t obstacleCells{ ApplyFlowObstacles(flowDomain, binding) };
					const RiverSettings settings{ MakeSettings(component) };
					ZEN_LOG(LogRenderSceneBinder, Info, u8"River: sections={Count} terrain={Terrain} sampler={Sampler} y0={Y0} translation=({TX}, {TY}, {TZ}) obstacles={Obstacles} obstacleCells={ObstacleCells}",
						static_cast<uint32_t>(samples.size()), terrain != nullptr ? 1 : 0, sampler != nullptr ? 1 : 0,
						samples.empty() ? 0.0f : samples[0].position.GetY(),
						terrainTranslation.GetX(), terrainTranslation.GetY(), terrainTranslation.GetZ(),
						static_cast<uint32_t>(binding.obstacles.size()), obstacleCells);
					const bool created{ !binding.river.IsValid() };
					if (created)
					{
						binding.river = _context.objectIds.rivers.Allocate();
					}
					// 今の状態を丸ごと積む(適用側は「無ければ作り、あれば設定と帯を置き換える」。同じ帯なら描画側は何もしない)。
					_context.commands.Push<u8"River.Set">(&RiverFeature::SetRiver, binding.river, settings, std::move(samples),
						std::move(flowDomain), binding.pickingId);
					if (created && binding.selected)
					{
						PushRiverSelected(binding.river, true); // 作るコマンドの後に、選択を付け直す
					}
				}
				else
				{
					ReleaseRenderObject<u8"River.Remove">(_context, binding.river, &RiverFeature::RemoveRiver, _context.objectIds.rivers);
				}

				// ---- 道路メッシュ(§13.14)----
				binding.materialId = Guid{};
				binding.materialUnresolved = false;
				if (road)
				{
					std::vector<SplineMeshSample> samples{ BuildRoadSamples(component, *spline, sampler) };
					MeshMaterialBinding material{ _context.bridge.FallbackMaterial() };
					binding.materialId = component.RoadMaterial().GetResourceId();
					if (binding.materialId.IsValid())
					{
						// メッシュ slot と同じ staleness 規則 = 常に正本を引き、差し替わっていれば component へ書き戻す。
						TResourcePtr<ResMaterial> fresh{ _context.resources.TryGet<ResMaterial>(ResourceId{ binding.materialId }) };
						if (!fresh)
						{
							binding.materialUnresolved = true; // Ready 通知の再同期で完成(それまで fallback で描く)
						}
						else
						{
							if (fresh.Get() != component.RoadMaterial().Get())
							{
								component.RoadMaterial() = fresh;
							}
							material = _context.bridge.ResolveMaterial(*fresh);
						}
					}
					const float uvTile{ (std::max)(component.RoadUvTile(), 0.01f) };
					ZEN_LOG(LogRenderSceneBinder, Info, u8"Road mesh: sections={Count} sampler={Sampler} material={Material} unresolved={Unresolved}",
						static_cast<uint32_t>(samples.size()), sampler != nullptr ? 1 : 0, binding.materialId.IsValid() ? 1 : 0,
						binding.materialUnresolved ? 1 : 0);
					const bool created{ !binding.road.IsValid() };
					if (created)
					{
						binding.road = _context.objectIds.splineMeshes.Allocate();
					}
					_context.commands.Push<u8"SplineMesh.Set">(&SplineMeshFeature::SetSplineMesh, binding.road, std::move(samples), uvTile,
						material, binding.pickingId);
					if (created && binding.selected)
					{
						PushRoadSelected(binding.road, true); // 作るコマンドの後に、選択を付け直す
					}
				}
				else
				{
					ReleaseRenderObject<u8"SplineMesh.Remove">(_context, binding.road, &SplineMeshFeature::RemoveSplineMesh,
						_context.objectIds.splineMeshes);
				}
				return ComponentSyncResult::Tracked;
			}

			void Release(const ComponentHandle componentHandle) override
			{
				if (const auto it{ _bindings.find(componentHandle.serial) }; it != _bindings.end())
				{
					ReleaseHandles(it->second);
					_bindings.erase(it);
				}
			}

			void ReleaseAll() override
			{
				for (auto& [componentHandle, binding] : _bindings)
				{
					ReleaseHandles(binding);
				}
				_bindings.clear();
			}

			/**
			* 岩などの障害物(§12)の変更 / 破棄 → 川を焼き直す。前回の焼きに効いた障害物が動いた / 消えた、または障害物になり得る
			* entity が川の範囲(+ 余白)に入った / 範囲で動いた。
			*/
			void CollectAffectedByEntityChanges(const Span<const uint64_t> changed, const Span<const uint64_t> destroyed,
				std::vector<uint64_t>& out) override
			{
				if (_bindings.empty())
				{
					return;
				}
				const auto usedBy{ [&](const uint64_t raw)
				{
					bool any{ false };
					for (const auto& [componentHandle, binding] : _bindings)
					{
						if (std::binary_search(binding.obstacles.begin(), binding.obstacles.end(), raw))
						{
							out.push_back(binding.entityRaw);
							any = true;
						}
					}
					return any;
				} };
				for (const uint64_t raw : destroyed)
				{
					(void)usedBy(raw);
				}
				for (const uint64_t raw : changed)
				{
					if (usedBy(raw))
					{
						continue;
					}
					const EntityHandle id{ raw };
					Entity* entity{ _context.world.GetEntity(id) };
					if (entity == nullptr || !IsFlowObstacle(*entity))
					{
						continue;
					}
					const Vector3f position{ ComputeWorldTransform(_context.world, id).translation };
					for (const auto& [componentHandle, binding] : _bindings)
					{
						if (binding.hasBounds
							&& position.GetX() >= binding.boundsMinX - kObstacleMargin && position.GetX() <= binding.boundsMaxX + kObstacleMargin
							&& position.GetZ() >= binding.boundsMinZ - kObstacleMargin && position.GetZ() <= binding.boundsMaxZ + kObstacleMargin)
						{
							out.push_back(binding.entityRaw);
						}
					}
				}
			}

			void CollectAffectedEntities(const RenderAssetChange& change, std::vector<uint64_t>& out) override
			{
				for (const auto& [componentHandle, binding] : _bindings)
				{
					bool affected{ false };
					switch (change.kind)
					{
					case RenderAssetChange::Kind::Ready:
						affected = (change.typeId == ResTerrain::kTypeId && (binding.terrainUnresolved || binding.terrainId == change.id))
							|| (change.typeId == ResMaterial::kTypeId && (binding.materialUnresolved || binding.materialId == change.id));
						break;
					case RenderAssetChange::Kind::Reloaded:
						// 地形の product 差し替え(保存 → 再 cook / ライブ cook)= 川底 / 路面の高さが変わる。道路マテリアルの差し替えも。
						affected = (change.typeId == ResTerrain::kTypeId && binding.terrainId == change.id)
							|| (change.typeId == ResMaterial::kTypeId && binding.materialId == change.id);
						break;
					case RenderAssetChange::Kind::PathRegistered:
						affected = binding.terrainUnresolved || binding.materialUnresolved;
						break;
					}
					if (affected)
					{
						out.push_back(binding.entityRaw);
					}
				}
			}

			void SetSelected(const ComponentHandle componentHandle, const bool selected) override
			{
				if (const auto it{ _bindings.find(componentHandle.serial) }; it != _bindings.end() && it->second.selected != selected)
				{
					it->second.selected = selected;
					PushRiverSelected(it->second.river, selected);
					PushRoadSelected(it->second.road, selected);
				}
			}

			void ClearSelection() override
			{
				for (auto& [componentHandle, binding] : _bindings)
				{
					if (binding.selected)
					{
						binding.selected = false;
						PushRiverSelected(binding.river, false);
						PushRoadSelected(binding.road, false);
					}
				}
			}

		private:
			struct State final
			{
				RiverObjectId river{};      // 川の水面の描画物(無効 = 無い)
				SplineMeshObjectId road{};  // 道路の帯の描画物(無効 = 無い)
				bool selected{ false };
				uint32_t pickingId{ 0 };
				uint64_t entityRaw{ 0 };
				Guid terrainId{};
				bool terrainUnresolved{ false };
				Guid materialId{};            // 道路マテリアル(未設定 = 無効)
				bool materialUnresolved{ false };
				// 流れの焼きの範囲(セル中心の XZ)と、前回の焼きで障害物になった entity(raw・昇順)。§12 の焼き直しの判定に使う。
				bool hasBounds{ false };
				float boundsMinX{ 0.0f };
				float boundsMaxX{ 0.0f };
				float boundsMinZ{ 0.0f };
				float boundsMaxZ{ 0.0f };
				std::vector<uint64_t> obstacles{};
			};

			// 障害物が川の範囲からこれだけ離れていても焼き直す(コライダーの原点は形の中心とは限らない = 大きな岩の端が入る)。
			static constexpr float kObstacleMargin{ 8.0f };
			// 障害物のレイを水面のこれだけ上から撃つ(水面から突き出た岩の頂を拾う)。
			static constexpr float kObstacleCastHeight{ 10.0f };

			/**
			* 流れの障害物になる entity(§12): コライダーを持ち、地形でなく、動かない(剛体が無い = Static か、剛体が Static)。
			* 動く物(キャラクターのカプセル・Dynamic / Kinematic の剛体)は障害物にしない = 歩くたびに焼き直さない。
			*/
			[[nodiscard]] static bool IsFlowObstacle(Entity& entity)
			{
				if (entity.FindComponentByType<TerrainComponent>() != nullptr || entity.FindComponentByType<ColliderComponent>() == nullptr)
				{
					return false;
				}
				const RigidBodyComponent* body{ entity.FindComponentByType<RigidBodyComponent>() };
				return body == nullptr || body->GetMotionType() == PhysicsBodyMotion::Static;
			}

			/**
			* 岩などの障害物を焼きの川底に入れる(§12。講演の「障害物の後ろの渦」)。セルごとに水面の上から下へレイを撃ち
			* (ボディ無しの空間クエリ層 = 表示中のコライダー)、障害物の頂が川底より上なら川底をそこまで上げる: 水面より上 =
			* 乾いたセル(固体 = 壁)、水面下 = 浅瀬(流れが乗り上げる)。地形と動く物はヒットから除いて撃ち直す。
			* 橋・張り出し(下に水の通る空き)は除く: 川底から上へ撃って水面より上で下面に当たる = 障害物ではない。
			* 戻り値 = 川底を上げたセル数。binding の範囲と障害物一覧も更新する。
			*/
			uint32_t ApplyFlowObstacles(RiverFlowDomain& domain, State& binding)
			{
				binding.obstacles.clear();
				binding.hasBounds = false;
				float minX{ (std::numeric_limits<float>::max)() };
				float maxX{ -(std::numeric_limits<float>::max)() };
				float minZ{ (std::numeric_limits<float>::max)() };
				float maxZ{ -(std::numeric_limits<float>::max)() };
				for (uint32_t i = 0; i < domain.CellCount(); ++i)
				{
					if (std::isnan(domain.surface[i]))
					{
						continue;
					}
					float x{}, z{};
					domain.CellCenter(i, x, z);
					minX = (std::min)(minX, x);
					maxX = (std::max)(maxX, x);
					minZ = (std::min)(minZ, z);
					maxZ = (std::max)(maxZ, z);
					binding.hasBounds = true;
				}
				if (!binding.hasBounds)
				{
					return 0;
				}
				binding.boundsMinX = minX;
				binding.boundsMaxX = maxX;
				binding.boundsMinZ = minZ;
				binding.boundsMaxZ = maxZ;

				WorldPhysicsAttachment* physics{ _context.world.Subsystems().Get<WorldPhysicsAttachment>() };
				if (physics == nullptr)
				{
					return 0;
				}
				physics->SyncBindings();
				std::vector<uint64_t> excluded{};                  // 地形・動く物(当たったら足して撃ち直す)
				std::unordered_map<uint64_t, bool> obstacleOf{};    // entity raw → 障害物か(判定の使い回し)
				const auto isObstacle{ [&](const uint64_t raw)
				{
					const auto [it, inserted]{ obstacleOf.try_emplace(raw, false) };
					if (inserted)
					{
						Entity* entity{ _context.world.GetEntity(EntityHandle{ raw }) };
						it->second = entity != nullptr && IsFlowObstacle(*entity);
					}
					return it->second;
				} };
				WorldPhysicsAttachment::QueryFilter filter{ .includeVisible = true, .includeHidden = false, .surfaces = true };
				const Vector3f down{ 0.0f, -1.0f, 0.0f };
				const Vector3f up{ 0.0f, 1.0f, 0.0f };
				uint32_t raised{ 0 };
				for (uint32_t i = 0; i < domain.CellCount(); ++i)
				{
					const float surface{ domain.surface[i] };
					if (std::isnan(surface))
					{
						continue;
					}
					float x{}, z{};
					domain.CellCenter(i, x, z);
					const float floor{ std::isnan(domain.bed[i]) ? surface - domain.fallbackDepth : domain.bed[i] };
					const float top{ surface + kObstacleCastHeight };
					WorldPhysicsAttachment::QueryHit hit{};
					bool found{ false };
					for (uint32_t attempt = 0; attempt < 8; ++attempt)
					{
						filter.excludeEntities = Span<const uint64_t>{ excluded.data(), excluded.size() };
						if (!physics->CastRay(Vector3f{ x, top, z }, down, top - floor + 0.05f, filter, hit))
						{
							break;
						}
						const uint64_t hitEntity{ static_cast<uint64_t>(hit.entity) };
						if (isObstacle(hitEntity))
						{
							found = true;
							break;
						}
						if (hitEntity == 0)
						{
							break; // 結線元の無い Body(焼き込み配置)は除外できない = これ以上は撃ち直さない
						}
						excluded.push_back(hitEntity);
					}
					if (!found)
					{
						continue;
					}
					const float obstacleTop{ hit.position.GetY() };
					if (!(obstacleTop > floor + 0.02f))
					{
						continue;
					}
					// 下に空き(橋の下面が水面より上)= 水が通る。岩の中から上へ撃つと、凸形状は開始点で当たり、メッシュは裏面を
					// 拾わない = どちらも「空きなし」になる。
					WorldPhysicsAttachment::QueryHit underside{};
					filter.excludeEntities = Span<const uint64_t>{ excluded.data(), excluded.size() };
					if (physics->CastRay(Vector3f{ x, floor + 0.02f, z }, up, obstacleTop - floor, filter, underside)
						&& underside.position.GetY() > surface)
					{
						continue;
					}
					domain.bed[i] = (std::min)(obstacleTop, surface + 1.0f);
					binding.obstacles.push_back(static_cast<uint64_t>(hit.entity));
					++raised;
				}
				std::sort(binding.obstacles.begin(), binding.obstacles.end());
				binding.obstacles.erase(std::unique(binding.obstacles.begin(), binding.obstacles.end()), binding.obstacles.end());
				return raised;
			}

			/** 制御点ごとの幅倍率を入力キーで線形補間(エディタの同期 TerrainSplineSync.WidthScaleAt と同形)。 */
			[[nodiscard]] static float WidthScaleAt(const TerrainSplineComponent& component, const float key)
			{
				const TArray<float>& scales{ component.PointWidthScale() };
				if (scales.Num() == 0)
				{
					return 1.0f;
				}
				const auto at{ [&](const int32_t index) {
					return index >= 0 && index < scales.Num() && scales[index] > 0.0f ? scales[index] : 1.0f;
				} };
				const float clamped{ (std::max)(key, 0.0f) };
				const int32_t i0{ static_cast<int32_t>(std::floor(clamped)) };
				const float t{ clamped - static_cast<float>(i0) };
				return at(i0) * (1.0f - t) + at(i0 + 1) * t;
			}

			static constexpr float kBankWidth{ 1.5f }; // 岸の濡れ帯の幅(水際から外へ。m)
			static constexpr float kBankInset{ 0.4f }; // 濡れ帯の内縁 = 水際の内側(水面下から始めて継ぎ目を隠す。m)
			static constexpr float kBankLift{ 0.15f }; // 地形から浮かせる(帯の頂点間・掘り込みの肩で地形に潜って濡れがのこぎり状に欠けない。m)

			/**
			* 帯の断面列(River.md §2-1)。y = 川底(物理高さ)+ depth − surfaceDrop、幅 = 法肩の斜面と水面の交線。
			* 地形が無い / 範囲外はスプラインの Y。
			*/
			[[nodiscard]] static std::vector<RiverRibbonSample> BuildSamples(const TerrainSplineComponent& component,
				const SplineComponent& spline, const TerrainHeightSampler* sampler)
			{
				std::vector<RiverRibbonSample> samples{};
				const float length{ spline.GetLength() };
				if (!(length > 0.0f))
				{
					return samples;
				}
				const float spacing{ (std::max)(component.SampleSpacing(), 0.5f) };
				const uint32_t sections{ static_cast<uint32_t>(std::ceil(length / spacing)) + 1u };
				samples.reserve(sections);
				const float depth{ (std::max)(component.Depth(), 0.0f) };
				const float drop{ std::clamp(component.SurfaceDrop(), 0.0f, depth) };
				const float bank{ (std::max)(component.BankHeight(), 0.0f) };
				const float shoulder{ (std::max)(component.Shoulder(), 0.0f) };
				const float slopeRise{ depth + bank };
				const float waterOnSlope{ slopeRise > 1.0e-4f ? std::clamp((depth - drop) / slopeRise, 0.0f, 1.0f) : 0.0f };
				for (uint32_t i = 0; i < sections; ++i)
				{
					const float d{ (std::min)(static_cast<float>(i) * spacing, length) };
					const float key{ spline.GetKeyAtDistance(d) };
					const Vector3f center{ spline.GetLocationAtKey(key, SplineSpace::World) };
					const Vector3f direction{ spline.GetDirectionAtKey(key, SplineSpace::World) };
					float y{ center.GetY() };
					float bed{ 0.0f };
					if (sampler != nullptr && sampler->Height(center.GetX(), center.GetZ(), bed))
					{
						y = bed + depth - drop;
					}
					const float halfWidth{ (std::max)(component.HalfWidth() * WidthScaleAt(component, key), 0.0f) };
					RiverRibbonSample sample{};
					sample.position = Vector3f{ center.GetX(), y, center.GetZ() };
					sample.flowDir = Vector3f{ direction.GetX(), 0.0f, direction.GetZ() };
					sample.halfWidth = halfWidth + shoulder * waterOnSlope + 0.1f;
					sample.distance = d;
					// 岸の濡れ帯(River.md §10): 水際の kBankInset 内側(水面下)から外へ kBankWidth、地形の物理高さ + kBankLift に沿わせる。
					if (sampler != nullptr)
					{
						float fx{ direction.GetX() }, fz{ direction.GetZ() };
						const float len{ std::sqrt(fx * fx + fz * fz) };
						if (len > 1.0e-6f) { fx /= len; fz /= len; } else { fx = 1.0f; fz = 0.0f; }
						const float rx{ fz }, rz{ -fx };
						sample.bankInset = kBankInset;
						sample.bankWidth = kBankWidth;
						const float inner{ (std::max)(sample.halfWidth - sample.bankInset, 0.0f) };
						for (uint32_t side = 0; side < 2; ++side)
						{
							const float sign{ side == 0 ? -1.0f : 1.0f };
							for (uint32_t b = 0; b < RiverRibbonSample::kBankVertices; ++b)
							{
								const float t{ static_cast<float>(b) / static_cast<float>(RiverRibbonSample::kBankVertices - 1) };
								const float offset{ inner + (sample.halfWidth + sample.bankWidth - inner) * t };
								float h{};
								sample.bankHeights[side][b] = sampler->Height(center.GetX() + rx * sign * offset,
									center.GetZ() + rz * sign * offset, h) ? h + kBankLift : y;
							}
						}
					}
					samples.push_back(sample);
				}
				return samples;
			}

			/**
			* 流れの焼きの入力(River.md §7)。帯の格子を張り、各セルの川底 = 地形の物理高さ(岸の斜面・盛った岩が
			* 固体になる)。地形が無い / 範囲外のセルは NaN = 焼きが中心の水深(depth − surfaceDrop)で埋める。
			*/
			[[nodiscard]] static RiverFlowDomain BuildFlowDomain(const TerrainSplineComponent& component,
				const std::vector<RiverRibbonSample>& samples, const TerrainHeightSampler* sampler)
			{
				const float depth{ (std::max)(component.Depth(), 0.0f) };
				const float drop{ std::clamp(component.SurfaceDrop(), 0.0f, depth) };
				RiverFlowDomain domain{ PlanRiverFlowDomain(Span<const RiverRibbonSample>{ samples.data(), samples.size() },
					RiverFeature::FlowBakeSettings(), depth - drop) };
				if (sampler == nullptr)
				{
					return domain;
				}
				for (uint32_t i = 0; i < domain.CellCount(); ++i)
				{
					if (std::isnan(domain.surface[i]))
					{
						continue;
					}
					float x{}, z{}, bed{};
					domain.CellCenter(i, x, z);
					if (sampler->Height(x, z, bed))
					{
						domain.bed[i] = bed;
					}
				}
				return domain;
			}

			/**
			* 道路の帯の断面列(§13.14)。中心線を SampleSpacing で刻み、断面の各頂点(u = −1..1 × 半幅 × 点の幅倍率)の高さを
			* 地形の物理高さ + 浮かせ量にする(道路層で均された路面に沿う)。地形が無い / 範囲外はスプラインの Y。
			*/
			[[nodiscard]] static std::vector<SplineMeshSample> BuildRoadSamples(const TerrainSplineComponent& component,
				const SplineComponent& spline, const TerrainHeightSampler* sampler)
			{
				std::vector<SplineMeshSample> samples{};
				const float length{ spline.GetLength() };
				if (!(length > 0.0f))
				{
					return samples;
				}
				const float spacing{ (std::max)(component.SampleSpacing(), 0.5f) };
				const uint32_t sections{ static_cast<uint32_t>(std::ceil(length / spacing)) + 1u };
				samples.reserve(sections);
				const float lift{ component.RoadMeshLift() };
				for (uint32_t i = 0; i < sections; ++i)
				{
					const float d{ (std::min)(static_cast<float>(i) * spacing, length) };
					const float key{ spline.GetKeyAtDistance(d) };
					const Vector3f center{ spline.GetLocationAtKey(key, SplineSpace::World) };
					const Vector3f direction{ spline.GetDirectionAtKey(key, SplineSpace::World) };
					float fx{ direction.GetX() }, fz{ direction.GetZ() };
					const float len{ std::sqrt(fx * fx + fz * fz) };
					if (len > 1.0e-6f) { fx /= len; fz /= len; } else { fx = 1.0f; fz = 0.0f; }
					const float rx{ fz }, rz{ -fx };
					SplineMeshSample sample{};
					sample.center = center;
					sample.dir = Vector3f{ fx, 0.0f, fz };
					sample.halfWidth = (std::max)(component.HalfWidth() * WidthScaleAt(component, key), 0.0f);
					sample.distance = d;
					for (uint32_t a = 0; a < SplineMeshSample::kAcross; ++a)
					{
						const float u{ -1.0f + 2.0f * static_cast<float>(a) / static_cast<float>(SplineMeshSample::kAcrossSegments) };
						const float x{ center.GetX() + rx * (u * sample.halfWidth) };
						const float z{ center.GetZ() + rz * (u * sample.halfWidth) };
						float h{};
						sample.heights[a] = (sampler != nullptr && sampler->Height(x, z, h)) ? h + lift : center.GetY() + lift;
					}
					samples.push_back(sample);
				}
				return samples;
			}

			[[nodiscard]] static RiverSettings MakeSettings(const TerrainSplineComponent& component)
			{
				RiverSettings settings{};
				settings.scatterColor[0] = component.WaterColorR();
				settings.scatterColor[1] = component.WaterColorG();
				settings.scatterColor[2] = component.WaterColorB();
				settings.roughness = std::clamp(component.WaterRoughness(), 0.01f, 1.0f);
				settings.absorption[0] = (std::max)(component.AbsorptionR(), 0.0f);
				settings.absorption[1] = (std::max)(component.AbsorptionG(), 0.0f);
				settings.absorption[2] = (std::max)(component.AbsorptionB(), 0.0f);
				settings.flowSpeed = component.FlowSpeed();
				settings.rippleScale = (std::max)(component.RippleScale(), 0.05f);
				settings.rippleStrength = std::clamp(component.RippleStrength(), 0.0f, 1.0f);
				settings.foamBankWidth = std::clamp(component.FoamBankWidth(), 0.0f, 1.0f);
				settings.foamStrength = (std::max)(component.FoamStrength(), 0.0f);
				return settings;
			}

			void PushRiverSelected(const RiverObjectId river, const bool selected)
			{
				PushRenderObjectSelected<u8"River.SetSelected">(_context, river, selected, &RiverFeature::SetRiverSelected);
			}

			void PushRoadSelected(const SplineMeshObjectId road, const bool selected)
			{
				PushRenderObjectSelected<u8"SplineMesh.SetSelected">(_context, road, selected, &SplineMeshFeature::SetSplineMeshSelected);
			}

			void ReleaseHandles(State& binding)
			{
				ReleaseRenderObject<u8"River.Remove">(_context, binding.river, &RiverFeature::RemoveRiver, _context.objectIds.rivers);
				ReleaseRenderObject<u8"SplineMesh.Remove">(_context, binding.road, &SplineMeshFeature::RemoveSplineMesh,
					_context.objectIds.splineMeshes);
				_context.picking.Free(binding.pickingId);
				binding.pickingId = 0;
			}

			const RenderBindContext& _context;
			ResTerrain _dummyTerrain{}; // 地形が無いときのサンプラ構築用(IsValid = false)
			std::unordered_map<uint64_t, State> _bindings{};
		};
	}

	std::unique_ptr<IComponentRenderBinder> CreateRiverRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<RiverRenderBinder>(context);
	}
}
