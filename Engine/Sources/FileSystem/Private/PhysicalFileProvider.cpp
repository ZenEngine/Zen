#include <ZnFileSystem/IFileProvider.h>
#include <ZnCore/Misc/Path.h>
#include <ZnFileSystem/PhysicalFileProvider.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnCore/Strings/StringCast.h>
#include <memory>
#include <cstddef>

namespace zen
{
	std::unique_ptr<IFileHandle> IFileProvider::OpenRead(PathView path)
	{
		const TStringCast<char8_t> utf8{ StrCast<char8_t>(path) };
		return OpenRead(utf8.Get());
	}

	std::unique_ptr<IFileHandle> IFileProvider::OpenWrite(PathView path)
	{
		const TStringCast<char8_t> utf8{ StrCast<char8_t>(path) };
		return OpenWrite(utf8.Get());
	}

	bool IFileProvider::FileExists(PathView path) const
	{
		const TStringCast<char8_t> utf8{ StrCast<char8_t>(path) };
		return FileExists(utf8.Get());
	}

	bool IFileProvider::MakeDirectory(PathView path)
	{
		const TStringCast<char8_t> utf8{ StrCast<char8_t>(path) };
		return MakeDirectory(utf8.Get());
	}

	bool IFileProvider::MakeDirectoryTree(PathView path)
	{
		const Path normalized{ PathOps::Normalize(path) };
		size_t cursor{ normalized.size() >= 3 && normalized[1] == ':' ? 3u : 1u };
		for (;;)
		{
			const size_t separator{ normalized.find('/', cursor) };
			const PathView current{
				normalized.data(), separator == Path::npos ? normalized.size() : separator };
			if (!DirectoryExists(current) && !MakeDirectory(current))
			{
				return false;
			}
			if (separator == Path::npos)
			{
				return true;
			}
			cursor = separator + 1;
		}
	}

	bool IFileProvider::DirectoryExists(PathView path) const
	{
		const TStringCast<char8_t> utf8{ StrCast<char8_t>(path) };
		return DirectoryExists(utf8.Get());
	}

	bool IFileProvider::RenameFile(PathView from, PathView to)
	{
		const TStringCast<char8_t> fromUtf8{ StrCast<char8_t>(from) };
		const TStringCast<char8_t> toUtf8{ StrCast<char8_t>(to) };
		return RenameFile(fromUtf8.Get(), toUtf8.Get());
	}

	std::unique_ptr<IFileHandle> PhysicalFileProvider::OpenRead(
		[[maybe_unused]] const char8_t* path)
	{
		return nullptr;
	}

	std::unique_ptr<IFileHandle> PhysicalFileProvider::OpenWrite(
		[[maybe_unused]] const char8_t* path)
	{
		return nullptr;
	}

	bool PhysicalFileProvider::FileExists([[maybe_unused]] const char8_t* path) const
	{
		return false;
	}

	bool PhysicalFileProvider::MakeDirectory([[maybe_unused]] const char8_t* path)
	{
		return false;
	}

	bool PhysicalFileProvider::DirectoryExists([[maybe_unused]] const char8_t* path) const
	{
		return false;
	}

	bool PhysicalFileProvider::RenameFile(
		[[maybe_unused]] const char8_t* from, [[maybe_unused]] const char8_t* to)
	{
		return false;
	}
}
