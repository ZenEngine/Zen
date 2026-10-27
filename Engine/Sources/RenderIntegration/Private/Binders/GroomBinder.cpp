#include "BinderCommon.h"

#include <ZnEngine/Assets/Products/GroomProduct.h>
#include <ZnEngine/Assets/ResGroom.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/GroomComponent.h>
#include <ZnRenderer/HairFeature.h>
#include <ZnRenderer/RenderScene.h>

#include <memory>
#include <unordered_map>
#include <vector>

// GroomComponent → HairFeature の結線(Docs/Design/StrandHair.md §3 / RenderBinding.md)。
// グルーム資産(ResGroom)は GPU のグルーム(点・ストランド表・クラスタ)へ 1 回だけ写し、同じ資産を使う
// コンポーネントで共有する(参照数。世代が変わったら別のグルームとして作り直す)。インスタンスはコンポーネントごと。
namespace zen
{
	namespace
	{
		/** ResGroom(頂点 LOD 0)→ HairFeature のグルーム。内容が無い・不整合なら 0。 */
		[[nodiscard]] uint32_t AcquireGroomFromResource(HairFeature& feature, const ResGroom& resource)
		{
			const Span<const GroomProductPoint> points{ resource.Points(0) };
			const Span<const GroomProductStrand> strands{ resource.Strands() };
			const Span<const GroomProductCluster> clusters{ resource.Clusters() };
			if (points.empty() || strands.empty() || clusters.empty())
			{
				return 0;
			}
			// GPU のストランド表(この LOD の欄だけ + 線分の先頭)。
			std::vector<HairStrandGpu> gpuStrands(strands.size());
			uint32_t segmentOffset{ 0 };
			for (size_t i{ 0 }; i < strands.size(); ++i)
			{
				const GroomProductStrand& strand{ strands[i] };
				gpuStrands[i].pointOffset = strand.pointOffset0;
				gpuStrands[i].segmentOffset = segmentOffset;
				gpuStrands[i].packed = HairStrandGpu::Pack(strand.pointCount0, strand.cluster);
				gpuStrands[i].random = static_cast<float>(strand.seed) / 65536.0f;
				segmentOffset += strand.pointCount0 > 0 ? static_cast<uint32_t>(strand.pointCount0) - 1u : 0u;
			}
			std::vector<HairClusterBoundsGpu> gpuClusters(clusters.size());
			for (size_t i{ 0 }; i < clusters.size(); ++i)
			{
				const GroomProductCluster& cluster{ clusters[i] };
				gpuClusters[i].boundsMin[0] = cluster.boundsMinX;
				gpuClusters[i].boundsMin[1] = cluster.boundsMinY;
				gpuClusters[i].boundsMin[2] = cluster.boundsMinZ;
				gpuClusters[i].boundsMax[0] = cluster.boundsMaxX;
				gpuClusters[i].boundsMax[1] = cluster.boundsMaxY;
				gpuClusters[i].boundsMax[2] = cluster.boundsMaxZ;
			}
			static_assert(sizeof(GroomProductPoint) == sizeof(HairPackedPoint)); // 同じ並び(x, y, z, radius, u)
			HairGroomDesc desc{};
			desc.points = Span<const HairPackedPoint>{ reinterpret_cast<const HairPackedPoint*>(points.data()), points.size() };
			desc.strands = Span<const HairStrandGpu>{ gpuStrands.data(), gpuStrands.size() };
			desc.clusters = Span<const HairClusterBoundsGpu>{ gpuClusters.data(), gpuClusters.size() };
			desc.maxRadius = resource.MaxRadius();
			return feature.AcquireGroom(desc);
		}

		class GroomRenderBinder final : public IComponentRenderBinder
		{
		public:
			explicit GroomRenderBinder(const RenderBindContext& context)
				: _context{ context }
				, _feature{ context.scene.GetHairFeature() }
			{
			}

