// 大域ジオメトリ系(Terrain / Ocean)の binder。どちらも feature がノード群を MeshFeature へ積む。
#include "BinderCommon.h"
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/TerrainFeature.h>
#include <ZnRenderer/TerrainRenderResource.h>
#include <ZnRenderer/OceanFeature.h>
#include <ZnEngine/Components/TerrainComponent.h>
#include <ZnEngine/Components/OceanComponent.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResTerrain.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnCore/Reflection/Cast.h>
#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <utility>

namespace zen
{
	namespace
	{
		class TerrainRenderBinder final : public IComponentRenderBinder
		{
		public:
			explicit TerrainRenderBinder(const RenderBindContext& context)
				: _context{ context }
				, _feature{ context.scene.GetTerrainFeature() }
			{
			}

			~TerrainRenderBinder() override { ReleaseAll(); }

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return TerrainComponent::StaticTypeInfo();
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state) override
			{
				TerrainComponent& component{ *Cast<TerrainComponent>(&base) };
				const uint64_t componentHandle{ component.GetComponentHandle().serial };

				// 参照 Guid → Resource(mesh と同じ staleness 規則: 常に正本を引き、差し替わっていれば書き戻す)。
				TResourcePtr<ResTerrain> terrain{ component.Terrain() };
				if (!terrain.GetResourceId().IsValid())
				{
					Release(component.GetComponentHandle());
					return ComponentSyncResult::NotTracked;
				}
				TResourcePtr<ResTerrain> fresh{
					_context.resources.TryGet<ResTerrain>(ResourceId{ terrain.GetResourceId() }, LoadPolicy::SelfOnly) };
				if (fresh && fresh.Get() != terrain.Get())
				{
					terrain = std::move(fresh);
					component.SetTerrain(terrain);
					ZEN_LOG(LogRenderSceneBinder, Info, u8"Terrain を解決しました: guid={Guid} nodes={Nodes}",
						terrain.GetResourceId().ToString().GetData(), static_cast<uint32_t>(terrain->Nodes().size()));
				}

				State& binding{ _bindings[componentHandle] };
				binding.entityRaw = state.entityRaw;
				binding.terrainId = terrain.GetResourceId();

				const TerrainRenderResource* resource{ terrain ? _context.bridge.ResolveTerrain(*terrain) : nullptr };
				if (resource == nullptr)
				{
					// 未ロード/GPU 生成失敗: 未解決マークで Ready 通知を待つ(手持ちがあれば keep-old)。
					binding.unresolved = true;
					return ComponentSyncResult::Tracked;
				}
				binding.unresolved = false;

				const TerrainInstance* current{ _feature.GetInstance(binding.terrain) };
				if (current == nullptr || current->terrain != resource)
				{
					// 新規 or 資産差し替え(reload): インスタンスを作り直す(ノード群は feature が cut で積む)。
					if (current != nullptr)
					{
						_feature.Release(binding.terrain);
					}
					if (binding.pickingId == 0)
					{
						binding.pickingId = _context.picking.Allocate(state.entityRaw);
					}
					binding.terrain = _feature.Acquire(*resource, state.transform, binding.pickingId, component.LodDistanceScale());
				}
				else
				{
					_feature.SetTransform(binding.terrain, state.transform);
					_feature.SetLodDistanceScale(binding.terrain, component.LodDistanceScale());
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
					case RenderAssetChange::Kind::Reloaded:
						affected = change.typeId == ResTerrain::kTypeId && binding.terrainId == change.id;
						break;
					case RenderAssetChange::Kind::PathRegistered:
						affected = binding.unresolved;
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
					_feature.SetSelected(it->second.terrain, selected);
				}
			}

			void ClearSelection() override
			{
				for (const auto& [componentHandle, binding] : _bindings)
				{
					_feature.SetSelected(binding.terrain, false);
				}
			}

		private:
			struct State final
			{
				TerrainHandle terrain{};
				uint32_t pickingId{ 0 };
				bool unresolved{ false };
				uint64_t entityRaw{ 0 };
				Guid terrainId{};
			};

			void ReleaseHandles(State& binding)
			{
				_feature.Release(binding.terrain);
				_context.picking.Free(binding.pickingId);
			}

			const RenderBindContext& _context;
			TerrainFeature& _feature;
			std::unordered_map<uint64_t, State> _bindings{};
		};

		class OceanRenderBinder final : public IComponentRenderBinder
		{
		public:
			explicit OceanRenderBinder(const RenderBindContext& context)
				: _context{ context }
				, _feature{ context.scene.GetOceanFeature() }
			{
			}

