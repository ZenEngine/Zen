#include <charconv>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>

namespace
{
	struct Request
	{
		int id{ 0 };
		std::string command;
		std::string texturePath;
		std::string outputPath;
	};

	[[nodiscard]] bool IsWhitespace(const char c)
	{
		return c == ' ' || c == '\t' || c == '\r' || c == '\n';
	}

	[[nodiscard]] std::optional<size_t> FindValueStart(const std::string& line, const std::string_view field)
	{
		const std::string needle{ "\"" + std::string{ field } + "\"" };
		const size_t keyPos{ line.find(needle) };
		if (keyPos == std::string::npos)
		{
			return std::nullopt;
		}

		size_t pos{ line.find(':', keyPos + needle.size()) };
		if (pos == std::string::npos)
		{
			return std::nullopt;
		}

		++pos;
		while (pos < line.size() && IsWhitespace(line[pos]))
		{
			++pos;
		}
		return pos;
	}

	[[nodiscard]] std::optional<std::string> FindStringField(const std::string& line, const std::string_view field)
	{
		const std::optional<size_t> start{ FindValueStart(line, field) };
		if (!start.has_value() || *start >= line.size() || line[*start] != '"')
		{
			return std::nullopt;
		}

		std::string value;
		bool escaping{ false };
		for (size_t pos{ *start + 1 }; pos < line.size(); ++pos)
		{
			const char c{ line[pos] };
			if (escaping)
			{
				switch (c)
				{
				case '"': value.push_back('"'); break;
				case '\\': value.push_back('\\'); break;
				case '/': value.push_back('/'); break;
				case 'b': value.push_back('\b'); break;
				case 'f': value.push_back('\f'); break;
				case 'n': value.push_back('\n'); break;
				case 'r': value.push_back('\r'); break;
				case 't': value.push_back('\t'); break;
				default: value.push_back(c); break;
				}
				escaping = false;
				continue;
			}

			if (c == '\\')
			{
				escaping = true;
				continue;
			}
			if (c == '"')
			{
				return value;
			}
			value.push_back(c);
		}

		return std::nullopt;
	}

	[[nodiscard]] std::optional<int> FindIntField(const std::string& line, const std::string_view field)
	{
		const std::optional<size_t> start{ FindValueStart(line, field) };
		if (!start.has_value() || *start >= line.size())
		{
			return std::nullopt;
		}

		int value{ 0 };
		const char* begin{ line.data() + *start };
		const char* end{ line.data() + line.size() };
		const std::from_chars_result result{ std::from_chars(begin, end, value) };
		if (result.ec != std::errc{})
		{
			return std::nullopt;
		}
		return value;
	}

	[[nodiscard]] std::string EscapeJsonString(const std::string_view value)
	{
		std::string escaped;
		escaped.reserve(value.size() + 8);
		for (const char c : value)
		{
			switch (c)
			{
			case '"': escaped += "\\\""; break;
			case '\\': escaped += "\\\\"; break;
			case '\b': escaped += "\\b"; break;
			case '\f': escaped += "\\f"; break;
			case '\n': escaped += "\\n"; break;
			case '\r': escaped += "\\r"; break;
			case '\t': escaped += "\\t"; break;
			default:
				if (static_cast<unsigned char>(c) < 0x20)
				{
					escaped += ' ';
				}
				else
				{
					escaped.push_back(c);
				}
				break;
			}
		}
		return escaped;
	}

	[[nodiscard]] bool ParseRequest(const std::string& line, Request& request)
	{
		request = {};
		if (const std::optional<int> id{ FindIntField(line, "id") })
		{
			request.id = *id;
		}
		if (const std::optional<std::string> command{ FindStringField(line, "command") })
		{
			request.command = *command;
		}
		if (const std::optional<std::string> texturePath{ FindStringField(line, "texturePath") })
		{
			request.texturePath = *texturePath;
		}
		else if (const std::optional<std::string> asset{ FindStringField(line, "asset") })
		{
			request.texturePath = *asset;
		}
		else if (const std::optional<std::string> path{ FindStringField(line, "path") })
		{
			request.texturePath = *path;
		}
		if (const std::optional<std::string> outputPath{ FindStringField(line, "outputPath") })
		{
			request.outputPath = *outputPath;
		}
		return !request.command.empty();
	}

