#include <ZnCore/Reflection/ReflectionJson.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnCore/Strings/String.h>
#include <cstdio>
#include <new>
#include <string>

namespace zen
{
	namespace
	{
		// 整数→String(char8_t)。std::to_stringはchar列なのでビュー経由で橋渡しする。
		template<typename T>
		[[nodiscard]] String ToStr(T value)
		{
			return String{ AsUtf8(std::to_string(value).c_str()) };
		}

		[[nodiscard]] const char8_t* KindToString(ReflectedKind kind)
		{
			switch (kind)
			{
			case ReflectedKind::Bool: return u8"Bool";
			case ReflectedKind::Int8: return u8"Int8";
			case ReflectedKind::UInt8: return u8"UInt8";
			case ReflectedKind::Int16: return u8"Int16";
			case ReflectedKind::UInt16: return u8"UInt16";
			case ReflectedKind::Int32: return u8"Int32";
			case ReflectedKind::UInt32: return u8"UInt32";
			case ReflectedKind::Int64: return u8"Int64";
			case ReflectedKind::UInt64: return u8"UInt64";
			case ReflectedKind::Float: return u8"Float";
			case ReflectedKind::Double: return u8"Double";
			case ReflectedKind::String: return u8"String";
			case ReflectedKind::Struct: return u8"Struct";
			case ReflectedKind::Vector: return u8"Vector";
			default: return u8"None";
			}
		}

		void AppendEscaped(String& out, const char8_t* text)
		{
			for (const char8_t* p{ text }; p && *p; ++p)
			{
				switch (*p)
				{
				case u8'"': out += u8"\\\""; break;
				case u8'\\': out += u8"\\\\"; break;
				case u8'\n': out += u8"\\n"; break;
				default: out += *p; break;
				}
			}
		}

