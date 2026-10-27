#include <ZnCore/Reflection/ObjectRefTranslator.h>
#include <ZnEngine/Entity/EntityAssembly.h>

#include <ZnAsset/FieldTaggedReader.h>
#include <ZnAsset/FieldTaggedWriter.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Reflection/Cast.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/ScriptComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>

#include <algorithm>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogEntityAssembly, Info, All);

		void ApplyTaggedValue(std::byte* dst, const ReflectedTypeDesc& type, const FieldTaggedValue& value,
			ResourceManager& resources, ObjectRefTranslator* refs, AssetRefUsage usage = AssetRefUsage::None);

		/** フィールドの宣言から参照の使われ方(cook が ImportMap 行へ書くものと同じ)。 */
		[[nodiscard]] AssetRefUsage UsageOf(const ReflectedField& field) noexcept
		{
			return field.IsFullMipResidency() ? AssetRefUsage::FullMipResidency : AssetRefUsage::None;
		}

		// ZTFS v2(名前キー)のフィールドを reflection(offset)でオブジェクトへ書き込む。型の継承チェーンを辿り、
		// tagged 側に存在するフィールドだけ適用(欠落=既定のまま・未知=無視。スキーマ進化に強い)。
		void ApplyTaggedFields(void* object, const TypeInfo& type, const FieldTaggedValue& tagged,
			ResourceManager& resources, ObjectRefTranslator* refs)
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
									ApplyTaggedValue(elements + i * field.elementSize, field.element, items[i], resources, refs, UsageOf(field));
								}
							}
						}
						else
						{
							ApplyTaggedValue(dst, field.type, *value, resources, refs, UsageOf(field));
						}
					}
				}
			}
		}

		// 型記述(ReflectedTypeDesc)に従って値 1 個を書き込む。**フィールド自身と配列要素の両方がこの 1 関数を通る**。
		void ApplyTaggedValue(std::byte* dst, const ReflectedTypeDesc& type, const FieldTaggedValue& value,
			ResourceManager& resources, ObjectRefTranslator* refs, const AssetRefUsage usage)
		{
			switch (type.kind)
			{
			case ReflectedKind::Bool:
			{
				// ビットフィールドは同じバイトの隣のフラグを壊さないよう、自分のビットだけを書く。
				WriteReflectedBool(dst, type, value.AsBool());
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
			case ReflectedKind::Enum:
			{
				// wire は VarIntSigned(C# の Enum)。基底型の幅だけ書く(little-endian = 下位バイト)。
				const ReflectedKind underlying{ type.structType != nullptr ? type.structType->GetUnderlyingKind() : ReflectedKind::Int32 };
				const int64_t v{ value.AsInt() };
				std::memcpy(dst, &v, GetReflectedKindSize(underlying));
				break;
			}
			case ReflectedKind::Struct:
			{
				if (type.structType != nullptr)
				{
					ApplyTaggedFields(dst, *type.structType, value, resources, refs); // Vector3f/Quaternion 等を再帰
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
					resources.DeclareUsage(rootId, usage); // ロード要求より前に宣言(cooked の ImportMap 行と同じ)
					resources.RequestRoots(Span<const ResourceId>{ &rootId, 1 });
				}
				break;
			}
			case ReflectedKind::EntityRef:
			case ReflectedKind::ComponentRef:
			{
				// wire は ObjectRef(16B): { entityId, componentId }(エディタのセッション id)。
				// ハンドルへの変換は呼び出し側の変換器(SceneSync の対応表)。id 0 は「参照なし」= ハンドルを無効にする。
				// 変換器が無い / wire が違う(古いエディタが文字列で送った等)場合は触らない。
				uint64_t entityId{ 0 };
				uint64_t componentId{ 0 };
				if (refs != nullptr && value.TryGetObjectRef(entityId, componentId))
				{
					if (type.kind == ReflectedKind::EntityRef)
					{
						refs->LoadEntityRef(dst, entityId);
					}
					else
					{
						refs->LoadComponentRef(dst, entityId, componentId);
					}
				}
				break;
			}
			case ReflectedKind::String:
			{
				// wire String(UTF-8)。Null = 空文字。衝突プリセット名(ColliderComponent::_collisionPreset)等がここを通る。
				// 2026-10-27 まで未対応で黙って捨てていた = PIE だけプリセット名が解けず全部 Ignore になった(#54 の根本原因)。
				if (value.Wire() == FieldWire::String || value.Wire() == FieldWire::Null)
				{
					const std::u8string& text{ value.AsString() };
					*reinterpret_cast<String*>(dst) = String{ StringView{ text.data(), text.size() } };
				}
				break;
			}
			default:
				break; // 未対応の kind は触らない(欠落 = 既定のまま)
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

	EntityComponent* FindDisallowMultipleConflict(Entity& entity, const TypeInfo& type)
	{
		const TypeInfo* root{ type.FindDisallowMultipleRoot() };
		if (root == nullptr)
		{
			return nullptr;
		}
		EntityComponent* conflict{ nullptr };
		entity.ForEachComponent([&](EntityComponent& component)
			{
				if (conflict == nullptr && component.GetTypeInfo().IsChildOf(*root))
				{
					conflict = &component;
				}
			});
		return conflict;
	}

	EntityComponent* CreateNativeComponent(Entity& entity, const TypeInfo& type)
	{
		// ZNCLASS(DisallowMultiple) の型は 2 個目を作らない。データ(cooked / エディタ同期)に 2 個目が居た場合は、
		// 同じ実型なら既存の 1 個を返す(値はそこへ入る = 取りこぼさない)。実型が違えば作れない。どちらも黙って通さない。
		if (EntityComponent* conflict{ FindDisallowMultipleConflict(entity, type) })
		{
			ZEN_LOG(LogEntityAssembly, Warning,
				u8"{Type} は同じ Entity に 1 個しか付けられません(DisallowMultiple)。2 個目は既存の個体へまとめます。", type.GetName());
			return &conflict->GetTypeInfo() == &type ? conflict : nullptr;
		}
		return entity.CreateComponent(&type);
	}

	EntityComponent* UpsertNativeComponent(Entity& entity, const TypeInfo& type)
	{
		if (EntityComponent* existing{ entity.FindComponentByType(&type) })
		{
			return existing;
		}
		return entity.CreateComponent(&type);
	}

	namespace
	{
		bool EncodeTaggedValue(const std::byte* src, const ReflectedTypeDesc& type, const ReflectedField* vectorField,
			FieldWire& outWire, FieldTaggedWriter& out);

		// 1 レコード(struct / コンポーネント)を書く。継承チェーンの全フィールドを名前 ordinal 昇順で。
		void EncodeTaggedRecord(const void* object, const TypeInfo& type, FieldTaggedWriter& out)
		{
			std::vector<const ReflectedField*> fields{};
			for (const TypeInfo* t{ &type }; t != nullptr; t = t->GetSuper())
			{
				for (const ReflectedField& field : t->GetFields())
				{
					if (!field.IsTransient())
					{
						fields.push_back(&field);
					}
				}
			}
			std::sort(fields.begin(), fields.end(), [](const ReflectedField* a, const ReflectedField* b)
				{
					return std::u8string_view{ a->name } < std::u8string_view{ b->name };
				});
			for (const ReflectedField* field : fields)
			{
				FieldTaggedWriter value{};
				FieldWire wire{ FieldWire::Null };
				const std::byte* src{ static_cast<const std::byte*>(object) + field->offset };
				if (EncodeTaggedValue(src, field->type, field, wire, value))
				{
					out.WriteField(std::u8string_view{ field->name }, wire, value.Bytes());
				}
			}
		}

		// 値 1 個(ApplyTaggedValue の逆)。書けない種類は false(フィールドごと省略 / 配列要素は Null)。
		// vectorField = 配列フィールド自身(要素数と要素のアドレスを引く口)。配列要素・struct の中では null。
		bool EncodeTaggedValue(const std::byte* src, const ReflectedTypeDesc& type, const ReflectedField* vectorField,
			FieldWire& outWire, FieldTaggedWriter& out)
		{
			switch (type.kind)
			{
			case ReflectedKind::Bool:
				out.WriteBool(ReadReflectedBool(src, type)); // ビットフィールドは自分のビットだけ読む
				outWire = FieldWire::Bool;
				return true;
			case ReflectedKind::Float:
			{
				float v{ 0.0f };
				std::memcpy(&v, src, sizeof(v));
				out.WriteFixed32(v);
				outWire = FieldWire::Fixed32;
				return true;
			}
			case ReflectedKind::Double:
			{
				double v{ 0.0 };
				std::memcpy(&v, src, sizeof(v));
				out.WriteFixed64(v);
				outWire = FieldWire::Fixed64;
				return true;
			}
			case ReflectedKind::Int8: case ReflectedKind::Int16: case ReflectedKind::Int32: case ReflectedKind::Int64:
			case ReflectedKind::UInt8: case ReflectedKind::UInt16: case ReflectedKind::UInt32: case ReflectedKind::UInt64:
			case ReflectedKind::Enum:
			{
				// C# の Int / Enum はどちらも VarIntSigned(zigzag)。符号は元の幅で拡張する。
				const ReflectedKind kind{ type.kind == ReflectedKind::Enum
					? (type.structType != nullptr ? type.structType->GetUnderlyingKind() : ReflectedKind::Int32)
					: type.kind };
				int64_t v{ 0 };
				switch (kind)
				{
				case ReflectedKind::Int8: { int8_t x; std::memcpy(&x, src, 1); v = x; break; }
				case ReflectedKind::Int16: { int16_t x; std::memcpy(&x, src, 2); v = x; break; }
				case ReflectedKind::Int32: { int32_t x; std::memcpy(&x, src, 4); v = x; break; }
				case ReflectedKind::Int64: { std::memcpy(&v, src, 8); break; }
				case ReflectedKind::UInt8: { uint8_t x; std::memcpy(&x, src, 1); v = x; break; }
				case ReflectedKind::UInt16: { uint16_t x; std::memcpy(&x, src, 2); v = x; break; }
				case ReflectedKind::UInt32: { uint32_t x; std::memcpy(&x, src, 4); v = x; break; }
				case ReflectedKind::UInt64: { std::memcpy(&v, src, 8); break; }
				default: return false;
				}
				out.WriteZigZag(v);
				outWire = FieldWire::VarIntSigned;
				return true;
			}
			case ReflectedKind::String:
			{
				const String& text{ *reinterpret_cast<const String*>(src) };
				out.WriteBytes(reinterpret_cast<const std::byte*>(text.GetData()), text.size() * sizeof(*text.GetData()));
				outWire = FieldWire::String;
				return true;
			}
			case ReflectedKind::ResourceRef:
			{
				// TResourcePtr の先頭 16B = Guid(identity)。無効な参照は書かない(C# の書き手と同じ)。
				Guid id{};
				std::memcpy(&id, src, sizeof(id));
				if (!id.IsValid())
				{
					return false;
				}
				out.WriteUInt64(id.low);
				out.WriteUInt64(id.high);
				outWire = FieldWire::AssetRef;
				return true;
			}
			case ReflectedKind::Struct:
				if (type.structType == nullptr)
				{
					return false;
				}
				EncodeTaggedRecord(src, *type.structType, out);
				outWire = FieldWire::Struct;
				return true;
			case ReflectedKind::Vector:
			{
				if (vectorField == nullptr || vectorField->vectorSizeFn == nullptr || vectorField->vectorDataFn == nullptr)
				{
					return false;
				}
				const size_t count{ vectorField->vectorSizeFn(src) };
				// vectorDataFn は非 const だが、ここでは読むだけ。
				const auto* elements{ static_cast<const std::byte*>(vectorField->vectorDataFn(const_cast<std::byte*>(src))) };
				out.WriteArrayCount(count);
				for (size_t i{ 0 }; i < count; ++i)
				{
					FieldTaggedWriter item{};
					FieldWire itemWire{ FieldWire::Null };
					if (!EncodeTaggedValue(elements + i * vectorField->elementSize, vectorField->element, nullptr, itemWire, item))
					{
						itemWire = FieldWire::Null; // 位置が意味を持つので、書けない要素も Null で場所を保つ
						item = FieldTaggedWriter{};
					}
					out.WriteArrayItem(itemWire, item.Bytes());
				}
				outWire = FieldWire::Array;
				return true;
			}
			default:
				return false; // EntityRef / ComponentRef / Map 等(受け手は今の値のまま)
			}
		}
	}

	std::vector<std::byte> WriteNamedFieldDocument(const EntityComponent& component, const TypeInfo& type)
	{
		FieldTaggedWriter out{};
		out.WriteHeader();
		EncodeTaggedRecord(&component, type, out);
		return out.TakeBytes();
	}

	bool ApplyNamedFieldDocument(
		EntityComponent& component, const TypeInfo& type, const Span<const std::byte> document, ResourceManager& resources,
		ObjectRefTranslator* refs)
	{
		const std::optional<FieldTaggedValue> root{ ParseFieldTagged(document) };
		if (!root.has_value())
		{
			return false;
		}
		ApplyTaggedFields(&component, type, *root, resources, refs);
		// reflection 直書き(セッターを通らない)なので明示マークする。描画反映は binder の PreRender flush
		// (SyncEntity は entity 全体を再導出 = TransformComponent の変更が sibling の mesh/light に波及)。
		component.MarkChanged();
		return true;
	}

	namespace
	{
		// ZTFS v2 のバイト列を**書き換え可能な位置つき**で辿る最小の走査(FieldTaggedReader は値の木を作るだけで位置を返さない)。
		// 形式: record = ( nameLen:varint, name, wire:u8, length:varint, payload )*。Struct の payload は record、
		// Array の payload は count:varint + ( wire:u8, length:varint, payload )*。全て長さ前置なので未知の wire は飛ばせる。
		constexpr uint8_t kWireStruct{ 7 };
		constexpr uint8_t kWireArray{ 8 };
		constexpr uint8_t kWireObjectRef{ 16 };

		struct PatchCursor final
		{
			std::byte* p{ nullptr };
			std::byte* end{ nullptr };
			bool err{ false };

			[[nodiscard]] size_t Remaining() const noexcept { return static_cast<size_t>(end - p); }

			uint8_t U8() noexcept
			{
				if (err || Remaining() < 1) { err = true; return 0; }
				return static_cast<uint8_t>(*p++);
			}

			uint64_t Var() noexcept
			{
				uint64_t result{ 0 };
				int shift{ 0 };
				for (int i{ 0 }; i < 10; ++i)
				{
					if (err || Remaining() < 1) { err = true; return 0; }
					const uint8_t b{ static_cast<uint8_t>(*p++) };
					result |= static_cast<uint64_t>(b & 0x7Fu) << shift;
					if ((b & 0x80u) == 0) { return result; }
					shift += 7;
				}
				err = true;
				return 0;
			}
		};

		void PatchRecord(PatchCursor& c, const ObjectRefLookup& lookup);

		void PatchValue(PatchCursor& c, const uint8_t wire, const ObjectRefLookup& lookup)
		{
			if (wire == kWireObjectRef)
			{
				if (c.Remaining() != 16) { c.err = true; return; }
				uint64_t ids[2]{ 0, 0 }; // entityId, componentId
				std::memcpy(ids, c.p, sizeof(ids));
				const ComponentHandle component{ ids[1] != 0 ? lookup.FindComponent(ids[1]) : ComponentHandle{} };
				const EntityHandle entity{ component.IsValid() ? component.owner : lookup.FindEntity(ids[0]) };
				const uint64_t handles[2]{ entity.raw, component.serial };
				std::memcpy(c.p, handles, sizeof(handles));
				c.p = c.end;
			}
			else if (wire == kWireStruct)
			{
				PatchRecord(c, lookup);
			}
			else if (wire == kWireArray)
			{
				const uint64_t count{ c.Var() };
				for (uint64_t i{ 0 }; i < count && !c.err; ++i)
				{
					const uint8_t itemWire{ c.U8() };
					const uint64_t length{ c.Var() };
					if (c.err || c.Remaining() < length) { c.err = true; return; }
					PatchCursor sub{ c.p, c.p + static_cast<size_t>(length) };
					PatchValue(sub, itemWire, lookup);
					if (sub.err) { c.err = true; return; }
					c.p += static_cast<size_t>(length);
				}
			}
			// それ以外の wire は参照を含まない(読み飛ばすだけ)。
		}

		void PatchRecord(PatchCursor& c, const ObjectRefLookup& lookup)
		{
			while (!c.err && c.Remaining() > 0)
			{
				const uint64_t nameLength{ c.Var() };
				if (c.err || c.Remaining() < nameLength) { c.err = true; return; }
				c.p += static_cast<size_t>(nameLength);
				const uint8_t wire{ c.U8() };
				const uint64_t length{ c.Var() };
				if (c.err || c.Remaining() < length) { c.err = true; return; }
				PatchCursor sub{ c.p, c.p + static_cast<size_t>(length) };
				PatchValue(sub, wire, lookup);
				if (sub.err) { c.err = true; return; }
				c.p += static_cast<size_t>(length);
			}
		}
	}

	bool TranslateObjectRefsInDocument(const Span<std::byte> document, const ObjectRefLookup& lookup)
	{
		if (document.size() < 6)
		{
			return document.size() == 0; // 空 = 既定値のスクリプト(書き換えるものが無い)
		}
		// 先に読み取り専用のパーサで検証する(壊れた document を途中まで書き換えない)。
		if (!ParseFieldTagged(Span<const std::byte>{ document.data(), document.size() }).has_value())
		{
			return false;
		}
		PatchCursor cursor{ document.data() + 6, document.data() + document.size() }; // 'ZTFS' + version の後ろ
		PatchRecord(cursor, lookup);
		return !cursor.err;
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

	ScriptComponent* CreateScriptAnchor(Entity& entity, const StringView scriptType)
	{
		auto* anchor{ new ScriptComponent() };
		anchor->SetScriptType(std::u8string{ scriptType.GetData(), scriptType.Len() });
		entity.AddComponent(anchor); // 所有はエンティティ(値は後から AttachScriptComponent で入れる)
		return anchor;
	}

	bool DetachComponent(Entity& entity, const ComponentHandle component)
	{
		bool attached{ false };
		entity.ForEachComponent([&](EntityComponent& candidate)
			{
				attached = attached || candidate.GetComponentHandle() == component;
			});
		if (!attached)
		{
			return false;
		}
		entity.DestroyComponentImmediate(component);
		return true;
	}

	ScriptComponent* AttachScriptComponent(
		World& world, const EntityHandle id, Entity& entity, const StringView scriptType, const Span<const std::byte> fields,
		const ComponentHandle existing, const bool createNew)
	{
		// 個体の指定があればそのアンカー(同じ Entity・同じスクリプト型のものに限る)。無ければ createNew に従う。
		ScriptComponent* anchor{ nullptr };
		if (existing.IsValid())
		{
			entity.ForEachComponent([&](EntityComponent& candidate)
				{
					if (ScriptComponent* script{ Cast<ScriptComponent>(&candidate) };
						script != nullptr && candidate.GetComponentHandle() == existing
						&& std::u8string_view{ script->GetScriptType() } == std::u8string_view{ scriptType.GetData(), scriptType.Len() })
					{
						anchor = script;
					}
				});
		}
		if (anchor == nullptr && !createNew)
		{
			anchor = FindScriptAnchor(entity, scriptType);
		}
		// 値はアンカーが運ぶ(LevelTransition.md §2.1)。managed へは World の通知だけで届く = Sink の登録の有無や
		// World の種類(エディタ / Play)に依存しない。
		if (anchor == nullptr)
		{
			anchor = new ScriptComponent();
			anchor->SetScriptType(std::u8string{ scriptType.GetData(), scriptType.Len() });
			anchor->SetFields(fields); // 追加の通知(OnComponentAdded)の時点で値が入っている = 値つきでインスタンスが作られる
			entity.AddComponent(anchor); // 所有はエンティティ
			return anchor;
		}
		anchor->SetFields(fields); // 既存の個体 = 値の再送(個体 = アンカー)
		world.NotifyScriptValuesChanged(id, *anchor);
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
