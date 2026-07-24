#include <ZnCore/Misc/Path.h>
#include <ZnCore/Windows/WindowsProcess.h>
#include <ZnCore/Misc/Paths.h>

#include <ZnCore/Hal/PlatformProcess.h>

#include <cstddef>
#include <mutex>
#include <optional>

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
