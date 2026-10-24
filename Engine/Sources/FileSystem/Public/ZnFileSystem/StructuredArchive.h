#pragma once
#include <ZnCore/Misc/Guid.h> // ResourceRef(アセット参照)の値
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnCore/Reflection/ObjectRefTranslator.h> // EntityRef / ComponentRef の id ⇔ ハンドル変換(省略可)
#include <ZnCore/Strings/String.h>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <limits>

/**
* リフレクション駆動の「構造化(名前付き)シリアライズ」。
*
* タグ付きバイナリ(TaggedSerialization.h)が {fieldId, kind, size} のID駆動・前方互換フォーマット
* なのに対し、こちらはJSON/TOML/XMLのような「キー=フィールド名」の名前駆動フォーマット向け。
* どちらも消費するメタデータは同じ TypeInfo ただ1つ ── つまり型に ZNPROPERTY を付けるだけで、
* 手書き Serialize 無しに tagged-binary も JSON も(将来TOMLも)出力できる。
*
* このヘッダは特定のフォーマットを知らない。下記2つの「概念(concept)」を満たすシンクなら何でも
* 駆動できる(JsonWriter / JsonReader は既にこれを満たす。TOMLは同じ語彙のシンクを足すだけ)。
* 実行時スロット(virtual)ではなく、コンパイル時の概念で表現する
* ── このウォーカ自体が kind switch + 関数ポインタのデータ駆動ループなので、バックエンドを
* テンプレートにしてもvirtualにしても差は誤差。既存(Archive.h)のゼロvirtual方針に合わせる。
*
* 読み込みの意味論(疎・スキーマ進化に強い):
* - 欠落フィールド   → 触らない = 呼び出し側のデフォルト値が残る(configの「上書きしたいキーだけ」に最適)
* - 余剰キー         → BeginField対象外なので無視される
* - Transientフィールド → 読み書きとも対象外
* 厳密/寛容の切り替えはシンク側のオプション(JsonReadOptions::allowMissingFields)に従う。
*
* 対応kind: bool / 整数 / 浮動小数 / enum(下層整数として) / String / リフレクト済みstruct /
* それらの std::vector。これは TypeInfo がリフレクトできる型と完全に一致する。
*/
namespace zen
{
	/** 構造化「書き込み」シンクが満たすべき語彙。JsonWriter が満たす。 */
	template<typename W>
	concept StructuredWriteArchive = requires(
		W& archive, const char8_t* name, bool boolean, int64_t i64, uint64_t u64, double real, StringView text)
	{
		archive.BeginObject();
		archive.EndObject();
		archive.BeginField(name);
		archive.EndField();
		archive.BeginArray();
		archive.EndArray();
		archive.WriteBool(boolean);
		archive.WriteInt64(i64);
		archive.WriteUInt64(u64);
		archive.WriteDouble(real);
		archive.WriteString(text);
		{ archive.HasError() } -> std::convertible_to<bool>;
	};

	/** 構造化「読み込み」シンクが満たすべき語彙。JsonReader が満たす。 */
	template<typename R>
	concept StructuredReadArchive = requires(
		R& archive, const char8_t* name, size_t index, bool boolean, int64_t i64, uint64_t u64, double real, String text)
	{
		{ archive.BeginObject() } -> std::convertible_to<bool>;
		{ archive.BeginField(name) } -> std::convertible_to<bool>;
		archive.EndField();
		{ archive.BeginArray(index) } -> std::convertible_to<bool>;
		archive.EndArray();
		{ archive.BeginArrayElement(index) } -> std::convertible_to<bool>;
		archive.EndArrayElement();
		{ archive.ReadBool(boolean) } -> std::convertible_to<bool>;
		{ archive.ReadInt64(i64) } -> std::convertible_to<bool>;
		{ archive.ReadUInt64(u64) } -> std::convertible_to<bool>;
		{ archive.ReadDouble(real) } -> std::convertible_to<bool>;
		{ archive.ReadString(text) } -> std::convertible_to<bool>;
		{ archive.HasError() } -> std::convertible_to<bool>;
		archive.SetError(StringView{});
	};

