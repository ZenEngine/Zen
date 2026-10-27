// Prefab の cook を C ABI で公開する cooker DLL。エディタ(PrefabCooker.cs)が P/Invoke する。
//
// 変換は **中間 JSON(フラット化済み)→ cooked エンティティ列('ZPFB' v5)**。
// エディタ側が「参照 + 疎な差分」を解決してフラットなエンティティ列にし、コンポーネントの値は
// **ZTFS v2 名前キー document**(C# StructValueTaggedCodec。SceneSync と同じエンコーダ)を hex で渡す。
// ここは値を解釈し直さず**そのまま** cooked へ書く(ランタイムの読み口は SceneSync と同じ ReadComponentValues
// = Docs/Design/PlayPathUnificationPlan.md D1)。型の検証(登録済み・生成可能・document が型へ適用できる)はここで行う。
// v4 までは JSON → reflection → SaveTagged(C++ タグ付きバイナリ)で、PIE と読み口が 2 本に分かれていた。
//
// .znasset のエンベロープ(AssetId/型 ID/Imports)は従来どおり C# 側が包むため、本 DLL は payload だけを出力する。
#include <ZnCore/Modules/ModuleManager.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnCore/Strings/String.h>
#include <ZnCore/Reflection/ObjectRefTranslator.h>
#include <ZnEngine/Entity/ComponentValues.h> // ReadComponentValues(値の検証。ランタイムと同じ読み口)
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/PrefabInstantiator.h> // kCookedEntitiesMagic / Version
#include <ZnFileSystem/Archive.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>
#include <ZnJson/JsonSerializer.h>
#include <ZnWorldPartitionCook/LevelPartitioner.h>
// Engine 以外のモジュールにあるコンポーネント(型登録を読み込ませるために各モジュールの型を 1 つずつ参照する)
#include <ZnNavigationIntegration/NavigationComponents.h>
#include <ZnRenderIntegration/PostProcess/ExposureEffect.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// ツール DLL のモジュール宣言(DLL 時のメモリオーバーライド + 静的リンクアンカー。1 バイナリ 1 回。詳細は ModuleManager.h)。
ZEN_IMPLEMENT_MODULE(zen::DefaultModuleImpl, PrefabCookHost)

namespace
{
	// cooked Prefab のヘッダ(PrefabInstantiator.h の定数が単一の真実。形式もそこに書いてある)。
	constexpr uint32_t kCookedMagic{ zen::kCookedEntitiesMagic };
	constexpr uint32_t kCookedVersion{ zen::kCookedEntitiesVersion };

	// スクリプトのデータアンカー型名(C++ ScriptComponent / C# PrefabJsonWriter.ScriptComponentTypeName と一致)。
	constexpr std::u8string_view kScriptComponentTypeName{ u8"ScriptComponent" };

	/**
	* コンポーネントを持つモジュールの型登録を確実に読み込ませる。モジュラー(Debug)ではモジュールが DLL で、
	* シンボルを 1 つも参照しないとリンカが import を落とし、DLL が読まれず型名の解決が全て失敗する
	* (以前は Engine だけだったため、ExposureEffect などを含むレベルの cook が「未知の型」で失敗した)。
	* モノリシックでは依存に足した static lib のアンカー(/INCLUDE)が登録 TU を取り込む。
	* コンポーネントを持つモジュールを増やしたら、PrefabCookHost.sharpmake.cs の依存とここに 1 行ずつ足す
	* (ZenEditor.Tests の PrefabCookComponentTypesTests がスキーマの全コンポーネント型で確かめる)。
	*/
	void EnsureComponentTypesRegistered()
	{
		(void)&zen::EntityComponent::StaticTypeInfo();       // Engine
		(void)&zen::ExposureEffect::StaticTypeInfo();        // RenderIntegration(ポストプロセスの効果)
		(void)&zen::NavMeshBoundsComponent::StaticTypeInfo(); // NavigationIntegration
	}

	/** 直前の ZenCookPrefab が失敗した理由(ZenCookPrefabLastError で取り出す)。成功・開始時に空にする。 */
	std::string g_lastError{};