		/** デフォルト構築したインスタンス(CDO相当)からプリミティブ/Stringの初期値をJSON値として読む。 */
		void AppendDefaultValue(String& out, const std::byte* defaultObject, const ReflectedField& field)
		{
			const void* address{ defaultObject + field.offset };
			char buffer[64];

			switch (field.kind)
			{
			case ReflectedKind::Bool:
				out += *static_cast<const bool*>(address) ? u8"true" : u8"false";
				return;
			case ReflectedKind::Int8: std::snprintf(buffer, sizeof(buffer), "%d", *static_cast<const int8_t*>(address)); break;
			case ReflectedKind::UInt8: std::snprintf(buffer, sizeof(buffer), "%u", *static_cast<const uint8_t*>(address)); break;
			case ReflectedKind::Int16: std::snprintf(buffer, sizeof(buffer), "%d", *static_cast<const int16_t*>(address)); break;
			case ReflectedKind::UInt16: std::snprintf(buffer, sizeof(buffer), "%u", *static_cast<const uint16_t*>(address)); break;
			case ReflectedKind::Int32: std::snprintf(buffer, sizeof(buffer), "%d", *static_cast<const int32_t*>(address)); break;
			case ReflectedKind::UInt32: std::snprintf(buffer, sizeof(buffer), "%u", *static_cast<const uint32_t*>(address)); break;
			case ReflectedKind::Int64: std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(*static_cast<const int64_t*>(address))); break;
			case ReflectedKind::UInt64: std::snprintf(buffer, sizeof(buffer), "%llu", static_cast<unsigned long long>(*static_cast<const uint64_t*>(address))); break;
			case ReflectedKind::Float: std::snprintf(buffer, sizeof(buffer), "%g", *static_cast<const float*>(address)); break;
			case ReflectedKind::Double: std::snprintf(buffer, sizeof(buffer), "%g", *static_cast<const double*>(address)); break;
			case ReflectedKind::String:
				out += u8'"';
				AppendEscaped(out, static_cast<const String*>(address)->c_str());
				out += u8'"';
				return;
			default:
				out += u8"null"; // Struct/Vectorのデフォルトは型情報側から再帰的に分かるので出さない。
				return;
			}
			out += AsUtf8(buffer);
		}
	}

	String SerializeReflectionToJson()
	{
		String json{};
		json.reserve(64 * 1024);
		json += u8"{\n\"version\": 1,\n\"types\": [\n";

		const std::vector<const TypeInfo*>& types{ TypeRegistry::Get().GetAllTypes() };
		for (size_t typeIndex{ 0 }; typeIndex < types.size(); ++typeIndex)
		{
			const TypeInfo& type{ *types[typeIndex] };

			// デフォルト値採取用のCDO相当インスタンス。
			std::byte* defaultObject{ nullptr };
			if (type.CanConstruct())
			{
				defaultObject = static_cast<std::byte*>(::operator new(type.GetSize(), std::align_val_t{ type.GetAlignment() }));
				type.ConstructAt(defaultObject);
			}

			json += u8"  {\"name\": \"";
			AppendEscaped(json, type.GetName());
			json += String{ u8"\", \"typeId\": " } + ToStr(type.GetTypeId());
			json += String{ u8", \"size\": " } + ToStr(type.GetSize());
			json += String{ u8", \"alignment\": " } + ToStr(type.GetAlignment());
			json += u8", \"kind\": \"";
			json += ZnTypeKindToString(type.GetKind());
			json += u8"\"";
			if (type.GetSuper())
			{
				json += u8", \"super\": \"";
				AppendEscaped(json, type.GetSuper()->GetName());
				json += u8"\"";
			}

			if (type.IsEnum())
			{
				json += u8",\n   \"entries\": [\n";
				const std::vector<ZnEnumEntry>& entries{ type.GetEnumEntries() };
				for (size_t i{ 0 }; i < entries.size(); ++i)
				{
					const ZnEnumEntry& entry{ entries[i] };
					json += u8"    {\"name\": \"";
					AppendEscaped(json, entry.name);
					json += String{ u8"\", \"valueId\": " } + ToStr(entry.valueId);
					json += String{ u8", \"value\": " } + ToStr(entry.value);
					json += u8"}";
					json += (i + 1 < entries.size()) ? u8",\n" : u8"\n";
				}
				json += u8"   ]";
			}

			json += u8",\n   \"fields\": [\n";
			const std::vector<ReflectedField>& fields{ type.GetFields() };
			for (size_t i{ 0 }; i < fields.size(); ++i)
			{
				const ReflectedField& field{ fields[i] };
				json += u8"    {\"name\": \"";
				AppendEscaped(json, field.name);
				json += String{ u8"\", \"fieldId\": " } + ToStr(field.fieldId);
				json += String{ u8", \"offset\": " } + ToStr(field.offset);
				json += u8", \"kind\": \"";
				json += KindToString(field.kind);
				json += u8"\"";
				if (field.kind == ReflectedKind::Struct && field.structType)
				{
					json += u8", \"structType\": \"";
					AppendEscaped(json, field.structType->GetName());
					json += u8"\"";
				}
				if (field.kind == ReflectedKind::Vector)
				{
					json += u8", \"elementKind\": \"";
					json += KindToString(field.elementKind);
					json += u8"\"";
					if (field.elementStructType)
					{
						json += u8", \"elementStructType\": \"";
						AppendEscaped(json, field.elementStructType->GetName());
						json += u8"\"";
					}
				}
				if (field.IsTransient())
				{
					json += u8", \"transient\": true";
				}
				if (defaultObject && field.kind != ReflectedKind::Struct && field.kind != ReflectedKind::Vector)
				{
					json += u8", \"defaultValue\": ";
					AppendDefaultValue(json, defaultObject, field);
				}
				json += u8"}";
				json += (i + 1 < fields.size()) ? u8",\n" : u8"\n";
			}
			json += u8"   ],\n";

			json += u8"   \"functions\": [\n";
			const std::vector<ReflectedFunction>& functions{ type.GetFunctions() };
			for (size_t i{ 0 }; i < functions.size(); ++i)
			{
				const ReflectedFunction& function{ functions[i] };
				json += u8"    {\"name\": \"";
				AppendEscaped(json, function.name);
				json += String{ u8"\", \"functionId\": " } + ToStr(function.functionId);
				json += u8", \"returnKind\": \"";
				json += KindToString(function.returnKind);
				json += u8"\", \"parameters\": [";
				for (size_t p{ 0 }; p < function.parameters.size(); ++p)
				{
					json += u8"{\"kind\": \"";
					json += KindToString(function.parameters[p].kind);
					json += u8"\"";
					if (function.parameters[p].structType)
					{
						json += u8", \"structType\": \"";
						AppendEscaped(json, function.parameters[p].structType->GetName());
						json += u8"\"";
					}
					json += u8"}";
					if (p + 1 < function.parameters.size())
					{
						json += u8", ";
					}
				}
				json += u8"]}";
				json += (i + 1 < functions.size()) ? u8",\n" : u8"\n";
			}
			json += u8"   ]}";

			if (defaultObject)
			{
				type.DestructAt(defaultObject);
				::operator delete(defaultObject, std::align_val_t{ type.GetAlignment() });
			}

			json += (typeIndex + 1 < types.size()) ? u8",\n" : u8"\n";
		}

		json += u8"]\n}\n";
		return json;
	}
}