	namespace structured_detail
	{
		//------------------------------------------------------------------
		// 書き込み
		//------------------------------------------------------------------

		template<StructuredWriteArchive W>
		void WriteStruct(W& archive, const void* object, const TypeInfo& type, ObjectRefTranslator* refs);

		/** プリミティブ(bool/整数/浮動小数/enum下層)を、kindに応じた最広の数値として書く。 */
		template<StructuredWriteArchive W>
		void WritePrimitive(W& archive, const void* address, const ReflectedKind kind)
		{
			switch (kind)
			{
			case ReflectedKind::Bool:   archive.WriteBool(*static_cast<const bool*>(address)); break;
			case ReflectedKind::Int8:   archive.WriteInt64(*static_cast<const int8_t*>(address)); break;
			case ReflectedKind::Int16:  archive.WriteInt64(*static_cast<const int16_t*>(address)); break;
			case ReflectedKind::Int32:  archive.WriteInt64(*static_cast<const int32_t*>(address)); break;
			case ReflectedKind::Int64:  archive.WriteInt64(*static_cast<const int64_t*>(address)); break;
			case ReflectedKind::UInt8:  archive.WriteUInt64(*static_cast<const uint8_t*>(address)); break;
			case ReflectedKind::UInt16: archive.WriteUInt64(*static_cast<const uint16_t*>(address)); break;
			case ReflectedKind::UInt32: archive.WriteUInt64(*static_cast<const uint32_t*>(address)); break;
			case ReflectedKind::UInt64: archive.WriteUInt64(*static_cast<const uint64_t*>(address)); break;
			case ReflectedKind::Float:  archive.WriteDouble(*static_cast<const float*>(address)); break;
			case ReflectedKind::Double: archive.WriteDouble(*static_cast<const double*>(address)); break;
			default: break;
			}
		}

		/** スカラ or String or struct を1値として書く(配列要素・単一フィールド共通。型は ReflectedTypeDesc で受ける)。 */
		template<StructuredWriteArchive W>
		void WriteScalar(W& archive, const void* address, const ReflectedTypeDesc& type, ObjectRefTranslator* refs)
		{
			switch (type.kind)
			{
			case ReflectedKind::String:
				archive.WriteString(*static_cast<const String*>(address));
				break;
			case ReflectedKind::Struct:
				WriteStruct(archive, address, *type.structType, refs);
				break;
			case ReflectedKind::Enum:
				// enum は下層整数として書く(TaggedSerialization と同じ扱い)。
				WritePrimitive(archive, address, type.structType->GetUnderlyingKind());
				break;
			case ReflectedKind::ResourceRef:
			{
				// アセット参照は Guid。表現は **{low, high} のオブジェクト**(SceneSync の wire と同形)。
				// Guid の文字列 parse が C++ に無いため、文字列にしない。
				// 読み出しは offset0(TResourcePtr の _id は先頭メンバ)から直接。
				const Guid& id{ *static_cast<const Guid*>(address) };
				archive.BeginObject();
				archive.BeginField(u8"low");
				archive.WriteUInt64(id.low);
				archive.EndField();
				archive.BeginField(u8"high");
				archive.WriteUInt64(id.high);
				archive.EndField();
				archive.EndObject();
				break;
			}
			case ReflectedKind::EntityRef:
			case ReflectedKind::ComponentRef:
			{
				// オブジェクト参照はハンドル(World のセッション内でしか意味を持たない)ので、値は **id** で運ぶ:
				// { "entity": u64, "component": u64 }(EntityRef は entity だけ)。変換器が無ければ 0(参照なし)。
				uint64_t entityId{ 0 };
				uint64_t componentId{ 0 };
				if (refs != nullptr)
				{
					if (type.kind == ReflectedKind::EntityRef) { entityId = refs->SaveEntityRef(address); }
					else { refs->SaveComponentRef(address, entityId, componentId); }
				}
				archive.BeginObject();
				archive.BeginField(u8"entity");
				archive.WriteUInt64(entityId);
				archive.EndField();
				if (type.kind == ReflectedKind::ComponentRef)
				{
					archive.BeginField(u8"component");
					archive.WriteUInt64(componentId);
					archive.EndField();
				}
				archive.EndObject();
				break;
			}
			default:
				if (type.kind == ReflectedKind::Bool)
				{
					archive.WriteBool(ReadReflectedBool(address, type)); // ビットフィールド対応
					break;
				}
				WritePrimitive(archive, address, type.kind);
				break;
			}
		}

