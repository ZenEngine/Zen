#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Hal/PlatformMisc.h>

namespace zen
{
	namespace
	{
		CommandLine* g_sharedCommandLine{ nullptr };
	}

	CommandLine& CommandLine::Get()
	{
		if (g_sharedCommandLine)
		{
			return *g_sharedCommandLine;
		}
		static CommandLine commandLine{};
		return commandLine;
	}

	void CommandLine::SetSharedInstanceForDynamicModule(CommandLine* instance) noexcept
	{
		g_sharedCommandLine = instance;
	}

	String CommandLine::NormalizeOptionName(StringView name)
	{
		String normalized{ name };
		for (char8_t& character : normalized)
		{
			if (character >= u8'A' && character <= u8'Z')
			{
				character = static_cast<char8_t>(character - u8'A' + u8'a');
			}
		}
		return normalized;
	}

	bool CommandLine::Parse(zen::Span<const StringView> arguments)
	{
		Reset();
		bool parsePositionalsOnly{ false };

		for (const StringView argument : arguments)
		{
			if (!parsePositionalsOnly && argument == u8"--")
			{
				parsePositionalsOnly = true;
				continue;
			}

			if (!parsePositionalsOnly && argument.StartsWith(u8"--"))
			{
				const StringView optionAndValue{ argument.Mid(2) };
				const size_t delimiter{ optionAndValue.Find(u8'=') };
				const StringView option{
					delimiter == StringView::npos
						? optionAndValue
						: optionAndValue.Left(delimiter) };

				if (option.IsEmpty())
				{
					_error = u8"Command-line option name cannot be empty.";
					_arguments.Reset();
					return false;
				}

				const StringView value{
					delimiter == StringView::npos
						? StringView{}
						: optionAndValue.Mid(delimiter + 1) };
				_arguments.Emplace(CommandLineArgument{
					.option = NormalizeOptionName(option),
					.value = String{ value },
				});
				continue;
			}

			_arguments.Emplace(CommandLineArgument{
				.value = String{ argument },
			});
		}

		return true;
	}

	bool CommandLine::Parse(int argc, const char* const* argv, bool skipExecutable)
	{
		TArray<StringView> arguments{};
		const int firstArgument{ skipExecutable && argc > 0 ? 1 : 0 };
		for (int index{ firstArgument }; index < argc; ++index)
		{
			arguments.Emplace(AsUtf8(argv[index]));
		}
		return Parse(zen::Span<const StringView>{ arguments.GetData(), arguments.size() });
	}

	bool CommandLine::ParseProcess(const int32_t argc, const char* const* const argv)
	{
		// OS が引数を UTF-8 で列挙できるならそれを使う(Windows)。できない OS は argv を解析する。
		TArray<String> arguments{};
		const bool enumerated{ PlatformMisc::EnumerateCommandLineArguments(
			[](void* const context, const std::u8string_view argument)
			{
				static_cast<TArray<String>*>(context)->Emplace(StringView{ argument.data(), argument.size() });
			},
			&arguments) };
		if (!enumerated)
		{
			if (argv == nullptr)
			{
				Reset();
				_error = u8"Failed to read the process command line.";
				return false;
			}
			return Parse(argc, argv);
		}

		TArray<StringView> argumentViews{};
		for (const String& argument : arguments)
		{
			argumentViews.Emplace(argument);
		}
		return Parse(zen::Span<const StringView>{ argumentViews.GetData(), argumentViews.size() });
	}

	void CommandLine::Reset()
	{
		_arguments.Reset();
		_error.Reset();
	}

	bool CommandLine::HasOption(StringView name) const
	{
		return GetNumOptionValues(name) != 0;
	}

	size_t CommandLine::GetNumOptionValues(StringView name) const
	{
		const String normalizedName{ NormalizeOptionName(name) };
		size_t count{ 0 };
		for (const CommandLineArgument& argument : _arguments)
		{
			if (argument.option == normalizedName)
			{
				++count;
			}
		}
		return count;
	}

	std::optional<StringView> CommandLine::GetOptionValue(StringView name) const
	{
		const size_t count{ GetNumOptionValues(name) };
		return count == 0 ? std::nullopt : GetOptionValue(name, count - 1);
	}

	std::optional<StringView> CommandLine::GetOptionValue(StringView name, size_t index) const
	{
		const String normalizedName{ NormalizeOptionName(name) };
		size_t currentIndex{ 0 };
		for (const CommandLineArgument& argument : _arguments)
		{
			if (argument.option == normalizedName)
			{
				if (currentIndex == index)
				{
					return StringView{ argument.value };
				}
				++currentIndex;
			}
		}
		return std::nullopt;
	}

	size_t CommandLine::GetNumPositionals() const
	{
		size_t count{ 0 };
		for (const CommandLineArgument& argument : _arguments)
		{
			if (!argument.IsOption())
			{
				++count;
			}
		}
		return count;
	}

	std::optional<StringView> CommandLine::GetPositional(size_t index) const
	{
		size_t currentIndex{ 0 };
		for (const CommandLineArgument& argument : _arguments)
		{
			if (!argument.IsOption())
			{
				if (currentIndex == index)
				{
					return StringView{ argument.value };
				}
				++currentIndex;
			}
		}
		return std::nullopt;
	}

	zen::Span<const CommandLineArgument> CommandLine::GetArguments() const noexcept
	{
		return zen::Span<const CommandLineArgument>{ _arguments.GetData(), _arguments.size() };
	}
}
