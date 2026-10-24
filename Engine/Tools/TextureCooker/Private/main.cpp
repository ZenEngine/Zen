// Zen-TextureCooker.exe: Zen-TextureCookHost.dll(mip 生成 + ブロック圧縮 + product 書き出し)の CLI ラッパ。
// 引数解釈・入力 .znasset の bulk 読み・.hdr/.exr デコードと stdout/stderr へのログ出力だけを担う。
// 符号化本体は DLL 側(Tools/TextureCookHost)。エディタは DLL を直接 P/Invoke する(本 exe は CLI/テスト用)。
//
// 契約(AssetSystemV2): 圧縮の意味づけ(Compression/sRGB/AddressMode/MipGen)は C#(TextureAsset)が決めて
// CLI で渡す。本 exe が payload(ZTFS)を掘るのは W/H が CLI に無いときのフォールバックだけ(旧アセット互換)。
#include <TextureCookHost.h>
#include <ZnCore/Modules/ModuleManager.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/FieldTaggedReader.h>
#include <ZnImage/HdrImageDecode.h> // --cube / --decode-image: .hdr/.exr(equirect)のデコード
#include <ZnImage/Image2D.h>

#define CXXOPTS_NO_EXCEPTIONS
#define CXXOPTS_NO_RTTI
#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#include <cxxopts/cxxopts.hpp>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

// EXE のモジュール宣言(メモリオーバーライド + 静的リンクアンカー。1 バイナリ 1 回。詳細は ModuleManager.h)。
ZEN_IMPLEMENT_APPLICATION(TextureCooker)

namespace
{
	[[nodiscard]] const char8_t* AsU8(const std::string& s)
	{
		return reinterpret_cast<const char8_t*>(s.c_str());
	}

	// DLL からのログ行。info/warn は stdout、error は stdout+stderr(エディタ経由の起動は stderr を失敗理由に使う)。
	void PrintLogLine(void* /*user*/, const int level, const char* line)
	{
		std::printf("%s\n", line);
		if (level >= 2)
		{
			std::fprintf(stderr, "%s\n", line);
		}
	}

	[[nodiscard]] uint32_t ParseSourceFormat(const std::string& name)
	{
		if (name == "g8") { return ZenTextureSourceFormat_G8; }
		if (name == "g16") { return ZenTextureSourceFormat_G16; }
		if (name == "rgba16") { return ZenTextureSourceFormat_Rgba16; }
		if (name == "rgba16f") { return ZenTextureSourceFormat_Rgba16F; }
		if (name == "rgba32f") { return ZenTextureSourceFormat_Rgba32F; }
		return ZenTextureSourceFormat_Rgba8;
	}

	[[nodiscard]] uint32_t ParseCompression(const std::string& name)
	{
		if (name == "normalmap") { return ZenTextureCompression_NormalMap; }
		if (name == "packedmask") { return ZenTextureCompression_PackedMask; }
		if (name == "hdr") { return ZenTextureCompression_Hdr; }
		if (name == "uncompressed") { return ZenTextureCompression_Uncompressed; }
		if (name == "grayscale") { return ZenTextureCompression_Grayscale; }
		return ZenTextureCompression_BaseColor;
	}

	[[nodiscard]] uint32_t ParseMipGen(const std::string& name)
	{
		if (name == "none") { return ZenTextureMipGen_None; }
		if (name == "coverage") { return ZenTextureMipGen_Coverage; }
		return ZenTextureMipGen_Average;
	}

	// zen::Guid{low,high} → 16B(low u64 LE, high u64 LE)。DLL 側 DecodeGuid と対。
	void EncodeGuid(const zen::Guid& guid, uint8_t out[16])
	{
		std::memcpy(out, &guid, 16);
	}

	[[nodiscard]] bool ReadWholeFile(const std::string& path, std::vector<std::byte>& out)
	{
		std::FILE* file{ nullptr };
		if (fopen_s(&file, path.c_str(), "rb") != 0 || file == nullptr)
		{
			return false;
		}
		std::fseek(file, 0, SEEK_END);
		const long size{ std::ftell(file) };
		std::fseek(file, 0, SEEK_SET);
		if (size <= 0)
		{
			std::fclose(file);
			return false;
		}
		out.resize(static_cast<size_t>(size));
		const size_t read{ std::fread(out.data(), 1, out.size(), file) };
		std::fclose(file);
		return read == out.size();
	}
}

