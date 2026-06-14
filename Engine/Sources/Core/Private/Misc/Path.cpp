#include <ZnCore/Misc/Path.h>

#include <cctype>
#include <vector>

namespace zen::PathOps
{
	bool IsAbsolute(PathView path)
	{
		return (!path.empty() && (path.front() == '/' || path.front() == '\\'))
			|| (path.size() >= 3 && std::isalpha(static_cast<unsigned char>(path[0]))
				&& path[1] == ':' && (path[2] == '/' || path[2] == '\\'));
	}

	Path Normalize(PathView path)
	{
		Path source{ path };
		for (char& character : source)
		{
			if (character == '\\')
			{
				character = '/';
			}
		}

		Path prefix;
		size_t cursor{ 0 };
		if (source.size() >= 2 && source[1] == ':')
		{
			prefix.assign(source.data(), 2);
			cursor = 2;
			if (cursor < source.size() && source[cursor] == '/')
			{
				prefix += '/';
				++cursor;
			}
		}
		else if (source.starts_with("//"))
		{
			prefix = "//";
			cursor = 2;
		}
		else if (!source.empty() && source.front() == '/')
		{
			prefix = "/";
			cursor = 1;
		}

		std::vector<PathView> components;
		while (cursor <= source.size())
		{
			const size_t separator{ source.find('/', cursor) };
			const size_t end{ separator == Path::npos ? source.size() : separator };
			const PathView component{ source.data() + cursor, end - cursor };
			if (!component.empty() && component != ".")
			{
				if (component == ".." && !components.empty() && components.back() != "..")
				{
					components.pop_back();
				}
				else if (component != ".." || prefix.empty())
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
			if (!result.empty() && result.back() != '/')
			{
				result += '/';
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
		if (!result.empty() && result.back() != '/' && result.back() != '\\')
		{
			result += '/';
		}
		result.append(right);
		return Normalize(result);
	}

	Path Parent(PathView path)
	{
		const Path normalized{ Normalize(path) };
		const size_t separator{ normalized.find_last_of('/') };
		if (separator == Path::npos)
		{
			return {};
		}
		if (separator == 0 || (separator == 2 && normalized[1] == ':'))
		{
			return normalized.substr(0, separator + 1);
		}
		return normalized.substr(0, separator);
	}

	Path Filename(PathView path)
	{
		const Path normalized{ Normalize(path) };
		const size_t separator{ normalized.find_last_of('/') };
		return separator == Path::npos ? normalized : normalized.substr(separator + 1);
	}
}
