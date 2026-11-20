#include "BinderCommon.h"

#include <ZnEngine/Assets/Products/GroomProduct.h>
#include <ZnEngine/Assets/ResGroom.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/GroomComponent.h>
#include <ZnRenderer/HairFeature.h> // HairStrandGpu / HairPackedPoint(グルームの中身の形)

#include <memory>
#include <unordered_map>
#include <vector>

// GroomComponent → 髪の描画物の結線(Docs/Design/StrandHair.md §3 / RenderBinding.md)。
// グルーム資産(ResGroom)は GPU のグルーム(点・ストランド表・クラスタ)へ 1 回だけ写し、同じ資産を使う
// コンポーネントで共有する(参照数。世代が変わったら別のグルームとして作り直す)。インスタンスはコンポーネントごと。
// **feature を呼ばない**(コマンド。RenderThread_WorldPartition_FastGeo_Review.md §7-7): グルームの中身(資産から写した
// 所有データ)とインスタンスの状態を、HairFeature のメソッドと値のコマンドとして積むだけ。GPU へ写すのは HairFeature。
// 順序は積む順で決める(グルームを作る → インスタンス、インスタンスを外す → グルームを外す)。共有の参照数はここ(ゲーム側)で数える。
namespace zen
{
	namespace
	{
		/** ResGroom(頂点 LOD 0)→ グルームの中身(所有データ)。内容が無ければ false。 */
		[[nodiscard]] bool BuildGroomData(const ResGroom& resource, HairGroomData& out)
		{
			const Span<const GroomProductPoint> points{ resource.Points(0) };
			const Span<const GroomProductStrand> strands{ resource.Strands() };
			const Span<const GroomProductCluster> clusters{ resource.Clusters() };
			if (points.empty() || strands.empty() || clusters.empty())
			{
				return false;
			}
			// GPU のストランド表(この LOD の欄だけ + 線分の先頭)。
			std::vector<HairStrandGpu>& gpuStrands{ out.strands };
			gpuStrands.assign(strands.size(), HairStrandGpu{});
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
			std::vector<HairClusterBoundsGpu>& gpuClusters{ out.clusters };
			gpuClusters.assign(clusters.size(), HairClusterBoundsGpu{});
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
			// 点は資産のメモリを指さずに写す(適用は同期点の後 = 資産が先に消えうる)。グルームを作る時の 1 回だけ。
			const HairPackedPoint* const firstPoint{ reinterpret_cast<const HairPackedPoint*>(points.data()) };
			out.points.assign(firstPoint, firstPoint + points.size());
			out.maxRadius = resource.MaxRadius();
			return true;
		}

		class GroomRenderBinder final : public IComponentRenderBinder
		{
		public:
			explicit GroomRenderBinder(const RenderBindContext& context)
				: _context{ context }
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
				if (binding.instance.IsValid() && !(binding.groomKey == key))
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

				if (!binding.instance.IsValid())
				{
					SharedGroom& shared{ _grooms[key] };
					if (!shared.object.IsValid())
					{
						HairGroomData groomData{};
						if (!BuildGroomData(*groom, groomData))
						{
							_grooms.erase(key); // 内容が無い資産(黙って成功にしない: 追跡はするが描かない)
							return ComponentSyncResult::Tracked;
						}
						shared.object = _context.objectIds.hairGrooms.Allocate();
						_context.commands.Push<u8"Hair.CreateGroom">(&HairFeature::CreateGroom, shared.object, std::move(groomData));
					}
					++shared.referenceCount;
					binding.groomKey = key;
					binding.groomObject = shared.object;
					binding.instance = _context.objectIds.hairInstances.Allocate();
				}
				// 今の状態を積む(適用側は「無ければそのグルームで作り、あれば置き換える」)。
				_context.commands.Push<u8"Hair.SetInstance">(&HairFeature::SetInstance, binding.instance, binding.groomObject, desc);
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
				HairGroomObjectId object{}; // 描画側のグルーム(無効 = まだ無い)
				uint32_t referenceCount{ 0 };
			};
			struct State final
			{
				HairInstanceObjectId instance{}; // 描画側のインスタンス(無効 = 無い)
				HairGroomObjectId groomObject{}; // instance が使っているグルーム
				GroomKey groomKey{};
				Guid groomId{};
				bool unresolved{ false };
				uint64_t entityRaw{ 0 };
			};

			/** インスタンスを外すコマンドを積む。そのグルームを使う最後の 1 つなら、続けてグルームも外す(積んだ順 = インスタンス → グルーム)。 */
			void ReleaseInstance(State& binding)
			{
				if (!binding.instance.IsValid())
				{
					return;
				}
				const HairInstanceObjectId instance{ binding.instance };
				_context.commands.Push<u8"Hair.RemoveInstance">(&HairFeature::RemoveInstance, instance);
				_context.objectIds.hairInstances.Release(instance);
				binding.instance = HairInstanceObjectId{};
				binding.groomObject = HairGroomObjectId{};
				if (const auto it{ _grooms.find(binding.groomKey) }; it != _grooms.end())
				{
					if (--it->second.referenceCount == 0)
					{
						const HairGroomObjectId groom{ it->second.object };
						_context.commands.Push<u8"Hair.RemoveGroom">(&HairFeature::RemoveGroom, groom);
						_context.objectIds.hairGrooms.Release(groom);
						_grooms.erase(it);
					}
				}
			}

			const RenderBindContext& _context;
			std::unordered_map<uint64_t, State> _bindings{};
			std::unordered_map<GroomKey, SharedGroom, GroomKeyHash> _grooms{};
		};
	}

	std::unique_ptr<IComponentRenderBinder> CreateGroomRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<GroomRenderBinder>(context);
	}
}