		template<StructuredWriteArchive W>
		void WriteField(W& archive, const void* address, const ReflectedField& field, ObjectRefTranslator* refs)
		{
			if (field.type.kind == ReflectedKind::Vector)
			{
				archive.BeginArray();
				const size_t count{ field.vectorSizeFn(address) };
				// vectorDataFnは非constだが書き込み時は読み取りにしか使わない(TaggedSerializationと同様)。
				const std::byte* elements{ static_cast<const std::byte*>(field.vectorDataFn(const_cast<void*>(address))) };
				for (size_t i{ 0 }; i < count; ++i)
				{
					WriteScalar(archive, elements + i * field.elementSize, field.element, refs);
				}
				archive.EndArray();
			}
			else
			{
				WriteScalar(archive, address, field.type, refs);
			}
		}

		/** 基底→派生の順に、継承チェーン全体の非Transientフィールドを1オブジェクトへ平坦に書く。 */
		template<StructuredWriteArchive W>
		void WriteFieldsInHierarchy(W& archive, const void* object, const TypeInfo& type, ObjectRefTranslator* refs)
		{
			if (const TypeInfo* super{ type.GetSuper() })
			{
				WriteFieldsInHierarchy(archive, object, *super, refs);
			}
			for (const ReflectedField& field : type.GetFields())
			{
				if (field.IsTransient())
				{
					continue;
				}
				archive.BeginField(field.name);
				WriteField(archive, static_cast<const std::byte*>(object) + field.offset, field, refs);
				archive.EndField();
			}
		}

		template<StructuredWriteArchive W>
		void WriteStruct(W& archive, const void* object, const TypeInfo& type, ObjectRefTranslator* refs)
		{
			archive.BeginObject();
			WriteFieldsInHierarchy(archive, object, type, refs);
			archive.EndObject();
		}

		//------------------------------------------------------------------
		// 読み込み
		//------------------------------------------------------------------

		template<StructuredReadArchive R>
		void ReadStruct(R& archive, void* object, const TypeInfo& type, ObjectRefTranslator* refs);

		/** 符号付き整数を範囲チェック付きで読む(JSONの値が目的の幅に収まらなければエラー)。 */
		template<StructuredReadArchive R, typename T>
		void ReadSignedRanged(R& archive, void* address)
		{
			int64_t value{};
			if (!archive.ReadInt64(value))
			{
				return;
			}
			if (value < static_cast<int64_t>((std::numeric_limits<T>::min)())
				|| value > static_cast<int64_t>((std::numeric_limits<T>::max)()))
			{
				archive.SetError(u8"Integer value is outside the destination type range.");
				return;
			}
			*static_cast<T*>(address) = static_cast<T>(value);
		}

		/** 符号なし整数を範囲チェック付きで読む。 */
		template<StructuredReadArchive R, typename T>
		void ReadUnsignedRanged(R& archive, void* address)
		{
			uint64_t value{};
			if (!archive.ReadUInt64(value))
			{
				return;
			}
			if (value > static_cast<uint64_t>((std::numeric_limits<T>::max)()))
			{
				archive.SetError(u8"Integer value is outside the destination type range.");
				return;
			}
			*static_cast<T*>(address) = static_cast<T>(value);
		}

