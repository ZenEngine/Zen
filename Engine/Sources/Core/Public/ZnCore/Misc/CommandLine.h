#pragma once

#include <ZnCore/CoreApi.h>

#include <ZnCore/Containers/Array.h>
#include <ZnCore/Strings/String.h>

#include <optional>
#include <ZnCore/Containers/Span.h>

namespace zen
{
	struct CommandLineArgument final
	{
		String option{};
		String value{};

		[[nodiscard]] bool IsOption() const noexcept { return !option.IsEmpty(); }
	};

	/**
	 * Parsed process command line shared by the engine and dynamically loaded modules.
	 *
	 * Supported option forms:
	 *   --key
	 *   --key=value
	 *
	 * A standalone "--" makes every following token positional. Values are never
	 * inferred from the next token and are never split on commas or semicolons.
	 */
	class ZNCORE_API CommandLine final
	{
	public:
		[[nodiscard]] static CommandLine& Get();
		static void SetSharedInstanceForDynamicModule(CommandLine* instance) noexcept;

		[[nodiscard]] bool Parse(zen::Span<const StringView> arguments);
		[[nodiscard]] bool Parse(int argc, const char* const* argv, bool skipExecutable = true);
		void Reset();

		[[nodiscard]] bool HasOption(StringView name) const;
		[[nodiscard]] size_t GetNumOptionValues(StringView name) const;
		[[nodiscard]] std::optional<StringView> GetOptionValue(StringView name) const;
		[[nodiscard]] std::optional<StringView> GetOptionValue(StringView name, size_t index) const;

		[[nodiscard]] size_t GetNumPositionals() const;
		[[nodiscard]] std::optional<StringView> GetPositional(size_t index) const;

		[[nodiscard]] zen::Span<const CommandLineArgument> GetArguments() const noexcept;
		[[nodiscard]] StringView GetError() const noexcept { return _error; }
		[[nodiscard]] bool HasError() const noexcept { return !_error.IsEmpty(); }

	private:
		[[nodiscard]] static String NormalizeOptionName(StringView name);

		TArray<CommandLineArgument> _arguments{};
		String _error{};
	};
}
