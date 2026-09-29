#include <ZnFileSystem/Archive.h>
#include <ZnFileSystem/TaggedSerialization.h>
#include <ZnCore/Misc/Guid.h> // ResourceRef の identity(所有ハンドルへは resourceAssignFn で代入する)
#include <ZnCore/Reflection/ObjectRefTranslator.h> // EntityRef / ComponentRef のハンドル ⇔ id 変換

/**
* タグ付きフォーマット:
*   StructBlock := fieldCount:u32, Field[fieldCount]
*   Field       := fieldId:u32, kind:u8, (kind==Vectorのとき elementKind:u8), payloadSize:u32, payload
*   payload:
*     プリミティブ → 生バイト(サイズ = kindのサイズ。Enum は下層整数のサイズ)
*     String       → バイト列(長さ = payloadSize)
*     Struct       → StructBlock(再帰)
*     Vector       → count:u32 + 要素列(プリミティブは一括 / Stringはu32長+バイト列 / StructはStructBlock)
*     EntityRef    → entityId:u64(ハンドルそのものは書かない。変換は ObjectRefTranslator)
*     ComponentRef → entityId:u64 + componentId:u64
*/
namespace zen
{
	namespace
	{
		//------------------------------------------------------------------
		// 書き込み
		//------------------------------------------------------------------

		/**
		* プリミティブの payload のバイト数。enum は下層整数として書く(StructuredArchive と同じ扱い)。
		* enum の kind のサイズは 0 なので、下層を見ないと値が落ちる(cooked の enum が既定値へ戻っていた)。
		*/
		[[nodiscard]] uint32_t GetPrimitivePayloadSize(const ReflectedTypeDesc& type) noexcept
		{
			if (type.kind == ReflectedKind::Enum)
			{
				return type.structType != nullptr ? GetReflectedKindSize(type.structType->GetUnderlyingKind()) : 0;
			}
			return GetReflectedKindSize(type.kind);
		}

		void WriteU32(BinaryWriter& writer, uint32_t value)
		{
			writer.SerializeBytes(&value, sizeof(value));
		}

		void WriteU8(BinaryWriter& writer, uint8_t value)
		{
			writer.SerializeBytes(&value, sizeof(value));
		}

		void WriteString(BinaryWriter& writer, const String& value)
		{
			writer.SerializeBytes(value.data(), value.size());
		}

		void WriteStructBlock(BinaryWriter& writer, const void* object, const TypeInfo& type, ObjectRefTranslator* refs);

		void WriteEntityRef(BinaryWriter& writer, const void* handle, ObjectRefTranslator* refs)
		{
			const uint64_t entityId{ refs != nullptr ? refs->SaveEntityRef(handle) : 0 };
			writer.SerializeBytes(&entityId, sizeof(entityId));
		}

		void WriteComponentRef(BinaryWriter& writer, const void* handle, ObjectRefTranslator* refs)
		{
			uint64_t ids[2]{ 0, 0 }; // entityId, componentId
			if (refs != nullptr)
			{
				refs->SaveComponentRef(handle, ids[0], ids[1]);
			}
			writer.SerializeBytes(ids, sizeof(ids));
		}

