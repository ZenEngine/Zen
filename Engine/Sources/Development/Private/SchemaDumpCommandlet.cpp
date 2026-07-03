#include <ZnEngine/Commandlet/Commandlet.h>

#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Misc/Path.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnCore/Strings/String.h>
#include <ZnCore/Containers/Span.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>
#include <ZnJson/JsonSerializer.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

// リフレクションスキーマ(エディタ用)を JSON で出力するコマンドレット。
//   Zen-Entry --run=SchemaDump --out <path> [--with-layout]   (--out は必須)
// TypeRegistry に登録された全型を走査し、record/enum を JSON v1 形式で書き出す。JSON 依存は本モジュール内に閉じる。
namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogSchemaDump, Display, All);

		// ReflectedKind → 安定文字列(C++ enum と 1:1)。
		[[nodiscard]] const char8_t* KindName(ReflectedKind kind) noexcept
		{
			switch (kind)
			{
			case ReflectedKind::Bool:   return u8"Bool";
			case ReflectedKind::Int8:   return u8"Int8";
			case ReflectedKind::UInt8:  return u8"UInt8";
			case ReflectedKind::Int16:  return u8"Int16";
			case ReflectedKind::UInt16: return u8"UInt16";
			case ReflectedKind::Int32:  return u8"Int32";
			case ReflectedKind::UInt32: return u8"UInt32";
			case ReflectedKind::Int64:  return u8"Int64";
			case ReflectedKind::UInt64: return u8"UInt64";
			case ReflectedKind::Float:  return u8"Float";
			case ReflectedKind::Double: return u8"Double";
			case ReflectedKind::String: return u8"String";
			case ReflectedKind::Struct: return u8"Struct";
			case ReflectedKind::Vector: return u8"Vector";
			case ReflectedKind::Enum:   return u8"Enum";
			case ReflectedKind::ResourceRef: return u8"ResourceRef";
			default:                    return u8"None";
			}
		}

		// 「type」参照(Struct/Enum のとき型名を書く)。
		void WriteTypeRef(JsonWriter& w, ReflectedKind kind, const TypeInfo* refType)
		{
			if ((kind == ReflectedKind::Struct || kind == ReflectedKind::Enum) && refType != nullptr)
			{
				w.BeginField(u8"type");
				w.WriteString(refType->GetName());
				w.EndField();
			}
		}

		void WriteField(JsonWriter& w, const ReflectedField& field, bool withLayout)
		{
			w.BeginObject();

			w.BeginField(u8"name"); w.WriteString(field.name); w.EndField();
			w.BeginField(u8"kind"); w.WriteString(KindName(field.kind)); w.EndField();

			if (field.kind == ReflectedKind::Vector)
			{
				w.BeginField(u8"element");
				w.BeginObject();
				w.BeginField(u8"kind"); w.WriteString(KindName(field.elementKind)); w.EndField();
				WriteTypeRef(w, field.elementKind, field.elementStructType);
				w.EndObject();
				w.EndField();
			}
			else
			{
				WriteTypeRef(w, field.kind, field.structType);
			}

			// アセット参照は参照先の wire 型 ID を出す(エディタが型制約=どのアセット型を選べるかに使う)。
			if (field.kind == ReflectedKind::ResourceRef)
			{
				w.BeginField(u8"resourceTypeId"); w.WriteUInt64(field.resourceTypeId); w.EndField();
			}

			if (field.IsTransient())
			{
				w.BeginField(u8"flags");
				w.BeginArray();
				w.WriteString(u8"Transient");
				w.EndArray();
				w.EndField();
			}

			if (withLayout)
			{
				w.BeginField(u8"offset"); w.WriteUInt64(field.offset); w.EndField();
			}

			w.EndObject();
		}

		void WriteEnumValues(JsonWriter& w, const TypeInfo& type)
		{
			const ReflectedKind underlying{ type.GetUnderlyingKind() };
			const bool wide{ underlying == ReflectedKind::Int64 || underlying == ReflectedKind::UInt64 };
			const bool isUnsigned{ underlying == ReflectedKind::UInt64 };

			w.BeginField(u8"values");
			w.BeginArray();
			for (const ReflectedEnumValue& value : type.GetEnumValues())
			{
				w.BeginObject();
				w.BeginField(u8"name"); w.WriteString(value.name); w.EndField();
				w.BeginField(u8"value");
				if (wide)
				{
					// 64bit は JSON 数値の精度(2^53)を超えうるため文字列で出す。
					char buffer[32];
					if (isUnsigned)
					{
						std::snprintf(buffer, sizeof(buffer), "%llu", static_cast<unsigned long long>(static_cast<uint64_t>(value.value)));
					}
					else
					{
						std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(value.value));
					}
					w.WriteString(reinterpret_cast<const char8_t*>(buffer));
				}
				else
				{
					w.WriteInt64(value.value);
				}
				w.EndField();
				w.EndObject();
			}
			w.EndArray();
			w.EndField();
		}

		void WriteType(JsonWriter& w, const TypeInfo& type, bool withLayout)
		{
			w.BeginObject();
			w.BeginField(u8"name"); w.WriteString(type.GetName()); w.EndField();
			w.BeginField(u8"id"); w.WriteUInt64(type.GetTypeId()); w.EndField();

			if (type.IsEnum())
			{
				w.BeginField(u8"category"); w.WriteString(u8"enum"); w.EndField();
				w.BeginField(u8"underlying"); w.WriteString(KindName(type.GetUnderlyingKind())); w.EndField();
				WriteEnumValues(w, type);
			}
			else
			{
				w.BeginField(u8"category"); w.WriteString(u8"record"); w.EndField();
				if (const TypeInfo* super{ type.GetSuper() })
				{
					w.BeginField(u8"super"); w.WriteString(super->GetName()); w.EndField();
				}
				w.BeginField(u8"constructible"); w.WriteBool(type.CanConstruct()); w.EndField();
				if (withLayout)
				{
					w.BeginField(u8"size"); w.WriteUInt64(type.GetSize()); w.EndField();
					w.BeginField(u8"align"); w.WriteUInt64(type.GetAlignment()); w.EndField();
				}
				w.BeginField(u8"fields");
				w.BeginArray();
				for (const ReflectedField& field : type.GetFields())
				{
					WriteField(w, field, withLayout);
				}
				w.EndArray();
				w.EndField();
			}

			w.EndObject();
		}

		class SchemaDumpCommandlet final : public Commandlet
		{
			ZEN_REFLECT_BODY();
		public:
			[[nodiscard]] const char8_t* Description() const override
			{
				return u8"リフレクションスキーマを JSON で出力する (--out <path> [--with-layout])";
			}

			[[nodiscard]] int Run(const CommandLine& args) override
			{
				// 出力先は呼び出し側が --out で確定する(エディタ/CLI が EditorPaths.ReflectionSchemaFile=
				// プロジェクトルート相対のパスを渡す)。--out 無しでは生成先が曖昧になるため失敗させる。
				const std::optional<StringView> out{ args.GetOptionValue(u8"out") };
				if (!out)
				{
					ZEN_LOG(LogSchemaDump, Error, u8"--out <path> が必要です(例: --out=<Project>/Intermediate/Reflection/schema.json)。");
					return 1;
				}
				const String outPath{ *out };

				const bool withLayout{ args.HasOption(u8"with-layout") };

				// 決定論的出力: name 昇順に並べたコピーを走査する。
				const std::vector<const TypeInfo*>& allTypes{ TypeRegistry::Get().GetAllTypes() };
				std::vector<const TypeInfo*> sorted{ allTypes.begin(), allTypes.end() };
				std::sort(sorted.begin(), sorted.end(), [](const TypeInfo* a, const TypeInfo* b)
				{
					return std::u8string_view{ a->GetName() } < std::u8string_view{ b->GetName() };
				});

				JsonWriter writer;
				writer.BeginObject();
				writer.BeginField(u8"schemaVersion"); writer.WriteInt64(1); writer.EndField();
				writer.BeginField(u8"generator"); writer.WriteString(u8"Zen SchemaDump"); writer.EndField();
				writer.BeginField(u8"types");
				writer.BeginArray();
				for (const TypeInfo* type : sorted)
				{
					WriteType(writer, *type, withLayout);
				}
				writer.EndArray();
				writer.EndField();
				writer.EndObject();

				const JsonResult result{ writer.Finish() };
				if (!result)
				{
					ZEN_LOG(LogSchemaDump, Error, u8"JSON 生成に失敗しました: {Error}", result.error);
					return 1;
				}

				IFileProvider& provider{ IFileProvider::GetPhysicalProvider() };
				// 出力先の親(Intermediate/Reflection 等)が無いと OpenWrite が失敗するので作っておく。
				provider.MakeDirectoryTree(PathOps::Parent(outPath));
				const std::unique_ptr<IFileHandle> handle{ provider.OpenWrite(outPath.GetData()) };
				if (!handle)
				{
					ZEN_LOG(LogSchemaDump, Error, u8"出力ファイルを開けません: {Path}", outPath.GetData());
					return 1;
				}

				const String& text{ result.text };
				const bool written{ handle->Write(Span<const std::byte>{
					reinterpret_cast<const std::byte*>(text.GetData()), text.Len() }) };
				handle->Flush();
				if (!written)
				{
					ZEN_LOG(LogSchemaDump, Error, u8"出力ファイルへの書き込みに失敗しました: {Path}", outPath.GetData());
					return 1;
				}

				ZEN_LOG(LogSchemaDump, Display, u8"スキーマを書き出しました: {Path} ({Count} 型)",
					outPath.GetData(), static_cast<int64_t>(sorted.size()));
				return 0;
			}
		};

		ZEN_BEGIN_REFLECT(SchemaDumpCommandlet)
			ZEN_REFLECT_SUPER(Commandlet)
		ZEN_END_REFLECT(SchemaDumpCommandlet)
	}
}
