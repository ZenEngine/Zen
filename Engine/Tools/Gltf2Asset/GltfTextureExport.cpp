#include "GltfTextureExport.h"
#include "ToolNaming.h"

#include <ZnCore/Misc/ThirdPartyWarnings.h>

// 実装展開は TinyGltfImpl.cpp(unity ビルドの二重展開対策)。ここは宣言のみ。
ZEN_THIRD_PARTY_INCLUDES_START
#include <tiny_gltf_v3.h>
#include <stb_image.h>
#include <stb_image_write.h>
ZEN_THIRD_PARTY_INCLUDES_END

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <vector>

namespace zen
{
	namespace
	{
		[[nodiscard]] std::string_view TgToView(const tg3_str& text)
		{
			return text.data != nullptr ? std::string_view{ text.data, text.len } : std::string_view{};
		}

		[[nodiscard]] bool EndsWithNoCase(const std::string& text, const char* suffix)
		{
			const size_t suffixLength{ std::strlen(suffix) };
			if (text.size() < suffixLength)
			{
				return false;
			}
			for (size_t i = 0; i < suffixLength; ++i)
			{
				const char a{ text[text.size() - suffixLength + i] };
				const char lowerA{ (a >= 'A' && a <= 'Z') ? static_cast<char>(a - 'A' + 'a') : a };
				if (lowerA != suffix[i])
				{
					return false;
				}
			}
			return true;
		}

		// URI の %XX パーセントエンコードを復号する(glTF の uri は未復号のまま格納されている)。
		[[nodiscard]] std::string PercentDecode(const std::string_view uri)
		{
			const auto hex = [](const char c) -> int
			{
				if (c >= '0' && c <= '9') { return c - '0'; }
				if (c >= 'a' && c <= 'f') { return c - 'a' + 10; }
				if (c >= 'A' && c <= 'F') { return c - 'A' + 10; }
				return -1;
			};
			std::string result{};
			result.reserve(uri.size());
			for (size_t i = 0; i < uri.size(); ++i)
			{
				if (uri[i] == '%' && i + 2 < uri.size())
				{
					const int high{ hex(uri[i + 1]) };
					const int low{ hex(uri[i + 2]) };
					if (high >= 0 && low >= 0)
					{
						result.push_back(static_cast<char>((high << 4) | low));
						i += 2;
						continue;
					}
				}
				result.push_back(uri[i]);
			}
			return result;
		}

		// data-URI の base64 ペイロードを復号する(失敗は空)。
		[[nodiscard]] std::vector<uint8_t> DecodeDataUri(const std::string_view uri)
		{
			const size_t comma{ uri.find(',') };
			if (comma == std::string_view::npos || uri.find(";base64") == std::string_view::npos)
			{
				return {};
			}
			const std::string_view payload{ uri.substr(comma + 1) };
			const auto value = [](const char c) -> int
			{
				if (c >= 'A' && c <= 'Z') { return c - 'A'; }
				if (c >= 'a' && c <= 'z') { return c - 'a' + 26; }
				if (c >= '0' && c <= '9') { return c - '0' + 52; }
				if (c == '+') { return 62; }
				if (c == '/') { return 63; }
				return -1;
			};
			std::vector<uint8_t> result{};
			result.reserve(payload.size() / 4 * 3);
			uint32_t accumulator{ 0 };
			int bits{ 0 };
			for (const char c : payload)
			{
				const int v{ value(c) };
				if (v < 0)
				{
					continue; // '=' パディング/空白は読み飛ばす
				}
				accumulator = (accumulator << 6) | static_cast<uint32_t>(v);
				bits += 6;
				if (bits >= 8)
				{
					bits -= 8;
					result.push_back(static_cast<uint8_t>((accumulator >> bits) & 0xFF));
				}
			}
			return result;
		}
	}

	GltfTextureExporter::GltfTextureExporter(
		const tg3_model& model, std::string sourceDir, std::string outputDir)
		: _model{ model }
		, _sourceDir{ std::move(sourceDir) }
		, _outputDir{ std::move(outputDir) }
	{
	}

