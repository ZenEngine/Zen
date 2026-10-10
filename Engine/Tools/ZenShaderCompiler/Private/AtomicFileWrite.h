#pragma once

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <system_error>

namespace zen::shader_compiler
{
	/**
	* 出力ファイルを「一時ファイルへ書き切ってから置き換える」で書く。途中で失敗・中断しても、出力先には
	* 前の完全なファイルが残るか、新しい完全なファイルが入るかのどちらか(書きかけの切れたファイルを残さない)。
	* ZenShaderBuild は「ジョブ鍵が一致 + 出力が存在」で再ビルドを省くので、書きかけが残ると壊れた出力が次のビルドでも
	* 使われ続ける(同じ入力で一度失敗した場合)。
	*/
	[[nodiscard]] inline bool WriteFileAtomically(const std::string& path, const void* data, const size_t size)
	{
		const std::filesystem::path target{ path };
		std::filesystem::path temporary{ target };
		temporary += ".tmp";
		{
			std::ofstream ofs(temporary, std::ios::out | std::ios::binary | std::ios::trunc);
			if (!ofs)
			{
				// presubmit-allow(cpp-no-stderr-direct): Core をリンクしないビルドツール(PlatformMisc が無い。既存の診断と同じく std::cerr)
				std::cerr << "[error] Failed to open output file: " << temporary.string() << "\n";
				return false;
			}
			ofs.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
			ofs.close();
			if (ofs.fail())
			{
				// presubmit-allow(cpp-no-stderr-direct): Core をリンクしないビルドツール(PlatformMisc が無い。既存の診断と同じく std::cerr)
				std::cerr << "[error] Failed to write output file: " << temporary.string() << "\n";
				std::error_code ignored{};
				std::filesystem::remove(temporary, ignored);
				return false;
			}
		}
		std::error_code ec{};
		std::filesystem::rename(temporary, target, ec); // 既存を置き換える
		if (ec)
		{
			// presubmit-allow(cpp-no-stderr-direct): Core をリンクしないビルドツール(PlatformMisc が無い。既存の診断と同じく std::cerr)
			std::cerr << "[error] Failed to replace output file: " << path << " (" << ec.message() << ")\n";
			std::error_code ignored{};
			std::filesystem::remove(temporary, ignored);
			return false;
		}
		return true;
	}

	[[nodiscard]] inline bool WriteFileAtomically(const std::string& path, const std::string& text)
	{
		return WriteFileAtomically(path, text.data(), text.size());
	}
}
