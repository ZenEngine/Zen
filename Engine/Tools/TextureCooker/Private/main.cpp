// texcook: エディタの Texture2DAsset(.znasset)を読み、BC7 圧縮して runtime 用 cooked .znasset を書き出す。
// 入力の bulk[0](RGBA8 ピクセル)+ guid + W/H を C++ AssetFile で読む。W/H は payload(C# tagged=ZTBS)の
// SourceData.Width/Height を ParseFieldTagged で直読みする(以前は「C++ が tagged を読めない」ため CLI で
// 橋渡ししていたが、ZnAsset に汎用リーダーができたので根本解決。--width/--height は任意 override として残す)。
#include <ZnCore/Memory/Memory.h>
#include <ZnTextureCook/TextureProduct.h>
#include <ZnTextureCook/EquirectToCube.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/FieldTaggedReader.h>
#include <ZnImage/HdrImageDecode.h> // --cube: .hdr/.exr(equirect)のデコード
#include <ZnImage/Image2D.h>
#include <utility>

#define CXXOPTS_NO_EXCEPTIONS
#define CXXOPTS_NO_RTTI
#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#include <cxxopts/cxxopts.hpp>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include <ZnTextureCook/MipChain.h>
#include <bc7e_ispc.h>
#include <ispc_texcomp.h> // BC1/BC3/BC5(Intel ISPC Texture Compressor)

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

	// ispc_texcomp は「幅/高さがブロック(4)の倍数」を要求する。端をクランプ複製して 4 の倍数へ pad する。
	[[nodiscard]] std::vector<uint8_t> PadRgba(const uint8_t* rgba, uint32_t w, uint32_t h, uint32_t padW, uint32_t padH)
	{
		std::vector<uint8_t> out(static_cast<size_t>(padW) * padH * 4u);
		for (uint32_t y{ 0 }; y < padH; ++y)
		{
			const uint32_t sy{ (y < h) ? y : (h - 1u) };
			for (uint32_t x{ 0 }; x < padW; ++x)
			{
				const uint32_t sx{ (x < w) ? x : (w - 1u) };
				const uint8_t* p{ rgba + (static_cast<size_t>(sy) * w + sx) * 4u };
				uint8_t* d{ out.data() + (static_cast<size_t>(y) * padW + x) * 4u };
				d[0] = p[0]; d[1] = p[1]; d[2] = p[2]; d[3] = p[3];
			}
		}
		return out;
	}

	// ispc_texcomp(BC1/BC3/BC5)。dst は blocksX*blocksY*blockBytes(BC1=8 / BC3・BC5=16)。
	[[nodiscard]] std::vector<std::byte> EncodeIspc(
		zen::TextureProductFormat format, const uint8_t* rgba, uint32_t width, uint32_t height)
	{
		const uint32_t padW{ (width + 3u) & ~3u };
		const uint32_t padH{ (height + 3u) & ~3u };
		const uint32_t blocksX{ padW / 4u };
		const uint32_t blocksY{ padH / 4u };
		const std::vector<uint8_t> padded{ PadRgba(rgba, width, height, padW, padH) };

		const uint32_t blockBytes{ (format == zen::TextureProductFormat::Bc1Unorm) ? 8u : 16u };
		std::vector<std::byte> blocks(static_cast<size_t>(blocksX) * blocksY * blockBytes);

		rgba_surface surface{};
		surface.width = static_cast<int32_t>(padW);
		surface.height = static_cast<int32_t>(padH);

		std::vector<uint8_t> rg{}; // BC5 用 RG8(16bit/pixel)
		if (format == zen::TextureProductFormat::Bc5Unorm)
		{
			rg.resize(static_cast<size_t>(padW) * padH * 2u);
			for (size_t i{ 0 }, n{ static_cast<size_t>(padW) * padH }; i < n; ++i)
			{
				rg[i * 2u + 0u] = padded[i * 4u + 0u];
				rg[i * 2u + 1u] = padded[i * 4u + 1u];
			}
			surface.ptr = rg.data();
			surface.stride = static_cast<int32_t>(padW * 2u);
		}
		else
		{
			surface.ptr = const_cast<uint8_t*>(padded.data());
			surface.stride = static_cast<int32_t>(padW * 4u);
		}

		uint8_t* dst{ reinterpret_cast<uint8_t*>(blocks.data()) };
		switch (format)
		{
		case zen::TextureProductFormat::Bc1Unorm: CompressBlocksBC1(&surface, dst); break;
		case zen::TextureProductFormat::Bc3Unorm: CompressBlocksBC3(&surface, dst); break;
		case zen::TextureProductFormat::Bc5Unorm: CompressBlocksBC5(&surface, dst); break;
		default: break;
		}
		return blocks;
	}

	// キューブ(RGBA16F face-major)の全 face×mip を BC6H(UF16)へ圧縮する。ブロック 4x4 なので
	// 4 未満の mip はクランプ複製で 4x4 へパディングして 1 ブロックにする(BC の mip 規約どおり、
	// 実寸は 2x2/1x1 のまま=1 ブロックで表現される)。
	[[nodiscard]] std::vector<std::byte> EncodeCubeBc6H(const zen::CubeBuildResult& cube)
	{
		bc6h_enc_settings settings{};
		GetProfile_bc6h_basic(&settings);

		// 出力サイズ: face ごとに Σ ceil(size/4)^2 × 16B。
		size_t bytesPerFace{ 0 };
		for (uint32_t mip{ 0 }; mip < cube.mipCount; ++mip)
		{
			const uint32_t mipSize{ cube.faceSize >> mip };
			const uint32_t blocks{ (mipSize + 3u) / 4u };
			bytesPerFace += static_cast<size_t>(blocks) * blocks * 16u;
		}
		std::vector<std::byte> out(bytesPerFace * 6u);

		size_t srcOffset{ 0 };
		size_t dstOffset{ 0 };
		std::vector<uint16_t> padded{};
		for (uint32_t face{ 0 }; face < 6u; ++face)
		{
			for (uint32_t mip{ 0 }; mip < cube.mipCount; ++mip)
			{
				const uint32_t mipSize{ cube.faceSize >> mip };
				const auto* src{ reinterpret_cast<const uint16_t*>(cube.pixels.data() + srcOffset) };
				const uint32_t padSize{ (mipSize + 3u) & ~3u };
				rgba_surface surface{};
				if (padSize != mipSize)
				{
					// 端をクランプ複製して 4 の倍数へ(PadRgba と同じ規約。half なので専用に組む)。
					padded.resize(static_cast<size_t>(padSize) * padSize * 4u);
					for (uint32_t y{ 0 }; y < padSize; ++y)
					{
						const uint32_t sy{ (y < mipSize) ? y : (mipSize - 1u) };
						for (uint32_t x{ 0 }; x < padSize; ++x)
						{
							const uint32_t sx{ (x < mipSize) ? x : (mipSize - 1u) };
							for (uint32_t c{ 0 }; c < 4u; ++c)
							{
								padded[(static_cast<size_t>(y) * padSize + x) * 4u + c] =
									src[(static_cast<size_t>(sy) * mipSize + sx) * 4u + c];
							}
						}
					}
					surface.ptr = reinterpret_cast<uint8_t*>(padded.data());
					surface.width = static_cast<int32_t>(padSize);
					surface.height = static_cast<int32_t>(padSize);
					surface.stride = static_cast<int32_t>(padSize * 8u);
				}
				else
				{
					surface.ptr = const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(src));
					surface.width = static_cast<int32_t>(mipSize);
					surface.height = static_cast<int32_t>(mipSize);
					surface.stride = static_cast<int32_t>(mipSize * 8u);
				}
				CompressBlocksBC6H(&surface, reinterpret_cast<uint8_t*>(out.data() + dstOffset), &settings);

				srcOffset += static_cast<size_t>(mipSize) * mipSize * 8u;
				const uint32_t blocks{ (mipSize + 3u) / 4u };
				dstOffset += static_cast<size_t>(blocks) * blocks * 16u;
			}
		}
		return out;
	}

	// 不透明判定(全ピクセル A==255 なら BC1、そうでなければ BC3)。
	[[nodiscard]] bool HasAlpha(const uint8_t* rgba, uint32_t width, uint32_t height)
	{
		for (size_t i{ 0 }, n{ static_cast<size_t>(width) * height }; i < n; ++i)
		{
			if (rgba[i * 4u + 3u] != 255u)
			{
				return true;
			}
		}
		return false;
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
		("format", "Low-level override: rgba8(=無圧縮テスト用)。空なら --compression で決める。", cxxopts::value<std::string>()->default_value(""), "fmt")
		("compression", "Semantic compression: basecolor|normalmap|packedmask|hdr|uncompressed.",
			cxxopts::value<std::string>()->default_value("basecolor"), "name")
		("address", "Sampler address mode: wrap|clamp|mirror.",
			cxxopts::value<std::string>()->default_value("wrap"), "name")
		("srgb", "sRGB sampling: 1|0. Omitted = derive from --compression (basecolor only).",
			cxxopts::value<int32_t>(), "0|1")
		("mips", "Generate mips (legacy flag; superseded by --mipgen).")
		("mipgen", "Mip generation: none|average|coverage(average + alpha coverage preservation).",
			cxxopts::value<std::string>()->default_value("average"), "mode")
		("alpha-coverage", "Alpha coverage threshold for --mipgen coverage (0..1).",
			cxxopts::value<float>()->default_value("0.5"), "t")
		("cube", "Cube mode: input bulk = original .hdr/.exr file bytes (equirect) -> RGBA16F cube product.")
		("facesize", "Cube face size (0 = auto: pow2 of height/2).", cxxopts::value<uint32_t>()->default_value("0"), "n")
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
	// 圧縮の意味づけは C#(TextureAsset.Compression)が決めて CLI で渡す。texcook は payload を掘らない。
	const std::string compression{ result["compression"].as<std::string>() };
	// アドレスモードも同様に C#(Texture2DAsset.AddressMode)が CLI で渡す(product の wire 値へ透過)。
	// 未指定/未知は 0=Wrap(従来挙動)。
	const std::string address{ result["address"].as<std::string>() };
	const uint8_t addressMode{ address == "clamp" ? uint8_t{ 1 }
		: address == "mirror" ? uint8_t{ 2 } : uint8_t{ 0 } };

	// 入力 .znasset の bulk[0](RGBA8 ピクセル、cube モードは元 .hdr/.exr ファイル)と guid を読む。
	const std::optional<zen::AssetFileHeader> header{ zen::ReadAssetFileHeader(AsU8(inPath)) };
	if (!header || header->bulkChunks.empty())
	{
		std::fprintf(stderr, "texcook: cannot read input or no bulk: %s\n", inPath.c_str());
		return 2;
	}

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
		zen::CubeBuildResult cube{};
		if (!zen::BuildCubeFromEquirectRgba32f(
				reinterpret_cast<const float*>(equirect.GetData().data()),
				static_cast<uint32_t>(equirect.GetWidth()), static_cast<uint32_t>(equirect.GetHeight()),
				result["facesize"].as<uint32_t>(), /*generateMips*/ true, cube))
		{
			std::fprintf(stderr, "texcook: equirect->cube conversion failed: %s\n", inPath.c_str());
			return 8;
		}

		// 既定 = BC6H(UF16)。--compression uncompressed で RGBA16F(A は BC6H に載らない=環境マップは不要)。
		zen::TextureProductFormat cubeFormat{ zen::TextureProductFormat::Bc6HUfloat };
		std::vector<std::byte> cubePixels{};
		if (compression == "uncompressed")
		{
			cubeFormat = zen::TextureProductFormat::Rgba16Float;
			cubePixels = std::move(cube.pixels);
		}
		else
		{
			cubePixels = EncodeCubeBc6H(cube);
		}
		if (!zen::WriteTextureCubeProduct(AsU8(outPath), header->assetGuid,
				cube.faceSize, cube.mipCount, cubeFormat,
				zen::Span<const std::byte>{ cubePixels.data(), cubePixels.size() }))
		{
			std::fprintf(stderr, "texcook: write failed: %s\n", outPath.c_str());
			return 5;
		}
		std::printf("texcook: %s -> %s (cube face=%u mips=%u fmt=%u, %zu bytes, equirect %dx%d)\n",
			inPath.c_str(), outPath.c_str(), cube.faceSize, cube.mipCount,
			static_cast<uint32_t>(cubeFormat), cubePixels.size(), equirect.GetWidth(), equirect.GetHeight());
		return 0;
	}

	// W/H: CLI 指定があれば優先、無ければ payload(ZTFS v2)の SourceData.Width/Height を読む。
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
	// sRGB は C#(TextureAsset.SRGB)が決めて --srgb で渡す。詳細パネルで上書きできる値なので
	// ここで Compression から導出し直さない。--srgb 省略時だけ従来の導出(色=basecolor のみ sRGB)へ落ちる。
	const bool srgb{ result.count("srgb") > 0 ? result["srgb"].as<int32_t>() != 0 : compression == "basecolor" };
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

	zen::TextureProductFormat cookedFormat{ zen::TextureProductFormat::Bc7Unorm };
	const uint8_t* rgba{ reinterpret_cast<const uint8_t*>(pixels.data()) };

	// フォーマット選択: CLI --format=rgba8 は明示 override(テスト用)。それ以外は --compression で決める:
	//   normalmap→BC5 / uncompressed→RGBA8 / basecolor・packedmask→BC1(不透明) or BC3(アルファ) / hdr・他→BC7。
	// フォーマットは mip0 で決める(mip 間で変えない = 1 テクスチャ 1 フォーマット)。
	if (format == "rgba8" || compression == "uncompressed")
	{
		cookedFormat = zen::TextureProductFormat::Rgba8Unorm;
	}
	else if (compression == "normalmap")
	{
		cookedFormat = zen::TextureProductFormat::Bc5Unorm;
	}
	else if (compression == "hdr")
	{
		cookedFormat = zen::TextureProductFormat::Bc7Unorm; // HDR は当面 BC7(float ソース非対応)
	}
	else // basecolor / packedmask: RGB(A)。sRGB は srgb 側(basecolor のみ)で決まる。
	{
		cookedFormat = HasAlpha(rgba, width, height)
			? zen::TextureProductFormat::Bc3Unorm : zen::TextureProductFormat::Bc1Unorm;
	}

	// mip チェーン(Foliage.md M2)。C#(TextureAsset.MipGen)が CLI で渡す。none = mip0 のみ(従来)。
	// カバレッジ保存はアルファ付きのときだけ意味がある(不透明 = 平均に縮退)。
	const std::string mipgen{ result["mipgen"].as<std::string>() };
	zen::MipChainOptions mipOptions{};
	mipOptions.mode = mipgen == "none" ? zen::MipGenMode::None
		: mipgen == "coverage" ? zen::MipGenMode::PreserveAlphaCoverage : zen::MipGenMode::Average;
	if (mipOptions.mode == zen::MipGenMode::PreserveAlphaCoverage && !HasAlpha(rgba, width, height))
	{
		mipOptions.mode = zen::MipGenMode::Average;
	}
	mipOptions.srgb = srgb;
	mipOptions.coverageThreshold = result["alpha-coverage"].as<float>();
	mipOptions.renormalizeRgbAsNormal = compression == "normalmap";
	const std::vector<zen::MipLevelRgba8> mipChain{ zen::BuildMipChainRgba8(
		zen::Span<const uint8_t>{ rgba, expected }, width, height, mipOptions) };
	if (mipChain.empty())
	{
		std::fprintf(stderr, "texcook: mip chain build failed\n");
		return 4;
	}

	// 各 mip を同じコーデックで圧縮して連結(D3D12 サブリソース順 = mip 0..N-1。BC は 4 未満の mip も 1 ブロック)。
	std::vector<std::byte> cookedPixels{};
	for (const zen::MipLevelRgba8& level : mipChain)
	{
		std::vector<std::byte> encoded{};
		switch (cookedFormat)
		{
		case zen::TextureProductFormat::Rgba8Unorm:
			encoded.assign(reinterpret_cast<const std::byte*>(level.pixels.data()),
				reinterpret_cast<const std::byte*>(level.pixels.data() + level.pixels.size()));
			break;
		case zen::TextureProductFormat::Bc7Unorm:
			encoded = EncodeBc7(level.pixels.data(), level.width, level.height);
			break;
		default:
			encoded = EncodeIspc(cookedFormat, level.pixels.data(), level.width, level.height);
			break;
		}
		cookedPixels.insert(cookedPixels.end(), encoded.begin(), encoded.end());
	}
	const uint32_t mipCount{ static_cast<uint32_t>(mipChain.size()) };

	if (!zen::WriteTextureProduct(AsU8(outPath), header->assetGuid, width, height, mipCount, cookedFormat, srgb,
		addressMode, zen::Span<const std::byte>{ cookedPixels.data(), cookedPixels.size() }))
	{
		std::fprintf(stderr, "texcook: write failed: %s\n", outPath.c_str());
		return 5;
	}
	std::printf("texcook: %s -> %s (%ux%u mips=%u, cookedFormat=%u srgb=%d mipgen=%s, %zu bytes)\n",
		inPath.c_str(), outPath.c_str(), width, height, mipCount,
		static_cast<uint32_t>(cookedFormat), srgb ? 1 : 0, mipgen.c_str(), cookedPixels.size());
	return 0;
}
