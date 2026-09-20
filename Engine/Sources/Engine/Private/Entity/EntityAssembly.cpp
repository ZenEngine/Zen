#include <ZnEngine/Entity/EntityAssembly.h>

#include <ZnAsset/FieldTaggedReader.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Reflection/Cast.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/ScriptComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>

#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zen
{
	namespace
	{
		void ApplyTaggedValue(std::byte* dst, const ReflectedTypeDesc& type, const FieldTaggedValue& value,
			ResourceManager& resources);

		// ZTFS v2(名前キー)のフィールドを reflection(offset)でオブジェクトへ書き込む。型の継承チェーンを辿り、
		// tagged 側に存在するフィールドだけ適用(欠落=既定のまま・未知=無視。スキーマ進化に強い)。
		void ApplyTaggedFields(void* object, const TypeInfo& type, const FieldTaggedValue& tagged,
			ResourceManager& resources)
		{
			for (const TypeInfo* t{ &type }; t != nullptr; t = t->GetSuper())
			{
				for (const ReflectedField& field : t->GetFields())
				{
					if (const FieldTaggedValue* value{ tagged.Field(field.name) })
					{
						std::byte* dst{ static_cast<std::byte*>(object) + field.offset };
						if (field.type.kind == ReflectedKind::Vector)
						{
							// Array = count と要素列。位置が意味を持つ(index=materialSlot 等)ので長さごと反映し、
							// Null 要素(エディタの「参照なし」スロット)は既定構築のまま触らない。
							if (value->Wire() != FieldWire::Array || field.vectorResizeFn == nullptr)
							{
								continue;
							}
							const std::vector<FieldTaggedValue>& items{ value->Items() };
							field.vectorResizeFn(dst, items.size());
							std::byte* elements{ static_cast<std::byte*>(field.vectorDataFn(dst)) };
							for (size_t i{ 0 }; i < items.size(); ++i)
							{
								if (!items[i].IsNull())
								{
									ApplyTaggedValue(elements + i * field.elementSize, field.element, items[i], resources);
								}
							}
						}
						else
						{
							ApplyTaggedValue(dst, field.type, *value, resources);
						}
					}
				}
			}
		}

		// 型記述(ReflectedTypeDesc)に従って値 1 個を書き込む。**フィールド自身と配列要素の両方がこの 1 関数を通る**。
		void ApplyTaggedValue(std::byte* dst, const ReflectedTypeDesc& type, const FieldTaggedValue& value,
			ResourceManager& resources)
		{
			switch (type.kind)
			{
			case ReflectedKind::Bool:
			{
				const bool v{ value.AsBool() };
				std::memcpy(dst, &v, sizeof(v));
				break;
			}
			case ReflectedKind::Float:
			{
				const float v{ value.AsFloat() };
				std::memcpy(dst, &v, sizeof(v));
				break;
			}
			case ReflectedKind::Double:
			{
				const double v{ value.AsDouble() };
				std::memcpy(dst, &v, sizeof(v));
				break;
			}
			case ReflectedKind::Int8:
			case ReflectedKind::UInt8:
			case ReflectedKind::Int16:
			case ReflectedKind::UInt16:
			case ReflectedKind::Int32:
			case ReflectedKind::UInt32:
			case ReflectedKind::Int64:
			case ReflectedKind::UInt64:
			{
				// little-endian 前提: int64 の下位バイトをフィールド幅ぶんコピー(符号付きも同値)。
				const int64_t v{ value.AsInt() };
				std::memcpy(dst, &v, GetReflectedKindSize(type.kind));
				break;
			}
			case ReflectedKind::Struct:
			{
				if (type.structType != nullptr)
				{
					ApplyTaggedFields(dst, *type.structType, value, resources); // Vector3f/Quaternion 等を再帰
				}
				break;
			}
			case ReflectedKind::ResourceRef:
			{
				// wire 表現は AssetRef(16B = Low/High)。
				// TResourcePtr は所有(参照カウント)ハンドルなので、生 memcpy でなく型付き代入フック
				// (resourceAssignFn = SetResourceId)を通す(guid 変更時は旧参照を解放して未解決化・
				// 同一 guid は no-op で解決済みキャッシュを壊さない)。upsert なので生きたコンポーネントへの
				// 再適用でも安全。配列要素も同じ経路。
				ZEN_CHECK(type.resourceAssignFn != nullptr);
				uint64_t low{ 0 };
				uint64_t high{ 0 };
				(void)value.TryGetAssetRef(low, high);
				const Guid ref{ low, high };
				type.resourceAssignFn(dst, ref);
				// ライブ World は cook 済み ImportMap を持たない=参照代入がルート要求の境界。
				// 参照先の Hard 閉包(mesh→material→texture 等)は fan-out が自動ロードする。
				if (ref.IsValid())
				{
					const ResourceId rootId{ ref };
					resources.RequestRoots(Span<const ResourceId>{ &rootId, 1 });
				}
				break;
			}
			default:
				break; // String 等はコンポーネント未使用のため未対応(必要時に追加)
			}
		}

		[[nodiscard]] ScriptComponent* FindScriptAnchor(Entity& entity, const StringView scriptType)
		{
			const std::u8string_view wanted{ scriptType.GetData(), scriptType.Len() };
			ScriptComponent* anchor{ nullptr };
			entity.ForEachComponent([&](EntityComponent& component)
				{
					if (ScriptComponent* script{ Cast<ScriptComponent>(&component) };
						script != nullptr && anchor == nullptr && std::u8string_view{ script->GetScriptType() } == wanted)
					{
						anchor = script;
					}
				});
			return anchor;
		}
	}

	ComponentTypeResolution ResolveComponentType(World& world, const StringView typeName)
	{
		ComponentTypeResolution result{};
		result.native = TypeRegistry::Get().FindByName(typeName);
		if (result.native == nullptr)
		{
			// native reflection に無い型名は managed スクリプト型の可能性(スクリプト型はエディタの schema にだけ
			// 存在し、ランタイムでは ScriptComponent アンカー + managed インスタンスとして具現化する)。
			const ScriptComponentSink* sink{ world.Subsystems().Get<ScriptComponentSink>() };
			result.script = sink != nullptr && sink->IsScriptType(typeName);
		}
		return result;
	}

	EntityComponent* UpsertNativeComponent(Entity& entity, const TypeInfo& type)
	{
		if (EntityComponent* existing{ entity.FindComponentByType(&type) })
		{
			return existing;
		}
		return entity.CreateComponent(&type);
	}

	bool ApplyNamedFieldDocument(
		EntityComponent& component, const TypeInfo& type, const Span<const std::byte> document, ResourceManager& resources)
	{
		const std::optional<FieldTaggedValue> root{ ParseFieldTagged(document) };
		if (!root.has_value())
		{
			return false;
		}
		ApplyTaggedFields(&component, type, *root, resources);
		// reflection 直書き(セッターを通らない)なので明示マークする。描画反映は binder の PreRender flush
		// (SyncEntity は entity 全体を再導出 = TransformComponent の変更が sibling の mesh/light に波及)。
		component.MarkChanged();
		return true;
	}

	bool DetachNativeComponent(Entity& entity, const TypeInfo& type)
	{
		EntityComponent* component{ entity.FindComponentByType(&type) };
		if (component == nullptr)
		{
			return false;
		}
		// binding の解放は OnComponentRemoving 観測者(binder)が行い、DestroyComponent 自身が
		// 変更リストへ積む → flush の SyncEntity diff が索引の残滓を掃除する(明示 Sync 不要)。
		entity.DestroyComponentImmediate(component->GetComponentHandle());
		return true;
	}

	ScriptComponent* AttachScriptComponent(
		World& world, const EntityHandle id, Entity& entity, const StringView scriptType, const Span<const std::byte> fields)
	{
		ScriptComponent* anchor{ FindScriptAnchor(entity, scriptType) };
		if (anchor == nullptr)
		{
			anchor = new ScriptComponent();
			anchor->SetScriptType(std::u8string{ scriptType.GetData(), scriptType.Len() });
			entity.AddComponent(anchor); // 所有はエンティティ(sink は WorldObserver としてここで既定値インスタンスを作る)
		}
		if (ScriptComponentSink* sink{ world.Subsystems().Get<ScriptComponentSink>() })
		{
			sink->OnScriptAttached(id, scriptType, fields); // upsert(値の再送も同じ入口)
		}
		return anchor;
	}

	bool DetachScriptComponent(World& world, const EntityHandle id, Entity& entity, const StringView scriptType)
	{
		if (ScriptComponent* anchor{ FindScriptAnchor(entity, scriptType) })
		{
			// アンカー破棄 → WorldObserver 経由で managed 側の detach が自動で走る(手動通知しない)。
			entity.DestroyComponentImmediate(anchor->GetComponentHandle());
			return true;
		}
		if (ScriptComponentSink* sink{ world.Subsystems().Get<ScriptComponentSink>() })
		{
			sink->OnScriptDetached(id, scriptType); // アンカー未生成(旧状態/取りこぼし)の保険
			return true;
		}
		return false;
	}
}
