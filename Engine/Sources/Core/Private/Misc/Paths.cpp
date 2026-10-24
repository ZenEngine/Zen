#include <ZnCore/Windows/WindowsProcess.h>
#include <ZnCore/Misc/Paths.h>

#include <ZnCore/Hal/PlatformProcess.h>
#include <ZnCore/Strings/StringCast.h>

#include <cstdlib>
#include <mutex>
#include <optional>
#include <vector>
#if defined(_WIN32)
#include <ZnCore/Windows/WindowsWrapper.h> // GetEnvironmentVariableW(%LOCALAPPDATA%)
#endif

namespace zen::Paths
{
	namespace
	{
		struct PathsState final
		{
			std::mutex mutex;
			std::optional<Path> engineDirectoryOverride;
			std::optional<Path> projectDirectoryOverride;
		};

		[[nodiscard]] PathsState& GetPathsState()
		{
			static PathsState state;
			return state;
		}

		// ディレクトリ名のASCIIケース無視比較。実行ファイルパスのケーシング(例: "Binaries" と
		// "binaries")はOSやビルド出力で揺れるため、大小無視で照合する。
		[[nodiscard]] bool EqualsIgnoreCaseAscii(PathView lhs, PathView rhs) noexcept
		{
			if (lhs.size() != rhs.size())
			{
				return false;
			}
			constexpr auto toLower = [](unsigned char c) noexcept -> unsigned char
			{
				return (c >= 'A' && c <= 'Z') ? static_cast<unsigned char>(c - 'A' + 'a') : c;
			};
			for (size_t i = 0; i < lhs.size(); ++i)
			{
				if (toLower(static_cast<unsigned char>(lhs[i])) != toLower(static_cast<unsigned char>(rhs[i])))
				{
					return false;
				}
			}
			return true;
		}

		[[nodiscard]] Path DiscoverEngineDirectory()
		{
			const Path executableDirectory{ PlatformProcess::ExecutableDirectory() };
			for (Path current = executableDirectory; !current.empty(); current = PathOps::Parent(current))
			{
				if (EqualsIgnoreCaseAscii(PathOps::Filename(current), u8"Binaries"))
				{
					return ConvertToAbsolutePath(PathOps::Parent(current));
				}
				const Path parent{ PathOps::Parent(current) };
				if (current == parent)
				{
					break;
				}
			}
			return ConvertToAbsolutePath(executableDirectory);
		}
	}

	Path ConvertToAbsolutePath(PathView path)
	{
		const Path normalized{ PathOps::Normalize(path) };
		if (PathOps::IsAbsolute(normalized))
		{
			return normalized;
		}
		return PathOps::Combine(PlatformProcess::ExecutableDirectory(), normalized);
	}

	Path ExecutableDirectory()
	{
		return PathOps::Normalize(PlatformProcess::ExecutableDirectory());
	}

	Path EngineDirectory()
	{
		PathsState& state{ GetPathsState() };
		std::lock_guard lock{ state.mutex };
		if (state.engineDirectoryOverride)
		{
			return *state.engineDirectoryOverride;
		}
		return DiscoverEngineDirectory();
	}

	Path AssetDirectory()
	{
		return PathOps::Combine(EngineDirectory(), u8"Assets");
	}

	Path SavedDirectory()
	{
		return PathOps::Combine(EngineDirectory(), u8"Saved");
	}

	Path ProjectDirectory()
	{
		{
			PathsState& state{ GetPathsState() };
			std::lock_guard lock{ state.mutex };
			if (state.projectDirectoryOverride)
			{
				return *state.projectDirectoryOverride;
			}
		}
		// 既定はリポジトリ/プロジェクトルート = Engine の親(exe→Binaries の親が Engine、そのさらに親)。
		// EngineDirectory() は同じ mutex をロックするため、必ずロック解放後に呼ぶこと
		// (std::mutex は非再帰=保持したまま呼ぶと自己デッドロックする)。
		return PathOps::Parent(EngineDirectory());
	}

	Path ProjectSavedDirectory()
	{
		return PathOps::Combine(ProjectDirectory(), u8"Saved");
	}

	Path UserDataDirectory()
	{
		const Path projectName{ PathOps::Filename(ProjectDirectory()) };
#if defined(_WIN32)
		std::vector<wchar_t> buffer(512);
		const DWORD length{ ::GetEnvironmentVariableW(L"LOCALAPPDATA", buffer.data(), static_cast<DWORD>(buffer.size())) };
		if (length > 0 && length < buffer.size())
		{
			const TStringCast<char8_t> utf8{ StrCast<char8_t>(std::wstring_view{ buffer.data(), length }) };
			if (utf8.IsValid())
			{
				return PathOps::Combine(PathOps::Combine(PathOps::Normalize(utf8.View()), u8"Zen"), projectName);
			}
		}
#else
		const char* const dataHome{ std::getenv("XDG_DATA_HOME") };
		const char* const home{ std::getenv("HOME") };
		if (dataHome != nullptr && dataHome[0] != '\0')
		{
			return PathOps::Combine(PathOps::Combine(Path{ reinterpret_cast<const char8_t*>(dataHome) }, u8"Zen"), projectName);
		}
		if (home != nullptr && home[0] != '\0')
		{
			return PathOps::Combine(PathOps::Combine(Path{ reinterpret_cast<const char8_t*>(home) }, u8".local/share/Zen"), projectName);
		}
#endif
		return PathOps::Combine(ProjectSavedDirectory(), u8"User");
	}

	void SetEngineDirectory(PathView directory)
	{
		PathsState& state{ GetPathsState() };
		std::lock_guard lock{ state.mutex };
		state.engineDirectoryOverride = ConvertToAbsolutePath(directory);
	}

	void ResetEngineDirectory()
	{
		PathsState& state{ GetPathsState() };
		std::lock_guard lock{ state.mutex };
		state.engineDirectoryOverride.reset();
	}

	void SetProjectDirectory(PathView directory)
	{
		PathsState& state{ GetPathsState() };
		std::lock_guard lock{ state.mutex };
		state.projectDirectoryOverride = ConvertToAbsolutePath(directory);
	}

	void ResetProjectDirectory()
	{
		PathsState& state{ GetPathsState() };
		std::lock_guard lock{ state.mutex };
		state.projectDirectoryOverride.reset();
	}
}
