#include <ZnWorldPartitionCook/LevelPartitioner.h>

#include <ZnCore/Reflection/ObjectRefTranslator.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/CapsuleColliderComponent.h>
#include <ZnEngine/Components/DecalComponent.h>
#include <ZnEngine/Components/MeshColliderComponent.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnEngine/Components/RigidBodyComponent.h>
#include <ZnEngine/Components/ScriptComponent.h>
#include <ZnEngine/Components/SphereColliderComponent.h>
#include <ZnEngine/Components/SpotLightComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Entity/ComponentValues.h> // ReadComponentValues(cooked の値の読み口。ランタイムの spawn と同じ)
#include <ZnEngine/Entity/PrefabInstantiator.h> // kCookedEntitiesMagic / Version
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnFileSystem/Archive.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace zen::wp
{
	namespace
	{
		// cooked Prefab のヘッダ(PrefabInstantiator.h の定数が単一の真実)。
		constexpr uint32_t kCookedMagic{ kCookedEntitiesMagic };
		constexpr uint32_t kCookedVersion{ kCookedEntitiesVersion };

		/** 参照プロパティの宛先(entity id)を記録するだけの変換器(cook の読み取り専用。実体は作らない)。 */
		class RefRecorder final : public ObjectRefLookup
		{
		public:
			[[nodiscard]] EntityHandle FindEntity(const uint64_t entityId) const override
			{
				Add(entityId);
				return EntityHandle{};
			}
			[[nodiscard]] ComponentHandle FindComponent(const uint64_t entityId, uint64_t) const override
			{
				Add(entityId);
				return ComponentHandle{};
			}
			mutable std::vector<uint64_t> targets{};

		private:
			void Add(const uint64_t entityId) const
			{
				if (entityId != 0)
				{
					targets.push_back(entityId);
				}
			}
		};

		struct EntityRecord final
		{
			size_t begin{ 0 };
			size_t end{ 0 };
			uint64_t localId{ 0 };
			uint64_t parent{ 0 };
			String name{};
			bool visible{ true };
			bool hasTransform{ false };
			Vector3f translation{ 0.0f, 0.0f, 0.0f };
			Quaternion rotation{ Quaternion::Identity };
			Vector3f scale{ 1.0f, 1.0f, 1.0f };
			Vector3f worldTranslation{ 0.0f, 0.0f, 0.0f };
			Quaternion worldRotation{ Quaternion::Identity };
			Vector3f worldScale{ 1.0f, 1.0f, 1.0f };
			bool hasStaticMesh{ false };
			Guid mesh{};
			std::vector<Guid> materials{};
			bool onlyTransformAndMesh{ true };
			AlwaysLoadedReason reason{ AlwaysLoadedReason::None };
			String reasonDetail{};
			std::vector<uint64_t> refTargets{};
			uint32_t root{ 0 }; // まとまり(ルート)の番号
		};

		/** エンティティの塊へ入れてよい型(許可リスト。表に無い型を 1 つでも持つまとまりは常時常駐 = 黙って落とさない)。 */
		[[nodiscard]] bool IsCellStreamable(const TypeInfo& type)
		{
			static const TypeInfo* const allowed[]{
				&TransformComponent::StaticTypeInfo(),
				&StaticMeshComponent::StaticTypeInfo(),
				&BoxColliderComponent::StaticTypeInfo(),
				&SphereColliderComponent::StaticTypeInfo(),
				&CapsuleColliderComponent::StaticTypeInfo(),
				&MeshColliderComponent::StaticTypeInfo(),
				&RigidBodyComponent::StaticTypeInfo(),
				&PointLightComponent::StaticTypeInfo(),
				&SpotLightComponent::StaticTypeInfo(),
				&DecalComponent::StaticTypeInfo(),
			};
			return std::find(std::begin(allowed), std::end(allowed), &type) != std::end(allowed);
		}

		void SetReason(EntityRecord& entity, const AlwaysLoadedReason reason, const StringView detail = {})
		{
			if (entity.reason == AlwaysLoadedReason::None)
			{
				entity.reason = reason;
				entity.reasonDetail = detail;
			}
		}

		[[nodiscard]] String Message(const char8_t* text, const StringView detail = {})
		{
			String message{ StringView{ text } };
			message += detail;
			return message;
		}

		/** 'ZPFB' を読み、エンティティごとのバイト範囲と判定に要る値を集める。 */
		[[nodiscard]] bool ParseCooked(const Span<const std::byte> cooked, std::vector<Guid>& outDependencies,
			std::vector<EntityRecord>& outEntities, String& outError)
		{
			BinaryReader reader{ std::vector<std::byte>{ cooked.begin(), cooked.end() }, 0, kCookedVersion };
			uint32_t magic{ 0 };
			uint32_t version{ 0 };
			reader(magic, version);
			if (reader.HasError() || magic != kCookedMagic || version != kCookedVersion)
			{
				outError = Message(u8"cooked のエンティティ列ではない(マジック / 版)");
				return false;
			}
			uint32_t dependencyCount{ 0 };
			reader(dependencyCount);
			for (uint32_t i{ 0 }; i < dependencyCount && !reader.HasError(); ++i)
			{
				Guid dependency{};
				reader(dependency.low, dependency.high);
				outDependencies.push_back(dependency);
			}
			uint32_t entityCount{ 0 };
			reader(entityCount);
			if (reader.HasError())
			{
				outError = Message(u8"cooked のエンティティ列が壊れている(ヘッダ)");
				return false;
			}
			const StringView scriptTypeName{ ScriptComponent::StaticTypeInfo().GetName() };
			for (uint32_t i{ 0 }; i < entityCount; ++i)
			{
				EntityRecord entity{};
				entity.begin = reader.GetPosition();
				int32_t index{ 0 };
				uint8_t visible{ 1 };
				uint32_t componentCount{ 0 };
				reader(entity.localId, entity.parent, index, entity.name, visible);
				reader(componentCount);
				entity.visible = visible != 0;
				for (uint32_t c{ 0 }; c < componentCount && !reader.HasError(); ++c)
				{
					String typeName{};
					uint64_t componentLocalId{ 0 };
					reader(typeName, componentLocalId);
					if (typeName.ToView() == scriptTypeName)
					{
						String script{};
						std::vector<uint8_t> fields{};
						reader(script, fields);
						SetReason(entity, AlwaysLoadedReason::Script, script.ToView());
						entity.onlyTransformAndMesh = false;
						continue;
					}
					std::vector<uint8_t> fields{};
					reader(fields);
					if (reader.HasError())
					{
						break; // 下の HasError で報告する
					}
					const TypeInfo* type{ TypeRegistry::Get().FindByName(typeName.ToView()) };
					if (type == nullptr || !type->CanConstruct())
					{
						outError = Message(u8"未知のコンポーネント型: ", typeName.ToView());
						return false;
					}
					std::vector<std::byte> storage(type->GetSize());
					type->ConstructAt(storage.data());
					RefRecorder refs{};
					const bool loaded{ ReadComponentValues(storage.data(), *type,
						Span<const std::byte>{ reinterpret_cast<const std::byte*>(fields.data()), fields.size() },
						ComponentValueSource{ &refs, nullptr }) };
					if (loaded)
					{
						for (const uint64_t target : refs.targets)
						{
							if (target != entity.localId)
							{
								entity.refTargets.push_back(target);
							}
						}
						if (!entity.refTargets.empty())
						{
							SetReason(entity, AlwaysLoadedReason::Reference, typeName.ToView());
						}
						if (type == &TransformComponent::StaticTypeInfo())
						{
							const auto* transform{ reinterpret_cast<const TransformComponent*>(storage.data()) };
							entity.hasTransform = true;
							entity.translation = transform->GetLocalTranslation();
							entity.rotation = transform->GetLocalRotation();
							entity.scale = transform->GetLocalScale();
						}
						else if (type == &StaticMeshComponent::StaticTypeInfo())
						{
							const auto* mesh{ reinterpret_cast<const StaticMeshComponent*>(storage.data()) };
							entity.onlyTransformAndMesh = entity.onlyTransformAndMesh && !entity.hasStaticMesh; // 2 個目は静的にしない
							entity.hasStaticMesh = true;
							entity.mesh = mesh->Mesh().GetResourceId();
							entity.materials.clear();
							for (const TResourcePtr<ResMaterial>& material : mesh->OverrideMaterials())
							{
								entity.materials.push_back(material.GetResourceId());
							}
						}
						else
						{
							entity.onlyTransformAndMesh = false;
							if (type == &RigidBodyComponent::StaticTypeInfo()
								&& reinterpret_cast<const RigidBodyComponent*>(storage.data())->GetMotionType() != PhysicsBodyMotion::Static)
							{
								SetReason(entity, AlwaysLoadedReason::MovableBody);
							}
							else if (!IsCellStreamable(*type))
							{
								SetReason(entity, AlwaysLoadedReason::UnsupportedComponent, typeName.ToView());
							}
						}
					}
					type->DestructAt(storage.data());
					if (!loaded)
					{
						outError = Message(u8"コンポーネントを読めない: ", typeName.ToView());
						return false;
					}
				}
				if (reader.HasError())
				{
					outError = Message(u8"cooked のエンティティ列が壊れている(エンティティ)");
					return false;
				}
				entity.end = reader.GetPosition();
				outEntities.push_back(std::move(entity));
			}
			if (reader.GetRemainingBytes() != 0)
			{
				outError = Message(u8"cooked のエンティティ列の後ろに余りがある");
				return false;
			}
			return true;
		}

		/** ローカルの箱を TRS で変換した世界の箱(8 隅)。 */
		[[nodiscard]] Aabb TransformBox(const Aabb& local, const Vector3f& t, const Quaternion& r, const Vector3f& s)
		{
			Aabb result{};
			for (uint32_t corner{ 0 }; corner < 8; ++corner)
			{
				const Vector3f p{ (corner & 1) ? local.max.GetX() : local.min.GetX(), (corner & 2) ? local.max.GetY() : local.min.GetY(),
					(corner & 4) ? local.max.GetZ() : local.min.GetZ() };
				const Vector3f world{ t + r.RotateVector(s * p) };
				if (corner == 0)
				{
					result = Aabb::Point(world);
				}
				else
				{
					result.Merge(Aabb::Point(world));
				}
			}
			return result;
		}

		/** 'ZPFB' を組む: ヘッダ + 依存 + 指定のエンティティの記録(元のバイト列をそのまま並べる)。 */
		[[nodiscard]] std::vector<std::byte> BuildCooked(const Span<const std::byte> cooked, const std::vector<Guid>& dependencies,
			const std::vector<EntityRecord>& entities, const std::vector<uint32_t>& indices)
		{
			BinaryWriter writer{ kCookedVersion };
			uint32_t magic{ kCookedMagic };
			uint32_t version{ kCookedVersion };
			uint32_t dependencyCount{ static_cast<uint32_t>(dependencies.size()) };
			writer(magic, version, dependencyCount);
			for (Guid dependency : dependencies)
			{
				writer(dependency.low, dependency.high);
			}
			uint32_t entityCount{ static_cast<uint32_t>(indices.size()) };
			writer(entityCount);
			std::vector<std::byte> bytes{ writer.GetData().begin(), writer.GetData().end() };
			for (const uint32_t index : indices)
			{
				const EntityRecord& entity{ entities[index] };
				bytes.insert(bytes.end(), cooked.begin() + static_cast<ptrdiff_t>(entity.begin), cooked.begin() + static_cast<ptrdiff_t>(entity.end));
			}
			return bytes;
		}

		[[nodiscard]] uint32_t AddAsset(StaticGeometryChunk& chunk, const Guid& asset)
		{
			const auto found{ std::find(chunk.assets.begin(), chunk.assets.end(), asset) };
			if (found != chunk.assets.end())
			{
				return static_cast<uint32_t>(found - chunk.assets.begin());
			}
			chunk.assets.push_back(asset);
			return static_cast<uint32_t>(chunk.assets.size() - 1);
		}

		struct CellKeyLess final
		{
			[[nodiscard]] bool operator()(const CellKey& a, const CellKey& b) const noexcept
			{
				if (a.grid != b.grid)
				{
					return a.grid < b.grid;
				}
				return a.z != b.z ? a.z < b.z : a.x < b.x;
			}
		};
	}

	const char8_t* ToString(const AlwaysLoadedReason reason) noexcept
	{
		switch (reason)
		{
		case AlwaysLoadedReason::None: return u8"None";
		case AlwaysLoadedReason::Script: return u8"スクリプトを持つ";
		case AlwaysLoadedReason::Reference: return u8"参照を持つ / 参照されている";
		case AlwaysLoadedReason::UnsupportedComponent: return u8"セルへ入れてよい型の表に無いコンポーネント";
		case AlwaysLoadedReason::MovableBody: return u8"Static でない剛体";
		case AlwaysLoadedReason::TooLarge: return u8"どの格子のセルにも収まらない";
		case AlwaysLoadedReason::NoTransform: return u8"位置が無い";
		}
		return u8"?";
	}

	LevelPartitionResult PartitionCookedLevel(const Span<const std::byte> cookedEntities, const LevelPartitionSettings& settings)
	{
		LevelPartitionResult result{};
		result.manifest.originX = settings.originX;
		result.manifest.originZ = settings.originZ;
		result.manifest.grids = settings.grids;
		if (!result.manifest.ValidateGrids(&result.error))
		{
			return result;
		}
		std::vector<Guid> dependencies{};
		std::vector<EntityRecord> entities{};
		if (!ParseCooked(cookedEntities, dependencies, entities, result.error))
		{
			return result;
		}

		// 1) 親子: 親は前に並ぶ(cook の順)。世界 TRS を合成し、まとまり(ルート)を決める。
		std::unordered_map<uint64_t, uint32_t> indexOf{};
		std::vector<uint32_t> roots{};
		for (uint32_t i{ 0 }; i < entities.size(); ++i)
		{
			EntityRecord& entity{ entities[i] };
			indexOf.emplace(entity.localId, i);
			const auto parent{ entity.parent != 0 ? indexOf.find(entity.parent) : indexOf.end() };
			if (parent == indexOf.end())
			{
				entity.root = i;
				entity.worldTranslation = entity.translation;
				entity.worldRotation = entity.rotation;
				entity.worldScale = entity.scale;
				roots.push_back(i);
				continue;
			}
			const EntityRecord& p{ entities[parent->second] };
			entity.root = p.root;
			entity.worldTranslation = p.worldTranslation + p.worldRotation.RotateVector(p.worldScale * entity.translation);
			entity.worldRotation = p.worldRotation * entity.rotation;
			entity.worldScale = p.worldScale * entity.scale;
		}

		// 2) まとまりごとの判定: 理由(子孫を含む)・参照(持つ側と宛先の両方)・bounds。
		struct RootInfo final
		{
			AlwaysLoadedReason reason{ AlwaysLoadedReason::None };
			String detail{};
			Aabb bounds{};
			bool hasBounds{ false };
			bool hasChildren{ false };
		};
		std::unordered_map<uint32_t, RootInfo> rootInfo{};
		for (const uint32_t root : roots)
		{
			rootInfo.emplace(root, RootInfo{});
		}
		const auto mark = [&](const uint32_t root, const AlwaysLoadedReason reason, const StringView detail)
		{
			RootInfo& info{ rootInfo[root] };
			if (info.reason == AlwaysLoadedReason::None)
			{
				info.reason = reason;
				info.detail = detail;
			}
		};
		for (uint32_t i{ 0 }; i < entities.size(); ++i)
		{
			const EntityRecord& entity{ entities[i] };
			RootInfo& info{ rootInfo[entity.root] };
			info.hasChildren = info.hasChildren || entity.root != i;
			if (entity.reason != AlwaysLoadedReason::None)
			{
				mark(entity.root, entity.reason, entity.reasonDetail.ToView());
			}
			for (const uint64_t target : entity.refTargets)
			{
				const auto found{ indexOf.find(target) };
				if (found != indexOf.end())
				{
					mark(entities[found->second].root, AlwaysLoadedReason::Reference, entity.name.ToView()); // 参照されている側も
				}
			}
			if (entity.root == i && !entity.hasTransform)
			{
				mark(entity.root, AlwaysLoadedReason::NoTransform, {});
			}
			Aabb box{ Aabb::Point(entity.worldTranslation) };
			if (entity.hasStaticMesh)
			{
				const auto bounds{ settings.meshBounds.find(entity.mesh) };
				if (bounds != settings.meshBounds.end())
				{
					box = TransformBox(bounds->second, entity.worldTranslation, entity.worldRotation, entity.worldScale);
				}
			}
			if (!info.hasBounds)
			{
				info.bounds = box;
				info.hasBounds = true;
			}
			else
			{
				info.bounds.Merge(box);
			}
		}

		// 3) 所属: 格子 = 水平の大きさが cellSize 以下の最も細かい格子 / セル = bounds の中心。
		std::vector<uint32_t> alwaysLoaded{};
		std::map<CellKey, uint32_t, CellKeyLess> cellIndex{};
		std::vector<std::vector<uint32_t>> cellEntities{};
		const auto cellFor = [&](const CellKey& key, const Aabb& bounds) -> uint32_t
		{
			const auto [it, inserted]{ cellIndex.emplace(key, static_cast<uint32_t>(result.manifest.cells.size())) };
			if (inserted)
			{
				CellDesc cell{};
				cell.key = key;
				cell.bounds = bounds;
				result.manifest.cells.push_back(std::move(cell));
				cellEntities.emplace_back();
			}
			else
			{
				result.manifest.cells[it->second].bounds.Merge(bounds);
			}
			return it->second;
		};
		std::vector<int32_t> cellOfRoot(entities.size(), -1);
		for (const uint32_t root : roots)
		{
			RootInfo& info{ rootInfo[root] };
			if (info.reason == AlwaysLoadedReason::None)
			{
				const Vector3f extent{ info.bounds.Extent() };
				const float size{ (std::max)(extent.GetX(), extent.GetZ()) };
				int32_t grid{ -1 };
				for (uint32_t g{ 0 }; g < settings.grids.size(); ++g)
				{
					if (size <= settings.grids[g].cellSize)
					{
						grid = static_cast<int32_t>(g);
						break;
					}
				}
				if (grid < 0)
				{
					mark(root, AlwaysLoadedReason::TooLarge, {});
				}
				else
				{
					const CellKey key{ CellKeyAt(result.manifest, static_cast<uint16_t>(grid), info.bounds.Center()) };
					cellOfRoot[root] = static_cast<int32_t>(cellFor(key, info.bounds));
				}
			}
			if (info.reason != AlwaysLoadedReason::None)
			{
				result.alwaysLoadedReport.push_back(LevelPartitionReportEntry{ entities[root].localId, entities[root].name, info.reason, info.detail });
			}
		}

		// まとまりが参照する資産(C# が渡す。無ければ cook の読み取りで分かる StaticMesh の分)。
		const auto addUnique = [](std::vector<Guid>& list, const Guid& id)
		{
			if (id != Guid{} && std::find(list.begin(), list.end(), id) == list.end())
			{
				list.push_back(id);
			}
		};
		std::unordered_map<uint32_t, std::vector<Guid>> assetsOfRoot{};
		for (const uint32_t root : roots)
		{
			std::vector<Guid>& assets{ assetsOfRoot[root] };
			if (const auto given{ settings.rootAssets.find(entities[root].localId) }; given != settings.rootAssets.end())
			{
				for (const Guid& id : given->second)
				{
					addUnique(assets, id);
				}
			}
		}
		for (const EntityRecord& entity : entities)
		{
			if (entity.hasStaticMesh)
			{
				std::vector<Guid>& assets{ assetsOfRoot[entity.root] };
				addUnique(assets, entity.mesh);
				for (const Guid& material : entity.materials)
				{
					addUnique(assets, material);
				}
			}
		}
		for (const uint32_t root : roots)
		{
			const int32_t cell{ cellOfRoot[root] };
			for (const Guid& id : assetsOfRoot[root])
			{
				addUnique(cell < 0 ? result.alwaysLoadedDependencies : result.manifest.cells[static_cast<uint32_t>(cell)].dependencies, id);
			}
		}

		// 4) 振り分け: 常時常駐 / セルの静的ジオメトリ / セルのエンティティの塊(元の順を保つ = 親が先)。
		for (uint32_t i{ 0 }; i < entities.size(); ++i)
		{
			const EntityRecord& entity{ entities[i] };
			const int32_t cell{ cellOfRoot[entity.root] };
			if (cell < 0)
			{
				alwaysLoaded.push_back(i);
				continue;
			}
			const RootInfo& info{ rootInfo[entity.root] };
			const bool staticGeometry{ settings.staticGeometry && !info.hasChildren && entity.onlyTransformAndMesh && entity.hasStaticMesh
				&& entity.hasTransform && entity.visible && entity.mesh != Guid{} };
			if (staticGeometry)
			{
				StaticGeometryChunk& chunk{ result.manifest.cells[static_cast<uint32_t>(cell)].staticGeometry };
				StaticGeometryInstance instance{};
				instance.mesh = AddAsset(chunk, entity.mesh);
				for (const Guid& material : entity.materials)
				{
					instance.materialOverrides.push_back(material == Guid{} ? kDefaultMaterial : AddAsset(chunk, material));
				}
				instance.translation = entity.worldTranslation;
				instance.rotation = entity.worldRotation;
				instance.scale = entity.worldScale;
				instance.stableId = entity.localId;
				chunk.instances.push_back(std::move(instance));
				++result.staticInstances;
				continue;
			}
			cellEntities[static_cast<uint32_t>(cell)].push_back(i);
			result.entityChunkRoots += entity.root == i ? 1 : 0;
		}

		result.alwaysLoaded = BuildCooked(cookedEntities, result.alwaysLoadedDependencies, entities, alwaysLoaded);
		(void)dependencies; // 元の列の依存(全体)。分けた後は常時常駐とセルごとの依存で置き換える
		for (uint32_t cell{ 0 }; cell < result.manifest.cells.size(); ++cell)
		{
			if (cellEntities[cell].empty())
			{
				continue;
			}
			// 塊のヘッダの依存 = セルの依存(セルの準備で読む集合と同じ)。
			result.manifest.cells[cell].entityChunk = BuildCooked(cookedEntities, result.manifest.cells[cell].dependencies, entities,
				cellEntities[cell]);
		}
		result.succeeded = true;
		return result;
	}
}
