#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnFileSystem/Archive.h>
#include <ZnFileSystem/StructuredArchive.h>
#include <ZnFileSystem/TaggedSerialization.h>
#include <ZnJson/JsonSerializer.h>
#include <ZnUiCore/Serialization/UiLayoutSerializer.h>
#include <ZnUiCore/Serialization/UiWidgetFactory.h>
#include <ZnUiCore/Widgets/UiWidget.h>
#include <cstdint>

namespace zen::ui::UiLayoutSerializer
{
	namespace
	{
		void WriteNode(JsonWriter& writer, const UiWidget& widget)
		{
			const TypeInfo& type{ widget.GetTypeInfo() };	// 動的型(基底ポインタ経由でも実型)

			writer.BeginObject();

			writer.BeginField(u8"type");
			writer.WriteString(StringView{ type.GetName() });
			writer.EndField();

			// プロパティは TypeInfo 駆動(ZNPROPERTY を足すだけで増える)。
			writer.BeginField(u8"properties");
			WriteReflected(writer, &widget, type);
			writer.EndField();

			const UiChildList children{ widget.GetDataChildren() };	// 内部部品は書かない
			if (!children.empty())
			{
				writer.BeginField(u8"children");
				writer.BeginArray();
				for (UiWidget* const child : children)
				{
					WriteNode(writer, *child);
				}
				writer.EndArray();
				writer.EndField();
			}

			writer.EndObject();
		}

		[[nodiscard]] std::unique_ptr<UiWidget> ReadNode(JsonReader& reader, String* outError)
		{
			if (!reader.BeginObject())
			{
				if (outError != nullptr) { *outError = String{ u8"ノードがオブジェクトではない" }; }
				return nullptr;
			}

			String typeName{};
			if (!reader.BeginField(u8"type") || !reader.ReadString(typeName))
			{
				if (outError != nullptr) { *outError = String{ u8"ノードに type が無い" }; }
				return nullptr;
			}
			reader.EndField();

			std::unique_ptr<UiWidget> widget{ UiWidgetFactory::Create(typeName.ToView()) };
			if (widget == nullptr)
			{
				if (outError != nullptr)
				{
					*outError = String{ u8"未登録のウィジェット型: " } + typeName;
				}
				return nullptr;
			}

			if (reader.BeginField(u8"properties"))
			{
				// 欠落フィールドは既定値のまま(疎・スキーマ進化に強い読み方)。
				if (!ReadReflected(reader, widget.get(), widget->GetTypeInfo()))
				{
					if (outError != nullptr) { *outError = String{ u8"プロパティの読み込みに失敗: " } + typeName; }
					return nullptr;
				}
				reader.EndField();
			}

			size_t childCount{ 0 };
			if (reader.BeginField(u8"children"))
			{
				if (reader.BeginArray(childCount))
				{
					for (size_t i{ 0 }; i < childCount; ++i)
					{
						if (!reader.BeginArrayElement(i))
						{
							break;
						}
						std::unique_ptr<UiWidget> child{ ReadNode(reader, outError) };
						if (child == nullptr)
						{
							return nullptr;
						}
						if (!widget->AcceptsChildren())
						{
							if (outError != nullptr)
							{
								*outError = String{ u8"子を受け取れない型に children がある: " } + typeName;
							}
							return nullptr;
						}
						if (i >= widget->GetMaxDataChildren())
						{
							// 単一子の型へ 2 つ目を渡すと SetChild が黙って差し替えるので、ここで弾く。
							if (outError != nullptr)
							{
								*outError = String{ u8"子の数が上限を超えている: " } + typeName;
							}
							return nullptr;
						}
						widget->AddChildFromData(std::move(child));
						reader.EndArrayElement();
					}
					reader.EndArray();
				}
				reader.EndField();
			}

			// setter を通らない書き込みだったので、派生キャッシュを作り直させる。
			widget->OnPropertiesChanged();
			return widget;
		}
	}

	String SaveToJson(const UiWidget& root, const bool prettyPrint, String* outError)
	{
		JsonWriteOptions options{};
		options.pretty = prettyPrint;
		JsonWriter writer{ options };
		WriteNode(writer, root);

		JsonResult result{ writer.Finish() };
		if (!result.success)
		{
			if (outError != nullptr) { *outError = result.error; }
			return String{};
		}
		return std::move(result.text);
	}

	//------------------------------------------------------------------
	// cooked(バイナリ)。ID駆動のタグ付き=パース不要・前方互換。
	//------------------------------------------------------------------

