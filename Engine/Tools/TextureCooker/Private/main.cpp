// texcook: エディタの Texture2DAsset(.znasset)を読み、BC7 圧縮して runtime 用 cooked .znasset を書き出す。
// 入力の bulk[0](RGBA8 ピクセル)+ guid + W/H を C++ AssetFile で読む。W/H は payload(C# tagged=ZTBS)の
// SourceData.Width/Height を ParseTaggedBinary で直読みする(以前は「C++ が tagged を読めない」ため CLI で
// 橋渡ししていたが、ZnAsset に汎用リーダーができたので根本解決。--width/--height は任意 override として残す)。
#include <ZnCore/Memory/Memory.h>
#include <ZnTextureCook/CookedTexture.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/TaggedBinaryReader.h>

#define CXXOPTS_NO_EXCEPTIONS
#define CXXOPTS_NO_RTTI
#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#include <cxxopts/cxxopts.hpp>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include <bc7e_ispc.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()

namespace
{
	[[nodiscard]] const char8_t* AsU8(const std::string& s)
	{
		return reinterpret_cast<const char8_t*>(s.c_str());
	}

	// RGBA8 → BC7(4x4 ブロックごと)。端は最近傍クランプ。出力は ceil(w/4)*ceil(h/4)*16B。
	// bc7e(Intel ISPC)版: ブロック行を uint32 RGBA(R が下位バイト)にパックし、行単位で一括圧縮する。
	// 出力ブロックは 16B(=uint64 x2)。perceptual=false(線形 RGBA 誤差。sRGB でも見た目十分・A も等価に扱う)。
	[[nodiscard]] std::vector<std::byte> EncodeBc7(const uint8_t* rgba, uint32_t width, uint32_t height)
	{
		ispc::bc7e_compress_block_init();
		ispc::bc7e_compress_block_params params{};
		ispc::bc7e_compress_block_params_init(&params, /*perceptual*/ false);

		const uint32_t blocksX{ (width + 3u) / 4u };
		const uint32_t blocksY{ (height + 3u) / 4u };
		std::vector<std::byte> blocks(static_cast<size_t>(blocksX) * blocksY * 16u);

		// 1 ブロック = 16 ピクセル(uint32 RGBA)。行(blocksX 個)ぶんをまとめて 1 回の呼び出しで圧縮する。
		std::vector<uint32_t> rowPixels(static_cast<size_t>(blocksX) * 16u);

		for (uint32_t by{ 0 }; by < blocksY; ++by)
		{
			for (uint32_t bx{ 0 }; bx < blocksX; ++bx)
			{
				uint32_t* dst{ &rowPixels[static_cast<size_t>(bx) * 16u] };
				for (uint32_t py{ 0 }; py < 4u; ++py)
				{
					for (uint32_t px{ 0 }; px < 4u; ++px)
					{
						const uint32_t sx{ (bx * 4u + px < width) ? (bx * 4u + px) : (width - 1u) };
						const uint32_t sy{ (by * 4u + py < height) ? (by * 4u + py) : (height - 1u) };
						const uint8_t* p{ rgba + (static_cast<size_t>(sy) * width + sx) * 4u };
						dst[py * 4u + px] = static_cast<uint32_t>(p[0])
							| (static_cast<uint32_t>(p[1]) << 8)
							| (static_cast<uint32_t>(p[2]) << 16)
							| (static_cast<uint32_t>(p[3]) << 24);
					}
				}
			}
			// 出力の行先頭(16B 境界)。bc7e は num_blocks 個へ 2x uint64/block を書く。
			uint64_t* outRow{ reinterpret_cast<uint64_t*>(&blocks[static_cast<size_t>(by) * blocksX * 16u]) };
			ispc::bc7e_compress_blocks(blocksX, outRow, rowPixels.data(), &params);
		}
		return blocks;
	}
}