		void WriteFieldPayload(BinaryWriter& writer, const void* fieldAddress, const ReflectedField& field, ObjectRefTranslator* refs)
		{
			switch (field.type.kind)
			{
			case ReflectedKind::String:
				WriteString(writer, *static_cast<const String*>(fieldAddress));
				break;

			case ReflectedKind::Struct:
				WriteStructBlock(writer, fieldAddress, *field.type.structType, refs);
				break;

			case ReflectedKind::EntityRef:
				WriteEntityRef(writer, fieldAddress, refs);
				break;

			case ReflectedKind::ComponentRef:
				WriteComponentRef(writer, fieldAddress, refs);
				break;

			case ReflectedKind::Vector:
			{
				const uint32_t count{ static_cast<uint32_t>(field.vectorSizeFn(fieldAddress)) };
				WriteU32(writer, count);

				// vectorDataFnは非constだが、書き込み時は読み取りにしか使わない。
				void* elements{ field.vectorDataFn(const_cast<void*>(fieldAddress)) };
				if (field.element.kind == ReflectedKind::Struct)
				{
					for (uint32_t i{ 0 }; i < count; ++i)
					{
						WriteStructBlock(writer, static_cast<const std::byte*>(elements) + static_cast<size_t>(i) * field.elementSize, *field.element.structType, refs);
					}
				}
				else if (field.element.kind == ReflectedKind::String)
				{
					const String* strings{ static_cast<const String*>(elements) };
					for (uint32_t i{ 0 }; i < count; ++i)
					{
						WriteU32(writer, static_cast<uint32_t>(strings[i].size()));
						WriteString(writer, strings[i]);
					}
				}
				else if (field.element.kind == ReflectedKind::ResourceRef)
				{
					// TResourcePtr は {Guid _id(先頭) + 実行時ポインタ}。直列化するのは identity(Guid=16B)だけ。
					// 生バイト一括(elementSize)だと _ptr まで書いてしまうため、要素ごとに先頭 16B を書く。
					for (uint32_t i{ 0 }; i < count; ++i)
					{
						writer.SerializeBytes(
							static_cast<const std::byte*>(elements) + static_cast<size_t>(i) * field.elementSize,
							GetReflectedKindSize(ReflectedKind::ResourceRef));
					}
				}
				else if (field.element.kind == ReflectedKind::EntityRef || field.element.kind == ReflectedKind::ComponentRef)
				{
					// 参照の配列: 要素ごとに id へ変換して書く(elementSize はハンドルの sizeof で、wire の幅ではない)。
					for (uint32_t i{ 0 }; i < count; ++i)
					{
						const void* element{ static_cast<const std::byte*>(elements) + static_cast<size_t>(i) * field.elementSize };
						if (field.element.kind == ReflectedKind::EntityRef) { WriteEntityRef(writer, element, refs); }
						else { WriteComponentRef(writer, element, refs); }
					}
				}
				else
				{
					writer.SerializeBytes(elements, static_cast<size_t>(count) * field.elementSize);
				}
				break;
			}

			default:
				// プリミティブ。
				if (field.type.kind == ReflectedKind::Bool && field.type.bitMask != 0)
				{
					// ビットフィールド: 格納バイトをそのまま書くと隣のフラグまで混ざるので、値 1 個を bool として書く。
					const bool value{ ReadReflectedBool(fieldAddress, field.type) };
					writer.SerializeBytes(&value, sizeof(value));
					break;
				}
				writer.SerializeBytes(fieldAddress, GetPrimitivePayloadSize(field.type));
				break;
			}
		}

		/** 基底→派生の順で、継承チェーン全体のシリアライズ対象フィールドを集める(単一継承前提)。 */
		void CollectSerializedFields(const TypeInfo& type, std::vector<const ReflectedField*>& outFields)
		{
			if (const TypeInfo* super{ type.GetSuper() })
			{
				CollectSerializedFields(*super, outFields);
			}
			for (const ReflectedField& field : type.GetFields())
			{
				// Transientはシリアライズ対象外。
				if (!field.IsTransient())
				{
					outFields.push_back(&field);
				}
			}
		}

		void WriteStructBlock(BinaryWriter& writer, const void* object, const TypeInfo& type, ObjectRefTranslator* refs)
		{
			std::vector<const ReflectedField*> serializedFields{};
			CollectSerializedFields(type, serializedFields);
			WriteU32(writer, static_cast<uint32_t>(serializedFields.size()));

			for (const ReflectedField* fieldPtr : serializedFields)
			{
				const ReflectedField& field{ *fieldPtr };
				WriteU32(writer, field.fieldId);
				WriteU8(writer, static_cast<uint8_t>(field.type.kind));
				if (field.type.kind == ReflectedKind::Vector)
				{
					WriteU8(writer, static_cast<uint8_t>(field.element.kind));
				}

				// ペイロードサイズは書いた後に確定するので、後からPatchする。
				const size_t sizePosition{ writer.Tell() };
				WriteU32(writer, 0);
				const size_t payloadStart{ writer.Tell() };

				WriteFieldPayload(writer, static_cast<const std::byte*>(object) + field.offset, field, refs);

				const uint32_t payloadSize{ static_cast<uint32_t>(writer.Tell() - payloadStart) };
				writer.PatchBytes(sizePosition, &payloadSize, sizeof(payloadSize));
			}
		}

		//------------------------------------------------------------------
		// 読み込み
		//------------------------------------------------------------------

		[[nodiscard]] uint32_t ReadU32(BinaryReader& reader)
		{
			uint32_t value{ 0 };
			reader.SerializeBytes(&value, sizeof(value));
			return value;
		}