	namespace
	{
		/** cooked ヘッダ: マジック 'ZUIL' + バージョン。 */
		constexpr uint32_t kBinaryMagic{ 0x5A55494Cu };
		constexpr uint32_t kBinaryVersion{ 1 };

		void WriteNodeBinary(BinaryWriter& writer, const UiWidget& widget)
		{
			const TypeInfo& type{ widget.GetTypeInfo() };

			// 型名(生成レジストリのキー)。将来 ID 化するならここだけを差し替える。
			String typeName{ StringView{ type.GetName() } };
			writer(typeName);

			// プロパティ: タグ付き({fieldId, kind, size})=前方互換。
			SaveTagged(writer, &widget, type);

			const UiChildList children{ widget.GetDataChildren() };	// 内部部品は書かない
			uint32_t childCount{ static_cast<uint32_t>(children.size()) };
			writer(childCount);
			for (UiWidget* const child : children)
			{
				WriteNodeBinary(writer, *child);
			}
		}

		[[nodiscard]] std::unique_ptr<UiWidget> ReadNodeBinary(BinaryReader& reader, String* outError)
		{
			String typeName{};
			reader(typeName);
			if (reader.HasError())
			{
				if (outError != nullptr) { *outError = String{ u8"cooked データが壊れている(型名)" }; }
				return nullptr;
			}

			std::unique_ptr<UiWidget> widget{ UiWidgetFactory::Create(typeName.ToView()) };
			if (widget == nullptr)
			{
				if (outError != nullptr)
				{
					*outError = String{ u8"未登録のウィジェット型: " } + typeName;
				}
				return nullptr;
			}

			if (!LoadTagged(reader, widget.get(), widget->GetTypeInfo()))
			{
				if (outError != nullptr) { *outError = String{ u8"プロパティの読み込みに失敗: " } + typeName; }
				return nullptr;
			}

			uint32_t childCount{ 0 };
			reader(childCount);
			if (reader.HasError())
			{
				if (outError != nullptr) { *outError = String{ u8"cooked データが壊れている(子数)" }; }
				return nullptr;
			}
			for (uint32_t i{ 0 }; i < childCount; ++i)
			{
				std::unique_ptr<UiWidget> child{ ReadNodeBinary(reader, outError) };
				if (child == nullptr)
				{
					return nullptr;
				}
				if (!widget->AcceptsChildren())
				{
					if (outError != nullptr)
					{
						*outError = String{ u8"子を受け取れない型に子がある: " } + typeName;
					}
					return nullptr;
				}
				if (i >= widget->GetMaxDataChildren())
				{
					if (outError != nullptr)
					{
						*outError = String{ u8"子の数が上限を超えている: " } + typeName;
					}
					return nullptr;
				}
				widget->AddChildFromData(std::move(child));
			}

			// setter を通らない書き込みだったので、派生キャッシュを作り直させる。
			widget->OnPropertiesChanged();
			return widget;
		}
	}

	std::vector<std::byte> SaveToBinary(const UiWidget& root)
	{
		BinaryWriter writer{ kBinaryVersion };
		uint32_t magic{ kBinaryMagic };
		uint32_t version{ kBinaryVersion };
		writer(magic, version);
		WriteNodeBinary(writer, root);

		const Span<const std::byte> data{ writer.GetData() };
		return std::vector<std::byte>{ data.begin(), data.end() };
	}

	std::unique_ptr<UiWidget> LoadFromBinary(const Span<const std::byte> data, String* outError)
	{
		BinaryReader reader{ std::vector<std::byte>{ data.begin(), data.end() }, 0, kBinaryVersion };
		uint32_t magic{ 0 };
		uint32_t version{ 0 };
		reader(magic, version);
		if (reader.HasError() || magic != kBinaryMagic)
		{
			if (outError != nullptr) { *outError = String{ u8"cooked UI レイアウトではない(マジック不一致)" }; }
			return nullptr;
		}
		if (version != kBinaryVersion)
		{
			if (outError != nullptr) { *outError = String{ u8"cooked UI レイアウトのバージョンが違う" }; }
			return nullptr;
		}
		return ReadNodeBinary(reader, outError);
	}

	std::unique_ptr<UiWidget> LoadFromJson(const StringView json, String* outError)
	{
		// 欠落フィールドは既定値のまま(疎な JSON を許す=スキーマ進化に強い)。
		JsonReadOptions options{};
		options.allowMissingFields = true;
		JsonReader reader{ json, options };
		std::unique_ptr<UiWidget> root{ ReadNode(reader, outError) };
		if (root != nullptr && reader.HasError())
		{
			if (outError != nullptr) { *outError = String{ reader.GetError() }; }
			return nullptr;
		}
		return root;
	}
}
