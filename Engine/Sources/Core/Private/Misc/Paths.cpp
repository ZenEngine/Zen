#include <ZnCore/Misc/Paths.h>

#include <ZnCore/Hal/PlatformProcess.h>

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
		};

		[[nodiscard]] PathsState& GetPathsState()
		{
			static PathsState state;
			return state;
		}

		[[nodiscard]] Path DiscoverEngineDirectory()
		{
			const Path executableDirectory{ PlatformProcess::ExecutableDirectory() };
			for (Path current = executableDirectory; !current.empty(); current = PathOps::Parent(current))
			{
				if (PathOps::Filename(current) == "Binaries")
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
		return PathOps::Combine(EngineDirectory(), "Assets");
	}

	Path SavedDirectory()
	{
		return PathOps::Combine(EngineDirectory(), "Saved");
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
}