		[[nodiscard]] uint8_t ReadU8(BinaryReader& reader)
		{
			uint8_t value{ 0 };
			reader.SerializeBytes(&value, sizeof(value));
			return value;
		}

		[[nodiscard]] bool ReadString(BinaryReader& reader, String& value, uint32_t length)
		{
			if (length > reader.GetRemainingBytes())
			{
				reader.SetError();
				return false;
			}
			value.resize(length);
			if (length > 0)
			{
				reader.SerializeBytes(value.data(), length);
			}
			return !reader.HasError();
		}

		[[nodiscard]] bool ReadStructBlock(BinaryReader& reader, void* object, const TypeInfo& type, ObjectRefTranslator* refs);

		/** 変換器が無ければ読み捨てる(ハンドルは現在の値のまま = 既定は無効)。 */
		[[nodiscard]] bool ReadEntityRef(BinaryReader& reader, void* handle, ObjectRefTranslator* refs)
		{
			uint64_t entityId{ 0 };
			reader.SerializeBytes(&entityId, sizeof(entityId));
			if (!reader.HasError() && refs != nullptr)
			{
				refs->LoadEntityRef(handle, entityId);
			}
			return !reader.HasError();
		}

		[[nodiscard]] bool ReadComponentRef(BinaryReader& reader, void* handle, ObjectRefTranslator* refs)
		{
			uint64_t ids[2]{ 0, 0 }; // entityId, componentId
			reader.SerializeBytes(ids, sizeof(ids));
			if (!reader.HasError() && refs != nullptr)
			{
				refs->LoadComponentRef(handle, ids[0], ids[1]);
			}
			return !reader.HasError();
		}

		/** フィールドの中身を読む。型が照合済みであることが前提。 */
		[[nodiscard]] bool ReadFieldPayload(BinaryReader& reader, void* fieldAddress, const ReflectedField& field, uint32_t payloadSize, ObjectRefTranslator* refs)
		{
			switch (field.type.kind)
			{
			case ReflectedKind::String:
				return ReadString(reader, *static_cast<String*>(fieldAddress), payloadSize);

			case ReflectedKind::Struct:
				return ReadStructBlock(reader, fieldAddress, *field.type.structType, refs);

			case ReflectedKind::EntityRef:
				return ReadEntityRef(reader, fieldAddress, refs);

			case ReflectedKind::ComponentRef:
				return ReadComponentRef(reader, fieldAddress, refs);

			case ReflectedKind::Vector:
			{
				const uint32_t count{ ReadU32(reader) };
				// 破損データによる巨大確保を防ぐ(要素は最低1バイトはあるはず)。
				if (count > reader.GetRemainingBytes())
				{
					reader.SetError();
					return false;
				}
				field.vectorResizeFn(fieldAddress, count);
				void* elements{ field.vectorDataFn(fieldAddress) };

				if (field.element.kind == ReflectedKind::Struct)
				{
					for (uint32_t i{ 0 }; i < count; ++i)
					{
						if (!ReadStructBlock(reader, static_cast<std::byte*>(elements) + static_cast<size_t>(i) * field.elementSize, *field.element.structType, refs))
						{
							return false;
						}
					}
				}
				else if (field.element.kind == ReflectedKind::String)
				{
					String* strings{ static_cast<String*>(elements) };
					for (uint32_t i{ 0 }; i < count; ++i)
					{
						const uint32_t length{ ReadU32(reader) };
						if (!ReadString(reader, strings[i], length))
						{
							return false;
						}
					}
				}
				else if (field.element.kind == ReflectedKind::ResourceRef)
				{
					// 要素ごとに Guid(16B)を読み、代入は型付きフック(SetResourceId)経由。所有(参照カウント)
					// ハンドルへの生バイト書き込みは参照の解放漏れになるため禁止(identity のみ復元し、
					// 実体は PostLoad/遅延解決に委ねる。書き込み側と対)。
					for (uint32_t i{ 0 }; i < count; ++i)
					{
						Guid guid{};
						reader.SerializeBytes(&guid, GetReflectedKindSize(ReflectedKind::ResourceRef));
						if (field.element.resourceAssignFn != nullptr)
						{
							field.element.resourceAssignFn(
								static_cast<std::byte*>(elements) + static_cast<size_t>(i) * field.elementSize, guid);
						}
					}
				}
				else if (field.element.kind == ReflectedKind::EntityRef || field.element.kind == ReflectedKind::ComponentRef)
				{
					for (uint32_t i{ 0 }; i < count; ++i)
					{
						void* element{ static_cast<std::byte*>(elements) + static_cast<size_t>(i) * field.elementSize };
						const bool ok{ field.element.kind == ReflectedKind::EntityRef
							? ReadEntityRef(reader, element, refs)
							: ReadComponentRef(reader, element, refs) };
						if (!ok)
						{
							return false;
						}
					}
				}
				else
				{
					reader.SerializeBytes(elements, static_cast<size_t>(count) * field.elementSize);
				}
				return !reader.HasError();
			}

			case ReflectedKind::ResourceRef:
			{
				// Guid(16B)を読み、代入は型付きフック(SetResourceId)経由(所有ハンドルの参照解放のため)。
				Guid guid{};
				reader.SerializeBytes(&guid, GetReflectedKindSize(ReflectedKind::ResourceRef));
				if (field.type.resourceAssignFn != nullptr)
				{
					field.type.resourceAssignFn(fieldAddress, guid);
				}
				return !reader.HasError();
			}

			default:
				// プリミティブ。サイズが想定と違うなら型が変わっている = スキップ対象なのでここには来ない。
				if (field.type.kind == ReflectedKind::Bool && field.type.bitMask != 0)
				{
					bool value{ false };
					reader.SerializeBytes(&value, sizeof(value));
					if (!reader.HasError())
					{
						WriteReflectedBool(fieldAddress, field.type, value);
					}
					return !reader.HasError();
				}
				reader.SerializeBytes(fieldAddress, GetPrimitivePayloadSize(field.type));
				return !reader.HasError();
			}
		}

