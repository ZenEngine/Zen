#include "StandaloneLevel.h"
#include "StartupAsset.h"
#include <ZnAsset/AssetFile.h>         // ReadAssetFileHeader(identity の解決に header だけ読む)
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Misc/Path.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Strings/StringCast.h>
#include <ZnEngine/Assets/ResLevel.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Entity/PrefabInstantiator.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Gameplay/WorldGameSettings.h>
#include <ZnWorldPartition/WorldPartitionSubsystem.h>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogStandaloneLevel, Info, All);

		constexpr std::u8string_view kAssetExtension{ u8".znasset" };
		constexpr std::u8string_view kGameRoot{ u8"/Game/" }; // エディタの仮想ルート(EditorPaths.ContentRoots)

		std::filesystem::path ToFsPath(const PathView path)
		{
			return std::filesystem::path{ std::u8string_view{ path.GetData(), path.Len() } };
		}

		std::filesystem::path ProjectAssetsDirectory()
		{
			return ToFsPath(PathOps::Combine(Paths::ProjectDirectory(), u8"Assets"));
		}

		std::filesystem::path ProjectCookedDirectory()
		{
			// 起動引数 `--cooked-dir=<dir>` で cooked の置き場を差し替える(実験用。zen cook の `--cook-cache-dir <dir>` で別の置き場へ焼いたものを読む =
			// 運用中の <Project>/Intermediate/Cooked を触らずに cook の変種を比べる。StandaloneLevelLaunch.md)。省略時は従来どおり固定。
			if (const std::optional<StringView> cookedDir{ CommandLine::Get().GetOptionValue(u8"cooked-dir") }; cookedDir.has_value() && !cookedDir->IsEmpty())
			{
				return ToFsPath(*cookedDir);
			}
			return ToFsPath(PathOps::Combine(PathOps::Combine(Paths::ProjectDirectory(), u8"Intermediate"), u8"Cooked"));
		}

		/** ディレクトリ配下(recursive=true で再帰)の .znasset を全部 RegisterAssetFile する。戻り = 登録数。 */
		uint32_t RegisterAssetFilesIn(ResourceManager& resources, const std::filesystem::path& directory, const bool recursive)
		{
			std::error_code ec{};
			if (!std::filesystem::is_directory(directory, ec))
			{
				return 0;
			}
			uint32_t registered{ 0 };
			const auto visit = [&](const std::filesystem::directory_entry& entry)
			{
				if (!entry.is_regular_file(ec))
				{
					return;
				}
				const std::u8string extension{ entry.path().extension().u8string() };
				if (extension != kAssetExtension)
				{
					return;
				}
				const std::u8string absolute{ entry.path().u8string() };
				if (resources.RegisterAssetFile(absolute.c_str()).value.IsValid())
				{
					++registered;
				}
			};
			if (recursive)
			{
				for (const auto& entry : std::filesystem::recursive_directory_iterator{ directory, ec })
				{
					visit(entry);
				}
			}
			else
			{
				for (const auto& entry : std::filesystem::directory_iterator{ directory, ec })
				{
					visit(entry);
				}
			}
			return registered;
		}

		/**
		* Guid 文字列をパースする。レイアウトは **エディタ(C# ResourceId.ToString)と cooked ファイル名** のもの:
		* 16 バイトのメモリ順(low の LE 8 バイト → high の LE 8 バイト)を .NET Guid 流に
		* "D1(low[0..3] を LE の u32)-D2(low[4..5])-D3(low[6..7])-high[0..1]-high[2..7]" と印字したもの。
		* C++ の Guid::ToString とは別レイアウトなので混同しないこと(ユーザーが目にするのはこちら)。
		*/
		std::optional<Guid> ParseGuid(const StringView text)
		{
			uint64_t nibbles[32]{};
			size_t count{ 0 };
			for (size_t i{ 0 }; i < text.Len(); ++i)
			{
				const char8_t ch{ text.GetData()[i] };
				if (ch == u8'-')
				{
					continue;
				}
				uint64_t value{};
				if (ch >= u8'0' && ch <= u8'9') { value = static_cast<uint64_t>(ch - u8'0'); }
				else if (ch >= u8'a' && ch <= u8'f') { value = static_cast<uint64_t>(ch - u8'a' + 10); }
				else if (ch >= u8'A' && ch <= u8'F') { value = static_cast<uint64_t>(ch - u8'A' + 10); }
				else { return std::nullopt; }
				if (count >= 32)
				{
					return std::nullopt;
				}
				nibbles[count++] = value;
			}
			if (count != 32)
			{
				return std::nullopt;
			}
			const auto take = [&](const size_t begin, const size_t length)
			{
				uint64_t v{ 0 };
				for (size_t i{ begin }; i < begin + length; ++i)
				{
					v = (v << 4) | nibbles[i];
				}
				return v;
			};
			// 16 進の並びをメモリ順のバイト列へ戻す。D1/D2/D3 は LE 整数として印字されているので、
			// そのまま low の下位から詰める。残り 8 バイトは high のメモリ順(LE)なので byte i → bit 8i。
			Guid guid{};
			guid.low = take(0, 8) | (take(8, 4) << 32) | (take(12, 4) << 48);
			uint64_t high{ 0 };
			for (size_t byteIndex{ 0 }; byteIndex < 8; ++byteIndex)
			{
				high |= take(16 + byteIndex * 2, 2) << (byteIndex * 8);
			}
			guid.high = high;
			return guid;
		}

		/** ParseGuid の逆(エディタ/cooked ファイル名と同じ表記)。ログはこちらで出す(C++ の Guid::ToString とは別物)。 */
		std::u8string ToEditorGuidString(const Guid& guid)
		{
			char buffer[40];
			std::snprintf(buffer, sizeof(buffer), "%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
				static_cast<uint32_t>(guid.low & 0xFFFFFFFFu),
				static_cast<uint32_t>((guid.low >> 32) & 0xFFFFu),
				static_cast<uint32_t>((guid.low >> 48) & 0xFFFFu),
				static_cast<uint32_t>(guid.high & 0xFFu), static_cast<uint32_t>((guid.high >> 8) & 0xFFu),
				static_cast<uint32_t>((guid.high >> 16) & 0xFFu), static_cast<uint32_t>((guid.high >> 24) & 0xFFu),
				static_cast<uint32_t>((guid.high >> 32) & 0xFFu), static_cast<uint32_t>((guid.high >> 40) & 0xFFu),
				static_cast<uint32_t>((guid.high >> 48) & 0xFFu), static_cast<uint32_t>((guid.high >> 56) & 0xFFu));
			return std::u8string{ reinterpret_cast<const char8_t*>(buffer) };
		}

		/** 仮想パス(/Game/Foo/Bar[.znasset] / Foo/Bar)→ <Project>/Assets/Foo/Bar.znasset */
		std::filesystem::path VirtualPathToSourceFile(StringView virtualPath)
		{
			std::u8string relative{ virtualPath.GetData(), virtualPath.Len() };
			for (char8_t& ch : relative)
			{
				if (ch == u8'\\') { ch = u8'/'; }
			}
			if (relative.starts_with(kGameRoot))
			{
				relative.erase(0, kGameRoot.size());
			}
			else if (relative.starts_with(u8"/"))
			{
				relative.erase(0, 1);
			}
			if (!relative.ends_with(kAssetExtension))
			{
				relative += kAssetExtension;
			}
			return ProjectAssetsDirectory() / std::filesystem::path{ relative };
		}
	}

	void RegisterProjectAssets(ResourceManager& resources)
	{
		// source を先、cooked を後(RegisterAssetPath は後着優先)。cooked の無い型は source が残る。
		const std::filesystem::path assets{ ProjectAssetsDirectory() };
		const std::filesystem::path cooked{ ProjectCookedDirectory() };
		const uint32_t sourceCount{ RegisterAssetFilesIn(resources, assets, /*recursive=*/true) };
		const uint32_t cookedCount{ RegisterAssetFilesIn(resources, cooked, /*recursive=*/false) };
		const std::u8string project{ ToFsPath(Paths::ProjectDirectory()).u8string() };
		const std::u8string cookedPath{ cooked.u8string() };
		ZEN_LOG(LogStandaloneLevel, Info,
			u8"プロジェクトのアセットを登録しました: source {Source} 件 / cooked {Cooked} 件 ({Project}。cooked = {CookedDir})",
			sourceCount, cookedCount, project.c_str(), cookedPath.c_str());
	}

	std::optional<Guid> ResolveStartupAsset(const StringView identity, const AssetTypeId expectedType, const char8_t* option)
	{
		// identity → Guid。Guid 文字列ならそのまま、そうでなければ仮想パス → source の header から読む。
		if (std::optional<Guid> guid{ ParseGuid(identity) })
		{
			return guid;
		}
		const std::filesystem::path sourceFile{ VirtualPathToSourceFile(identity) };
		const std::u8string sourcePath{ sourceFile.u8string() };
		const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(sourcePath.c_str()) };
		if (!header)
		{
			ZEN_LOG(LogStandaloneLevel, Error, u8"{Option}: アセットが見つかりません: {Identity} → {Path}",
				option, std::u8string{ identity.GetData(), identity.Len() }.c_str(), sourcePath.c_str());
			return std::nullopt;
		}
		if (header->assetTypeId != expectedType)
		{
			ZEN_LOG(LogStandaloneLevel, Error, u8"{Option}: 型が違います(assetTypeId={TypeId}): {Path}",
				option, header->assetTypeId.value, sourcePath.c_str());
			return std::nullopt;
		}
		return header->assetGuid;
	}

	bool SpawnStartupLevel(World& world, ResourceManager& resources, const StringView levelIdentity)
	{
		const std::optional<Guid> guid{ ResolveStartupAsset(levelIdentity, ResLevel::kTypeId, u8"--level") };
		if (!guid)
		{
			return false;
		}

		const ResourceId id{ *guid };
		// SelfOnly: レベル product の Hard import(メッシュ/マテリアル等)は結線層が実体化後に Guid で引く
		// (PrefabInstantiator は依存を解決しない)。WithHardDependencies だと、レベル内の 1 個の未解決/壊れた
		// 参照(古い cooked の decode 失敗など)でレベル全体が FailedDependency になり何も出ない。
		resources.Load(Span<const ResourceId>{ &id, 1 }, LoadPolicy::SelfOnly)->Wait();
		const TResourcePtr<ResLevel> level{ resources.TryGet<ResLevel>(id, LoadPolicy::SelfOnly) };
		if (!level)
		{
			const std::u8string cookedDir{ ProjectCookedDirectory().u8string() };
			ZEN_LOG(LogStandaloneLevel, Error,
				u8"--level: cooked レベルを読み込めません({Id})。エディタでレベルを開くか `zen cook --runtime <path>` で {Cooked} へ焼いてください",
				ToEditorGuidString(*guid).c_str(), cookedDir.c_str());
			return false;
		}

		// レベル設定(既定の Experience)を起動構成へ(Play 開始時に game world へ写る。GameFramework.md §3)。実体化より**前**に書く:
		// スタンドアロンの GameSession は、実体化でスクリプトが付いた時点で起動構成を読んで始まる(#122)。
		if (WorldGameSettings* const settings{ world.Subsystems().Get<WorldGameSettings>() })
		{
			settings->levelChoice = level->DefaultExperienceChoice();
			settings->levelExperience = level->DefaultExperience();
		}

		const PrefabSpawnResult spawned{ SpawnLevel(world, resources, *level.Get()) };
		if (spawned.entities.empty())
		{
			ZEN_LOG(LogStandaloneLevel, Error, u8"--level: レベルの実体化に失敗しました({Id})", ToEditorGuidString(*guid).c_str());
			return false;
		}
		ZEN_LOG(LogStandaloneLevel, Info, u8"--level: {Count} エンティティを実体化しました({Id})",
			static_cast<uint32_t>(spawned.entities.size()), ToEditorGuidString(*guid).c_str());
		// 分割したレベル(Docs/Design/WorldPartition.md §14): 上の entities は常時常駐の個体だけ。セルは World Partition が
		// source(既定 = メインの描画カメラ)の近くだけ出す。
		if (const Span<const std::byte> partition{ level->PartitionManifest() }; !partition.empty())
		{
			WorldPartitionSubsystem* const subsystem{ world.Subsystems().Get<WorldPartitionSubsystem>() };
			WorldPartitionManifest manifest{};
			if (subsystem == nullptr || !wp::LoadManifest(partition, manifest) || !subsystem->Load(std::move(manifest)))
			{
				ZEN_LOG(LogStandaloneLevel, Error, u8"--level: World Partition の目録を読めません({Id})", ToEditorGuidString(*guid).c_str());
				return false;
			}
		}
		return true;
	}
}
