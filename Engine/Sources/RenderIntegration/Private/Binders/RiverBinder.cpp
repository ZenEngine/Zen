// TerrainSplineComponent の binder: 川の水面(Docs/Design/River.md §3。kind = River・_waterSurface → RiverFeature)と
// 道路メッシュ(ProceduralLandscape.md §13.14。kind = Road・_roadMesh → SplineMeshFeature)。どちらも同じ Entity の
// SplineComponent(形)と World の最初の地形(高さの真実 = 物理高さ)から帯の断面列を作る。
#include "BinderCommon.h"
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RiverFeature.h>
#include <ZnRenderer/RiverFlowBake.h>
#include <ZnRenderer/SplineMeshFeature.h>
#include <ZnEngine/Components/TerrainSplineComponent.h>
#include <ZnEngine/Components/SplineComponent.h>
#include <ZnEngine/Components/TerrainComponent.h>
#include <ZnEngine/Assets/ResTerrain.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/Foliage/FoliageScatter.h> // TerrainHeightSampler(物理高さ = 編集で更新される場)
#include <ZnCore/Reflection/Cast.h>
#include <algorithm>
#include <cmath>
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
				, _feature{ context.scene.GetRiverFeature() }
				, _splineMeshes{ context.scene.GetSplineMeshFeature() }
			{
			}

			~RiverRenderBinder() override { ReleaseAll(); }

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return TerrainSplineComponent::StaticTypeInfo();
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state) override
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
				binding.terrainId = Guid{};
				binding.terrainUnresolved = false;

				// 高さの真実 = World の最初の地形の物理高さ。無ければスプラインの Y(地形の無いレベルでも帯は出る)。
				Vector3f terrainTranslation{};
				const ResTerrain* terrain{ FindTerrain(binding.terrainId, terrainTranslation, binding.terrainUnresolved) };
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
					const RiverSettings settings{ MakeSettings(component) };
					ZEN_LOG(LogRenderSceneBinder, Info, u8"River: sections={Count} terrain={Terrain} sampler={Sampler} y0={Y0} translation=({TX}, {TY}, {TZ})",
						static_cast<uint32_t>(samples.size()), terrain != nullptr ? 1 : 0, sampler != nullptr ? 1 : 0,
						samples.empty() ? 0.0f : samples[0].position.GetY(),
						terrainTranslation.GetX(), terrainTranslation.GetY(), terrainTranslation.GetZ());
					if (_feature.GetInstance(binding.river) == nullptr)
					{
						binding.river = _feature.Acquire(settings, Span<const RiverRibbonSample>{ samples.data(), samples.size() }, binding.pickingId,
							std::move(flowDomain));
					}
					else
					{
						_feature.SetSettings(binding.river, settings);
						_feature.SetRibbon(binding.river, Span<const RiverRibbonSample>{ samples.data(), samples.size() }, std::move(flowDomain));
					}
				}
				else if (_feature.GetInstance(binding.river) != nullptr)
				{
					_feature.Release(binding.river);
					binding.river = RiverHandle{};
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
					if (_splineMeshes.GetInstance(binding.road) == nullptr)
					{
						binding.road = _splineMeshes.Acquire(Span<const SplineMeshSample>{ samples.data(), samples.size() }, uvTile, material, binding.pickingId);
					}
					else
					{
						_splineMeshes.SetRibbon(binding.road, Span<const SplineMeshSample>{ samples.data(), samples.size() }, uvTile);
						_splineMeshes.SetMaterial(binding.road, material);
					}
				}
				else if (_splineMeshes.GetInstance(binding.road) != nullptr)
				{
					_splineMeshes.Release(binding.road);
					binding.road = SplineMeshHandle{};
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
				if (const auto it{ _bindings.find(componentHandle.serial) }; it != _bindings.end())
				{
					_feature.SetSelected(it->second.river, selected);
					_splineMeshes.SetSelected(it->second.road, selected);
				}
			}

			void ClearSelection() override
			{
				for (const auto& [componentHandle, binding] : _bindings)
				{
					_feature.SetSelected(binding.river, false);
					_splineMeshes.SetSelected(binding.road, false);
				}
			}

		private:
			struct State final
			{
				RiverHandle river{};
				SplineMeshHandle road{};
				uint32_t pickingId{ 0 };
				uint64_t entityRaw{ 0 };
				Guid terrainId{};
				bool terrainUnresolved{ false };
				Guid materialId{};            // 道路マテリアル(未設定 = 無効)
				bool materialUnresolved{ false };
			};

			/** World 内の最初のロード済み TerrainComponent(FoliageScatterBinder と同じ規約)。無ければ null。 */
			[[nodiscard]] const ResTerrain* FindTerrain(Guid& outTerrainId, Vector3f& outTranslation, bool& outUnresolved)
			{
				for (Entity& entity : _context.world.Entities())
				{
					const TerrainComponent* terrainComponent{ entity.FindComponentByType<TerrainComponent>() };
					if (terrainComponent == nullptr || !terrainComponent->Terrain().GetResourceId().IsValid())
					{
						continue;
					}
					outTerrainId = terrainComponent->Terrain().GetResourceId();
					const ResTerrain* terrain{ terrainComponent->Terrain().Get() };
					if (terrain == nullptr || !terrain->IsLoaded())
					{
						const TResourcePtr<ResTerrain> fresh{
							_context.resources.TryGet<ResTerrain>(ResourceId{ outTerrainId }, LoadPolicy::SelfOnly) };
						terrain = fresh ? fresh.Get() : nullptr;
						if (terrain == nullptr || !terrain->IsLoaded())
						{
							outUnresolved = true;
							return nullptr;
						}
					}
					outTranslation = ComputeWorldTransform(_context.world, entity.GetId()).translation;
					return terrain;
				}
				return nullptr;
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

			void ReleaseHandles(State& binding)
			{
				_feature.Release(binding.river);
				binding.river = RiverHandle{};
				_splineMeshes.Release(binding.road);
				binding.road = SplineMeshHandle{};
				_context.picking.Free(binding.pickingId);
				binding.pickingId = 0;
			}

			const RenderBindContext& _context;
			RiverFeature& _feature;
			SplineMeshFeature& _splineMeshes;
			ResTerrain _dummyTerrain{}; // 地形が無いときのサンプラ構築用(IsValid = false)
			std::unordered_map<uint64_t, State> _bindings{};
		};
	}

	std::unique_ptr<IComponentRenderBinder> CreateRiverRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<RiverRenderBinder>(context);
	}
}