		bool ReadStructBlock(BinaryReader& reader, void* object, const TypeInfo& type, ObjectRefTranslator* refs)
		{
			const uint32_t fieldCount{ ReadU32(reader) };
			if (reader.HasError())
			{
				return false;
			}

			for (uint32_t i{ 0 }; i < fieldCount; ++i)
			{
				const uint32_t fieldId{ ReadU32(reader) };
				const ReflectedKind kind{ static_cast<ReflectedKind>(ReadU8(reader)) };
				ReflectedKind elementKind{ ReflectedKind::None };
				if (kind == ReflectedKind::Vector)
				{
					elementKind = static_cast<ReflectedKind>(ReadU8(reader));
				}
				const uint32_t payloadSize{ ReadU32(reader) };
				if (reader.HasError())
				{
					return false;
				}

				const ReflectedField* field{ type.FindFieldInHierarchy(fieldId) };

				// 未知のフィールド、型が変わったフィールド、Transient化されたフィールドはスキップ(スキーマ進化)。
				// enum は下層整数のサイズと一致するときだけ読む(下層の型が変わった・修正前の 0 バイトの enum は既定値のまま)。
				const bool matches{ field != nullptr
					&& !field->IsTransient()
					&& field->type.kind == kind
					&& (kind != ReflectedKind::Vector || field->element.kind == elementKind)
					&& (GetReflectedKindSize(kind) == 0 || GetReflectedKindSize(kind) == payloadSize)
					&& (kind != ReflectedKind::EntityRef || payloadSize == kEntityRefWireSize)
					&& (kind != ReflectedKind::ComponentRef || payloadSize == kComponentRefWireSize)
					&& (kind != ReflectedKind::Enum || payloadSize == GetPrimitivePayloadSize(field->type)) };
				if (!matches)
				{
					reader.Skip(payloadSize);
					if (reader.HasError())
					{
						return false;
					}
					continue;
				}

				// サイズ不整合(破損)を検出するため、消費量を照合する。
				const size_t before{ reader.GetRemainingBytes() };
				if (!ReadFieldPayload(reader, static_cast<std::byte*>(object) + field->offset, *field, payloadSize, refs))
				{
					return false;
				}
				const size_t consumed{ before - reader.GetRemainingBytes() };
				if (consumed != payloadSize)
				{
					reader.SetError();
					return false;
				}
			}

			return true;
		}
	}

	void SaveTagged(BinaryWriter& writer, const void* object, const TypeInfo& type, ObjectRefTranslator* refs)
	{
		WriteStructBlock(writer, object, type, refs);
	}

	bool LoadTagged(BinaryReader& reader, void* object, const TypeInfo& type, ObjectRefTranslator* refs)
	{
		return ReadStructBlock(reader, object, type, refs) && !reader.HasError();
	}
}
