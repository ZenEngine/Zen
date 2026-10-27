// 部品の値を読む / 書く唯一の入口(ZnEngine/Entity/ComponentValues.h。Docs/Design/EntityCreationAndValues.md)。
// 形式 = ZTFS v2 名前キー document(C# StructValueTaggedCodec と同じ wire)。旧 EntityAssembly.cpp の値の半分をここへ分けた
// (作る半分は World::CreateEntity / Entity::CreateComponent)。
#include <ZnEngine/Entity/ComponentValues.h>

#include <ZnAsset/FieldTaggedReader.h>
#include <ZnAsset/FieldTaggedWriter.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Reflection/Cast.h>
#include <ZnCore/Reflection/ObjectRefTranslator.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/ScriptComponent.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Entity/World.h>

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
		void ApplyTaggedValue(std::byte* dst, const ReflectedTypeDesc& type, const FieldTaggedValue& value,
			ResourceManager* resources, const ObjectRefLookup* refs, AssetRefUsage usage = AssetRefUsage::None);

		/** フィールドの宣言から参照の使われ方(cook が ImportMap 行へ書くものと同じ)。 */
		[[nodiscard]] AssetRefUsage UsageOf(const ReflectedField& field) noexcept
		{
			return field.IsFullMipResidency() ? AssetRefUsage::FullMipResidency : AssetRefUsage::None;
		}

		// ZTFS v2(名前キー)のフィールドを reflection(offset)でオブジェクトへ書き込む。型の継承チェーンを辿り、
		// tagged 側に存在するフィールドだけ適用(欠落=既定のまま・未知=無視。スキーマ進化に強い)。
		// resources = アセット参照のルート要求先(null = identity の代入だけ。cooked は ImportMap が閉包を運ぶ)。
		void ApplyTaggedFields(void* object, const TypeInfo& type, const FieldTaggedValue& tagged,
			ResourceManager* resources, const ObjectRefLookup* refs)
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
			ResourceManager* resources, const ObjectRefLookup* refs, const AssetRefUsage usage)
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
				// cooked(resources = null)は ImportMap が閉包と使われ方を運ぶので要求しない(依存側から要求すると
				// ImportMap 欠落の cook バグを偶然補って隠す。ResourceManager::RequestRoots の約束)。
				if (ref.IsValid() && resources != nullptr)
				{
					const ResourceId rootId{ ref };
					resources->DeclareUsage(rootId, usage); // ロード要求より前に宣言(cooked の ImportMap 行と同じ)
					resources->RequestRoots(Span<const ResourceId>{ &rootId, 1 });
				}
				break;
			}
			case ReflectedKind::EntityRef:
			case ReflectedKind::ComponentRef:
			{
				// wire は ObjectRef(16B): { entityId, componentId }(エディタのセッション id)。
				// ハンドルへの変換は供給元の引き当て(ComponentValueSource::refs)。id 0 は「参照なし」= ハンドルを無効にする。
				// 変換器が無い / wire が違う(古いエディタが文字列で送った等)場合は触らない。
				// 引き当ては**その場で**(呼び手は参照先を全部作ってから読む = 前方参照も引ける)。未知の id は無効ハンドル。
				uint64_t entityId{ 0 };
				uint64_t componentId{ 0 };
				if (refs != nullptr && value.TryGetObjectRef(entityId, componentId))
				{
					if (type.kind == ReflectedKind::EntityRef)
					{
						*reinterpret_cast<EntityHandle*>(dst) = entityId != 0 ? refs->FindEntity(entityId) : EntityHandle{};
					}
					else
					{
						*reinterpret_cast<ComponentHandle*>(dst) = componentId != 0 ? refs->FindComponent(entityId, componentId) : ComponentHandle{};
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
	}

	namespace
	{
		bool EncodeTaggedValue(const std::byte* src, const ReflectedTypeDesc& type, const ReflectedField* vectorField,
			ObjectRefTranslator* refs, FieldWire& outWire, FieldTaggedWriter& out);

		// 1 レコード(struct / コンポーネント)を書く。継承チェーンの全フィールドを名前 ordinal 昇順で。
		void EncodeTaggedRecord(const void* object, const TypeInfo& type, ObjectRefTranslator* refs, FieldTaggedWriter& out)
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
				if (EncodeTaggedValue(src, field->type, field, refs, wire, value))
				{
					out.WriteField(std::u8string_view{ field->name }, wire, value.Bytes());
				}
			}
		}

		// 値 1 個(ApplyTaggedValue の逆)。書けない種類は false(フィールドごと省略 / 配列要素は Null)。
		// vectorField = 配列フィールド自身(要素数と要素のアドレスを引く口)。配列要素・struct の中では null。
		// refs = オブジェクト参照のハンドル → id 変換器(null = 参照は書かない)。
		bool EncodeTaggedValue(const std::byte* src, const ReflectedTypeDesc& type, const ReflectedField* vectorField,
			ObjectRefTranslator* refs, FieldWire& outWire, FieldTaggedWriter& out)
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
				EncodeTaggedRecord(src, *type.structType, refs, out);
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
					if (!EncodeTaggedValue(elements + i * vectorField->elementSize, vectorField->element, nullptr, refs, itemWire, item))
					{
						itemWire = FieldWire::Null; // 位置が意味を持つので、書けない要素も Null で場所を保つ
						item = FieldTaggedWriter{};
					}
					out.WriteArrayItem(itemWire, item.Bytes());
				}
				outWire = FieldWire::Array;
				return true;
			}
			case ReflectedKind::EntityRef:
			case ReflectedKind::ComponentRef:
			{
				// wire ObjectRef(16B = entityId + componentId)。id への変換は呼び出し側の変換器(cooked local id 等)。
				// 変換器が無ければ書かない(受け手は今の値のまま。実行時ハンドルを id として運ばない)。
				if (refs == nullptr)
				{
					return false;
				}
				uint64_t entityId{ 0 };
				uint64_t componentId{ 0 };
				if (type.kind == ReflectedKind::EntityRef)
				{
					entityId = refs->SaveEntityRef(src);
				}
				else
				{
					refs->SaveComponentRef(src, entityId, componentId);
				}
				out.WriteUInt64(entityId);
				out.WriteUInt64(componentId);
				outWire = FieldWire::ObjectRef;
				return true;
			}
			default:
				return false; // Map 等(受け手は今の値のまま)
			}
		}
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
				int32_t shift{ 0 };
				for (int32_t i{ 0 }; i < 10; ++i)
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
				const ComponentHandle component{ ids[1] != 0 ? lookup.FindComponent(ids[0], ids[1]) : ComponentHandle{} };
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
	

		/** 不透明な document(スクリプトの値)の中の wire ObjectRef だけを、その場で実行時の値へ書き換える(長さは変わらない)。 */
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
	}

	bool ReadComponentValues(
		void* object, const TypeInfo& type, const Span<const std::byte> document, const ComponentValueSource& source)
	{
		if (type.IsChildOf(ScriptComponent::StaticTypeInfo()))
		{
			// スクリプトの値は C++ から見て不透明(復号は managed)。中のオブジェクト参照(wire ObjectRef)だけ実行時の値へ
			// 書き換えてアンカーに持たせ、World の通知で managed へ届ける(購読者の居ない運転ではアンカーと値だけ残る)。
			ScriptComponent& anchor{ *static_cast<ScriptComponent*>(object) };
			std::vector<std::byte> fields{ document.begin(), document.end() };
			if (source.refs != nullptr && !TranslateObjectRefsInDocument(Span<std::byte>{ fields.data(), fields.size() }, *source.refs))
			{
				// ZTFS として読めない blob は何も書き換えずそのまま渡す(不透明。読めるかは managed が決める)。
				fields.assign(document.begin(), document.end());
			}
			anchor.SetFields(Span<const std::byte>{ fields.data(), fields.size() });
			if (World* const world{ anchor.GetWorld() })
			{
				world->NotifyScriptValuesChanged(anchor.GetComponentHandle().owner, anchor);
			}
			return true;
		}
		const std::optional<FieldTaggedValue> root{ ParseFieldTagged(document) };
		if (!root.has_value())
		{
			return false;
		}
		ApplyTaggedFields(object, type, *root, source.rootRequests, source.refs);
		if (type.IsChildOf(EntityComponent::StaticTypeInfo()))
		{
			// reflection 直書き(セッターを通らない)なので明示マークする(描画反映は binder の flush。World 未所属は no-op)。
			static_cast<EntityComponent*>(object)->MarkChanged();
		}
		return true;
	}

	std::vector<std::byte> WriteComponentValues(const void* object, const TypeInfo& type, ObjectRefTranslator* refs)
	{
		if (type.IsChildOf(ScriptComponent::StaticTypeInfo()))
		{
			const Span<const std::byte> fields{ static_cast<const ScriptComponent*>(object)->GetFields() };
			return std::vector<std::byte>{ fields.begin(), fields.end() };
		}
		FieldTaggedWriter out{};
		out.WriteHeader();
		EncodeTaggedRecord(object, type, refs, out);
		return out.TakeBytes();
	}
}