		template<StructuredReadArchive R>
		void ReadPrimitive(R& archive, void* address, const ReflectedKind kind)
		{
			switch (kind)
			{
			case ReflectedKind::Bool:   { bool value{}; if (archive.ReadBool(value)) { *static_cast<bool*>(address) = value; } break; }
			case ReflectedKind::Int8:   ReadSignedRanged<R, int8_t>(archive, address); break;
			case ReflectedKind::Int16:  ReadSignedRanged<R, int16_t>(archive, address); break;
			case ReflectedKind::Int32:  ReadSignedRanged<R, int32_t>(archive, address); break;
			case ReflectedKind::Int64:  ReadSignedRanged<R, int64_t>(archive, address); break;
			case ReflectedKind::UInt8:  ReadUnsignedRanged<R, uint8_t>(archive, address); break;
			case ReflectedKind::UInt16: ReadUnsignedRanged<R, uint16_t>(archive, address); break;
			case ReflectedKind::UInt32: ReadUnsignedRanged<R, uint32_t>(archive, address); break;
			case ReflectedKind::UInt64: ReadUnsignedRanged<R, uint64_t>(archive, address); break;
			case ReflectedKind::Float:  { double value{}; if (archive.ReadDouble(value)) { *static_cast<float*>(address) = static_cast<float>(value); } break; }
			case ReflectedKind::Double: { double value{}; if (archive.ReadDouble(value)) { *static_cast<double*>(address) = value; } break; }
			default: break;
			}
		}

		template<StructuredReadArchive R>
		void ReadScalar(R& archive, void* address, const ReflectedTypeDesc& type, ObjectRefTranslator* refs)
		{
			switch (type.kind)
			{
			case ReflectedKind::String:
				(void)archive.ReadString(*static_cast<String*>(address));
				break;
			case ReflectedKind::Struct:
				ReadStruct(archive, address, *type.structType, refs);
				break;
			case ReflectedKind::Enum:
				// enum は下層整数として読む(範囲チェックは ReadPrimitive の Ranged 版が行う)。
				ReadPrimitive(archive, address, type.structType->GetUnderlyingKind());
				break;
			case ReflectedKind::ResourceRef:
			{
				// {low, high} の Guid。**代入は必ず resourceAssignFn(= TResourcePtr::SetResourceId)経由**
				// —— 参照ハンドルは所有(参照カウント)を持つので、生 memcpy は解放漏れになる。
				if (!archive.BeginObject())
				{
					break;
				}
				Guid id{};
				if (archive.BeginField(u8"low"))
				{
					(void)archive.ReadUInt64(id.low);
					archive.EndField();
				}
				if (archive.BeginField(u8"high"))
				{
					(void)archive.ReadUInt64(id.high);
					archive.EndField();
				}
				// 読み側の archive(JsonReader)は object を閉じない(ReadStruct も BeginObject のみ)。
				if (type.resourceAssignFn != nullptr)
				{
					type.resourceAssignFn(address, id);
				}
				break;
			}
			case ReflectedKind::EntityRef:
			case ReflectedKind::ComponentRef:
			{
				// 書き側と対: { "entity", "component" }。変換器が無ければハンドルには触らない。
				// 読み側の archive(JsonReader)は object を閉じない(ReadStruct も BeginObject のみ)。
				if (!archive.BeginObject())
				{
					break;
				}
				uint64_t entityId{ 0 };
				uint64_t componentId{ 0 };
				if (archive.BeginField(u8"entity"))
				{
					(void)archive.ReadUInt64(entityId);
					archive.EndField();
				}
				if (archive.BeginField(u8"component"))
				{
					(void)archive.ReadUInt64(componentId);
					archive.EndField();
				}
				if (refs != nullptr)
				{
					if (type.kind == ReflectedKind::EntityRef) { refs->LoadEntityRef(address, entityId); }
					else { refs->LoadComponentRef(address, entityId, componentId); }
				}
				break;
			}
			default:
				if (type.kind == ReflectedKind::Bool)
				{
					bool value{};
					if (archive.ReadBool(value)) { WriteReflectedBool(address, type, value); } // ビットフィールド対応
					break;
				}
				ReadPrimitive(archive, address, type.kind);
				break;
			}
		}

