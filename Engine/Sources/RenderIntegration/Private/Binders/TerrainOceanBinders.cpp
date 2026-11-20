// 大域ジオメトリ系(Terrain / Ocean)の binder。どちらも描画側の feature がノード群を MeshFeature へ積む。
// **feature を呼ばない**(コマンド。RenderThread_WorldPartition_FastGeo_Review.md §7-7): 同期点では「今の状態」・外す ID・
// 選択の変更をコマンドで積むだけ。描画シーンへ書くのは TerrainFeature::SetTerrain / OceanFeature::SetOcean(と、外す・選択)。
// 資産の GPU への準備(bridge の ResolveTerrain / ResolveMaterial)は今までどおり同期点で行う(準備を外へ出すのは別の段)。
#include "BinderCommon.h"
#include <ZnRenderer/OceanFeature.h>   // コマンドの宛先(メソッドのポインタを積むだけ。呼ばない)
#include <ZnRenderer/TerrainFeature.h>
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderer/TerrainRenderResource.h>
#include <ZnEngine/Components/TerrainComponent.h>
#include <ZnEngine/Components/OceanComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Terrain/WorldTerrainGenerationAdoption.h> // 地形の世代切り替え: GPU 実体の準備(消費者)
#include <ZnRenderer/RenderSceneWriteGate.h>                  // 準備(GPU 実体生成)を同期窓として数える
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResTerrain.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnCore/Reflection/Cast.h>
#include <ZnCore/Hal/PlatformInstant.h> // GPU 実体生成 / インスタンス差し替えの計測(ResourceGenerationSwap.md §0)
#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <utility>

namespace zen
{
	namespace
	{
		class TerrainRenderBinder final : public IComponentRenderBinder, public ITerrainGenerationConsumer
		{
		public:
			explicit TerrainRenderBinder(const RenderBindContext& context)
				: _context{ context }
			{
			}

			~TerrainRenderBinder() override
			{
				if (_adoption != nullptr)
				{
					_adoption->UnregisterConsumer(*this); // 採用判断サブシステムは描画添付より先に Register = 後に破棄される
				}
				ReleaseAll();
			}

