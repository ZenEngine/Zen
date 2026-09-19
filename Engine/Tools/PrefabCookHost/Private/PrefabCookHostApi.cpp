// Prefab の cook を C ABI で公開する cooker DLL。エディタ(PrefabCooker.cs)が P/Invoke する。
//
// 変換は **中間 JSON(フラット化済み)→ タグ付きバイナリ(cooked)**。
// エディタ側が「参照 + 疎な差分」を解決してフラットなエンティティ列にし、ここが reflection で
// コンポーネントを組んで **SaveTagged**(fieldId 駆動・パース不要)へ落とす。
//
// なぜネイティブか: cooked の意味論(fieldId のハッシュ・kind・継承順・Transient)の真実は C++ の TypeInfo
// ただ 1 つ。C# の TaggedBinarySerializer は別形式(ZTBS = エディタ同期用)なので、C# で書くと二つ目の真実になる。
// SceneSync/ZTBS の語彙は**ランタイムへ持ち込まない**(エディタ専用の適用器を引き上げない)。
//
// .znasset のエンベロープ(AssetId/型 ID/Imports)は従来どおり C# 側が包むため、本 DLL は payload だけを出力する。
#include <ZnCore/Modules/ModuleManager.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnCore/Strings/String.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnFileSystem/Archive.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>
#include <ZnFileSystem/StructuredArchive.h>
#include <ZnFileSystem/TaggedSerialization.h>
#include <ZnJson/JsonSerializer.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

// ツール DLL のモジュール宣言(DLL 時のメモリオーバーライド + 静的リンクアンカー。1 バイナリ 1 回。詳細は ModuleManager.h)。
ZEN_IMPLEMENT_MODULE(zen::DefaultModuleImpl, PrefabCookHost)

namespace
{
	// cooked Prefab のヘッダ(ランタイムの PrefabInstantiator と一致させる)。'ZPFB'。
	constexpr uint32_t kCookedMagic{ 0x5A504642u };
	constexpr uint32_t kCookedVersion{ 3 }; // v3: スクリプトコンポーネント record(型名 + ZTFS v2 blob)を追加(PrefabInstantiator と一致)

	// スクリプトのデータアンカー型名(C++ ScriptComponent / C# PrefabJsonWriter.ScriptComponentTypeName と一致)。
	constexpr std::u8string_view kScriptComponentTypeName{ u8"ScriptComponent" };

	[[nodiscard]] bool DecodeHex(const zen::StringView text, std::vector<uint8_t>& out)
	{
		if ((text.Len() % 2) != 0)
		{
			return false;
		}
		const auto nibble = [](const char8_t ch, uint8_t& value) -> bool
		{
			if (ch >= u8'0' && ch <= u8'9') { value = static_cast<uint8_t>(ch - u8'0'); return true; }
			if (ch >= u8'a' && ch <= u8'f') { value = static_cast<uint8_t>(ch - u8'a' + 10); return true; }
			if (ch >= u8'A' && ch <= u8'F') { value = static_cast<uint8_t>(ch - u8'A' + 10); return true; }
			return false;
		};
		out.clear();
		out.reserve(text.Len() / 2);
		for (size_t i{ 0 }; i < text.Len(); i += 2)
		{
			uint8_t high{ 0 };
			uint8_t low{ 0 };
			if (!nibble(text.GetData()[i], high) || !nibble(text.GetData()[i + 1], low))
			{
				return false;
			}
			out.push_back(static_cast<uint8_t>((high << 4) | low));
		}
		return true;
	}

	/**
	* スクリプトコンポーネント 1 個: JSON { "type": "ScriptComponent", "script": "<managed 完全名>", "fields": "<hex>" }
	* → record(型名 "ScriptComponent" + script 型名 + blob)。blob は ZTFS v2(managed 側が復号・適用)で、
	* cook host は中身を解釈しない(reflection の実体を組まない = 型名が「ドット付き」でも cook できる)。
	*/
	[[nodiscard]] bool CookScriptComponent(zen::JsonReader& reader, zen::BinaryWriter& writer)
	{
		zen::String scriptType{};
		if (!reader.BeginField(u8"script") || !reader.ReadString(scriptType))
		{
			return false;
		}
		reader.EndField();
		if (scriptType.Len() == 0)
		{
			return false;
		}
		std::vector<uint8_t> fields{};
		if (reader.BeginField(u8"fields"))
		{
			zen::String hex{};
			const bool ok{ reader.ReadString(hex) && DecodeHex(hex.ToView(), fields) };
			reader.EndField();
			if (!ok)
			{
				return false;
			}
		}
		zen::String anchorType{ zen::StringView{ kScriptComponentTypeName.data(), kScriptComponentTypeName.size() } };
		writer(anchorType, scriptType, fields);
		return true;
	}

