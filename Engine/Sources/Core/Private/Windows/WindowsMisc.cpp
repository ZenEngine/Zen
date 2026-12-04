#include <ZnCore/Windows/WindowsMisc.h>
#include <ZnCore/Strings/StringCast.h>

#include <Windows.h>
#include <shellapi.h>
#include <werapi.h>

#include <algorithm>
#include <cstring>
#include <cwchar>
#include <limits>

namespace zen
{
	bool WindowsMisc::IsDebuggerPresent() noexcept
	{
		return ::IsDebuggerPresent() != FALSE;
	}

	void WindowsMisc::DebugBreak() noexcept
	{
		__debugbreak();
	}

	void WindowsMisc::SuppressErrorDialogs() noexcept
	{
		// DLL/ドライブ不在のハードエラー窓と、未処理例外の「動作を停止しました」窓を出さない(既存ビットは残す)。
		::SetErrorMode(::GetErrorMode() | SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
		// __fastfail 等 SetErrorMode を通らない経路でも WER に UI を出させない。
		::WerSetFlags(WER_FAULT_REPORTING_NO_UI);
	}

	bool WindowsMisc::FindCommandLineOption(const wchar_t* const name, wchar_t* const outValue, const size_t valueCapacity) noexcept
	{
		return FindOptionInCommandLine(::GetCommandLineW(), name, outValue, valueCapacity);
	}

	bool WindowsMisc::FindOptionInCommandLine(const wchar_t* const commandLine, const wchar_t* const name, wchar_t* const outValue,
		const size_t valueCapacity) noexcept
	{
		if (outValue != nullptr && valueCapacity > 0)
		{
			outValue[0] = L'\0';
		}
		if (commandLine == nullptr || name == nullptr || name[0] == L'\0')
		{
			return false;
		}
		const size_t nameLength{ std::wcslen(name) };
		const auto isSpace = [](const wchar_t c) noexcept { return c == L' ' || c == L'\t'; };

		// トークンの先頭(行頭・引用符の外の空白の直後。引用符で囲んだトークンは開き引用符の直後)だけを name と比べる。
		// 引用符は「囲みの切り替え」としてだけ扱う(\" のエスケープは解釈しない。値の末尾の \ もそのまま値に入る)。
		bool inQuotes{ false };
		bool atTokenStart{ true };
		for (const wchar_t* cursor{ commandLine }; *cursor != L'\0'; ++cursor)
		{
			const wchar_t c{ *cursor };
			if (c == L'"')
			{
				inQuotes = !inQuotes;
				continue;
			}
			if (!inQuotes && isSpace(c))
			{
				atTokenStart = true;
				continue;
			}
			if (!atTokenStart)
			{
				continue;
			}
			atTokenStart = false;
			if (std::wcsncmp(cursor, name, nameLength) != 0)
			{
				continue;
			}
			const wchar_t* tail{ cursor + nameLength };
			if (*tail == L'\0' || *tail == L'"' || (!inQuotes && isSpace(*tail)))
			{
				return true; // 値なし(--name)
			}
			if (*tail != L'=')
			{
				continue; // 前方一致しただけの別のオプション(--name-other)
			}
			++tail;
			bool valueInQuotes{ inQuotes };
			size_t length{ 0 };
			for (; *tail != L'\0'; ++tail)
			{
				if (*tail == L'"')
				{
					valueInQuotes = !valueInQuotes;
					continue;
				}
				if (!valueInQuotes && isSpace(*tail))
				{
					break;
				}
				if (outValue != nullptr)
				{
					if (length + 1 >= valueCapacity)
					{
						if (valueCapacity > 0)
						{
							outValue[0] = L'\0';
						}
						return false; // 収まらない
					}
					outValue[length] = *tail;
				}
				++length;
			}
			if (outValue != nullptr)
			{
				if (valueCapacity == 0)
				{
					return false;
				}
				outValue[length] = L'\0';
			}
			return true;
		}
		return false;
	}

	bool WindowsMisc::EnumerateCommandLineArguments(const CommandLineArgumentVisitor visitor, void* const context)
	{
		int32_t argumentCount{ 0 };
		wchar_t** const wideArguments{ ::CommandLineToArgvW(::GetCommandLineW(), &argumentCount) };
		if (!wideArguments)
		{
			return false;
		}
		bool valid{ true };
		for (int32_t index{ 1 }; index < argumentCount; ++index)
		{
			const TStringCast<char8_t> argument{ StrCast<char8_t>(wideArguments[index]) };
			if (!argument.IsValid())
			{
				valid = false;
				break;
			}
			const StringView view{ argument.View() };
			visitor(context, std::u8string_view{ view.data(), view.size() });
		}
		::LocalFree(wideArguments);
		return valid;
	}

	uint64_t WindowsMisc::CurrentThreadId() noexcept
	{
		return ::GetCurrentThreadId();
	}

	bool WindowsMisc::SetCurrentThreadAffinity(const uint32_t workerIndex, const uint32_t workerCount) noexcept
	{
		DWORD_PTR processMask{ 0 };
		DWORD_PTR systemMask{ 0 };
		if (::GetProcessAffinityMask(::GetCurrentProcess(), &processMask, &systemMask) == FALSE || processMask == 0)
		{
			return false;
		}

		uint32_t availableCpuCount{ 0 };
		for (uint32_t bit{ 0 }; bit < static_cast<uint32_t>(sizeof(DWORD_PTR) * 8); ++bit)
		{
			if ((processMask & (DWORD_PTR{ 1 } << bit)) != 0)
			{
				++availableCpuCount;
			}
		}
		if (availableCpuCount == 0)
		{
			return false;
		}

		const uint32_t normalizedWorkerCount{ workerCount != 0 ? workerCount : 1 };
		const uint32_t targetOrdinal{ workerIndex % (std::min)(normalizedWorkerCount, availableCpuCount) };
		uint32_t ordinal{ 0 };
		for (uint32_t bit{ 0 }; bit < static_cast<uint32_t>(sizeof(DWORD_PTR) * 8); ++bit)
		{
			const DWORD_PTR mask{ DWORD_PTR{ 1 } << bit };
			if ((processMask & mask) == 0)
			{
				continue;
			}
			if (ordinal == targetOrdinal)
			{
				return ::SetThreadAffinityMask(::GetCurrentThread(), mask) != 0;
			}
			++ordinal;
		}
		return false;
	}

	void WindowsMisc::WriteToStdErr(const std::u8string_view utf8Text) noexcept
	{
		const HANDLE handle{ ::GetStdHandle(STD_ERROR_HANDLE) };
		if (handle == nullptr || handle == INVALID_HANDLE_VALUE || utf8Text.empty())
		{
			return;
		}

		DWORD consoleMode{ 0 };
		if (::GetConsoleMode(handle, &consoleMode) == FALSE)
		{
			// リダイレクト先(ファイル/パイプ): UTF-8 のまま。
			size_t offset{ 0 };
			while (offset < utf8Text.size())
			{
				const DWORD length{ static_cast<DWORD>(
					(std::min)(utf8Text.size() - offset, static_cast<size_t>((std::numeric_limits<DWORD>::max)()))) };
				DWORD written{ 0 };
				if (::WriteFile(handle, utf8Text.data() + offset, length, &written, nullptr) == FALSE || written == 0)
				{
					return;
				}
				offset += written;
			}
			return;
		}

		// 本物のコンソール: UTF-16 で書く。UTF-8 は 1 バイト ≤ 1 UTF-16 単位なので、ChunkBytes バイトずつ
		// 固定長バッファへ変換できる。文字の途中(継続バイト 10xxxxxx)で切らないよう区切りを手前へ戻す。
		constexpr size_t ChunkBytes{ 1024 };
		wchar_t wide[ChunkBytes];
		const char* const bytes{ reinterpret_cast<const char*>(utf8Text.data()) };
		size_t offset{ 0 };
		while (offset < utf8Text.size())
		{
			size_t chunk{ (std::min)(utf8Text.size() - offset, ChunkBytes) };
			if (offset + chunk < utf8Text.size())
			{
				size_t boundary{ chunk };
				while (boundary > 0 && (static_cast<unsigned char>(bytes[offset + boundary]) & 0xC0u) == 0x80u)
				{
					--boundary;
				}
				if (boundary > 0)
				{
					chunk = boundary; // 不正な列(継続バイトだけが続く)なら区切り直さずそのまま進める
				}
			}
			const int32_t wideLength{ ::MultiByteToWideChar(CP_UTF8, 0, bytes + offset, static_cast<int32_t>(chunk),
				wide, static_cast<int32_t>(ChunkBytes)) };
			if (wideLength > 0)
			{
				DWORD written{ 0 };
				::WriteConsoleW(handle, wide, static_cast<DWORD>(wideLength), &written, nullptr);
			}
			offset += chunk;
		}
	}

	void WindowsMisc::LogToDebugger(std::u8string_view utf8Message) noexcept
	{
		// OutputDebugStringAは内部でACP→UTF-16変換するため日本語が化けうる。
		// UTF-8を明示的にUTF-16へ変換し、OutputDebugStringWへ直接渡す。
		const TStringCast<wchar_t> wide{ StrCast<wchar_t>(utf8Message) };
		::OutputDebugStringW(wide.Get());
	}

	void WindowsMisc::LowLevelOutputDebugString(std::u8string_view message) noexcept
	{
		WriteToStdErr(message);

		const char* const text{ reinterpret_cast<const char*>(message.data()) };

		char debugText[2048]{};
		const size_t debugLength{ (std::min)(message.size(), sizeof(debugText) - 1) };
		std::memcpy(debugText, text, debugLength);
		debugText[debugLength] = '\0';
		::OutputDebugStringA(debugText);
	}
}