			//--- 地形の世代切り替え(ResourceGenerationSwap.md §2.2): 準備 = 新世代の GPU 実体(bulk 読み + upload)。
			//    公開(インスタンス差し替え)は採用後の Sync が行う(component の世代に従う)。
			[[nodiscard]] TerrainGenerationPrepareState PrepareTerrainGeneration(EntityHandle, const ResTerrain& next) override
			{
				if (!next.IsLoaded())
				{
					return TerrainGenerationPrepareState::Preparing;
				}
				const RenderSceneSyncWindowScope window{}; // GPU 実体の生成 + upload の enqueue = ゲーム側の同期窓として数える
				switch (_context.bridge.PrepareTerrain(next)) // bulk 読みはワーカー・生成はここ(メイン)
				{
				case RenderResourceBridge::TerrainPrepareResult::Ready: return TerrainGenerationPrepareState::Ready;
				case RenderResourceBridge::TerrainPrepareResult::Failed: return TerrainGenerationPrepareState::Failed;
				default: return TerrainGenerationPrepareState::Preparing;
				}
			}
			void DiscardTerrainGeneration(EntityHandle) override
			{
				// 準備中のジョブは entity ではなく資産キーで持つ。採用されなかった世代は次の Supersede/Find で自然に落ちる
				// (ジョブは資産をピンしているので走り切っても安全)。
			}

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return TerrainComponent::StaticTypeInfo();
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state, ChangeKind /*kind*/) override
			{
				TerrainComponent& component{ *Cast<TerrainComponent>(&base) };
				const uint64_t componentHandle{ component.GetComponentHandle().serial };

				EnsureAdoptionRegistered();
				// 参照 Guid → Resource。初回(component の参照が未ロード)は正本を引いて書き戻す(mesh と同じ staleness 規則)。
				// ロード済みの参照が reload で差し替わる場合は **WorldTerrainGenerationAdoption が採用**(描画+物理 Ready)
				// してから component.SetTerrain する = ここでは component の世代に従うだけ(旧世代は保持で生きている §2.6)。
				// 採用判断が無い World(プレビュー等)は従来どおりここで切り替える。
				TResourcePtr<ResTerrain> terrain{ component.Terrain() };
				if (!terrain.GetResourceId().IsValid())
				{
					Release(component.GetComponentHandle());
					return ComponentSyncResult::NotTracked;
				}
				const bool currentLoaded{ terrain && terrain->IsLoaded() };
				if (!currentLoaded || _adoption == nullptr)
				{
					TResourcePtr<ResTerrain> fresh{
						_context.resources.TryGet<ResTerrain>(ResourceId{ terrain.GetResourceId() }, LoadPolicy::SelfOnly) };
					if (fresh && fresh.Get() != terrain.Get())
					{
						terrain = std::move(fresh);
						component.SetTerrain(terrain);
						ZEN_LOG(LogRenderSceneBinder, Info, u8"Terrain を解決しました: guid={Guid} nodes={Nodes}",
							terrain.GetResourceId().ToString().GetData(), static_cast<uint32_t>(terrain->Nodes().size()));
					}
				}

				State& binding{ _bindings[componentHandle] };
				binding.entityRaw = state.entityRaw;
				binding.terrainId = terrain.GetResourceId();

				// 生成(bulk 読み + GPU 実体)と切り替え(インスタンス差し替え)を分けて時間を取る(ResourceGenerationSwap.md §0)。
				const bool creating{ terrain && _context.bridge.FindTerrain(*terrain) == nullptr };
				const PlatformInstant resolveStart{ PlatformInstant::Now() };
				const TerrainRenderResource* resource{ terrain ? _context.bridge.ResolveTerrain(*terrain) : nullptr };
				const double resolveMs{ resolveStart.ElapsedAsSeconds() * 1000.0 };
				if (resource == nullptr)
				{
					// 未ロード/GPU 生成失敗: 未解決マークで Ready 通知を待つ(手持ちがあれば keep-old)。
					binding.unresolved = true;
					return ComponentSyncResult::Tracked;
				}
				binding.unresolved = false;

				if (binding.hold.Get() != resource)
				{
					// 新規 or 資産差し替え(reload): 使う世代を保持し直す。インスタンスの作り直しは適用側(違う世代の状態が届いたら作り直す)。
					binding.hold = _context.bridge.HoldTerrain(*resource);
					ZEN_LOG(LogRenderSceneBinder, Info, u8"Terrain の世代を差し替え: guid={Guid} 生成={ResolveMs}ms(生成あり={Created})",
						terrain.GetResourceId().ToString().GetData(), resolveMs, creating);
				}
				const bool created{ !binding.terrain.IsValid() };
				if (created)
				{
					binding.terrain = _context.objectIds.terrains.Allocate();
				}
				if (binding.pickingId == 0)
				{
					binding.pickingId = _context.picking.Allocate(state.entityRaw);
				}
				// 今の状態を丸ごと積む(適用側は「無ければ作り、世代が違えば作り直し、同じなら姿勢と LOD の係数を置き換える」)。
				_context.commands.Push<u8"Terrain.Set">(&TerrainFeature::SetTerrain, binding.terrain, binding.hold, state.transform,
					binding.pickingId, component.LodDistanceScale());
				if (created && binding.selected)
				{
					PushSelected(binding.terrain, true); // 選択中の component の描画物を作り直した: 新しい ID へ選択を付け直す(作るコマンドの後)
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
				if (const auto it{ _bindings.find(componentHandle.serial) }; it != _bindings.end() && it->second.selected != selected)
				{
					it->second.selected = selected;
					PushSelected(it->second.terrain, selected);
				}
			}

			void ClearSelection() override
			{
				for (auto& [componentHandle, binding] : _bindings)
				{
					if (binding.selected)
					{
						binding.selected = false;
						PushSelected(binding.terrain, false);
					}
				}
			}

		private:
			struct State final
			{
				TerrainObjectId terrain{};     // 描画側の描画物(無効 = まだ無い)
				TerrainGenerationRef hold{};   // 送った世代の GPU 実体の保持(状態にも同じ保持を載せる)
				uint32_t pickingId{ 0 };
				bool unresolved{ false };
				bool selected{ false };
				uint64_t entityRaw{ 0 };
				Guid terrainId{};
			};

			void PushSelected(const TerrainObjectId terrain, const bool selected)
			{
				PushRenderObjectSelected<u8"Terrain.SetSelected">(_context, terrain, selected, &TerrainFeature::SetTerrainSelected);
			}

			void ReleaseHandles(State& binding)
			{
				ReleaseRenderObject<u8"Terrain.Remove">(_context, binding.terrain, &TerrainFeature::RemoveTerrain, _context.objectIds.terrains);
				binding.hold.Reset(); // 外すコマンドを積んだ後に放す(描画側のインスタンスが、適用まで自分の保持で生かしている)
				_context.picking.Free(binding.pickingId);
			}

			void EnsureAdoptionRegistered()
			{
				if (_adoptionChecked)
				{
					return;
				}
				_adoptionChecked = true;
				_adoption = _context.world.Subsystems().Get<WorldTerrainGenerationAdoption>();
				if (_adoption != nullptr)
				{
					_adoption->RegisterConsumer(*this);
				}
			}

			const RenderBindContext& _context;
			std::unordered_map<uint64_t, State> _bindings{};
			WorldTerrainGenerationAdoption* _adoption{ nullptr }; // 非所有(World の採用判断。無ければ null = 従来どおり)
			bool _adoptionChecked{ false };
		};