	[[nodiscard]] bool ReadTextFile(const char8_t* path, zen::String& outText)
	{
		zen::IFileProvider& files{ zen::IFileProvider::GetPhysicalProvider() };
		const std::unique_ptr<zen::IFileHandle> handle{ files.OpenRead(path) };
		if (handle == nullptr)
		{
			return false;
		}
		const int64_t size{ handle->Size() };
		if (size <= 0)
		{
			return false;
		}
		std::vector<std::byte> bytes(static_cast<size_t>(size));
		if (!handle->ReadExactly(zen::Span<std::byte>{ bytes.data(), bytes.size() }))
		{
			return false;
		}
		outText = zen::StringView{ reinterpret_cast<const char8_t*>(bytes.data()), bytes.size() };
		return true;
	}

	/**
	* コンポーネント 1 個: JSON(名前駆動)→ 実体 → SaveTagged(ID 駆動)。
	*
	* 型は EntityComponent 派生でデフォルト構築可能でなければならない(reflection の CanConstruct)。
	* 生成 → ReadReflected でフィールド適用 → SaveTagged で書き出し → 破棄、の 1 往復。
	*/
	[[nodiscard]] bool CookComponent(zen::JsonReader& reader, zen::BinaryWriter& writer)
	{
		zen::String typeName{};
		if (!reader.BeginField(u8"type") || !reader.ReadString(typeName))
		{
			return false;
		}
		reader.EndField();

		if (std::u8string_view{ typeName.GetData(), typeName.Len() } == kScriptComponentTypeName)
		{
			return CookScriptComponent(reader, writer); // スクリプト: 実体を組まず blob をそのまま運ぶ
		}

		const zen::TypeInfo* type{ zen::TypeRegistry::Get().FindByName(typeName.ToView()) };
		if (type == nullptr || !type->CanConstruct())
		{
			return false; // 未知型 / 生成不能はエラー(cook がバリデーションを兼ねる)
		}

		// 実体を 1 個組んで、JSON のフィールドを reflection で流し込む。
		std::vector<std::byte> storage(type->GetSize());
		type->ConstructAt(storage.data());
		bool ok{ true };
		if (reader.BeginField(u8"properties"))
		{
			// 欠落フィールドは既定値のまま(疎な JSON を許す = スキーマ進化に強い)。
			ok = zen::ReadReflected(reader, storage.data(), *type);
			reader.EndField();
		}

		if (ok)
		{
			writer(typeName);
			zen::SaveTagged(writer, storage.data(), *type);
		}
		type->DestructAt(storage.data());
		return ok;
	}
}

