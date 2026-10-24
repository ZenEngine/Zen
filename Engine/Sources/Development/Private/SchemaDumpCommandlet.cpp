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
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <new>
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
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogSchemaDump, Info, All);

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
			case ReflectedKind::EntityRef:   return u8"EntityRef";
			case ReflectedKind::ComponentRef: return u8"ComponentRef";
			default:                    return u8"None";
			}
		}

		/**
		* 型記述(ReflectedTypeDesc)の属性を書く。**フィールド自身と配列要素の両方がこの1関数を通る**ので、
		* Struct/Enum の型名も ResourceRef の resourceTypeId も置き場所によらず同じ形で出る。
		*/
		void WriteTypeDescAttributes(JsonWriter& w, const ReflectedTypeDesc& type)
		{
			if ((type.kind == ReflectedKind::Struct || type.kind == ReflectedKind::Enum) && type.structType != nullptr)
			{
				w.BeginField(u8"type");
				w.WriteString(type.structType->GetName());
				w.EndField();
			}
			// コンポーネント参照は参照先の型制約を出す(TComponentHandle<T> の T。型なしの ComponentHandle は出さない)。
			if (const TypeInfo* componentType{ type.GetComponentRefType() })
			{
				w.BeginField(u8"componentType");
				w.WriteString(componentType->GetName());
				w.EndField();
			}
			// アセット参照は参照先の wire 型 ID を出す(エディタが型制約=どのアセット型を選べるかに使う)。
			if (type.kind == ReflectedKind::ResourceRef)
			{
				w.BeginField(u8"resourceTypeId"); w.WriteUInt64(type.resourceTypeId.value); w.EndField();
				// 所有するか(= cook の RefKind。true=Hard / false=Soft)。型制約とは独立した性質。
				w.BeginField(u8"ownsResource"); w.WriteBool(type.ownsResource); w.EndField();
			}
		}

		// この kind は値の既定を JSON に出せるか(scalar/enum/struct のみ。
		// String/ResourceRef/Map はエディタの空/null が正しいので出さない。Vector は HasEmittableFieldDefault)。
		[[nodiscard]] bool HasEmittableDefault(ReflectedKind kind) noexcept
		{
			switch (kind)
			{
			case ReflectedKind::Bool:
			case ReflectedKind::Int8:  case ReflectedKind::UInt8:
			case ReflectedKind::Int16: case ReflectedKind::UInt16:
			case ReflectedKind::Int32: case ReflectedKind::UInt32:
			case ReflectedKind::Int64: case ReflectedKind::UInt64:
			case ReflectedKind::Float: case ReflectedKind::Double:
			case ReflectedKind::Enum:  case ReflectedKind::Struct:
				return true;
			default:
				return false;
			}
		}

		[[nodiscard]] int64_t ReadIntegerAsInt64(ReflectedKind kind, const void* p) noexcept
		{
			switch (kind)
			{
			case ReflectedKind::Int8:   return *static_cast<const int8_t*>(p);
			case ReflectedKind::UInt8:  return *static_cast<const uint8_t*>(p);
			case ReflectedKind::Int16:  return *static_cast<const int16_t*>(p);
			case ReflectedKind::UInt16: return *static_cast<const uint16_t*>(p);
			case ReflectedKind::Int32:  return *static_cast<const int32_t*>(p);
			case ReflectedKind::UInt32: return *static_cast<const uint32_t*>(p);
			case ReflectedKind::Int64:  return *static_cast<const int64_t*>(p);
			case ReflectedKind::UInt64: return static_cast<int64_t>(*static_cast<const uint64_t*>(p));
			default:                    return 0;
			}
		}

		// フィールドの既定値を JSON に出せるか。配列(Vector)は要素が出せる種類のときだけ(要素ごとに出す。
		// 空配列は [] = エディタの空と同じ)。
		[[nodiscard]] bool HasEmittableFieldDefault(const ReflectedField& field) noexcept
		{
			if (field.type.kind == ReflectedKind::Vector)
			{
				return field.element.kind != ReflectedKind::Vector && HasEmittableDefault(field.element.kind)
					&& field.vectorSizeFn != nullptr && field.vectorDataFn != nullptr;
			}
			return HasEmittableDefault(field.type.kind);
		}

		void WriteDefaultValue(JsonWriter& w, const ReflectedTypeDesc& type, const void* valuePtr);

		// フィールド 1 つの既定値(fieldPtr = 所有インスタンスの base + offset)。配列は要素ごとに WriteDefaultValue。
		void WriteFieldDefault(JsonWriter& w, const ReflectedField& field, const void* fieldPtr)
		{
			if (field.type.kind != ReflectedKind::Vector)
			{
				WriteDefaultValue(w, field.type, fieldPtr);
				return;
			}
			const size_t count{ field.vectorSizeFn(fieldPtr) };
			// vectorDataFn は非 const だが、ここでは読むだけ。
			const auto* elements{ static_cast<const std::byte*>(field.vectorDataFn(const_cast<void*>(fieldPtr))) };
			w.BeginArray();
			for (size_t i{ 0 }; i < count; ++i)
			{
				WriteDefaultValue(w, field.element, elements + i * field.elementSize);
			}
			w.EndArray();
		}

		// 型記述に従って valuePtr の既定値を書く。**scalar と nested struct を再帰**で扱う
		// (struct は所有インスタンスの該当バイト列から各サブフィールドを読む=フィールド単位の既定を捉える)。
		void WriteDefaultValue(JsonWriter& w, const ReflectedTypeDesc& type, const void* valuePtr)
		{
			switch (type.kind)
			{
			case ReflectedKind::Bool:   w.WriteBool(ReadReflectedBool(valuePtr, type)); break; // ビットフィールド対応
			case ReflectedKind::Float:  w.WriteDouble(*static_cast<const float*>(valuePtr)); break;
			case ReflectedKind::Double: w.WriteDouble(*static_cast<const double*>(valuePtr)); break;
			case ReflectedKind::UInt8:  w.WriteUInt64(*static_cast<const uint8_t*>(valuePtr)); break;
			case ReflectedKind::UInt16: w.WriteUInt64(*static_cast<const uint16_t*>(valuePtr)); break;
			case ReflectedKind::UInt32: w.WriteUInt64(*static_cast<const uint32_t*>(valuePtr)); break;
			case ReflectedKind::UInt64: w.WriteUInt64(*static_cast<const uint64_t*>(valuePtr)); break;
			case ReflectedKind::Int8:
			case ReflectedKind::Int16:
			case ReflectedKind::Int32:
			case ReflectedKind::Int64:  w.WriteInt64(ReadIntegerAsInt64(type.kind, valuePtr)); break;
			case ReflectedKind::Enum:
				w.WriteInt64(ReadIntegerAsInt64(
					type.structType != nullptr ? type.structType->GetUnderlyingKind() : ReflectedKind::Int32,
					valuePtr));
				break;
			case ReflectedKind::Struct:
				w.BeginObject();
				if (type.structType != nullptr)
				{
					for (const ReflectedField& sub : type.structType->GetFields())
					{
						if (!HasEmittableFieldDefault(sub))
						{
							continue;
						}
						w.BeginField(sub.name);
						WriteFieldDefault(w, sub, static_cast<const std::byte*>(valuePtr) + sub.offset);
						w.EndField();
					}
				}
				w.EndObject();
				break;
			default:
				w.WriteNull();
				break;
			}
		}

		void WriteField(JsonWriter& w, const ReflectedField& field, bool withLayout, const void* instanceBase)
		{
			w.BeginObject();

			w.BeginField(u8"name"); w.WriteString(field.name); w.EndField();
			w.BeginField(u8"kind"); w.WriteString(KindName(field.type.kind)); w.EndField();

			if (field.type.kind == ReflectedKind::Vector)
			{
				w.BeginField(u8"element");
				w.BeginObject();
				w.BeginField(u8"kind"); w.WriteString(KindName(field.element.kind)); w.EndField();
				WriteTypeDescAttributes(w, field.element);
				w.EndObject();
				w.EndField();
			}
			else
			{
				WriteTypeDescAttributes(w, field.type);
			}

			if (field.IsTransient() || field.IsKeyable() || field.IsInlineEditConditionToggle() || field.IsFullMipResidency()
				|| field.IsFixedSlots())
			{
				w.BeginField(u8"flags");
				w.BeginArray();
				if (field.IsTransient()) { w.WriteString(u8"Transient"); }
				if (field.IsKeyable()) { w.WriteString(u8"Keyable"); }
				if (field.IsInlineEditConditionToggle()) { w.WriteString(u8"InlineEditConditionToggle"); }
				if (field.IsFullMipResidency()) { w.WriteString(u8"FullMipResidency"); }
				if (field.IsFixedSlots()) { w.WriteString(u8"FixedSlots"); }
				w.EndArray();
				w.EndField();
			}

			// 編集条件(ZNPROPERTY(EditCondition = bool フィールド名))。エディタが編集可否 / 埋め込みトグルに使う。
			if (field.editCondition != nullptr)
			{
				w.BeginField(u8"editCondition"); w.WriteString(field.editCondition); w.EndField();
			}

			// エディタ向けの属性(ZNPROPERTY(ColorGradingMode = Gain) など)。{ キー: 値 } で流し、エディタの Property.Meta へ入る。
			if (field.editorMetaCount > 0 && field.editorMeta != nullptr)
			{
				w.BeginField(u8"meta");
				w.BeginObject();
				for (uint32_t i = 0; i < field.editorMetaCount; ++i)
				{
					w.BeginField(field.editorMeta[i * 2]); w.WriteString(field.editorMeta[i * 2 + 1]); w.EndField();
				}
				w.EndObject();
				w.EndField();
			}

			// リネームの読み互換 alias(ZNPROPERTY(Alias = 旧名))。エディタが旧名の保存データを現行名へ解決する。
			if (field.aliasCount > 0 && field.aliases != nullptr)
			{
				w.BeginField(u8"aliases");
				w.BeginArray();
				for (uint32_t i = 0; i < field.aliasCount; ++i)
				{
					w.WriteString(field.aliases[i]);
				}
				w.EndArray();
				w.EndField();
			}

			if (withLayout)
			{
				w.BeginField(u8"offset"); w.WriteUInt64(field.offset); w.EndField();
			}

			// 既定値: 所有インスタンスの当該フィールド(base + offset)から読む。エディタが 0 合成ではなく
			// C++ の初期化子(例 LinearColor _color{1,1,1,1})を使えるようにする。
			if (instanceBase != nullptr && HasEmittableFieldDefault(field))
			{
				w.BeginField(u8"default");
				WriteFieldDefault(w, field, static_cast<const std::byte*>(instanceBase) + field.offset);
				w.EndField();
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
				// ZNCLASS(DisallowMultiple)(直接宣言分。継承は読み手が super で辿る)。
				if (type.DeclaresDisallowMultiple())
				{
					w.BeginField(u8"disallowMultiple"); w.WriteBool(true); w.EndField();
				}
				// ZNCLASS(AddComponentMenu = "…"): エディタの追加メニューに出す型だけ(opt-in)。
				if (type.GetAddComponentMenu() != nullptr)
				{
					w.BeginField(u8"addComponentMenu"); w.WriteString(type.GetAddComponentMenu()); w.EndField();
				}
				// ZNCLASS(RequireComponent = X) の X 型名(直接宣言分。継承は読み手が super で集約)。
				// エディタ/スクリプト境界が「追加時に不足分を自動追加」を同じ宣言から再現するための露出。
				if (!type.GetRequiredComponents().empty())
				{
					w.BeginField(u8"requires");
					w.BeginArray();
					for (const uint32_t requiredTypeId : type.GetRequiredComponents())
					{
						if (const TypeInfo* required{ TypeRegistry::Get().FindByTypeId(requiredTypeId) })
						{
							w.WriteString(required->GetName());
						}
					}
					w.EndArray();
					w.EndField();
				}
				if (withLayout)
				{
					w.BeginField(u8"size"); w.WriteUInt64(type.GetSize()); w.EndField();
					w.BeginField(u8"align"); w.WriteUInt64(type.GetAlignment()); w.EndField();
				}
				w.BeginField(u8"fields");
				w.BeginArray();
				// 既定値を読むため一度だけデフォルト構築する(可能な型のみ)。全フィールドで共有して読む。
				void* instance{ nullptr };
				if (type.CanConstruct() && type.GetSize() > 0)
				{
					instance = ::operator new(type.GetSize(), std::align_val_t{ type.GetAlignment() });
					type.ConstructAt(instance);
				}
				for (const ReflectedField& field : type.GetFields())
				{
					WriteField(w, field, withLayout, instance);
				}
				w.EndArray();
				w.EndField();

				// 継承フィールドの既定値上書き: 派生クラスのコンストラクタが基底の初期化子を書き換える場合
				// (例 DirectionalLightComponent が LightComponent::_intensity を 100000 にする)、基底 record の
				// "default" だけではエディタ側の新規作成値が基底のまま(太陽が照度 1)になる。派生の既定構築
				// インスタンスから継承フィールドを読み、"inheritedDefaults" として出力する(読み手は最派生を優先)。
				if (instance != nullptr && type.GetSuper() != nullptr)
				{
					w.BeginField(u8"inheritedDefaults");
					w.BeginArray();
					for (const TypeInfo* super{ type.GetSuper() }; super != nullptr; super = super->GetSuper())
					{
						for (const ReflectedField& field : super->GetFields())
						{
							if (HasEmittableFieldDefault(field))
							{
								WriteField(w, field, false, instance);
							}
						}
					}
					w.EndArray();
					w.EndField();
				}
				if (instance != nullptr)
				{
					type.DestructAt(instance);
					::operator delete(instance, std::align_val_t{ type.GetAlignment() });
				}
			}

			w.EndObject();
		}

		class SchemaDumpCommandlet final : public Commandlet
		{
			ZEN_REFLECT_BODY()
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

				ZEN_LOG(LogSchemaDump, Info, u8"スキーマを書き出しました: {Path} ({Count} 型)",
					outPath.GetData(), static_cast<int64_t>(sorted.size()));
				return 0;
			}
		};

		ZEN_BEGIN_REFLECT(SchemaDumpCommandlet)
			ZEN_REFLECT_SUPER(Commandlet)
		ZEN_END_REFLECT(SchemaDumpCommandlet)
	}
}

// この TU の静的登録子を消させないリンクアンカー(<Module>Module.cpp が ZEN_PULL_TU で参照)。
#include <ZnCore/Modules/ModuleBoilerplate.h>
ZEN_STATIC_REGISTRATION_TU(DevelopmentSchemaDumpCommandlet)