int main(int argc, char** argv)
{
	cxxopts::Options options{ "texcook", "Zen texture cooker (RGBA8 .znasset -> BC7 cooked .znasset)." };
	options.custom_help("[options]");
	options.add_options()
		("in", "Input texture .znasset (editor source).", cxxopts::value<std::string>(), "path")
		("out", "Output cooked .znasset.", cxxopts::value<std::string>(), "path")
		("width", "Source width in pixels.", cxxopts::value<uint32_t>(), "n")
		("height", "Source height in pixels.", cxxopts::value<uint32_t>(), "n")
		("format", "Target format: bc7 | rgba8.", cxxopts::value<std::string>()->default_value("bc7"), "fmt")
		("mips", "Generate mips (ignored for now).")
		("h,help", "Show this help.");

	const cxxopts::ParseResult result{ options.parse(argc, argv) };
	if (result.count("help") > 0 || result.count("in") == 0 || result.count("out") == 0)
	{
		std::printf("%s\n", options.help().c_str());
		return result.count("help") > 0 ? 0 : 1;
	}

	const std::string inPath{ result["in"].as<std::string>() };
	const std::string outPath{ result["out"].as<std::string>() };
	const std::string format{ result["format"].as<std::string>() };

	// 入力 .znasset の bulk[0](RGBA8 ピクセル)と guid を読む。
	const std::optional<zen::AssetFileHeader> header{ zen::ReadAssetFileHeader(AsU8(inPath)) };
	if (!header || header->bulkChunks.empty())
	{
		std::fprintf(stderr, "texcook: cannot read input or no bulk: %s\n", inPath.c_str());
		return 2;
	}

	// W/H: CLI 指定があれば優先、無ければ payload(tagged=ZTBS)の SourceData.Width/Height を読む。
	uint32_t width{ result.count("width") > 0 ? result["width"].as<uint32_t>() : 0u };
	uint32_t height{ result.count("height") > 0 ? result["height"].as<uint32_t>() : 0u };
	if (width == 0u || height == 0u)
	{
		std::vector<std::byte> payload{};
		if (zen::ReadAssetPayload(AsU8(inPath), *header, payload))
		{
			if (const std::optional<zen::TaggedValue> root{ zen::ParseTaggedBinary(
					zen::Span<const std::byte>{ payload.data(), payload.size() }) })
			{
				if (const zen::TaggedValue* src{ root->Field(u8"SourceData") })
				{
					int64_t v{ 0 };
					if (width == 0u && src->TryGetInt(u8"Width", v)) { width = static_cast<uint32_t>(v); }
					if (height == 0u && src->TryGetInt(u8"Height", v)) { height = static_cast<uint32_t>(v); }
				}
			}
		}
	}
	if (width == 0u || height == 0u)
	{
		std::fprintf(stderr, "texcook: width/height unknown (not in CLI nor payload SourceData): %s\n", inPath.c_str());
		return 6;
	}

	std::vector<std::byte> pixels{};
	if (!zen::ReadAssetBulkChunk(AsU8(inPath), header->bulkChunks[0], pixels))
	{
		std::fprintf(stderr, "texcook: cannot read pixel bulk: %s\n", inPath.c_str());
		return 3;
	}
	const size_t expected{ static_cast<size_t>(width) * height * 4u };
	if (pixels.size() < expected)
	{
		std::fprintf(stderr, "texcook: pixel bulk too small (%zu < %zu)\n", pixels.size(), expected);
		return 4;
	}

	zen::CookedTextureData cooked{};
	cooked.width = width;
	cooked.height = height;
	cooked.mipCount = 1;
	const uint8_t* rgba{ reinterpret_cast<const uint8_t*>(pixels.data()) };
	if (format == "rgba8")
	{
		cooked.format = zen::CookedTextureFormat::Rgba8Unorm;
		cooked.data.assign(pixels.begin(), pixels.begin() + static_cast<std::ptrdiff_t>(expected));
	}
	else
	{
		cooked.format = zen::CookedTextureFormat::Bc7Unorm;
		cooked.data = EncodeBc7(rgba, width, height);
	}

	if (!zen::WriteCookedTexture(AsU8(outPath), header->assetGuid, cooked))
	{
		std::fprintf(stderr, "texcook: write failed: %s\n", outPath.c_str());
		return 5;
	}
	std::printf("texcook: %s -> %s (%ux%u, %s, %zu bytes)\n",
		inPath.c_str(), outPath.c_str(), width, height, format.c_str(), cooked.data.size());
	return 0;
}
