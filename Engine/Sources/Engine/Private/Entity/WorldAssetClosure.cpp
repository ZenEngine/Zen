#include <ZnEngine/Entity/WorldAssetClosure.h>

#include <ZnAsset/FieldTaggedReader.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Reflection/Cast.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/ScriptComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Entity/World.h>

#include <algorithm>
#include <cstring>
#include <optional>
#include <string>
#include <unordered_set>

namespace zen
{
	namespace
	{
		struct GuidHash final
		{
			[[nodiscard]] size_t operator()(const Guid& id) const noexcept
			{
				return static_cast<size_t>(id.low ^ (id.high * 0x9E3779B97F4A7C15ull));
			}
		};

		/** 集める先(重複なし・見つけた順)。 */
		struct RootCollector final
		{
			std::vector<ResourceId>& out;
			std::unordered_set<Guid, GuidHash> seen{};

			void Add(const Guid& id)
			{
				if (id.IsValid() && seen.insert(id).second)
				{
					out.push_back(ResourceId{ id });
				}
			}
		};

		void CollectObject(const std::byte* object, const TypeInfo& type, RootCollector& collector, uint32_t depth);

		/** 値 1 個(単独のフィールド・配列の要素)。TResourcePtr の先頭 16B = Guid(identity)。 */
		void CollectValue(const std::byte* src, const ReflectedTypeDesc& type, RootCollector& collector, const uint32_t depth)
		{
			if (type.kind == ReflectedKind::ResourceRef)
			{
				Guid id{};
				std::memcpy(&id, src, sizeof(id));
				collector.Add(id);
			}
			else if (type.kind == ReflectedKind::Struct && type.structType != nullptr)
			{
				CollectObject(src, *type.structType, collector, depth + 1);
			}
		}

		/** 継承チェーンの全フィールド(Transient も = 実行時に参照していれば閉包に入る)。 */
		void CollectObject(const std::byte* object, const TypeInfo& type, RootCollector& collector, const uint32_t depth)
		{
			if (depth > 16)
			{
				return; // 再帰型の保険(値型の自己参照は配列越しにしか起きない)
			}
			for (const TypeInfo* t{ &type }; t != nullptr; t = t->GetSuper())
			{
				for (const ReflectedField& field : t->GetFields())
				{
					const std::byte* src{ object + field.offset };
					if (field.type.kind == ReflectedKind::Vector)
					{
						if (field.vectorSizeFn == nullptr || field.vectorDataFn == nullptr
							|| (field.element.kind != ReflectedKind::ResourceRef && field.element.kind != ReflectedKind::Struct))
						{
							continue;
						}
						const size_t count{ field.vectorSizeFn(src) };
						// vectorDataFn は非 const だが、ここでは読むだけ。
						const auto* elements{ static_cast<const std::byte*>(field.vectorDataFn(const_cast<std::byte*>(src))) };
						for (size_t i{ 0 }; i < count; ++i)
						{
							CollectValue(elements + i * field.elementSize, field.element, collector, depth);
						}
					}
					else
					{
						CollectValue(src, field.type, collector, depth);
					}
				}
			}
		}

		/** スクリプトの値(ZTFS v2)の中の AssetRef(C++ はスクリプトの型を知らないので wire で見分ける)。 */
		void CollectDocument(const FieldTaggedValue& value, RootCollector& collector, const uint32_t depth)
		{
			if (depth > 32)
			{
				return;
			}
			uint64_t low{ 0 };
			uint64_t high{ 0 };
			if (value.TryGetAssetRef(low, high))
			{
				collector.Add(Guid{ low, high });
				return;
			}
			for (const auto& [name, field] : value.Fields())
			{
				CollectDocument(field, collector, depth + 1);
			}
			for (const FieldTaggedValue& item : value.Items())
			{
				CollectDocument(item, collector, depth + 1);
			}
		}

		[[nodiscard]] bool IsFailed(const ResourceState state) noexcept
		{
			return state == ResourceState::FailedSelf || state == ResourceState::FailedDependency;
		}

		/** 失敗の行が「場所の未着」か(自分、または Hard 閉包の自分で失敗した行の場所が未登録)。 */
		[[nodiscard]] bool IsAwaitingRegistration(const ResourceManager& resources, const ResourceId& id, const ResourceState state)
		{
			if (resources.FindAssetPath(id) == nullptr)
			{
				return true;
			}
			if (state != ResourceState::FailedDependency)
			{
				return false;
			}
			std::vector<Guid> closure{};
			resources.CollectHardClosure(id.value, closure);
			return std::any_of(closure.begin(), closure.end(), [&](const Guid& dependency)
				{
					const ResourceId dependencyId{ dependency };
					return resources.GetState(dependencyId) == ResourceState::FailedSelf && resources.FindAssetPath(dependencyId) == nullptr;
				});
		}
	}

	void CollectWorldAssetRoots(World& world, std::vector<ResourceId>& out)
	{
		RootCollector collector{ out };
		for (const ResourceId& existing : out)
		{
			collector.seen.insert(existing.value);
		}
		for (Entity& entity : world.Entities())
		{
			entity.ForEachComponent([&](const EntityComponent& component)
				{
					if (const ScriptComponent* script{ Cast<const ScriptComponent>(&component) })
					{
						const Span<const std::byte> fields{ script->GetFields() };
						if (!fields.empty())
						{
							if (const std::optional<FieldTaggedValue> root{ ParseFieldTagged(fields) })
							{
								CollectDocument(*root, collector, 0);
							}
						}
						return;
					}
					CollectObject(reinterpret_cast<const std::byte*>(&component), component.GetTypeInfo(), collector, 0);
				});
		}
	}

	WorldAssetReadiness EvaluateAssetReadiness(
		ResourceManager& resources, const Span<const ResourceId> roots, const bool requestRoots, const bool waitForRegistration)
	{
		if (requestRoots && !roots.empty())
		{
			resources.RequestRoots(roots);
		}
		WorldAssetReadiness result{};
		result.total = static_cast<uint32_t>(roots.size());
		for (const ResourceId& id : roots)
		{
			const ResourceState state{ resources.GetState(id) };
			if (state == ResourceState::ReadyWithHardDeps)
			{
				++result.ready;
			}
			else if (IsFailed(state))
			{
				if (waitForRegistration && IsAwaitingRegistration(resources, id, state))
				{
					result.pending.push_back(id);
				}
				else
				{
					result.failed.push_back(id);
				}
			}
			else
			{
				result.pending.push_back(id); // Unknown(要求前)/ Queued / Loading / PayloadReady(閉包待ち)
			}
		}
		return result;
	}

	String DescribeAssets(const ResourceManager& resources, const Span<const ResourceId> ids, const uint32_t maxNames)
	{
		String text{};
		uint32_t written{ 0 };
		for (const ResourceId& id : ids)
		{
			if (written == maxNames)
			{
				text += StringView{ u8" ほか " };
				const std::string rest{ std::to_string(ids.size() - written) };
				text += StringView{ reinterpret_cast<const char8_t*>(rest.data()), rest.size() };
				text += StringView{ u8" 件" };
				break;
			}
			if (written != 0)
			{
				text += StringView{ u8", " };
			}
			if (const std::u8string* path{ resources.FindAssetPath(id) })
			{
				text += StringView{ path->data(), path->size() };
			}
			else
			{
				text += id.value.ToString().ToView();
				text += StringView{ u8"(場所が未登録)" };
			}
			++written;
		}
		return text;
	}
}