	void WriteError(const int id, const std::string_view message)
	{
		std::cout
			<< "{\"id\":" << id
			<< ",\"success\":false,\"errors\":[\"" << EscapeJsonString(message) << "\"]}\n";
		std::cout.flush();
	}

	void WriteCookAccepted(const Request& request)
	{
		std::cout
			<< "{\"id\":" << request.id
			<< ",\"success\":true"
			<< ",\"runtimeResourceType\":\"Runtime.Texture2D\""
			<< ",\"stub\":true"
			<< ",\"texturePath\":\"" << EscapeJsonString(request.texturePath) << "\""
			<< ",\"outputPath\":\"" << EscapeJsonString(request.outputPath) << "\""
			<< ",\"message\":\"texture cook request accepted\""
			<< "}\n";
		std::cout.flush();
	}

	void HandleCook(const Request& request)
	{
		if (request.texturePath.empty())
		{
			WriteError(request.id, "cook requires texturePath.");
			return;
		}

		std::error_code error;
		const bool exists{ std::filesystem::exists(request.texturePath, error) };
		if (error)
		{
			WriteError(request.id, "failed to query texturePath.");
			return;
		}
		if (!exists)
		{
			WriteError(request.id, "texturePath does not exist.");
			return;
		}

		WriteCookAccepted(request);
	}

	int RunWorker()
	{
		std::string line;
		while (std::getline(std::cin, line))
		{
			if (line.empty())
			{
				continue;
			}

			Request request;
			if (!ParseRequest(line, request))
			{
				WriteError(0, "invalid worker request.");
				continue;
			}

			if (request.command == "cook")
			{
				HandleCook(request);
				continue;
			}
			if (request.command == "ping")
			{
				std::cout << "{\"id\":" << request.id << ",\"success\":true,\"message\":\"pong\"}\n";
				std::cout.flush();
				continue;
			}
			if (request.command == "shutdown")
			{
				std::cout << "{\"id\":" << request.id << ",\"success\":true,\"message\":\"shutdown\"}\n";
				std::cout.flush();
				return 0;
			}

			WriteError(request.id, "unknown command.");
		}
		return 0;
	}

	void PrintUsage(const char* programName)
	{
		const char* const name{ programName != nullptr ? programName : "Zen-TextureCooker" };
		std::cout << "Usage:\n";
		std::cout << "  " << name << " --worker\n";
		std::cout << "  " << name << " --cook <texture.znasset> [--output <path>]\n";
	}

	[[nodiscard]] bool IsArg(const char* arg, const std::string_view expected)
	{
		return arg != nullptr && expected == std::string_view{ arg };
	}
}

int main(const int argc, char** argv)
{
	if (argc <= 1 || IsArg(argv[1], "--help") || IsArg(argv[1], "-h"))
	{
		PrintUsage(argc > 0 ? argv[0] : nullptr);
		return argc <= 1 ? 1 : 0;
	}

	if (IsArg(argv[1], "--worker"))
	{
		return RunWorker();
	}

	if (IsArg(argv[1], "--cook"))
	{
		if (argc < 3)
		{
			std::cerr << "[error] --cook requires a texture path.\n";
			return 1;
		}

		Request request;
		request.id = 1;
		request.command = "cook";
		request.texturePath = argv[2];

		for (int index{ 3 }; index + 1 < argc; ++index)
		{
			if (IsArg(argv[index], "--output"))
			{
				request.outputPath = argv[index + 1];
				++index;
			}
		}

		HandleCook(request);
		return 0;
	}

	std::cerr << "[error] Unknown TextureCooker mode.\n";
	PrintUsage(argc > 0 ? argv[0] : nullptr);
	return 1;
}