		template<StructuredReadArchive R>
		void ReadField(R& archive, void* address, const ReflectedField& field, ObjectRefTranslator* refs)
		{
			if (field.type.kind == ReflectedKind::Vector)
			{
				size_t count{ 0 };
				if (!archive.BeginArray(count))
				{
					return;
				}
				field.vectorResizeFn(address, count);
				std::byte* elements{ static_cast<std::byte*>(field.vectorDataFn(address)) };
				for (size_t i{ 0 }; i < count && !archive.HasError(); ++i)
				{
					if (archive.BeginArrayElement(i))
					{
						ReadScalar(archive, elements + i * field.elementSize, field.element, refs);
						archive.EndArrayElement();
					}
				}
				archive.EndArray();
			}
			else
			{
				ReadScalar(archive, address, field.type, refs);
			}
		}

		/** スキーマ駆動: リフレクト済みフィールドを順に探す。欠落は触らない(デフォルト維持)。 */
		template<StructuredReadArchive R>
		void ReadFieldsInHierarchy(R& archive, void* object, const TypeInfo& type, ObjectRefTranslator* refs)
		{
			if (const TypeInfo* super{ type.GetSuper() })
			{
				ReadFieldsInHierarchy(archive, object, *super, refs);
			}
			for (const ReflectedField& field : type.GetFields())
			{
				if (archive.HasError())
				{
					return;
				}
				if (field.IsTransient())
				{
					continue;
				}
				if (archive.BeginField(field.name))
				{
					ReadField(archive, static_cast<std::byte*>(object) + field.offset, field, refs);
					archive.EndField();
				}
			}
		}

		template<StructuredReadArchive R>
		void ReadStruct(R& archive, void* object, const TypeInfo& type, ObjectRefTranslator* refs)
		{
			if (!archive.BeginObject())
			{
				return;
			}
			ReadFieldsInHierarchy(archive, object, type, refs);
		}
	}

	//----------------------------------------------------------------------
	// 公開エントリポイント
	//----------------------------------------------------------------------

	/** TypeInfoに従い、構造化シンク(JSON等)へオブジェクトを書き出す。 */
	template<StructuredWriteArchive W>
	void WriteReflected(W& archive, const void* object, const TypeInfo& type, ObjectRefTranslator* refs = nullptr)
	{
		structured_detail::WriteStruct(archive, object, type, refs);
	}

	template<StructuredWriteArchive W, ReflectedStruct T>
	void WriteReflected(W& archive, const T& object)
	{
		structured_detail::WriteStruct(archive, &object, T::StaticTypeInfo(), nullptr);
	}

	/**
	* 構造化シンク(JSON等)からオブジェクトへ読み込む。
	* 欠落フィールドは現在値のまま。エラー(型不一致・範囲外・厳密モードの欠落)時のみfalse。
	*/
	template<StructuredReadArchive R>
	[[nodiscard]] bool ReadReflected(R& archive, void* object, const TypeInfo& type, ObjectRefTranslator* refs = nullptr)
	{
		structured_detail::ReadStruct(archive, object, type, refs);
		return !archive.HasError();
	}

	template<StructuredReadArchive R, ReflectedStruct T>
	[[nodiscard]] bool ReadReflected(R& archive, T& object)
	{
		return ReadReflected(archive, &object, T::StaticTypeInfo());
	}
}
