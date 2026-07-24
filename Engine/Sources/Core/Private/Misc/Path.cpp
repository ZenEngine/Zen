#include <ZnCore/Misc/Path.h>

#include <cctype>
#include <cstddef>
#include <vector>

namespace zen::PathOps
{
	bool IsAbsolute(PathView path)
	{
		return (!path.empty() && (path.front() == u8'/' || path.front() == u8'\\'))
			|| (path.size() >= 3 && std::isalpha(static_cast<unsigned char>(path[0]))
				&& path[1] == u8':' && (path[2] == u8'/' || path[2] == u8'\\'));
	}

	Path Normalize(PathView path)
	{
		Path source{ path };
		for (char8_t& character : source)
		{
			if (character == u8'\\')
			{
				character = u8'/';
			}
		}

		Path prefix;
		size_t cursor{ 0 };
		if (source.size() >= 2 && source[1] == u8':')
		{
			prefix.assign(source.data(), 2);
			cursor = 2;
			if (cursor < source.size() && source[cursor] == u8'/')
			{
				prefix += u8'/';
				++cursor;
			}
		}
		else if (source.starts_with(u8"//"))
		{
			prefix = u8"//";
			cursor = 2;
		}
		else if (!source.empty() && source.front() == u8'/')
		{
			prefix = u8"/";
			cursor = 1;
		}

		std::vector<PathView> components;
		while (cursor <= source.size())
		{
			const size_t separator{ source.find(u8'/', cursor) };
			const size_t end{ separator == Path::npos ? source.size() : separator };
			const PathView component{ source.data() + cursor, end - cursor };
			if (!component.empty() && component != u8".")
			{
				if (component == u8".." && !components.empty() && components.back() != u8"..")
				{
					components.pop_back();
				}
				else if (component != u8".." || prefix.empty())
				{
					components.push_back(component);
				}
			}
			if (separator == Path::npos)
			{
				break;
			}
			cursor = separator + 1;
		}

		Path result{ prefix };
		for (PathView component : components)
		{
			if (!result.empty() && result.back() != u8'/')
			{
				result += u8'/';
			}
			result.append(component);
		}
		return result;
	}

	Path Combine(PathView left, PathView right)
	{
		if (right.empty())
		{
			return Normalize(left);
		}
		if (IsAbsolute(right))
		{
			return Normalize(right);
		}

		Path result{ left };
		if (!result.empty() && result.back() != u8'/' && result.back() != u8'\\')
		{
			result += u8'/';
		}
		result.append(right);
		return Normalize(result);
	}

	Path Parent(PathView path)
	{
		const Path normalized{ Normalize(path) };
		const size_t separator{ normalized.find_last_of(u8'/') };
		if (separator == Path::npos)
		{
			return {};
		}
		if (separator == 0 || (separator == 2 && normalized[1] == u8':'))
		{
			return normalized.substr(0, separator + 1);
		}
		return normalized.substr(0, separator);
	}

	Path Filename(PathView path)
	{
		const Path normalized{ Normalize(path) };
		const size_t separator{ normalized.find_last_of(u8'/') };
		return separator == Path::npos ? normalized : normalized.substr(separator + 1);
	}
}