		class OceanRenderBinder final : public IComponentRenderBinder
		{
		public:
			explicit OceanRenderBinder(const RenderBindContext& context)
				: _context{ context }
			{
			}

			~OceanRenderBinder() override { ReleaseAll(); }

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return OceanComponent::StaticTypeInfo();
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state, ChangeKind /*kind*/) override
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

				const bool created{ !binding.ocean.IsValid() };
				if (created)
				{
					binding.ocean = _context.objectIds.oceans.Allocate();
				}
				if (binding.pickingId == 0)
				{
					binding.pickingId = _context.picking.Allocate(state.entityRaw);
				}
				// 今の状態を丸ごと積む(適用側は「無ければ作り、あれば設定と姿勢を置き換える」)。
				_context.commands.Push<u8"Ocean.Set">(&OceanFeature::SetOcean, binding.ocean, settings, state.transform, binding.pickingId);
				if (created && binding.selected)
				{
					PushSelected(binding.ocean, true); // 作るコマンドの後に、選択を付け直す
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
				if (const auto it{ _bindings.find(componentHandle.serial) }; it != _bindings.end() && it->second.selected != selected)
				{
					it->second.selected = selected;
					PushSelected(it->second.ocean, selected);
				}
			}

			void ClearSelection() override
			{
				for (auto& [componentHandle, binding] : _bindings)
				{
					if (binding.selected)
					{
						binding.selected = false;
						PushSelected(binding.ocean, false);
					}
				}
			}

		private:
			struct State final
			{
				OceanObjectId ocean{}; // 描画側の描画物(無効 = まだ無い)
				uint32_t pickingId{ 0 };
				bool unresolved{ false };
				bool selected{ false };
				uint64_t entityRaw{ 0 };
				Guid materialId{};
			};

			void PushSelected(const OceanObjectId ocean, const bool selected)
			{
				PushRenderObjectSelected<u8"Ocean.SetSelected">(_context, ocean, selected, &OceanFeature::SetOceanSelected);
			}

			void ReleaseHandles(State& binding)
			{
				ReleaseRenderObject<u8"Ocean.Remove">(_context, binding.ocean, &OceanFeature::RemoveOcean, _context.objectIds.oceans);
				_context.picking.Free(binding.pickingId);
			}

			const RenderBindContext& _context;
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