	void SetLastError(const std::string& message)
	{
		if (g_lastError.empty())
		{
			g_lastError = message; // 最初の原因を残す(後続の失敗は連鎖なので上書きしない)
		}
	}

	/**
	* 参照プロパティ(EntityHandle / ComponentHandle)の id を、検証の適用(document → 実体)の間だけ
	* **ハンドルのビットにそのまま載せる**変換器。cook host に World は無く、id を解決する相手が居ない。
	* 実体は検証にだけ使い、cooked へは document をそのまま書く(直後に破棄する)。
	*/
	/** 検証のための引き当て: 参照は引かない(cook の時点で相手の実体は無い。値の形が読めることだけ確かめる)。 */
	class NoObjectRefs final : public zen::ObjectRefLookup
	{
	public:
		[[nodiscard]] zen::EntityHandle FindEntity(uint64_t) const override { return zen::EntityHandle{}; }
		[[nodiscard]] zen::ComponentHandle FindComponent(uint64_t, uint64_t) const override { return zen::ComponentHandle{}; }
	};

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
	[[nodiscard]] bool CookScriptComponent(zen::JsonReader& reader, zen::BinaryWriter& writer, uint64_t componentId)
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
		writer(anchorType, componentId, scriptType, fields);
		return true;
	}

	[[nodiscard]] bool ReadBinaryFile(const char8_t* path, std::vector<std::byte>& outBytes)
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
		outBytes.resize(static_cast<size_t>(size));
		return handle->ReadExactly(zen::Span<std::byte>{ outBytes.data(), outBytes.size() });
	}

	[[nodiscard]] bool WriteBinaryFile(const char8_t* path, const zen::Span<const std::byte> bytes)
	{
		zen::IFileProvider& files{ zen::IFileProvider::GetPhysicalProvider() };
		const std::unique_ptr<zen::IFileHandle> handle{ files.OpenWrite(path) };
		return handle != nullptr && (bytes.empty() || handle->Write(bytes));
	}

	/** JSON 文字列(" と \ を逃がし、制御文字は空白にする)。 */
	void AppendJsonString(std::string& out, const zen::StringView text)
	{
		out += '"';
		for (const char8_t ch : text)
		{
			if (ch == u8'"' || ch == u8'\\')
			{
				out += '\\';
				out += static_cast<char>(ch);
			}
			else if (ch < 0x20)
			{
				out += ' ';
			}
			else
			{
				out += static_cast<char>(ch);
			}
		}
		out += '"';
	}

	[[nodiscard]] bool ReadVec3(zen::JsonReader& reader, const char8_t* field, zen::Vector3f& out)
	{
		if (!reader.BeginField(field))
		{
			return false;
		}
		size_t count{ 0 };
		double v[3]{};
		bool ok{ reader.BeginArray(count) && count == 3 };
		for (size_t i{ 0 }; ok && i < 3; ++i)
		{
			ok = reader.BeginArrayElement(i) && reader.ReadDouble(v[i]);
			reader.EndArrayElement();
		}
		if (ok)
		{
			reader.EndArray();
		}
		reader.EndField();
		out = zen::Vector3f{ static_cast<float>(v[0]), static_cast<float>(v[1]), static_cast<float>(v[2]) };
		return ok;
	}

	/**
	* 分割の設定 JSON: { "originX", "originZ", "staticGeometry", "grids": [{ "name", "cellSize", "loadingRange", "block" }],
	* "meshBounds": [{ "low", "high", "min": [x,y,z], "max": [x,y,z] }] }
	*/
	[[nodiscard]] bool ReadPartitionSettings(const zen::String& json, zen::wp::LevelPartitionSettings& out)
	{
		zen::JsonReadOptions options{};
		options.allowMissingFields = true;
		zen::JsonReader reader{ json.ToView(), options };
		if (!reader.BeginObject())
		{
			return false;
		}
		double value{ 0.0 };
		if (reader.BeginField(u8"originX")) { (void)reader.ReadDouble(value); reader.EndField(); out.originX = static_cast<float>(value); }
		value = 0.0;
		if (reader.BeginField(u8"originZ")) { (void)reader.ReadDouble(value); reader.EndField(); out.originZ = static_cast<float>(value); }
		if (reader.BeginField(u8"staticGeometry")) { (void)reader.ReadBool(out.staticGeometry); reader.EndField(); }
		size_t count{ 0 };
		if (!reader.BeginField(u8"grids") || !reader.BeginArray(count))
		{
			return false;
		}
		for (size_t i{ 0 }; i < count; ++i)
		{
			if (!reader.BeginArrayElement(i) || !reader.BeginObject())
			{
				return false;
			}
			zen::wp::GridDesc grid{};
			double cellSize{ 0.0 };
			double range{ 0.0 };
			if (reader.BeginField(u8"name")) { (void)reader.ReadString(grid.name); reader.EndField(); }
			if (reader.BeginField(u8"cellSize")) { (void)reader.ReadDouble(cellSize); reader.EndField(); }
			if (reader.BeginField(u8"loadingRange")) { (void)reader.ReadDouble(range); reader.EndField(); }
			if (reader.BeginField(u8"block")) { (void)reader.ReadBool(grid.blockOnSlowStreaming); reader.EndField(); }
			grid.cellSize = static_cast<float>(cellSize);
			grid.loadingRange = static_cast<float>(range);
			out.grids.push_back(std::move(grid));
			reader.EndArrayElement();
		}
		reader.EndArray();
		reader.EndField();
		if (reader.BeginField(u8"rootAssets"))
		{
			if (reader.BeginArray(count))
			{
				for (size_t i{ 0 }; i < count; ++i)
				{
					if (!reader.BeginArrayElement(i) || !reader.BeginObject())
					{
						return false;
					}
					uint64_t root{ 0 };
					if (reader.BeginField(u8"id")) { (void)reader.ReadUInt64(root); reader.EndField(); }
					std::vector<zen::Guid>& assets{ out.rootAssets[root] };
					size_t assetCount{ 0 };
					if (reader.BeginField(u8"assets"))
					{
						if (reader.BeginArray(assetCount))
						{
							for (size_t a{ 0 }; a < assetCount; ++a)
							{
								if (!reader.BeginArrayElement(a) || !reader.BeginObject())
								{
									return false;
								}
								zen::Guid id{};
								if (reader.BeginField(u8"low")) { (void)reader.ReadUInt64(id.low); reader.EndField(); }
								if (reader.BeginField(u8"high")) { (void)reader.ReadUInt64(id.high); reader.EndField(); }
								assets.push_back(id);
								reader.EndArrayElement();
							}
							reader.EndArray();
						}
						reader.EndField();
					}
					reader.EndArrayElement();
				}
				reader.EndArray();
			}
			reader.EndField();
		}
		if (reader.BeginField(u8"meshBounds"))
		{
			if (reader.BeginArray(count))
			{
				for (size_t i{ 0 }; i < count; ++i)
				{
					if (!reader.BeginArrayElement(i) || !reader.BeginObject())
					{
						return false;
					}
					zen::Guid id{};
					zen::wp::Aabb box{};
					if (reader.BeginField(u8"low")) { (void)reader.ReadUInt64(id.low); reader.EndField(); }
					if (reader.BeginField(u8"high")) { (void)reader.ReadUInt64(id.high); reader.EndField(); }
					if (!ReadVec3(reader, u8"min", box.min) || !ReadVec3(reader, u8"max", box.max))
					{
						return false;
					}
					out.meshBounds[id] = box;
					reader.EndArrayElement();
				}
				reader.EndArray();
			}
			reader.EndField();
		}
		return !reader.HasError();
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
	* コンポーネント 1 個: JSON { "type", "id", "fields": "<ZTFS v2 の hex>" } → record(型名 + id + document)。
	*
	* 型は EntityComponent 派生でデフォルト構築可能でなければならない(reflection の CanConstruct)。
	* 検証 = 実体を 1 個組んでランタイムと同じ ReadComponentValues で document を適用できること(壊れた document を cooked に入れない)。
	* 書くのは C# が書いた document そのもの(値を C++ で書き直さない = PIE の SceneSync と同じバイト列が届く)。
	*/
	[[nodiscard]] bool CookComponent(zen::JsonReader& reader, zen::BinaryWriter& writer)
	{
		zen::String typeName{};
		if (!reader.BeginField(u8"type") || !reader.ReadString(typeName))
		{
			return false;
		}
		reader.EndField();

		// cooked local なコンポーネント id(参照プロパティの解決キー。省略 = 0 = 参照されない)。
		uint64_t componentId{ 0 };
		if (reader.BeginField(u8"id"))
		{
			(void)reader.ReadUInt64(componentId);
			reader.EndField();
		}

		if (std::u8string_view{ typeName.GetData(), typeName.Len() } == kScriptComponentTypeName)
		{
			return CookScriptComponent(reader, writer, componentId); // スクリプト: 実体を組まず blob をそのまま運ぶ
		}

		const zen::TypeInfo* type{ zen::TypeRegistry::Get().FindByName(typeName.ToView()) };
		if (type == nullptr || !type->CanConstruct())
		{
			// 未知型 / 生成不能はエラー(cook がバリデーションを兼ねる)。どの型かを呼び出し側へ返す。
			const std::string name{ reinterpret_cast<const char*>(typeName.GetData()), typeName.Len() };
			SetLastError(type == nullptr ? "unknown component type '" + name + "' (not registered in the cook tool)"
				: "component type '" + name + "' cannot be constructed");
			return false;
		}

		const std::string name{ reinterpret_cast<const char*>(typeName.GetData()), typeName.Len() };
		if (reader.BeginField(u8"properties"))
		{
			// v4 までの中間 JSON(名前駆動の値)。今のエディタは書かない = 古いエディタと新しい cook ツールの組み合わせ。
			reader.EndField();
			SetLastError("component '" + name + "': intermediate JSON uses the old 'properties' form (update the editor)");
			return false;
		}
		std::vector<uint8_t> fields{};
		if (reader.BeginField(u8"fields"))
		{
			zen::String hex{};
			const bool decoded{ reader.ReadString(hex) && DecodeHex(hex.ToView(), fields) };
			reader.EndField();
			if (!decoded)
			{
				SetLastError("component '" + name + "': 'fields' is not a hex string");
				return false;
			}
		}

		// 検証: 実体を 1 個組んで、ランタイムと同じ読み口で適用できること(空 = 既定値のまま = 可)。
		bool ok{ true };
		if (!fields.empty())
		{
			const NoObjectRefs refs{};
			std::vector<std::byte> storage(type->GetSize());
			type->ConstructAt(storage.data());
			ok = zen::ReadComponentValues(storage.data(), *type,
				zen::Span<const std::byte>{ reinterpret_cast<const std::byte*>(fields.data()), fields.size() },
				zen::ComponentValueSource{ &refs, nullptr });
			type->DestructAt(storage.data());
			if (!ok)
			{
				SetLastError("component '" + name + "': fields are not a valid ZTFS v2 document");
			}
		}
		if (ok)
		{
			writer(typeName, componentId, fields);
		}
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

		// コンポーネントを持つモジュールの DLL を確実にロードさせる(EnsureComponentTypesRegistered)。
		EnsureComponentTypesRegistered();
		g_lastError.clear();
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

	/**
	* 直前の ZenCookPrefab が失敗した理由(UTF-8)を buffer へ書く(終端 NUL を含めて capacity まで)。
	* 戻り値 = 理由の長さ(NUL を除く)。0 = 理由なし。buffer が null か小さければ長さだけ返す。
	*/
	__declspec(dllexport) int32_t ZenCookPrefabLastError(char* buffer, const int32_t capacity)
	{
		const int32_t length{ static_cast<int32_t>(g_lastError.size()) };
		if (buffer != nullptr && capacity > length)
		{
			std::memcpy(buffer, g_lastError.data(), g_lastError.size());
			buffer[length] = '\0';
		}
		return length;
	}

	/** cook ツールがこのコンポーネント型を組めるか(登録済みで生成できる)。1 = できる / 0 = できない。 */
	__declspec(dllexport) int32_t ZenCookKnowsComponentType(const char* typeName)
	{
		if (typeName == nullptr)
		{
			return 0;
		}
		EnsureComponentTypesRegistered();
		const zen::TypeInfo* type{ zen::TypeRegistry::Get().FindByName(zen::StringView{ reinterpret_cast<const char8_t*>(typeName) }) };
		return type != nullptr && type->CanConstruct() ? 1 : 0;
	}

	/**
	* cook 済みのレベルのエンティティ列を World Partition のセルへ分ける(Docs/Design/WorldPartition.md §14.2)。
	* 出力: 常時常駐のエンティティ列('ZPFB')/ 目録('ZNWP')/ レポート JSON(常時常駐にした理由・件数)。
	* 戻り値: 0=成功 / 1=引数不正 / 2=入力読込失敗 / 3=設定が不正 / 4=書込失敗 / 5=分割に失敗(理由はレポート)。
	*/
	__declspec(dllexport) int32_t ZenPartitionLevel(const char* cookedEntitiesPath, const char* settingsJsonPath,
		const char* outEntitiesPath, const char* outPartitionPath, const char* outReportPath)
	{
		if (cookedEntitiesPath == nullptr || settingsJsonPath == nullptr || outEntitiesPath == nullptr || outPartitionPath == nullptr
			|| outReportPath == nullptr)
		{
			return 1;
		}
		EnsureComponentTypesRegistered(); // コンポーネントの型登録を確実にロードさせる(ZenCookPrefab と同じ)
		std::vector<std::byte> cooked{};
		zen::String settingsJson{};
		if (!ReadBinaryFile(reinterpret_cast<const char8_t*>(cookedEntitiesPath), cooked)
			|| !ReadTextFile(reinterpret_cast<const char8_t*>(settingsJsonPath), settingsJson))
		{
			return 2;
		}
		zen::wp::LevelPartitionSettings settings{};
		if (!ReadPartitionSettings(settingsJson, settings))
		{
			return 3;
		}
		const zen::wp::LevelPartitionResult result{ zen::wp::PartitionCookedLevel({ cooked.data(), cooked.size() }, settings) };

		// レポート(C# の cook が警告へ写す。常時常駐にしたまとまりは全件)
		std::string report{ "{\"succeeded\":" };
		report += result.succeeded ? "true" : "false";
		report += ",\"error\":";
		AppendJsonString(report, result.error.ToView());
		report += ",\"cells\":" + std::to_string(result.manifest.cells.size());
		report += ",\"staticInstances\":" + std::to_string(result.staticInstances);
		report += ",\"entityChunkRoots\":" + std::to_string(result.entityChunkRoots);
		report += ",\"alwaysLoadedDependencies\":[";
		for (size_t i{ 0 }; i < result.alwaysLoadedDependencies.size(); ++i)
		{
			const zen::Guid& id{ result.alwaysLoadedDependencies[i] };
			report += i == 0 ? "{" : ",{";
			report += "\"low\":" + std::to_string(id.low) + ",\"high\":" + std::to_string(id.high) + "}";
		}
		report += "]";
		report += ",\"alwaysLoaded\":[";
		for (size_t i{ 0 }; i < result.alwaysLoadedReport.size(); ++i)
		{
			const zen::wp::LevelPartitionReportEntry& entry{ result.alwaysLoadedReport[i] };
			report += i == 0 ? "{" : ",{";
			report += "\"id\":" + std::to_string(entry.rootLocalId) + ",\"name\":";
			AppendJsonString(report, entry.rootName.ToView());
			report += ",\"reason\":";
			AppendJsonString(report, zen::StringView{ zen::wp::ToString(entry.reason) });
			report += ",\"detail\":";
			AppendJsonString(report, entry.detail.ToView());
			report += "}";
		}
		report += "]}";
		if (!WriteBinaryFile(reinterpret_cast<const char8_t*>(outReportPath),
				zen::Span<const std::byte>{ reinterpret_cast<const std::byte*>(report.data()), report.size() }))
		{
			return 4;
		}
		if (!result.succeeded)
		{
			return 5;
		}
		const std::vector<std::byte> manifest{ zen::wp::SaveManifest(result.manifest) };
		if (!WriteBinaryFile(reinterpret_cast<const char8_t*>(outEntitiesPath), { result.alwaysLoaded.data(), result.alwaysLoaded.size() })
			|| !WriteBinaryFile(reinterpret_cast<const char8_t*>(outPartitionPath), { manifest.data(), manifest.size() }))
		{
			return 4;
		}
		return 0;
	}
}
