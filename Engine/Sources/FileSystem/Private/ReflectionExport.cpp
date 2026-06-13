#include <ZnFileSystem/ReflectionExport.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <cstdio>
#include <new>
#include <span>
#include <string>

namespace zen
{
	namespace
	{
		[[nodiscard]] const char* KindToString(ReflectedKind kind)
		{
			switch (kind)
			{
			case ReflectedKind::Bool: return "Bool";
			case ReflectedKind::Int8: return "Int8";
			case ReflectedKind::UInt8: return "UInt8";
			case ReflectedKind::Int16: return "Int16";
			case ReflectedKind::UInt16: return "UInt16";
			case ReflectedKind::Int32: return "Int32";
			case ReflectedKind::UInt32: return "UInt32";
			case ReflectedKind::Int64: return "Int64";
			case ReflectedKind::UInt64: return "UInt64";
			case ReflectedKind::Float: return "Float";
			case ReflectedKind::Double: return "Double";
			case ReflectedKind::String: return "String";
			case ReflectedKind::Struct: return "Struct";
			case ReflectedKind::Vector: return "Vector";
			default: return "None";
			}
		}

		void AppendEscaped(std::string& out, const char* text)
		{
			for (const char* p{ text }; p && *p; ++p)
			{
				switch (*p)
				{
				case '"': out += "\\\""; break;
				case '\\': out += "\\\\"; break;
				case '\n': out += "\\n"; break;
				default: out += *p; break;
				}
			}
		}

		/** デフォルト構築したインスタンス(CDO相当)からプリミティブ/Stringの初期値をJSON値として読む。 */
		void AppendDefaultValue(std::string& out, const std::byte* defaultObject, const ReflectedField& field)
		{
			const void* address{ defaultObject + field.offset };
			char buffer[64];

			switch (field.kind)
			{
			case ReflectedKind::Bool:
				out += *static_cast<const bool*>(address) ? "true" : "false";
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
				out += '"';
				AppendEscaped(out, static_cast<const String*>(address)->c_str());
				out += '"';
				return;
			default:
				out += "null"; // Struct/Vectorのデフォルトは型情報側から再帰的に分かるので出さない。
				return;
			}
			out += buffer;
		}
	}

	bool ExportReflectionToJson(const char8_t* path)
	{
		std::string json{};
		json.reserve(64 * 1024);
		json += "{\n\"version\": 1,\n\"types\": [\n";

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

			json += "  {\"name\": \"";
			AppendEscaped(json, type.GetName());
			json += "\", \"typeId\": " + std::to_string(type.GetTypeId());
			json += ", \"size\": " + std::to_string(type.GetSize());
			json += ", \"alignment\": " + std::to_string(type.GetAlignment());
			if (type.GetSuper())
			{
				json += ", \"super\": \"";
				AppendEscaped(json, type.GetSuper()->GetName());
				json += "\"";
			}

			json += ",\n   \"fields\": [\n";
			const std::vector<ReflectedField>& fields{ type.GetFields() };
			for (size_t i{ 0 }; i < fields.size(); ++i)
			{
				const ReflectedField& field{ fields[i] };
				json += "    {\"name\": \"";
				AppendEscaped(json, field.name);
				json += "\", \"fieldId\": " + std::to_string(field.fieldId);
				json += ", \"offset\": " + std::to_string(field.offset);
				json += ", \"kind\": \"";
				json += KindToString(field.kind);
				json += "\"";
				if (field.kind == ReflectedKind::Struct && field.structType)
				{
					json += ", \"structType\": \"";
					AppendEscaped(json, field.structType->GetName());
					json += "\"";
				}
				if (field.kind == ReflectedKind::Vector)
				{
					json += ", \"elementKind\": \"";
					json += KindToString(field.elementKind);
					json += "\"";
					if (field.elementStructType)
					{
						json += ", \"elementStructType\": \"";
						AppendEscaped(json, field.elementStructType->GetName());
						json += "\"";
					}
				}
				if (field.IsTransient())
				{
					json += ", \"transient\": true";
				}
				if (defaultObject && field.kind != ReflectedKind::Struct && field.kind != ReflectedKind::Vector)
				{
					json += ", \"defaultValue\": ";
					AppendDefaultValue(json, defaultObject, field);
				}
				json += "}";
				json += (i + 1 < fields.size()) ? ",\n" : "\n";
			}
			json += "   ],\n";

			json += "   \"functions\": [\n";
			const std::vector<ReflectedFunction>& functions{ type.GetFunctions() };
			for (size_t i{ 0 }; i < functions.size(); ++i)
			{
				const ReflectedFunction& function{ functions[i] };
				json += "    {\"name\": \"";
				AppendEscaped(json, function.name);
				json += "\", \"functionId\": " + std::to_string(function.functionId);
				json += ", \"returnKind\": \"";
				json += KindToString(function.returnKind);
				json += "\", \"parameters\": [";
				for (size_t p{ 0 }; p < function.parameters.size(); ++p)
				{
					json += "{\"kind\": \"";
					json += KindToString(function.parameters[p].kind);
					json += "\"";
					if (function.parameters[p].structType)
					{
						json += ", \"structType\": \"";
						AppendEscaped(json, function.parameters[p].structType->GetName());
						json += "\"";
					}
					json += "}";
					if (p + 1 < function.parameters.size())
					{
						json += ", ";
					}
				}
				json += "]}";
				json += (i + 1 < functions.size()) ? ",\n" : "\n";
			}
			json += "   ]}";

			if (defaultObject)
			{
				type.DestructAt(defaultObject);
				::operator delete(defaultObject, std::align_val_t{ type.GetAlignment() });
			}

			json += (typeIndex + 1 < types.size()) ? ",\n" : "\n";
		}

		json += "]\n}\n";

		std::unique_ptr<IFileHandle> file{ IFileProvider::GetPhysicalProvider().OpenWrite(path) };
		if (!file)
		{
			return false;
		}
		return file->Write(std::span<const std::byte>{ reinterpret_cast<const std::byte*>(json.data()), json.size() });
	}
}