			~GroomRenderBinder() override { ReleaseAll(); }

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return GroomComponent::StaticTypeInfo();
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state, ChangeKind /*kind*/) override
			{
				GroomComponent& component{ *Cast<GroomComponent>(&base) };
				const uint64_t componentHandle{ component.GetComponentHandle().serial };
				State& binding{ _bindings[componentHandle] };
				binding.entityRaw = state.entityRaw;

				// 資産の正本を引く(reload 追従。未ロードは unresolved = Ready 通知で再同期。ロード要求はルート側の責務)。
				TResourcePtr<ResGroom> groom{ component.GetGroom() };
				const Guid groomId{ groom.GetResourceId() };
				binding.groomId = groomId;
				binding.unresolved = false;
				if (groomId.IsValid())
				{
					TResourcePtr<ResGroom> fresh{ _context.resources.TryGet<ResGroom>(ResourceId{ groomId }) };
					if (fresh && fresh.Get() != groom.Get())
					{
						groom = std::move(fresh);
						component.SetGroom(groom);
					}
				}
				const bool usable{ groom && groom->IsLoaded() };
				if (!usable)
				{
					// 資産なし / 未ロード: 描くものが無い。インスタンスがあれば手放す(追跡は続ける = Ready で戻ってくる)。
					binding.unresolved = groomId.IsValid();
					ReleaseInstance(binding);
					return ComponentSyncResult::Tracked;
				}

				// グルーム(GPU)は資産ごと・世代ごとに 1 つ。
				const GroomKey key{ groomId, groom->Generation() };
				if (binding.instance != 0 && !(binding.groomKey == key))
				{
					ReleaseInstance(binding); // 資産が差し替わった / 再ロードされた
				}

				HairInstanceDesc desc{};
				desc.localToWorld = state.transform;
				desc.widthScale = component.GetWidthScale();
				desc.shadowStrength = component.GetShadowStrength();
				const LinearColor& color{ component.GetBaseColor() };
				desc.shading.baseColor = Vector3f{ color.GetR(), color.GetG(), color.GetB() };
				desc.shading.roughness = component.GetRoughness();
				desc.shading.specularScale = component.GetSpecularScale();
				desc.shading.scatter = component.GetScatter();

				if (binding.instance == 0)
				{
					SharedGroom& shared{ _grooms[key] };
					if (shared.handle == 0)
					{
						shared.handle = AcquireGroomFromResource(_feature, *groom);
					}
					if (shared.handle == 0)
					{
						_grooms.erase(key); // 内容が無い資産(黙って成功にしない: 追跡はするが描かない)
						return ComponentSyncResult::Tracked;
					}
					++shared.referenceCount;
					binding.groomKey = key;
					binding.instance = _feature.AcquireInstance(shared.handle, desc);
				}
				else
				{
					_feature.UpdateInstance(binding.instance, desc);
				}
				return ComponentSyncResult::Tracked;
			}

			void Release(const ComponentHandle componentHandle) override
			{
				if (const auto it{ _bindings.find(componentHandle.serial) }; it != _bindings.end())
				{
					ReleaseInstance(it->second);
					_bindings.erase(it);
				}
			}

			void ReleaseAll() override
			{
				for (auto& [componentHandle, binding] : _bindings)
				{
					ReleaseInstance(binding);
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
						affected = change.typeId == ResGroom::kTypeId && binding.unresolved && binding.groomId == change.id;
						break;
					case RenderAssetChange::Kind::Reloaded:
						affected = change.typeId == ResGroom::kTypeId && binding.groomId == change.id;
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

		private:
			struct GroomKey final
			{
				Guid id{};
				uint32_t generation{ 0 };
				[[nodiscard]] bool operator==(const GroomKey& other) const noexcept { return id == other.id && generation == other.generation; }
			};
			struct GroomKeyHash final
			{
				[[nodiscard]] size_t operator()(const GroomKey& key) const noexcept
				{
					return std::hash<Guid>{}(key.id) ^ (static_cast<size_t>(key.generation) * 0x9E3779B97F4A7C15ull);
				}
			};
			struct SharedGroom final
			{
				uint32_t handle{ 0 };
				uint32_t referenceCount{ 0 };
			};
			struct State final
			{
				uint32_t instance{ 0 };
				GroomKey groomKey{};
				Guid groomId{};
				bool unresolved{ false };
				uint64_t entityRaw{ 0 };
			};

			void ReleaseInstance(State& binding)
			{
				if (binding.instance == 0)
				{
					return;
				}
				_feature.ReleaseInstance(binding.instance);
				binding.instance = 0;
				if (const auto it{ _grooms.find(binding.groomKey) }; it != _grooms.end())
				{
					if (--it->second.referenceCount == 0)
					{
						_feature.ReleaseGroom(it->second.handle);
						_grooms.erase(it);
					}
				}
			}

			const RenderBindContext& _context;
			HairFeature& _feature;
			std::unordered_map<uint64_t, State> _bindings{};
			std::unordered_map<GroomKey, SharedGroom, GroomKeyHash> _grooms{};
		};
	}

	std::unique_ptr<IComponentRenderBinder> CreateGroomRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<GroomRenderBinder>(context);
	}
}