extern "C"
{
	/**
	* 中間 JSON(フラット化済み Prefab)を cook し、payload(タグ付きバイナリ)を outputPath へ書く。
	* 戻り値: 0=成功 / 1=引数不正 / 2=入力読込失敗 / 3=不正な JSON・未知の型 / 4=書込失敗。
	*/
	__declspec(dllexport) int ZenCookPrefab(const char* inputJsonPath, const char* outputPayloadPath)
	{
		if (inputJsonPath == nullptr || outputPayloadPath == nullptr)
		{
			return 1;
		}

		// **Engine の DLL を確実にロードさせる**: コンポーネント型(TransformComponent 等)の reflection は
		// Engine 内の静的登録で入る。Engine のシンボルを 1 つも参照しないとリンカが import を落とし、
		// DLL がロードされず登録も走らない(= 型名の解決が全て失敗する)。
		(void)&zen::EntityComponent::StaticTypeInfo();
		const char8_t* in8{ reinterpret_cast<const char8_t*>(inputJsonPath) };
		const char8_t* out8{ reinterpret_cast<const char8_t*>(outputPayloadPath) };

		zen::String json{};
		if (!ReadTextFile(in8, json))
		{
			return 2;
		}

		zen::JsonReadOptions options{};
		options.allowMissingFields = true;
		zen::JsonReader reader{ json.ToView(), options };

		zen::BinaryWriter writer{ kCookedVersion };
		uint32_t magic{ kCookedMagic };
		uint32_t version{ kCookedVersion };
		writer(magic, version);

		if (!reader.BeginObject())
		{
			return 3;
		}

		// 依存アセット(mesh/material)の Guid 一覧。ランタイムはプリロード判断に使える。
		std::vector<std::pair<uint64_t, uint64_t>> dependencies{};
		if (reader.BeginField(u8"dependencies"))
		{
			size_t count{ 0 };
			if (reader.BeginArray(count))
			{
				for (size_t i{ 0 }; i < count; ++i)
				{
					if (!reader.BeginArrayElement(i) || !reader.BeginObject())
					{
						return 3;
					}
					uint64_t low{ 0 };
					uint64_t high{ 0 };
					if (reader.BeginField(u8"low")) { (void)reader.ReadUInt64(low); reader.EndField(); }
					if (reader.BeginField(u8"high")) { (void)reader.ReadUInt64(high); reader.EndField(); }
					dependencies.emplace_back(low, high);
					reader.EndArrayElement();
				}
				reader.EndArray();
			}
			reader.EndField();
		}
		uint32_t dependencyCount{ static_cast<uint32_t>(dependencies.size()) };
		writer(dependencyCount);
		for (auto& [low, high] : dependencies)
		{
			writer(low, high);
		}

		// エンティティ列(cook 済み = 親 → 子の順。id は prefab-local)。
		// 件数は BeginArray が先に返すので、そのまま先頭へ書ける(バッファの積み直しが要らない)。
		if (!reader.BeginField(u8"entities"))
		{
			return 3;
		}
		size_t entities{ 0 };
		if (!reader.BeginArray(entities))
		{
			return 3;
		}
		uint32_t entityCount{ static_cast<uint32_t>(entities) };
		writer(entityCount);

		for (size_t i{ 0 }; i < entities; ++i)
		{
			if (!reader.BeginArrayElement(i) || !reader.BeginObject())
			{
				return 3;
			}

			uint64_t id{ 0 };
			uint64_t parent{ 0 };
			int64_t index{ 0 };
			zen::String name{};
			bool visible{ true }; // 省略 = 表示(旧 JSON との後方互換)
			if (reader.BeginField(u8"id")) { (void)reader.ReadUInt64(id); reader.EndField(); }
			if (reader.BeginField(u8"parent")) { (void)reader.ReadUInt64(parent); reader.EndField(); }
			if (reader.BeginField(u8"index")) { (void)reader.ReadInt64(index); reader.EndField(); }
			if (reader.BeginField(u8"name")) { (void)reader.ReadString(name); reader.EndField(); }
			if (reader.BeginField(u8"visible")) { (void)reader.ReadBool(visible); reader.EndField(); }

			int32_t index32{ static_cast<int32_t>(index) };
			uint8_t visible8{ static_cast<uint8_t>(visible ? 1 : 0) };
			writer(id, parent, index32, name, visible8);

			// コンポーネント: 型名 + タグ付きプロパティ。
			size_t components{ 0 };
			if (!reader.BeginField(u8"components") || !reader.BeginArray(components))
			{
				return 3;
			}
			uint32_t componentCount{ static_cast<uint32_t>(components) };
			writer(componentCount);

			for (size_t c{ 0 }; c < components; ++c)
			{
				if (!reader.BeginArrayElement(c) || !reader.BeginObject() || !CookComponent(reader, writer))
				{
					return 3;
				}
				reader.EndArrayElement();
			}
			reader.EndArray();
			reader.EndField();

			reader.EndArrayElement();
		}
		reader.EndArray();
		reader.EndField();

		if (reader.HasError())
		{
			return 3;
		}

		const zen::Span<const std::byte> cooked{ writer.GetData() };
		zen::IFileProvider& files{ zen::IFileProvider::GetPhysicalProvider() };
		const std::unique_ptr<zen::IFileHandle> handle{ files.OpenWrite(out8) };
		if (handle == nullptr || !handle->Write(cooked))
		{
			return 4;
		}
		return 0;
	}
}