	std::string GltfTextureExporter::ResolvePng(const int32_t imageIndex)
	{
		if (imageIndex < 0 || static_cast<uint32_t>(imageIndex) >= _model.images_count)
		{
			return {};
		}
		if (const auto it{ _cache.find(imageIndex) }; it != _cache.end())
		{
			return it->second;
		}

		const tg3_image& image{ _model.images[imageIndex] };
		const std::string_view uri{ TgToView(image.uri) };
		const bool isDataUri{ !uri.empty() && uri.rfind("data:", 0) == 0 };

		// エンコード済み画像 bytes の取り出し(v3 は画像を一切デコード/ロードしない)。
		std::string directPngPath{};   // 外部 .png はコピーせず直接参照
		std::vector<uint8_t> ownedBytes{};
		const uint8_t* encoded{ nullptr };
		size_t encodedSize{ 0 };

		if (!uri.empty() && !isDataUri)
		{
			std::error_code ec{};
			const std::filesystem::path candidate{
				std::filesystem::absolute(std::filesystem::path{ _sourceDir } / PercentDecode(uri), ec) };
			const std::string candidateUtf8{ candidate.string() };
			if (ec || !std::filesystem::exists(candidate, ec) || ec)
			{
				std::printf("[warn] image %d: external file not found: %s\n", imageIndex, candidateUtf8.c_str());
			}
			else if (EndsWithNoCase(candidateUtf8, ".png"))
			{
				directPngPath = candidateUtf8; // C# TextureImporter が直接読める
			}
			else
			{
				std::ifstream file{ candidate, std::ios::binary };
				ownedBytes.assign(std::istreambuf_iterator<char>{ file }, std::istreambuf_iterator<char>{});
				encoded = ownedBytes.data();
				encodedSize = ownedBytes.size();
			}
		}
		else if (isDataUri)
		{
			ownedBytes = DecodeDataUri(uri);
			encoded = ownedBytes.data();
			encodedSize = ownedBytes.size();
		}
		else if (image.buffer_view >= 0 && static_cast<uint32_t>(image.buffer_view) < _model.buffer_views_count)
		{
			// GLB 埋め込み: bufferView の範囲を切り出す。
			const tg3_buffer_view& bufferView{ _model.buffer_views[image.buffer_view] };
			if (bufferView.buffer >= 0 && static_cast<uint32_t>(bufferView.buffer) < _model.buffers_count)
			{
				const tg3_buffer& buffer{ _model.buffers[bufferView.buffer] };
				if (buffer.data.data != nullptr
					&& bufferView.byte_offset + bufferView.byte_length <= buffer.data.count)
				{
					encoded = buffer.data.data + bufferView.byte_offset;
					encodedSize = static_cast<size_t>(bufferView.byte_length);
				}
			}
		}

		std::string resolved{ std::move(directPngPath) };
		if (resolved.empty() && encoded != nullptr && encodedSize > 0)
		{
			// stem: image 名 → uri のファイル名 → image_<idx>。アセット名になるので Sanitize を通す。
			std::string stemSource{ TgToView(image.name) };
			if (stemSource.empty() && !uri.empty() && !isDataUri)
			{
				stemSource = std::filesystem::path{ PercentDecode(uri) }.stem().string();
			}
			std::string stem{ gltf2asset::SanitizeName(
				stemSource.empty() ? nullptr : stemSource.c_str(),
				static_cast<size_t>(imageIndex), "image") };
			if (!_usedStems.insert(stem).second)
			{
				size_t suffix{ 1 };
				std::string candidate{};
				do { candidate = stem + "_" + std::to_string(suffix++); } while (!_usedStems.insert(candidate).second);
				stem = std::move(candidate);
			}

			int width{ 0 };
			int height{ 0 };
			int components{ 0 };
			stbi_uc* pixels{ stbi_load_from_memory(encoded, static_cast<int>(encodedSize),
				&width, &height, &components, 0) };
			if (pixels == nullptr)
			{
				std::printf("[warn] image %d ('%s'): decode failed (%s), texture dropped\n",
					imageIndex, stem.c_str(), stbi_failure_reason() != nullptr ? stbi_failure_reason() : "?");
			}
			else
			{
				std::error_code ec{};
				const std::filesystem::path texturesDir{
					std::filesystem::absolute(std::filesystem::path{ _outputDir } / "textures", ec) };
				std::filesystem::create_directories(texturesDir, ec);
				const std::filesystem::path outPath{ texturesDir / (stem + ".png") };
				const std::string outPathUtf8{ outPath.string() };
				if (stbi_write_png(outPathUtf8.c_str(), width, height, components,
					pixels, width * components) == 0)
				{
					std::printf("[error] failed to write %s\n", outPathUtf8.c_str());
				}
				else
				{
					std::printf("[wrote] %s (%dx%d c%d)\n", outPathUtf8.c_str(), width, height, components);
					resolved = outPathUtf8;
				}
				stbi_image_free(pixels);
			}
		}
		else if (resolved.empty())
		{
			std::printf("[warn] image %d: no image bytes (uri/bufferView missing), texture dropped\n", imageIndex);
		}

		_cache.emplace(imageIndex, resolved);
		return resolved;
	}
}