int main(int argc, char** argv)
{
	cxxopts::Options options{ "texcook", "Zen texture cooker (source .znasset -> block-compressed cooked .znasset)." };
	options.custom_help("[options]");
	options.add_options()
		("in", "Input texture .znasset (editor source).", cxxopts::value<std::string>(), "path")
		("out", "Output cooked .znasset.", cxxopts::value<std::string>(), "path")
		("width", "Source width in pixels.", cxxopts::value<uint32_t>(), "n")
		("height", "Source height in pixels.", cxxopts::value<uint32_t>(), "n")
		("format", "Low-level override: rgba8(=無圧縮テスト用)。空なら --compression で決める。", cxxopts::value<std::string>()->default_value(""), "fmt")
		("compression", "Semantic compression: basecolor|normalmap|packedmask|hdr|uncompressed|grayscale.",
			cxxopts::value<std::string>()->default_value("basecolor"), "name")
		("srcformat", "Source pixel format: rgba8|g8|g16|rgba16|rgba16f|rgba32f. Default rgba8.",
			cxxopts::value<std::string>()->default_value("rgba8"), "fmt")
		("decode-image", "Decode mode: --in .hdr/.exr file -> --out raw RGBA32F ('ZIMG' 16B header). Import 用。")
		("address", "Sampler address mode: wrap|clamp|mirror.",
			cxxopts::value<std::string>()->default_value("wrap"), "name")
		("srgb", "sRGB sampling: 1|0. Omitted = derive from --compression (basecolor only).",
			cxxopts::value<int32_t>(), "0|1")
		("mips", "Generate mips (legacy flag; superseded by --mipgen).")
		("mipgen", "Mip generation: none|average|coverage(average + alpha coverage preservation).",
			cxxopts::value<std::string>()->default_value("average"), "mode")
		("alpha-coverage", "Alpha coverage threshold for --mipgen coverage (0..1).",
			cxxopts::value<float>()->default_value("0.5"), "t")
		("threads", "Encoder thread count (0 = all logical cores).", cxxopts::value<uint32_t>()->default_value("0"), "n")
		("quality", "BC7 encode quality: 0 (fastest) .. 1 (default quality).", cxxopts::value<float>()->default_value("1"), "q")
		("maxsize", "Downscale before encoding until the longer edge <= n (0 = unlimited).",
			cxxopts::value<uint32_t>()->default_value("0"), "n")
		("cube", "Cube mode: input bulk = original .hdr/.exr file bytes (equirect) -> RGBA16F cube product.")
		("facesize", "Cube face size (0 = auto: pow2 of height/2).", cxxopts::value<uint32_t>()->default_value("0"), "n")
		("h,help", "Show this help.");

	const cxxopts::ParseResult result{ options.parse(argc, argv) };
	if (result.count("help") > 0 || result.count("in") == 0 || result.count("out") == 0)
	{
		std::printf("%s\n", options.help().c_str());
		return result.count("help") > 0 ? 0 : 1;
	}

	// 段階ログは即時フラッシュする(パイプ/リダイレクト下でもどこで止まったか分かるように)。
	std::setvbuf(stdout, nullptr, _IONBF, 0);

	const std::string inPath{ result["in"].as<std::string>() };
	const std::string outPath{ result["out"].as<std::string>() };
	const std::string compression{ result["compression"].as<std::string>() };
	const uint32_t threads{ result["threads"].as<uint32_t>() };

	// ---- decode モード: .hdr/.exr を RGBA32F の生バイトへ展開して返す(エディタの import が使う)。 ----
	// C# 側に EXR デコーダが無いので、native の既存デコーダをそのまま貸す。出力は 16B ヘッダ + float 本体。
	if (result.count("decode-image") > 0)
	{
		std::vector<std::byte> fileBytes{};
		if (!ReadWholeFile(inPath, fileBytes))
		{
			std::fprintf(stderr, "texcook: cannot read image file: %s\n", inPath.c_str());
			return 3;
		}
		zen::Image2D decoded{};
		if (!zen::DecodeHdrOrExrImage(
				zen::Span<const std::byte>{ fileBytes.data(), fileBytes.size() }, decoded)
			|| decoded.GetImageFormat() != zen::RawImageFormat::Rgba32f)
		{
			std::fprintf(stderr, "texcook: cannot decode .hdr/.exr: %s\n", inPath.c_str());
			return 7;
		}
		const uint32_t decodedWidth{ static_cast<uint32_t>(decoded.GetWidth()) };
		const uint32_t decodedHeight{ static_cast<uint32_t>(decoded.GetHeight()) };
		std::FILE* out{ nullptr };
		if (fopen_s(&out, outPath.c_str(), "wb") != 0 || out == nullptr)
		{
			std::fprintf(stderr, "texcook: cannot open output: %s\n", outPath.c_str());
			return 5;
		}
		// ヘッダ: 'ZIMG'(4B) + width(4B) + height(4B) + format(4B。0 = RGBA32F)。以降が密パックの float。
		const uint32_t magic{ 0x474D495Au }; // 'ZIMG'(リトルエンディアン)
		const uint32_t rawFormat{ 0 };
		std::fwrite(&magic, sizeof(magic), 1, out);
		std::fwrite(&decodedWidth, sizeof(decodedWidth), 1, out);
		std::fwrite(&decodedHeight, sizeof(decodedHeight), 1, out);
		std::fwrite(&rawFormat, sizeof(rawFormat), 1, out);
		std::fwrite(decoded.GetData().data(), 1, decoded.GetData().size(), out);
		std::fclose(out);
		std::printf("texcook: decoded %s -> %s (%ux%u RGBA32F)\n",
			inPath.c_str(), outPath.c_str(), decodedWidth, decodedHeight);
		return 0;
	}

	// 入力 .znasset の bulk[0](ソース形式のピクセル、cube モードは元 .hdr/.exr ファイル)と guid を読む。
	const std::optional<zen::AssetFileHeader> header{ zen::ReadAssetFileHeader(AsU8(inPath)) };
	if (!header || header->bulkChunks.empty())
	{
		std::fprintf(stderr, "texcook: cannot read input or no bulk: %s\n", inPath.c_str());
		return 2;
	}
	uint8_t guidBytes[16];
	EncodeGuid(header->assetGuid, guidBytes);

	// ---- cube モード: bulk[0] = 元 .hdr/.exr(equirect)→ デコード → 6 面 RGBA16F+mips の cube product。 ----
	if (result.count("cube") > 0)
	{
		std::vector<std::byte> fileBytes{};
		if (!zen::ReadAssetBulkChunk(AsU8(inPath), header->bulkChunks[0], fileBytes))
		{
			std::fprintf(stderr, "texcook: cannot read source file bulk: %s\n", inPath.c_str());
			return 3;
		}
		zen::Image2D equirect{};
		if (!zen::DecodeHdrOrExrImage(
				zen::Span<const std::byte>{ fileBytes.data(), fileBytes.size() }, equirect)
			|| equirect.GetImageFormat() != zen::RawImageFormat::Rgba32f)
		{
			std::fprintf(stderr, "texcook: cannot decode .hdr/.exr source: %s\n", inPath.c_str());
			return 7;
		}
		return ZenCookTextureCube(
			reinterpret_cast<const float*>(equirect.GetData().data()),
			static_cast<uint32_t>(equirect.GetWidth()), static_cast<uint32_t>(equirect.GetHeight()),
			result["facesize"].as<uint32_t>(), compression == "uncompressed" ? 1u : 0u, threads,
			guidBytes, outPath.c_str(), &PrintLogLine, nullptr);
	}

	// W/H: CLI 指定があれば優先、無ければ payload(ZTFS v2)の SourceData.Width/Height を読む(旧アセット互換)。
	uint32_t width{ result.count("width") > 0 ? result["width"].as<uint32_t>() : 0u };
	uint32_t height{ result.count("height") > 0 ? result["height"].as<uint32_t>() : 0u };
	if (width == 0u || height == 0u)
	{
		std::vector<std::byte> payload{};
		if (zen::ReadAssetPayload(AsU8(inPath), *header, payload))
		{
			if (const std::optional<zen::FieldTaggedValue> root{ zen::ParseFieldTagged(
					zen::Span<const std::byte>{ payload.data(), payload.size() }) })
			{
				if (const zen::FieldTaggedValue* src{ root->Field(u8"SourceData") })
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

	// sRGB は C#(TextureAsset.SRGB)が決めて --srgb で渡す。--srgb 省略時だけ従来の導出(basecolor のみ sRGB)へ落ちる。
	const bool srgb{ result.count("srgb") > 0 ? result["srgb"].as<int32_t>() != 0 : compression == "basecolor" };
	const std::string address{ result["address"].as<std::string>() };

	ZenTexture2DCookDesc desc{};
	desc.size = sizeof(ZenTexture2DCookDesc);
	desc.width = width;
	desc.height = height;
	desc.sourceFormat = ParseSourceFormat(result["srcformat"].as<std::string>());
	desc.compression = ParseCompression(compression);
	desc.mipGen = ParseMipGen(result["mipgen"].as<std::string>());
	desc.addressMode = address == "clamp" ? 1u : address == "mirror" ? 2u : 0u;
	desc.srgb = srgb ? 1u : 0u;
	desc.forceRgba8 = result["format"].as<std::string>() == "rgba8" ? 1u : 0u;
	desc.alphaCoverageThreshold = result["alpha-coverage"].as<float>();
	desc.threadCount = threads;
	desc.compressionQuality = result["quality"].as<float>();
	desc.maxSize = result["maxsize"].as<uint32_t>();
	std::memcpy(desc.assetGuid, guidBytes, sizeof(guidBytes));

	return ZenCookTexture2D(&desc, pixels.data(), pixels.size(), outPath.c_str(), &PrintLogLine, nullptr);
}
