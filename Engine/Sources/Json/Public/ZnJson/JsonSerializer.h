#pragma once

#include <ZnJson/JsonApi.h>

#include <ZnFileSystem/Archive.h>
#include <ZnFileSystem/StructuredArchive.h>
#include <ZnCore/Containers/Array.h>
#include <ZnCore/Strings/String.h>

#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace zen
{
	class JsonWriter;
	class JsonReader;

	struct JsonWriteOptions final
	{
		bool pretty{ true };
		uint32_t indentSpaces{ 2 };
	};

	struct JsonReadOptions final
	{
		bool allowMissingFields{ false };
	};

	struct JsonResult final
	{
		String text{};
		String error{};
		size_t errorOffset{ 0 };
		bool success{ false };

		[[nodiscard]] explicit operator bool() const noexcept { return success; }
	};

	namespace JsonDetail
	{
		template<typename T>
		void SerializeValue(JsonWriter& archive, T&& value);

		template<typename T>
		void SerializeValue(JsonReader& archive, T& value);

		template<typename T>
		void SerializeValue(JsonWriter& archive, NameValuePair<T> field);

		template<typename T>
		void SerializeValue(JsonReader& archive, NameValuePair<T> field);
	}

	class ZNJSON_API JsonWriter final
	{
	public:
		static constexpr bool IsLoading{ false };

		explicit JsonWriter(JsonWriteOptions options = {});
		~JsonWriter();
		JsonWriter(JsonWriter&&) noexcept;
		JsonWriter& operator=(JsonWriter&&) noexcept;

		JsonWriter(const JsonWriter&) = delete;
		JsonWriter& operator=(const JsonWriter&) = delete;

		template<typename... Values>
		JsonWriter& operator()(Values&&... values)
		{
			(JsonDetail::SerializeValue(*this, std::forward<Values>(values)), ...);
			return *this;
		}

		[[nodiscard]] bool HasError() const noexcept;
		void SetError(StringView message);
		[[nodiscard]] uint32_t GetVersion() const noexcept { return 0; }

		void BeginField(const char8_t* name);
		void EndField();
		void BeginObject();
		void EndObject();
		void BeginArray();
		void EndArray();

		void WriteNull();
		void WriteBool(bool value);
		void WriteInt64(int64_t value);
		void WriteUInt64(uint64_t value);
		void WriteDouble(double value);
		void WriteString(StringView value);
		void SerializeBytes(const void* data, size_t size);

		[[nodiscard]] JsonResult Finish();

	private:
		class Impl;
		std::unique_ptr<Impl> _impl;
	};

	class ZNJSON_API JsonReader final
	{
	public:
		static constexpr bool IsLoading{ true };

		explicit JsonReader(StringView json, JsonReadOptions options = {});
		~JsonReader();
		JsonReader(JsonReader&&) noexcept;
		JsonReader& operator=(JsonReader&&) noexcept;

		JsonReader(const JsonReader&) = delete;
		JsonReader& operator=(const JsonReader&) = delete;

		template<typename... Values>
		JsonReader& operator()(Values&&... values)
		{
			(JsonDetail::SerializeValue(*this, std::forward<Values>(values)), ...);
			return *this;
		}

		[[nodiscard]] bool HasError() const noexcept;
		void SetError(StringView message);
		[[nodiscard]] StringView GetError() const noexcept;
		[[nodiscard]] size_t GetErrorOffset() const noexcept;
		[[nodiscard]] uint32_t GetVersion() const noexcept { return 0; }

		[[nodiscard]] bool BeginField(const char8_t* name);
		void EndField();
		[[nodiscard]] bool BeginObject();
		[[nodiscard]] bool BeginArray(size_t& size);
		void EndArray();
		[[nodiscard]] bool BeginArrayElement(size_t index);
		void EndArrayElement();

		[[nodiscard]] bool IsNull() const;
		[[nodiscard]] bool ReadBool(bool& value);
		[[nodiscard]] bool ReadInt64(int64_t& value);
		[[nodiscard]] bool ReadUInt64(uint64_t& value);
		[[nodiscard]] bool ReadDouble(double& value);
		[[nodiscard]] bool ReadString(String& value);
		void SerializeBytes(void* data, size_t size);

	private:
		class Impl;
		std::unique_ptr<Impl> _impl;
	};

	namespace JsonDetail
	{
		template<typename>
		inline constexpr bool AlwaysFalse{ false };

		template<typename TArchive, typename T>
		concept HasMemberSerialize = requires(TArchive& archive, T& value)
		{
			value.Serialize(archive);
		};

		template<typename T>
		struct IsOptional : std::false_type {};

		template<typename T>
		struct IsOptional<std::optional<T>> : std::true_type {};

		template<typename T>
		void ResizeSequence(T& value, const size_t size)
		{
			if constexpr (requires { value.resize(size); })
			{
				value.resize(size);
			}
			else
			{
				value.Resize(size);
			}
		}

		template<typename T>
		void SerializeValue(JsonWriter& archive, T&& value)
		{
			using Value = std::remove_cvref_t<T>;
			if constexpr (std::is_same_v<Value, bool>)
			{
				archive.WriteBool(value);
			}
			else if constexpr (std::is_enum_v<Value>)
			{
				using Underlying = std::underlying_type_t<Value>;
				Underlying converted{ static_cast<Underlying>(value) };
				JsonDetail::SerializeValue(archive, converted);
			}
			else if constexpr (std::is_integral_v<Value> && std::is_signed_v<Value>)
			{
				archive.WriteInt64(static_cast<int64_t>(value));
			}
			else if constexpr (std::is_integral_v<Value> && std::is_unsigned_v<Value>)
			{
				archive.WriteUInt64(static_cast<uint64_t>(value));
			}
			else if constexpr (std::is_floating_point_v<Value>)
			{
				archive.WriteDouble(static_cast<double>(value));
			}
			else if constexpr (std::is_same_v<Value, String>)
			{
				archive.WriteString(value);
			}
			else if constexpr (std::is_same_v<Value, StringView>)
			{
				archive.WriteString(value);
			}
			else if constexpr (std::is_same_v<Value, std::string>)
			{
				archive.WriteString(AsUtf8(value.data(), value.size()));
			}
			else if constexpr (IsOptional<Value>::value)
			{
				if (value)
				{
					JsonDetail::SerializeValue(archive, *value);
				}
				else
				{
					archive.WriteNull();
				}
			}
			else if constexpr (requires { value.size(); value.begin(); value.end(); }
				&& !HasMemberSerialize<JsonWriter, Value>)
			{
				archive.BeginArray();
				for (auto& element : value)
				{
					JsonDetail::SerializeValue(archive, element);
				}
				archive.EndArray();
			}
			else if constexpr (HasMemberSerialize<JsonWriter, Value>)
			{
				archive.BeginObject();
				const_cast<Value&>(value).Serialize(archive);
				archive.EndObject();
			}
			else
			{
				static_assert(AlwaysFalse<Value>, "No JSON serialization is defined for this type.");
			}
		}

		template<typename T>
		void SerializeValue(JsonWriter& archive, NameValuePair<T> field)
		{
			archive.BeginField(field.name);
			JsonDetail::SerializeValue(archive, field.value);
			archive.EndField();
		}

		template<typename T>
		void SerializeValue(JsonReader& archive, T& value)
		{
			using Value = std::remove_cvref_t<T>;
			if constexpr (std::is_same_v<Value, bool>)
			{
				archive.ReadBool(value);
			}
			else if constexpr (std::is_enum_v<Value>)
			{
				using Underlying = std::underlying_type_t<Value>;
				Underlying converted{};
				JsonDetail::SerializeValue(archive, converted);
				if (!archive.HasError())
				{
					value = static_cast<Value>(converted);
				}
			}
			else if constexpr (std::is_integral_v<Value> && std::is_signed_v<Value>)
			{
				int64_t converted{};
				if (archive.ReadInt64(converted))
				{
					if (converted < static_cast<int64_t>((std::numeric_limits<Value>::min)())
						|| converted > static_cast<int64_t>((std::numeric_limits<Value>::max)()))
					{
						archive.SetError(u8"JSON integer is outside the destination type range.");
						return;
					}
					value = static_cast<Value>(converted);
				}
			}
			else if constexpr (std::is_integral_v<Value> && std::is_unsigned_v<Value>)
			{
				uint64_t converted{};
				if (archive.ReadUInt64(converted))
				{
					if (converted > static_cast<uint64_t>((std::numeric_limits<Value>::max)()))
					{
						archive.SetError(u8"JSON integer is outside the destination type range.");
						return;
					}
					value = static_cast<Value>(converted);
				}
			}
			else if constexpr (std::is_floating_point_v<Value>)
			{
				double converted{};
				if (archive.ReadDouble(converted))
				{
					value = static_cast<Value>(converted);
				}
			}
			else if constexpr (std::is_same_v<Value, String>)
			{
				(void)archive.ReadString(value);
			}
			else if constexpr (std::is_same_v<Value, std::string>)
			{
				String converted{};
				if (archive.ReadString(converted))
				{
					value.assign(AsChar(converted.data()), converted.size());
				}
			}
			else if constexpr (IsOptional<Value>::value)
			{
				if (archive.IsNull())
				{
					value.reset();
				}
				else
				{
					if (!value)
					{
						value.emplace();
					}
					JsonDetail::SerializeValue(archive, *value);
				}
			}
			else if constexpr (
				(requires { value.resize(size_t{}); value[0]; }
					|| requires { value.Resize(size_t{}); value[0]; })
				&& !HasMemberSerialize<JsonReader, Value>)
			{
				size_t count{};
				if (!archive.BeginArray(count))
				{
					return;
				}
				ResizeSequence(value, count);
				for (size_t index{ 0 }; index < count && !archive.HasError(); ++index)
				{
					if (archive.BeginArrayElement(index))
					{
						JsonDetail::SerializeValue(archive, value[index]);
						archive.EndArrayElement();
					}
				}
				archive.EndArray();
			}
			else if constexpr (HasMemberSerialize<JsonReader, Value>)
			{
				if (archive.BeginObject())
				{
					value.Serialize(archive);
				}
			}
			else
			{
				static_assert(AlwaysFalse<Value>, "No JSON deserialization is defined for this type.");
			}
		}

		template<typename T>
		void SerializeValue(JsonReader& archive, NameValuePair<T> field)
		{
			if (archive.BeginField(field.name))
			{
				JsonDetail::SerializeValue(archive, field.value);
				archive.EndField();
			}
		}
	}

	class JsonSerializer final
	{
	public:
		template<typename T>
		[[nodiscard]] static JsonResult Serialize(
			T& value,
			JsonWriteOptions options = {})
		{
			JsonWriter writer{ options };
			JsonDetail::SerializeValue(writer, value);
			return writer.Finish();
		}

		template<typename T>
		[[nodiscard]] static JsonResult Serialize(
			const T& value,
			JsonWriteOptions options = {})
		{
			return Serialize(const_cast<T&>(value), options);
		}

		template<typename T>
		[[nodiscard]] static JsonResult Deserialize(
			StringView json,
			T& value,
			JsonReadOptions options = {})
		{
			JsonReader reader{ json, options };
			if (!reader.HasError())
			{
				JsonDetail::SerializeValue(reader, value);
			}
			return JsonResult{
				.error = String{ reader.GetError() },
				.errorOffset = reader.GetErrorOffset(),
				.success = !reader.HasError(),
			};
		}

		//------------------------------------------------------------------
		// リフレクション駆動(手書き Serialize 不要)。
		// ZNPROPERTY を付けた型は TypeInfo を真実として、これだけでJSON化できる。
		// 型が実行時にしか分からないケース(アセットローダ等)向けに void*+TypeInfo 版も提供する。
		//------------------------------------------------------------------

		[[nodiscard]] static JsonResult SerializeReflected(
			const void* object,
			const TypeInfo& type,
			JsonWriteOptions options = {})
		{
			JsonWriter writer{ options };
			WriteReflected(writer, object, type);
			return writer.Finish();
		}

		template<ReflectedStruct T>
		[[nodiscard]] static JsonResult SerializeReflected(
			const T& value,
			JsonWriteOptions options = {})
		{
			return SerializeReflected(&value, T::StaticTypeInfo(), options);
		}

		[[nodiscard]] static JsonResult DeserializeReflected(
			StringView json,
			void* object,
			const TypeInfo& type,
			JsonReadOptions options = {})
		{
			JsonReader reader{ json, options };
			if (!reader.HasError())
			{
				(void)ReadReflected(reader, object, type);
			}
			return JsonResult{
				.error = String{ reader.GetError() },
				.errorOffset = reader.GetErrorOffset(),
				.success = !reader.HasError(),
			};
		}

		template<ReflectedStruct T>
		[[nodiscard]] static JsonResult DeserializeReflected(
			StringView json,
			T& value,
			JsonReadOptions options = {})
		{
			return DeserializeReflected(json, &value, T::StaticTypeInfo(), options);
		}
	};

	ZNJSON_API bool WriteJsonFile(StringView path, StringView json);
	ZNJSON_API JsonResult ReadJsonFile(StringView path);

	template<typename T>
	[[nodiscard]] bool SaveJsonToFile(
		StringView path,
		const T& value,
		JsonWriteOptions options = {})
	{
		const JsonResult result{ JsonSerializer::Serialize(value, options) };
		return result && WriteJsonFile(path, result.text);
	}

	template<typename T>
	[[nodiscard]] JsonResult LoadJsonFromFile(
		StringView path,
		T& value,
		JsonReadOptions options = {})
	{
		JsonResult file{ ReadJsonFile(path) };
		if (!file)
		{
			return file;
		}
		return JsonSerializer::Deserialize(file.text, value, options);
	}

	/** リフレクション駆動でファイルへ保存する(手書き Serialize 不要)。 */
	template<ReflectedStruct T>
	[[nodiscard]] bool SaveReflectedJsonToFile(
		StringView path,
		const T& value,
		JsonWriteOptions options = {})
	{
		const JsonResult result{ JsonSerializer::SerializeReflected(value, options) };
		return result && WriteJsonFile(path, result.text);
	}

	/** リフレクション駆動でファイルから読み込む。欠落キーは value の現在値が残る。 */
	template<ReflectedStruct T>
	[[nodiscard]] JsonResult LoadReflectedJsonFromFile(
		StringView path,
		T& value,
		JsonReadOptions options = {})
	{
		JsonResult file{ ReadJsonFile(path) };
		if (!file)
		{
			return file;
		}
		return JsonSerializer::DeserializeReflected(file.text, value, options);
	}
}
