#include "DxilNonUniformCheck.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objidl.h> // IUnknown / IStream(WIN32_LEAN_AND_MEAN では windows.h が含めない。dxcapi.h が使う)
#include <dxcapi.h>
#include <wrl/client.h>

#include <cctype>
#include <cstdint>
#include <map>
#include <set>
#include <sstream>
#include <utility>

namespace zen::shader_compiler
{
	namespace
	{
		/** s の pos から SSA 名(%name)か整数定数を読む。読めなければ空。 */
		[[nodiscard]] std::string_view ReadValue(std::string_view s, size_t pos)
		{
			const size_t begin{ pos };
			if (pos < s.size() && s[pos] == '%')
			{
				++pos;
			}
			while (pos < s.size() && (std::isalnum(static_cast<unsigned char>(s[pos])) != 0 || s[pos] == '_' || s[pos] == '.'))
			{
				++pos;
			}
			return s.substr(begin, pos - begin);
		}

		/** 行 "%x = phi i32 [ %a, %bb ], [ %a, %bb2 ]" の入力値がすべて同じなら (x, a)。 */
		[[nodiscard]] bool ParseTrivialPhi(std::string_view line, std::string& result, std::string& source)
		{
			const size_t eq{ line.find(" = phi i32 ") };
			if (eq == std::string_view::npos)
			{
				return false;
			}
			const size_t nameBegin{ line.find('%') };
			if (nameBegin == std::string_view::npos || nameBegin > eq)
			{
				return false;
			}
			result = std::string{ line.substr(nameBegin, eq - nameBegin) };
			std::set<std::string> incoming{};
			size_t pos{ eq };
			while ((pos = line.find("[ ", pos)) != std::string_view::npos)
			{
				pos += 2;
				const std::string_view value{ ReadValue(line, pos) };
				if (value.empty())
				{
					return false;
				}
				incoming.insert(std::string{ value });
			}
			if (incoming.size() != 1)
			{
				return false;
			}
			source = *incoming.begin();
			return true;
		}

		/** 行 "define void @name(...)" の関数名。関数の定義行でなければ空。 */
		[[nodiscard]] std::string_view FunctionName(std::string_view line)
		{
			if (!line.starts_with("define "))
			{
				return {};
			}
			const size_t at{ line.find('@') };
			const size_t paren{ line.find('(', at) };
			if (at == std::string_view::npos || paren == std::string_view::npos)
			{
				return {};
			}
			return line.substr(at + 1, paren - at - 1);
		}

		/** 1 関数ぶんの判定(SSA 名は関数ごとの名前空間)。 */
		struct FunctionScan final
		{
			std::string name{};
			std::map<std::string, std::string> alias{};                 // 自明な phi → 元の値
			std::vector<std::pair<std::string, bool>> handles{};        // (index, nonUniform)

			void Collect(std::vector<std::string>& mixed) const
			{
				std::map<std::string, uint32_t> flagsByIndex{}; // bit0 = 無印あり / bit1 = 印付きあり
				for (const auto& [index, nonUniform] : handles)
				{
					std::string root{ index };
					for (uint32_t guard{ 0 }; guard < 64; ++guard) // phi の連鎖(循環は無い想定だが打ち切る)
					{
						const auto it{ alias.find(root) };
						if (it == alias.end())
						{
							break;
						}
						root = it->second;
					}
					flagsByIndex[root] |= nonUniform ? 2u : 1u;
				}
				for (const auto& [index, flags] : flagsByIndex)
				{
					if (flags == 3u)
					{
						mixed.push_back(name + ":" + index);
					}
				}
			}
		};

		/** LoadLibrary の参照を確実に返す(COM オブジェクトはこれより先に破棄する = 宣言を先に置く)。 */
		struct ModuleGuard final
		{
			HMODULE module{ nullptr };
			ModuleGuard() = default;
			ModuleGuard(const ModuleGuard&) = delete;
			ModuleGuard& operator=(const ModuleGuard&) = delete;
			~ModuleGuard()
			{
				if (module != nullptr)
				{
					FreeLibrary(module);
				}
			}
		};
	}

