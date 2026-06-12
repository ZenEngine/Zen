#pragma once
#include <ZnCore/Strings/String.h>
#include <ZnCore/AssertionMacros.h>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <vector>

/**
* 最小のランタイムリフレクション。
*
* 最初のユースケースはタグ付きシリアライズ(ZnFileSystem/TaggedSerialization.h)。
* 将来のGC参照列挙・エディタプロパティ・Undoもこのメタデータの消費者として実装する
* (UEのようにSerialize関数へ相乗りさせない)。
*
* 使い方:
*   // ヘッダ
*   struct PlayerData
*   {
*       int32_t health{};
*       String name{};
*       std::vector<Item> items{};
*
*       ZEN_REFLECT_BODY();
*   };
*
*   // cpp
*   ZEN_BEGIN_REFLECT(PlayerData)
*       ZEN_REFLECT_FIELD(health)
*       ZEN_REFLECT_FIELD(name)
*       ZEN_REFLECT_FIELD(items)
*   ZEN_END_REFLECT()
*
* 対応フィールド型: bool / 整数 / 浮動小数 / enum / String / リフレクト済みstruct /
* それらのstd::vector(vectorの入れ子は未対応)。
*/
namespace zen
{
	class TypeInfo;

	enum class ReflectedKind : uint8_t
	{
		None = 0,
		Bool,
		Int8,
		UInt8,
		Int16,
		UInt16,
		Int32,
		UInt32,
		Int64,
		UInt64,
		Float,
		Double,
		String,
		Struct,
		Vector,
	};

	/** プリミティブKindのバイトサイズ(String/Struct/Vectorは0)。 */
	[[nodiscard]] constexpr uint32_t GetReflectedKindSize(ReflectedKind kind) noexcept
	{
		switch (kind)
		{
		case ReflectedKind::Bool:
		case ReflectedKind::Int8:
		case ReflectedKind::UInt8: return 1;
		case ReflectedKind::Int16:
		case ReflectedKind::UInt16: return 2;
		case ReflectedKind::Int32:
		case ReflectedKind::UInt32:
		case ReflectedKind::Float: return 4;
		case ReflectedKind::Int64:
		case ReflectedKind::UInt64:
		case ReflectedKind::Double: return 8;
		default: return 0;
		}
	}

	/** フィールド名/型名のハッシュ(FNV-1a)。シリアライズのタグにも使うため、リネームは別フィールド扱いになる。 */
	[[nodiscard]] constexpr uint32_t HashReflectedName(const char* name) noexcept
	{
		uint32_t hash{ 2166136261u };
		for (const char* p{ name }; *p; ++p)
		{
			hash = (hash ^ static_cast<uint8_t>(*p)) * 16777619u;
		}
		return hash;
	}

	struct ReflectedField final
	{
		const char* name{ nullptr };
		uint32_t fieldId{ 0 };
		uint32_t offset{ 0 };
		ReflectedKind kind{ ReflectedKind::None };

		/** kind == Struct のときの型情報。 */
		const TypeInfo* structType{ nullptr };

		// kind == Vector のときの要素情報と、void*越しにvectorを操作するための関数。
		ReflectedKind elementKind{ ReflectedKind::None };
		const TypeInfo* elementStructType{ nullptr };
		uint32_t elementSize{ 0 };
		void* (*vectorDataFn)(void* vector){ nullptr };
		size_t (*vectorSizeFn)(const void* vector){ nullptr };
		void (*vectorResizeFn)(void* vector, size_t newSize){ nullptr };
	};

	class TypeInfo final
	{
	public:
		TypeInfo(const char* name, uint32_t size)
			: _name{ name }
			, _typeId{ HashReflectedName(name) }
			, _size{ size }
		{
		}

		[[nodiscard]] const char* GetName() const noexcept { return _name; }
		[[nodiscard]] uint32_t GetTypeId() const noexcept { return _typeId; }
		[[nodiscard]] uint32_t GetSize() const noexcept { return _size; }
		[[nodiscard]] const std::vector<ReflectedField>& GetFields() const noexcept { return _fields; }

		[[nodiscard]] const ReflectedField* FindField(uint32_t fieldId) const noexcept
		{
			for (const ReflectedField& field : _fields)
			{
				if (field.fieldId == fieldId)
				{
					return &field;
				}
			}
			return nullptr;
		}

		void AddField(ReflectedField&& field) { _fields.push_back(std::move(field)); }

	private:
		const char* _name;
		uint32_t _typeId;
		uint32_t _size;
		std::vector<ReflectedField> _fields{};
	};

	/** リフレクション登録済みの型。 */
	template<typename T>
	concept ReflectedStruct = requires
	{
		{ T::StaticTypeInfo() } -> std::convertible_to<const TypeInfo&>;
	};

	namespace reflection_detail
	{
		template<typename T>
		struct TIsStdVector : std::false_type {};
		template<typename T, typename A>
		struct TIsStdVector<std::vector<T, A>> : std::true_type {};