			~OceanRenderBinder() override { ReleaseAll(); }

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return OceanComponent::StaticTypeInfo();
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state) override
			{
				OceanComponent& component{ *Cast<OceanComponent>(&base) };
				const uint64_t componentHandle{ component.GetComponentHandle().serial };

				// コンポーネント値 → 描画設定(Docs/Design/Ocean.md §4)。
				OceanSettings settings{};
				settings.simulation.spectrum.resolution = static_cast<uint32_t>((std::max)(component.Resolution(), 0));
				settings.simulation.spectrum.seed = static_cast<uint32_t>(component.Seed());
				settings.simulation.spectrum.patchLength = component.PatchLengthMeters();
				settings.simulation.spectrum.windSpeed = component.WindSpeed();
				const float dirRad{ component.WindDirectionDegrees() * 3.14159265f / 180.0f };
				settings.simulation.spectrum.windDirX = std::cos(dirRad);
				settings.simulation.spectrum.windDirZ = std::sin(dirRad);
				settings.simulation.spectrum.fetch = component.FetchKm() * 1000.0f;
				settings.simulation.spectrum.swell = std::clamp(component.Swell(), 0.0f, 1.0f);
				settings.simulation.spectrum.swellWavelength = (std::max)(component.SwellWavelengthMeters(), 10.0f);
				const float swellRad{ dirRad + component.SwellDirectionOffsetDegrees() * 3.14159265f / 180.0f };
				settings.simulation.spectrum.swellDirX = std::cos(swellRad);
				settings.simulation.spectrum.swellDirZ = std::sin(swellRad);
				settings.simulation.amplitude = component.Amplitude();
				settings.simulation.choppiness = component.Choppiness();
				settings.simulation.foamThreshold = component.FoamThreshold();
				// 風プリセット(0 以外)は風速/フェッチ/振幅/choppiness/泡しきい値を個別値の代わりに埋める。
				if (const OceanWindPreset* preset{ component.ActiveWindPreset() })
				{
					settings.simulation.spectrum.windSpeed = preset->windSpeed;
					settings.simulation.spectrum.fetch = preset->fetchKm * 1000.0f;
					settings.simulation.spectrum.swell = preset->swell;
					settings.simulation.amplitude = preset->amplitude;
					settings.simulation.choppiness = preset->choppiness;
					settings.simulation.foamThreshold = preset->foamThreshold;
				}
				settings.lodDistanceScale = component.LodDistanceScale();
				settings.deepColor[0] = component.DeepColorR();
				settings.deepColor[1] = component.DeepColorG();
				settings.deepColor[2] = component.DeepColorB();
				settings.roughness = component.Roughness();
				settings.foamRoughness = component.FoamRoughness();

				State& binding{ _bindings[componentHandle] };
				binding.entityRaw = state.entityRaw;
				binding.materialId = component.Material().GetResourceId();
				binding.unresolved = false;

				// ---- SingleLayerWater マテリアル(未設定/未 Ready/非水モード = 組み込み既定の水面)。 ----
				// MaterialBindingCache の結線(forward PSO + パラメータブロック offset)をそのまま流用する
				// (メッシュ slot と同じ staleness 規則 = 常に正本を引き、reload で差し替わったら書き戻す)。
				if (binding.materialId.IsValid())
				{
					const ResourceId materialId{ binding.materialId };
					TResourcePtr<ResMaterial> fresh{ _context.resources.TryGet<ResMaterial>(materialId) };
					if (!fresh)
					{
						binding.unresolved = true; // Ready 通知の再同期で完成(それまで組み込み既定で描く)
					}
					else
					{
						if (fresh.Get() != component.Material().Get())
						{
							component.Material() = fresh;
							ZEN_LOG(LogRenderSceneBinder, Info, u8"Ocean material を解決しました: guid={Guid}",
								fresh.GetResourceId().ToString().GetData());
						}
						if (fresh->IsWater())
						{
							const MeshMaterialBinding materialBinding{ _context.bridge.ResolveMaterial(*fresh) };
							settings.waterPipeline = materialBinding.forwardPipeline;
							settings.waterMaterialParamOffset = materialBinding.paramOffset;
						}
						else if (_nonWaterWarned != materialId)
						{
							_nonWaterWarned = materialId; // 毎同期のスパムを避けて 1 回だけ
							ZEN_LOG(LogRenderSceneBinder, Warning,
								u8"Ocean material が SingleLayerWater ではありません(無視して組み込み既定で描画): guid={Guid}",
								fresh.GetResourceId().ToString().GetData());
						}
					}
				}

				if (_feature.GetInstance(binding.ocean) == nullptr)
				{
					if (binding.pickingId == 0)
					{
						binding.pickingId = _context.picking.Allocate(state.entityRaw);
					}
					binding.ocean = _feature.Acquire(settings, state.transform, binding.pickingId);
				}
				else
				{
					_feature.SetSettings(binding.ocean, settings);
					_feature.SetTransform(binding.ocean, state.transform);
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
						affected = change.typeId == ResMaterial::kTypeId && binding.unresolved && binding.materialId == change.id;
						break;
					case RenderAssetChange::Kind::Reloaded:
						// SingleLayerWater マテリアルの保存/再ロードで PSO/paramOffset が変わる。
						affected = change.typeId == ResMaterial::kTypeId && binding.materialId == change.id;
						break;
					case RenderAssetChange::Kind::PathRegistered:
						affected = binding.unresolved;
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
					_feature.SetSelected(it->second.ocean, selected);
				}
			}

			void ClearSelection() override
			{
				for (const auto& [componentHandle, binding] : _bindings)
				{
					_feature.SetSelected(binding.ocean, false);
				}
			}

		private:
			struct State final
			{
				OceanHandle ocean{};
				uint32_t pickingId{ 0 };
				bool unresolved{ false };
				uint64_t entityRaw{ 0 };
				Guid materialId{};
			};

			void ReleaseHandles(State& binding)
			{
				_feature.Release(binding.ocean);
				_context.picking.Free(binding.pickingId);
			}

			const RenderBindContext& _context;
			OceanFeature& _feature;
			ResourceId _nonWaterWarned{}; // 非水マテリアル警告を出した material id(1 回だけ)
			std::unordered_map<uint64_t, State> _bindings{};
		};
	}

	std::unique_ptr<IComponentRenderBinder> CreateTerrainRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<TerrainRenderBinder>(context);
	}

	std::unique_ptr<IComponentRenderBinder> CreateOceanRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<OceanRenderBinder>(context);
	}
}
