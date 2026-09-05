#include "SceneSyncWorldApplier.h"
#include <ZnCore/Reflection/Cast.h>

#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/ScriptComponent.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnRenderIntegration/RenderSceneBinder.h>
#include <ZnEditorRuntime/PreviewSessionSubsystem.h> // ホットリロードのプレビュー通知
#include <ZnAsset/FieldTaggedReader.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Reflection/TypeInfo.h>

#include <cstring>
#include <optional>
#include <utility>
#include <vector>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogSceneSyncApplier, Info, All);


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

		// 型記述(ReflectedTypeDesc)に従って値1個を書き込む。**フィールド自身と配列要素の両方がこの1関数を通る**。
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
				// (resourceAssignFn = SetAssetId)を通す(guid 変更時は旧参照を解放して未解決化・
				// 同一 guid は no-op で解決済みキャッシュを壊さない)。AttachComponent は upsert なので
				// 生きたコンポーネントへの再適用でも安全。配列要素も同じ経路。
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
					const AssetId rootId{ ref };
					resources.RequestRoots(Span<const AssetId>{ &rootId, 1 });
				}
				break;
			}
			default:
				break; // String 等はコンポーネント未使用のため未対応(必要時に追加)
			}
		}
	}

	SceneSyncWorldApplier::SceneSyncWorldApplier(World& world, ResourceManager& resources, RenderSceneBinder& renderBinding)
		: _world{ world }
		, _resources{ resources }
		, _renderBinding{ renderBinding }
	{
	}

	void SceneSyncWorldApplier::RegisterAssetPath(const Guid& asset, const std::u8string_view absolutePath)
	{
		if (absolutePath.empty())
		{
			return;
		}
		_resources.RegisterAssetPath(AssetId{ asset }, std::u8string{ absolutePath });
		ZEN_LOG(LogSceneSyncApplier, Info, u8"RegisterAssetPath: {GuidLow}", asset.low);
		// 型別の無効化・再解決(ホットリロード/後着依存/未解決再試行)は binder の単一入口に集約。
		_renderBinding.OnAssetPathRegistered(asset);
		// プレビューワールドはメイン binder のリロード経路の外にいる(表示中メッシュが旧世代を
		// 掴んだままコリジョン等が stale になる)ため、表示中セッションへ再解決を通知する。
		if (PreviewSessionSubsystem* preview{ PreviewSessionSubsystem::GetActive() })
		{
			preview->NotifyAssetReloaded(asset);
		}
	}

	void SceneSyncWorldApplier::BeginLoad()
	{
		// binding の解放を World 破棄より**先**に行う(消えた entity を key にした handle を残さない)。
		_renderBinding.Reset();
		const std::vector<EntityId> roots{ _world.Roots() };
		for (const EntityId root : roots)
		{
			_world.DestroyEntity(root);
		}
		_toNative.clear();
		_toEditor.clear();
	}

	void SceneSyncWorldApplier::EndLoad()
	{
	}

	void SceneSyncWorldApplier::Spawn(uint64_t id, uint64_t parent, int32_t index, std::string name, const bool visible)
	{
		const EntityId nativeId{ _world.CreateEntity(std::move(name)) };
		_toNative[id] = nativeId;
		_toEditor[Raw(nativeId)] = id;

		if (parent != 0)
		{
			const auto it{ _toNative.find(parent) };
			if (it != _toNative.end())
			{
				_world.SetParent(nativeId, it->second, index);
			}
		}
		_world.SetVisible(nativeId, visible); // 初期状態(既定 true なら no-op)
		// component は後続の AttachComponent が付けてマークする(Spawn 時点では描画物なし)。
	}

	void SceneSyncWorldApplier::SetVisibility(uint64_t id, const bool visible, const bool editorHidden)
	{
		const auto it{ _toNative.find(id) };
		if (it == _toNative.end())
		{
			return;
		}
		// 導出(階層 AND)と変更リスト積みは World が行い、描画は binder の flush が追従する。
		_world.SetVisible(it->second, visible);
		_world.SetEditorHidden(it->second, editorHidden);
	}

	void SceneSyncWorldApplier::Destroy(uint64_t id)
	{
		const auto it{ _toNative.find(id) };
		if (it == _toNative.end())
		{
			return;
		}

		const EntityId nativeRoot{ it->second };
		EraseSubtreeFromMaps(nativeRoot); // subtree の各 entity で binding も解放する
		_world.DestroyEntity(nativeRoot);
	}

	void SceneSyncWorldApplier::Rename(uint64_t id, std::string name)
	{
		const auto it{ _toNative.find(id) };
		if (it == _toNative.end())
		{
			return;
		}

		if (Entity* entity{ _world.GetEntity(it->second) })
		{
			entity->SetName(std::move(name));
		}
	}

	void SceneSyncWorldApplier::Reparent(uint64_t id, uint64_t parent, int32_t index)
	{
		const auto it{ _toNative.find(id) };
		if (it == _toNative.end())
		{
			return;
		}

		EntityId nativeParent{};
		if (parent != 0)
		{
			const auto parentIt{ _toNative.find(parent) };
			if (parentIt != _toNative.end())
			{
				nativeParent = parentIt->second;
			}
		}
		// 親が変わると world transform(階層合成)が変わる。World::SetParent が変更リストへ積み、
		// binder の PreRender flush がサブツリーを再同期する(SyncEntity は子孫へ再帰)。
		_world.SetParent(it->second, nativeParent, index);
	}

	// エディタの ComponentInstance を native コンポーネントとして具現化する。
	// typeName → TypeInfo(reflection) → 生成 → ZTFS v2 payload のフィールドを reflection で書き込む。
	// 未知の型/壊れた payload は無視(スキーマずれに寛容=エディタが新しくても落ちない)。
	void SceneSyncWorldApplier::AttachComponent(uint64_t id, const std::string& typeName, Span<const std::byte> blob)
	{
		const auto it{ _toNative.find(id) };
		if (it == _toNative.end())
		{
			return;
		}
		Entity* entity{ _world.GetEntity(it->second) };
		if (entity == nullptr)
		{
			return;
		}
		const TypeInfo* type{ TypeRegistry::Get().FindByName(
			reinterpret_cast<const char8_t*>(typeName.c_str())) };
		if (type == nullptr)
		{
			// native reflection に無い型名は C# スクリプト型の可能性(スクリプト型はエディタの schema にだけ
			// 存在し、ランタイムでは ScriptComponent アンカー+managed インスタンスとして具現化する)。
			// スクリプトでも無ければ従来どおり skip(ランタイムが古い等に寛容)。
			TryAttachScriptComponent(it->second, *entity, typeName, blob);
			return;
		}
		// upsert: 同型の既存コンポーネントがあればそこへ再適用する(プロパティ編集の再送で重複させない)。
		// 無ければ生成。エディタは Spawn 直後と編集のたびに AttachComponent を送るので、両者を吸収する。
		EntityComponent* component{ entity->FindComponentByType(type) };
		if (component == nullptr)
		{
			component = entity->CreateComponent(type);
		}
		if (component == nullptr)
		{
			return;
		}
		if (const std::optional<FieldTaggedValue> root{ ParseFieldTagged(blob) })
		{
			ApplyTaggedFields(component, *type, *root, _resources);
		}
		// reflection 直書き(セッターを通らない)なので明示マークする。描画反映は binder の PreRender flush
		// (SyncEntity は entity 全体を再導出 = TransformComponent の変更が sibling の mesh/light に波及)。
		component->MarkChanged();
	}

	// AttachComponent の script 型経路: 型名が managed スクリプトなら ScriptComponent(アンカー)を upsert し、
	// managed 側へ通知する(blob=ZTFS v2 はそのまま渡し、復号・適用は managed が行う)。
	void SceneSyncWorldApplier::TryAttachScriptComponent(
		EntityId nativeId, Entity& entity, const std::string& typeName, Span<const std::byte> blob)
	{
		ScriptComponentSink* sink{ _world.Subsystems().Get<ScriptComponentSink>() };
		const StringView typeNameView{ reinterpret_cast<const char8_t*>(typeName.data()), typeName.size() };
		if (sink == nullptr || !sink->IsScriptType(typeNameView))
		{
			return;
		}
		// upsert: 同じ scriptType のアンカーが既にあれば生成しない(プロパティ再送は managed 側が吸収)。
		const std::u8string_view wanted{ reinterpret_cast<const char8_t*>(typeName.data()), typeName.size() };
		ScriptComponent* anchor{ nullptr };
		entity.ForEachComponent([&](EntityComponent& component)
			{
				if (ScriptComponent* script{ Cast<ScriptComponent>(&component) };
					script != nullptr && std::u8string_view{ script->GetScriptType() } == wanted)
				{
					anchor = script;
				}
			});
		if (anchor == nullptr)
		{
			auto* created{ new ScriptComponent() };
			created->SetScriptType(std::u8string{ wanted });
			entity.AddComponent(created); // 所有はエンティティ
		}
		sink->OnScriptAttached(nativeId, typeNameView, blob);
	}

	// エンティティから型一致のコンポーネントを破棄し、描画側の binding も同期で外す。
	void SceneSyncWorldApplier::DetachComponent(uint64_t id, const std::string& typeName)
	{
		const auto it{ _toNative.find(id) };
		if (it == _toNative.end())
		{
			return;
		}
		Entity* entity{ _world.GetEntity(it->second) };
		if (entity == nullptr)
		{
			return;
		}
		const TypeInfo* type{ TypeRegistry::Get().FindByName(
			reinterpret_cast<const char8_t*>(typeName.c_str())) };
		if (type == nullptr)
		{
			TryDetachScriptComponent(it->second, *entity, typeName); // script 型の detach 経路
			return;
		}
		if (EntityComponent* component{ entity->FindComponentByType(type) })
		{
			// binding の解放は OnComponentRemoving 観測者(binder)が行い、DestroyComponent 自身が
			// 変更リストへ積む → flush の SyncEntity diff が索引の残滓を掃除する(明示 Sync 不要)。
			entity->DestroyComponent(component->GetComponentID());
		}
	}

	// DetachComponent の script 型経路: アンカー(ScriptComponent)を外し、managed インスタンスも外す。
	void SceneSyncWorldApplier::TryDetachScriptComponent(EntityId nativeId, Entity& entity, const std::string& typeName)
	{
		ScriptComponentSink* sink{ _world.Subsystems().Get<ScriptComponentSink>() };
		const StringView typeNameView{ reinterpret_cast<const char8_t*>(typeName.data()), typeName.size() };
		if (sink == nullptr || !sink->IsScriptType(typeNameView))
		{
			return; // スクリプトでもない未知型は従来どおり skip
		}
		const std::u8string_view wanted{ reinterpret_cast<const char8_t*>(typeName.data()), typeName.size() };
		ScriptComponent* anchor{ nullptr };
		entity.ForEachComponent([&](EntityComponent& component)
			{
				if (ScriptComponent* script{ Cast<ScriptComponent>(&component) };
					script != nullptr && std::u8string_view{ script->GetScriptType() } == wanted)
				{
					anchor = script;
				}
			});
		if (anchor != nullptr)
		{
			// アンカー破棄 → WorldObserver 経由で managed 側の detach が自動で走る(手動通知しない)。
			entity.DestroyComponent(anchor->GetComponentID());
		}
		else
		{
			// アンカー未生成(旧状態/取りこぼし)の保険として直接通知する。
			sink->OnScriptDetached(nativeId, typeNameView);
		}
	}

	void SceneSyncWorldApplier::EraseSubtreeFromMaps(EntityId native)
	{
		if (const Entity* entity{ _world.GetEntity(native) })
		{
			const std::vector<EntityId> children{ entity->GetChildren() };
			for (const EntityId child : children)
			{
				EraseSubtreeFromMaps(child);
			}
		}

		// 描画 binding / managed スクリプトの後始末はここではしない: 後続の World::DestroyEntity が
		// WorldObserver(binder / ScriptComponentSink)へ通知する=直接破棄と同じ単一経路。

		const auto editorIt{ _toEditor.find(Raw(native)) };
		if (editorIt != _toEditor.end())
		{
			_toNative.erase(editorIt->second);
			_toEditor.erase(editorIt);
		}
	}

	uint64_t SceneSyncWorldApplier::Raw(EntityId id)
	{
		return static_cast<uint64_t>(id);
	}

	uint64_t SceneSyncWorldApplier::ToNativeRaw(uint64_t editorId) const
	{
		const auto it{ _toNative.find(editorId) };
		return it != _toNative.end() ? Raw(it->second) : 0;
	}

	uint64_t SceneSyncWorldApplier::ToEditorId(uint64_t nativeRaw) const
	{
		const auto it{ _toEditor.find(nativeRaw) };
		return it != _toEditor.end() ? it->second : 0;
	}
}