		template<typename T>
		[[nodiscard]] constexpr ReflectedKind GetPrimitiveKind() noexcept
		{
			using Decayed = std::remove_cv_t<T>;
			if constexpr (std::is_enum_v<Decayed>)
			{
				return GetPrimitiveKind<std::underlying_type_t<Decayed>>();
			}
			else if constexpr (std::is_same_v<Decayed, bool>) { return ReflectedKind::Bool; }
			else if constexpr (std::is_same_v<Decayed, int8_t>) { return ReflectedKind::Int8; }
			else if constexpr (std::is_same_v<Decayed, uint8_t>) { return ReflectedKind::UInt8; }
			else if constexpr (std::is_same_v<Decayed, int16_t>) { return ReflectedKind::Int16; }
			else if constexpr (std::is_same_v<Decayed, uint16_t>) { return ReflectedKind::UInt16; }
			else if constexpr (std::is_same_v<Decayed, int32_t>) { return ReflectedKind::Int32; }
			else if constexpr (std::is_same_v<Decayed, uint32_t>) { return ReflectedKind::UInt32; }
			else if constexpr (std::is_same_v<Decayed, int64_t>) { return ReflectedKind::Int64; }
			else if constexpr (std::is_same_v<Decayed, uint64_t>) { return ReflectedKind::UInt64; }
			else if constexpr (std::is_same_v<Decayed, float>) { return ReflectedKind::Float; }
			else if constexpr (std::is_same_v<Decayed, double>) { return ReflectedKind::Double; }
			else { return ReflectedKind::None; }
		}
	}

	class TypeInfoBuilder final
	{
	public:
		TypeInfoBuilder(const char* name, uint32_t size)
			: _info{ name, size }
		{
		}

		template<typename T>
		void AddField(const char* name, uint32_t offset, T* /*typeTag*/)
		{
			ReflectedField field{};
			field.name = name;
			field.fieldId = HashReflectedName(name);
			field.offset = offset;

			using Decayed = std::remove_cv_t<T>;
			if constexpr (ReflectedStruct<Decayed>)
			{
				field.kind = ReflectedKind::Struct;
				field.structType = &Decayed::StaticTypeInfo();
			}
			else if constexpr (std::is_same_v<Decayed, String>)
			{
				field.kind = ReflectedKind::String;
			}
			else if constexpr (reflection_detail::TIsStdVector<Decayed>::value)
			{
				using Element = typename Decayed::value_type;
				static_assert(!std::is_same_v<Element, bool>, "std::vector<bool>はリフレクション非対応");
				static_assert(!reflection_detail::TIsStdVector<Element>::value, "vectorの入れ子は未対応");

				field.kind = ReflectedKind::Vector;
				field.elementSize = sizeof(Element);
				field.vectorDataFn = [](void* vector) -> void* { return static_cast<Decayed*>(vector)->data(); };
				field.vectorSizeFn = [](const void* vector) -> size_t { return static_cast<const Decayed*>(vector)->size(); };
				field.vectorResizeFn = [](void* vector, size_t newSize) { static_cast<Decayed*>(vector)->resize(newSize); };

				if constexpr (ReflectedStruct<Element>)
				{
					field.elementKind = ReflectedKind::Struct;
					field.elementStructType = &Element::StaticTypeInfo();
				}
				else if constexpr (std::is_same_v<Element, String>)
				{
					field.elementKind = ReflectedKind::String;
				}
				else
				{
					field.elementKind = reflection_detail::GetPrimitiveKind<Element>();
					static_assert(reflection_detail::GetPrimitiveKind<Element>() != ReflectedKind::None,
						"この要素型はリフレクション非対応");
				}
			}
			else
			{
				field.kind = reflection_detail::GetPrimitiveKind<Decayed>();
				static_assert(ReflectedStruct<Decayed> || std::is_same_v<Decayed, String>
					|| reflection_detail::TIsStdVector<Decayed>::value
					|| reflection_detail::GetPrimitiveKind<Decayed>() != ReflectedKind::None,
					"この型はリフレクション非対応です(ZEN_REFLECT_BODYを実装するか、対応型を使ってください)");
			}

			_info.AddField(std::move(field));
		}

		[[nodiscard]] TypeInfo Build() { return std::move(_info); }

	private:
		TypeInfo _info;
	};
}

/** クラス/構造体の中に書く。StaticTypeInfo()を宣言する。 */
#define ZEN_REFLECT_BODY() static const ::zen::TypeInfo& StaticTypeInfo()

/** cppに書く。フィールド登録の開始。 */
#define ZEN_BEGIN_REFLECT(Type) \
	const ::zen::TypeInfo& Type::StaticTypeInfo() \
	{ \
		using ReflectedType = Type; \
		static const ::zen::TypeInfo s_typeInfo{ []() \
		{ \
			::zen::TypeInfoBuilder builder{ #Type, sizeof(ReflectedType) };

#define ZEN_REFLECT_FIELD(FieldName) \
			builder.AddField(#FieldName, static_cast<uint32_t>(offsetof(ReflectedType, FieldName)), \
				static_cast<decltype(ReflectedType::FieldName)*>(nullptr));

#define ZEN_END_REFLECT() \
			return builder.Build(); \
		}() }; \
		return s_typeInfo; \
	}