	std::vector<std::string> FindMixedNonUniformHandles(const std::string_view disassembly)
	{
		static constexpr std::string_view kCreate{ "@dx.op.createHandleFromHeap(i32 218, i32 " };
		std::vector<std::string> mixed{};
		FunctionScan scan{};
		size_t lineBegin{ 0 };
		while (lineBegin < disassembly.size())
		{
			size_t lineEnd{ disassembly.find('\n', lineBegin) };
			if (lineEnd == std::string_view::npos)
			{
				lineEnd = disassembly.size();
			}
			const std::string_view line{ disassembly.substr(lineBegin, lineEnd - lineBegin) };
			lineBegin = lineEnd + 1;

			if (const std::string_view function{ FunctionName(line) }; !function.empty())
			{
				scan.Collect(mixed);
				scan = FunctionScan{};
				scan.name = std::string{ function };
				continue;
			}
			std::string phiResult{};
			std::string phiSource{};
			if (ParseTrivialPhi(line, phiResult, phiSource))
			{
				scan.alias[phiResult] = phiSource;
				continue;
			}
			const size_t create{ line.find(kCreate) };
			if (create == std::string_view::npos)
			{
				continue;
			}
			// createHandleFromHeap(i32 218, i32 <index>, i1 <samplerHeap>, i1 <nonUniform>)
			const size_t indexPos{ create + kCreate.size() };
			const std::string_view index{ ReadValue(line, indexPos) };
			const size_t close{ line.find(')', indexPos) };
			if (index.empty() || index.front() != '%' || close == std::string_view::npos)
			{
				continue; // 定数 index は一様(混在の対象外)
			}
			const std::string_view args{ line.substr(indexPos, close - indexPos) };
			const size_t lastI1{ args.rfind("i1 ") };
			if (lastI1 == std::string_view::npos)
			{
				continue;
			}
			scan.handles.emplace_back(std::string{ index }, args.substr(lastI1 + 3).starts_with("true"));
		}
		scan.Collect(mixed);
		return mixed;
	}

	NonUniformCheckResult CheckDxilNonUniformConsistency(const void* const dxil, const size_t size, std::string& error)
	{
		// dxcompiler.dll はこの exe と同じフォルダ(Slang が DXIL 生成に使うものと同じ。既に読み込まれていれば同じモジュール)。
		wchar_t exePath[MAX_PATH]{};
		const DWORD length{ GetModuleFileNameW(nullptr, exePath, MAX_PATH) };
		if (length == 0 || length >= MAX_PATH)
		{
			error = "nonuniform check: GetModuleFileNameW failed";
			return NonUniformCheckResult::CheckFailed;
		}
		std::wstring dllPath{ exePath, length };
		dllPath.resize(dllPath.find_last_of(L"\\/") + 1);
		dllPath += L"dxcompiler.dll";
		ModuleGuard module{};
		module.module = LoadLibraryExW(dllPath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
		if (module.module == nullptr)
		{
			error = "nonuniform check: dxcompiler.dll not found next to Zen-ShaderCompiler.exe";
			return NonUniformCheckResult::CheckFailed;
		}
		const auto createInstance{ reinterpret_cast<DxcCreateInstanceProc>(
			reinterpret_cast<void*>(GetProcAddress(module.module, "DxcCreateInstance"))) };
		if (createInstance == nullptr)
		{
			error = "nonuniform check: DxcCreateInstance not exported by dxcompiler.dll";
			return NonUniformCheckResult::CheckFailed;
		}

		std::string disassembly{};
		{
			// COM オブジェクトはこのブロックで破棄する(ModuleGuard の FreeLibrary より先)。
			Microsoft::WRL::ComPtr<IDxcCompiler3> compiler{};
			if (FAILED(createInstance(CLSID_DxcCompiler, IID_PPV_ARGS(compiler.GetAddressOf()))))
			{
				error = "nonuniform check: failed to create IDxcCompiler3";
				return NonUniformCheckResult::CheckFailed;
			}
			const DxcBuffer buffer{ dxil, size, DXC_CP_ACP };
			Microsoft::WRL::ComPtr<IDxcResult> result{};
			Microsoft::WRL::ComPtr<IDxcBlobUtf8> text{};
			if (FAILED(compiler->Disassemble(&buffer, IID_PPV_ARGS(result.GetAddressOf())))
				|| FAILED(result->GetOutput(DXC_OUT_DISASSEMBLY, IID_PPV_ARGS(text.GetAddressOf()), nullptr))
				|| text == nullptr)
			{
				error = "nonuniform check: failed to disassemble DXIL";
				return NonUniformCheckResult::CheckFailed;
			}
			disassembly.assign(text->GetStringPointer(), text->GetStringLength());
		}

		const std::vector<std::string> mixed{ FindMixedNonUniformHandles(disassembly) };
		if (mixed.empty())
		{
			return NonUniformCheckResult::Consistent;
		}
		std::ostringstream message{};
		message << "nonuniform mixed: a descriptor index has handles both with and without the nonuniform mark in one function."
			" Usually DXC -O1 dropped the mark from a handle re-created after a branch (it happens even when every use is marked):"
			" do not lower this entry below O2 (see kDefaultShaderOptimization). If the index is really wave-uniform, mark it"
			" consistently (all or none). DXIL values:";
		for (const std::string& index : mixed)
		{
			message << ' ' << index;
		}
		error = message.str();
		return NonUniformCheckResult::Mixed;
	}
}
