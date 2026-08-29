#pragma once
#include <string>
#include <string_view>

namespace zen::gltf2asset
{
	// ノード/アセット名 → ファイル名。出力名は **エディタ採用時の正規化(C# AssetNaming.Sanitize)の
	// 不動点**であること — ツール出力名と採用後のファイル名が一致しないと、再インポートの突き合わせが
	// 崩れて unmatched +「name 2」増殖になる。Fbx2Asset の SanitizeName とバイト同一の規則:
	//   - 空白と '^' は除去(C# Sanitize が除去する)
	//   - OS 禁止文字/制御文字は '_' へ置換(Sanitize は '_' を残すので不動点)
	// 空になったら <fallbackPrefix>_<idx>。
	[[nodiscard]] inline std::string SanitizeName(
		const char* name, const size_t fallbackIndex, const char* fallbackPrefix = "mesh")
	{
		const std::string_view source{ name != nullptr ? name : "" };
		std::string result{};
		result.reserve(source.size());
		for (const char c : source)
		{
			if (c == '^' || c == ' ')
			{
				continue; // 除去(C# Sanitize と同じ)
			}
			const bool replaced{ c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' || c == '"'
				|| c == '<' || c == '>' || c == '|' || static_cast<unsigned char>(c) < 0x20 };
			result.push_back(replaced ? '_' : c);
		}
		if (result.empty())
		{
			result = std::string{ fallbackPrefix } + "_" + std::to_string(fallbackIndex);
		}
		return result;
	}
}
