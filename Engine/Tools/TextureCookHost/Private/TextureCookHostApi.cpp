// Zen-TextureCookHost.dll: テクスチャ cook 本体(mip 生成 + ブロック圧縮 + product 書き出し)を C ABI で公開する。
// エディタ(TextureCooker.cs)が P/Invoke し、CLI(Zen-TextureCooker.exe)は薄いラッパとして同じ関数を呼ぶ。
// 旧 Zen-TextureCooker.exe の main.cpp から符号化処理を移設したもの。出力バイト列は旧 exe と同一
// (ブロック単位の決定的エンコードなので、行分割の並列化でもバイトは変わらない)。
#include <TextureCookHost.h>

#include <ZnCore/Modules/ModuleManager.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnTextureCook/EquirectToCube.h>
#include <ZnTextureCook/HalfFloat.h> // FloatToHalf / HalfToFloat(BC6H 入出力)
#include <ZnTextureCook/MipChain.h>
#include <ZnTextureCook/TextureProduct.h>

#include <bc7e_ispc.h>
#include <ispc_texcomp.h> // BC1/BC3/BC5/BC6H(Intel ISPC Texture Compressor)

#include <algorithm>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

// ツール DLL のモジュール宣言(DLL 時のメモリオーバーライド + 静的リンクアンカー。1 バイナリ 1 回。詳細は ModuleManager.h)。
ZEN_IMPLEMENT_MODULE(zen::DefaultModuleImpl, TextureCookHost)

namespace
{
	// ---- ログ(呼び出しごとのシンク。null なら stdout/stderr) ----
	struct LogSink final
	{
		ZenTexLogFn fn{ nullptr };
		void* user{ nullptr };

		void Write(int level, const char* format, ...) const
		{
			char line[1024];
			va_list args;
			va_start(args, format);
			std::vsnprintf(line, sizeof(line), format, args);
			va_end(args);
			if (fn != nullptr)
			{
				fn(user, level, line);
				return;
			}
			std::printf("%s\n", line);
			if (level >= 2)
			{
				std::fprintf(stderr, "%s\n", line);
			}
		}
	};

	[[nodiscard]] const char8_t* AsU8(const char* s)
	{
		return reinterpret_cast<const char8_t*>(s);
	}

	// ---- 行並列ヘルパ ----
	// [0,count) のブロック行を threadCount 個の連続区間へ分け、各区間を別スレッドで fn(begin,end) する。
	// 区間は呼び出し側バッファの互いに素な範囲へ書くだけなので同期不要。threadCount 0 = 論理コア数。
	// 小さいテクスチャ(区間が minRowsPerThread 未満)はスレッドを立てず呼び出しスレッドで回す。
	// TaskSystem は使わない: 本 DLL は C# プロセスに常駐し、解放されない(FreeLibrary 禁止)ので
	// 常駐ワーカーを持つと終了時の join が問題になる。呼び出し内で作って join する短命スレッドに閉じる。
	[[nodiscard]] uint32_t ResolveThreadCount(uint32_t requested, uint32_t rows, uint32_t minRowsPerThread)
	{
		const uint32_t threads{ requested != 0u ? requested : std::max(1u, std::thread::hardware_concurrency()) };
		const uint32_t maxUseful{ std::max(1u, rows / std::max(1u, minRowsPerThread)) };
		return std::min(threads, maxUseful);
	}

	template <typename Fn>
	void ParallelRows(uint32_t rows, uint32_t threadCount, uint32_t minRowsPerThread, Fn&& fn)
	{
		const uint32_t threads{ ResolveThreadCount(threadCount, rows, minRowsPerThread) };
		if (threads <= 1u || rows <= 1u)
		{
			fn(0u, rows);
			return;
		}
		std::vector<std::thread> workers{};
		workers.reserve(threads);
		const uint32_t chunk{ (rows + threads - 1u) / threads };
		for (uint32_t t{ 0 }; t < threads; ++t)
		{
			const uint32_t begin{ t * chunk };
			const uint32_t end{ std::min(rows, begin + chunk) };
			if (begin >= end)
			{
				break;
			}
			workers.emplace_back([&fn, begin, end]() { fn(begin, end); });
		}
		for (std::thread& worker : workers)
		{
			worker.join();
		}
	}

	// ---- BC7(bc7e・Intel ISPC) ----
	// RGBA8 → BC7(4x4 ブロックごと)。端は最近傍クランプ。出力は ceil(w/4)*ceil(h/4)*16B。
	// ブロック行を uint32 RGBA(R が下位バイト)にパックし、行単位で一括圧縮する。
	// perceptual=false(線形 RGBA 誤差。sRGB でも見た目十分・A も等価に扱う)。
	std::once_flag g_bc7eInit{};

	[[nodiscard]] std::vector<std::byte> EncodeBc7(
		const uint8_t* rgba, uint32_t width, uint32_t height, uint32_t threadCount)
	{
		std::call_once(g_bc7eInit, []() { ispc::bc7e_compress_block_init(); });
		ispc::bc7e_compress_block_params params{};
		ispc::bc7e_compress_block_params_init(&params, /*perceptual*/ false);

		const uint32_t blocksX{ (width + 3u) / 4u };
		const uint32_t blocksY{ (height + 3u) / 4u };
		std::vector<std::byte> blocks(static_cast<size_t>(blocksX) * blocksY * 16u);

		ParallelRows(blocksY, threadCount, /*minRowsPerThread*/ 4u, [&](uint32_t beginRow, uint32_t endRow)
			{
				// 1 ブロック = 16 ピクセル(uint32 RGBA)。行(blocksX 個)ぶんをまとめて 1 回の呼び出しで圧縮する。
				std::vector<uint32_t> rowPixels(static_cast<size_t>(blocksX) * 16u);
				for (uint32_t by{ beginRow }; by < endRow; ++by)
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
			});
		return blocks;
	}

	// ispc_texcomp は「幅/高さがブロック(4)の倍数」を要求する。端をクランプ複製して 4 の倍数へ pad する。
	[[nodiscard]] std::vector<uint8_t> PadRgba(const uint8_t* rgba, uint32_t w, uint32_t h, uint32_t padW, uint32_t padH)
	{
		std::vector<uint8_t> out(static_cast<size_t>(padW) * padH * 4u);
		if (padW == w && padH == h)
		{
			std::memcpy(out.data(), rgba, out.size()); // 4 の倍数なら 1 回のコピー(ピクセルループを回さない)
			return out;
		}
		for (uint32_t y{ 0 }; y < padH; ++y)
		{
			const uint32_t sy{ (y < h) ? y : (h - 1u) };
			const uint8_t* srcRow{ rgba + static_cast<size_t>(sy) * w * 4u };
			uint8_t* dstRow{ out.data() + static_cast<size_t>(y) * padW * 4u };
			std::memcpy(dstRow, srcRow, static_cast<size_t>(w) * 4u);
			for (uint32_t x{ w }; x < padW; ++x)
			{
				std::memcpy(dstRow + static_cast<size_t>(x) * 4u, srcRow + static_cast<size_t>(w - 1u) * 4u, 4u);
			}
		}
		return out;
	}

	// ispc_texcomp(BC1/BC3/BC5)。dst は blocksX*blocksY*blockBytes(BC1=8 / BC3・BC5=16)。
	// ブロック行の区間ごとに部分サーフェス(ptr/height をずらす)で呼ぶ = 出力は行優先で連続。
	[[nodiscard]] std::vector<std::byte> EncodeIspc(
		zen::TextureProductFormat format, const uint8_t* rgba, uint32_t width, uint32_t height, uint32_t threadCount)
	{
		const uint32_t padW{ (width + 3u) & ~3u };
		const uint32_t padH{ (height + 3u) & ~3u };
		const uint32_t blocksX{ padW / 4u };
		const uint32_t blocksY{ padH / 4u };
		const std::vector<uint8_t> padded{ PadRgba(rgba, width, height, padW, padH) };

		const uint32_t blockBytes{ (format == zen::TextureProductFormat::Bc1Unorm) ? 8u : 16u };
		std::vector<std::byte> blocks(static_cast<size_t>(blocksX) * blocksY * blockBytes);

		std::vector<uint8_t> rg{}; // BC5 用 RG8(16bit/pixel)
		const uint8_t* surfacePtr{ padded.data() };
		uint32_t stride{ padW * 4u };
		if (format == zen::TextureProductFormat::Bc5Unorm)
		{
			rg.resize(static_cast<size_t>(padW) * padH * 2u);
			for (size_t i{ 0 }, n{ static_cast<size_t>(padW) * padH }; i < n; ++i)
			{
				rg[i * 2u + 0u] = padded[i * 4u + 0u];
				rg[i * 2u + 1u] = padded[i * 4u + 1u];
			}
			surfacePtr = rg.data();
			stride = padW * 2u;
		}

		ParallelRows(blocksY, threadCount, /*minRowsPerThread*/ 8u, [&](uint32_t beginRow, uint32_t endRow)
			{
				rgba_surface surface{};
				surface.ptr = const_cast<uint8_t*>(surfacePtr + static_cast<size_t>(beginRow) * 4u * stride);
				surface.width = static_cast<int32_t>(padW);
				surface.height = static_cast<int32_t>((endRow - beginRow) * 4u);
				surface.stride = static_cast<int32_t>(stride);
				uint8_t* dst{ reinterpret_cast<uint8_t*>(blocks.data()) + static_cast<size_t>(beginRow) * blocksX * blockBytes };
				switch (format)
				{
				case zen::TextureProductFormat::Bc1Unorm: CompressBlocksBC1(&surface, dst); break;
				case zen::TextureProductFormat::Bc3Unorm: CompressBlocksBC3(&surface, dst); break;
				case zen::TextureProductFormat::Bc5Unorm: CompressBlocksBC5(&surface, dst); break;
				default: break;
				}
			});
		return blocks;
	}

	// RGBA16F(密パック)の 1 サーフェスを BC6H(UF16)へ。4 の倍数でなければクランプ複製で pad。
	// dst は ceil(w/4)*ceil(h/4)*16B。キューブ/2D 共通。
	void EncodeBc6HSurface(
		const uint16_t* halfRgba, uint32_t width, uint32_t height, uint32_t threadCount, std::byte* dst)
	{
		bc6h_enc_settings settings{};
		GetProfile_bc6h_basic(&settings);

		const uint32_t padW{ (width + 3u) & ~3u };
		const uint32_t padH{ (height + 3u) & ~3u };
		const uint32_t blocksX{ padW / 4u };
		const uint32_t blocksY{ padH / 4u };
		std::vector<uint16_t> padded{};
		const uint16_t* src{ halfRgba };
		if (padW != width || padH != height)
		{
			// 端をクランプ複製して 4 の倍数へ(PadRgba と同じ規約。half なので専用に組む)。
			padded.resize(static_cast<size_t>(padW) * padH * 4u);
			for (uint32_t y{ 0 }; y < padH; ++y)
			{
				const uint32_t sy{ (y < height) ? y : (height - 1u) };
				for (uint32_t x{ 0 }; x < padW; ++x)
				{
					const uint32_t sx{ (x < width) ? x : (width - 1u) };
					std::memcpy(&padded[(static_cast<size_t>(y) * padW + x) * 4u],
						&halfRgba[(static_cast<size_t>(sy) * width + sx) * 4u], sizeof(uint16_t) * 4u);
				}
			}
			src = padded.data();
		}

		ParallelRows(blocksY, threadCount, /*minRowsPerThread*/ 4u, [&](uint32_t beginRow, uint32_t endRow)
			{
				rgba_surface surface{};
				surface.ptr = const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(
					src + static_cast<size_t>(beginRow) * 4u * padW * 4u));
				surface.width = static_cast<int32_t>(padW);
				surface.height = static_cast<int32_t>((endRow - beginRow) * 4u);
				surface.stride = static_cast<int32_t>(padW * 8u);
				CompressBlocksBC6H(&surface,
					reinterpret_cast<uint8_t*>(dst) + static_cast<size_t>(beginRow) * blocksX * 16u, &settings);
			});
	}

	// キューブ(RGBA16F face-major)の全 face×mip を BC6H(UF16)へ圧縮する。ブロック 4x4 なので
	// 4 未満の mip はクランプ複製で 4x4 へパディングして 1 ブロックにする(BC の mip 規約どおり、
	// 実寸は 2x2/1x1 のまま=1 ブロックで表現される)。面(6)で並列し、面内は mip0 を行並列する。
	[[nodiscard]] std::vector<std::byte> EncodeCubeBc6H(const zen::CubeBuildResult& cube, uint32_t threadCount)
	{
		// 出力サイズ: face ごとに Σ ceil(size/4)^2 × 16B。入力は face ごとに Σ size^2 × 8B。
		size_t bytesPerFace{ 0 };
		size_t srcBytesPerFace{ 0 };
		for (uint32_t mip{ 0 }; mip < cube.mipCount; ++mip)
		{
			const uint32_t mipSize{ cube.faceSize >> mip };
			const uint32_t blocks{ (mipSize + 3u) / 4u };
			bytesPerFace += static_cast<size_t>(blocks) * blocks * 16u;
			srcBytesPerFace += static_cast<size_t>(mipSize) * mipSize * 8u;
		}
		std::vector<std::byte> out(bytesPerFace * 6u);

		const uint32_t totalThreads{ threadCount != 0u ? threadCount : std::max(1u, std::thread::hardware_concurrency()) };
		const uint32_t faceThreads{ std::min(6u, totalThreads) };
		const uint32_t innerThreads{ std::max(1u, totalThreads / faceThreads) };
		ParallelRows(6u, faceThreads, 1u, [&](uint32_t beginFace, uint32_t endFace)
			{
				for (uint32_t face{ beginFace }; face < endFace; ++face)
				{
					size_t srcOffset{ srcBytesPerFace * face };
					size_t dstOffset{ bytesPerFace * face };
					for (uint32_t mip{ 0 }; mip < cube.mipCount; ++mip)
					{
						const uint32_t mipSize{ cube.faceSize >> mip };
						const auto* src{ reinterpret_cast<const uint16_t*>(cube.pixels.data() + srcOffset) };
						EncodeBc6HSurface(src, mipSize, mipSize, innerThreads, out.data() + dstOffset);
						srcOffset += static_cast<size_t>(mipSize) * mipSize * 8u;
						const uint32_t blocks{ (mipSize + 3u) / 4u };
						dstOffset += static_cast<size_t>(blocks) * blocks * 16u;
					}
				}
			});
		return out;
	}

	// ---- ソースピクセル形式(C# TextureSourceFormat と 1 対 1) ----
	// import は元ファイルの深度/チャンネル数を保つので、8bit 4ch へ潰すのはここ(符号化の直前)。
	using SourceFormat = ZenTextureSourceFormat;

	[[nodiscard]] size_t SourceBytesPerPixel(SourceFormat format)
	{
		switch (format)
		{
		case ZenTextureSourceFormat_G8:      return 1u;
		case ZenTextureSourceFormat_G16:     return 2u;
		case ZenTextureSourceFormat_Rgba16:  return 8u;
		case ZenTextureSourceFormat_Rgba16F: return 8u;
		case ZenTextureSourceFormat_Rgba32F: return 16u;
		default:                             return 4u;
		}
	}

	[[nodiscard]] bool IsFloatSource(SourceFormat format)
	{
		return format == ZenTextureSourceFormat_Rgba16F || format == ZenTextureSourceFormat_Rgba32F;
	}

	// 任意のソース形式 → RGBA8(LDR コーデックの入力)。16bit は上位バイト、float はクランプ。
	// float の色空間変換はしない(HDR を LDR コーデックへ落とすのは非推奨経路。compression=hdr を使う)。
	[[nodiscard]] std::vector<uint8_t> SourceToRgba8(
		const std::byte* src, uint32_t width, uint32_t height, SourceFormat format)
	{
		const size_t count{ static_cast<size_t>(width) * height };
		std::vector<uint8_t> rgba(count * 4u);
		const auto* bytes{ reinterpret_cast<const uint8_t*>(src) };
		const size_t bpp{ SourceBytesPerPixel(format) };
		const auto toByte{ [](float unit) -> uint8_t {
			return static_cast<uint8_t>(std::clamp(unit * 255.0f + 0.5f, 0.0f, 255.0f));
		} };
		for (size_t i = 0; i < count; ++i)
		{
			const uint8_t* p{ bytes + i * bpp };
			uint8_t* d{ &rgba[i * 4u] };
			switch (format)
			{
			case ZenTextureSourceFormat_G8:
				d[0] = d[1] = d[2] = p[0];
				d[3] = 255u;
				break;
			case ZenTextureSourceFormat_G16:
				d[0] = d[1] = d[2] = p[1]; // リトルエンディアンの上位バイト
				d[3] = 255u;
				break;
			case ZenTextureSourceFormat_Rgba16:
				d[0] = p[1]; d[1] = p[3]; d[2] = p[5]; d[3] = p[7];
				break;
			case ZenTextureSourceFormat_Rgba16F:
				for (int c = 0; c < 4; ++c)
				{
					const uint16_t half{ static_cast<uint16_t>(p[c * 2] | (p[c * 2 + 1] << 8)) };
					d[c] = toByte(zen::HalfToFloat(half));
				}
				break;
			case ZenTextureSourceFormat_Rgba32F:
				for (int c = 0; c < 4; ++c)
				{
					float value{ 0.0f };
					std::memcpy(&value, p + c * 4, sizeof(value));
					d[c] = toByte(value);
				}
				break;
			default:
				d[0] = p[0]; d[1] = p[1]; d[2] = p[2]; d[3] = p[3];
				break;
			}
		}
		return rgba;
	}

	// 任意のソース形式 → RGBA32F(BC6H の入力)。整数形式は 0..1 へ正規化する。
	[[nodiscard]] std::vector<float> SourceToRgba32f(
		const std::byte* src, uint32_t width, uint32_t height, SourceFormat format)
	{
		const size_t count{ static_cast<size_t>(width) * height };
		std::vector<float> rgba(count * 4u);
		const auto* bytes{ reinterpret_cast<const uint8_t*>(src) };
		const size_t bpp{ SourceBytesPerPixel(format) };
		for (size_t i = 0; i < count; ++i)
		{
			const uint8_t* p{ bytes + i * bpp };
			float* d{ &rgba[i * 4u] };
			switch (format)
			{
			case ZenTextureSourceFormat_G8:
				d[0] = d[1] = d[2] = static_cast<float>(p[0]) / 255.0f;
				d[3] = 1.0f;
				break;
			case ZenTextureSourceFormat_G16:
				d[0] = d[1] = d[2] = static_cast<float>(p[0] | (p[1] << 8)) / 65535.0f;
				d[3] = 1.0f;
				break;
			case ZenTextureSourceFormat_Rgba16:
				for (int c = 0; c < 4; ++c)
				{
					d[c] = static_cast<float>(p[c * 2] | (p[c * 2 + 1] << 8)) / 65535.0f;
				}
				break;
			case ZenTextureSourceFormat_Rgba16F:
				for (int c = 0; c < 4; ++c)
				{
					d[c] = zen::HalfToFloat(static_cast<uint16_t>(p[c * 2] | (p[c * 2 + 1] << 8)));
				}
				break;
			case ZenTextureSourceFormat_Rgba32F:
				std::memcpy(d, p, sizeof(float) * 4u);
				break;
			default:
				for (int c = 0; c < 4; ++c)
				{
					d[c] = static_cast<float>(p[c]) / 255.0f;
				}
				break;
			}
		}
		return rgba;
	}

	// RGBA32F の 2D 1 mip → BC6H(UF16)。負値は 0 へクランプ(UF16 は符号なし。エンコーダが暴れる)。
	[[nodiscard]] std::vector<std::byte> EncodeBc6H2D(
		const float* rgba, uint32_t width, uint32_t height, uint32_t threadCount)
	{
		std::vector<uint16_t> half(static_cast<size_t>(width) * height * 4u);
		for (size_t i{ 0 }, n{ half.size() }; i < n; ++i)
		{
			half[i] = zen::FloatToHalf(std::max(rgba[i], 0.0f));
		}
		const uint32_t blocksX{ (width + 3u) / 4u };
		const uint32_t blocksY{ (height + 3u) / 4u };
		std::vector<std::byte> blocks(static_cast<size_t>(blocksX) * blocksY * 16u);
		EncodeBc6HSurface(half.data(), width, height, threadCount, blocks.data());
		return blocks;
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

	[[nodiscard]] zen::Guid DecodeGuid(const uint8_t bytes[16])
	{
		zen::Guid guid{};
		std::memcpy(&guid, bytes, sizeof(zen::Guid)); // low u64 LE, high u64 LE(C# 側と共有するバイト順契約)
		return guid;
	}

	void AppendBytes(std::vector<std::byte>& dst, const std::vector<std::byte>& src)
	{
		dst.insert(dst.end(), src.begin(), src.end());
	}
}

extern "C"
{
	int ZenCookTexture2D(
		const ZenTexture2DCookDesc* descIn, const void* pixelsIn, uint64_t pixelBytes,
		const char* outputPath, ZenTexLogFn log, void* logUser)
	{
		const LogSink sink{ log, logUser };
		if (descIn == nullptr || pixelsIn == nullptr || outputPath == nullptr || outputPath[0] == '\0')
		{
			sink.Write(2, "texcook: invalid arguments (desc/pixels/outputPath)");
			return 1;
		}
		ZenTexture2DCookDesc desc{};
		{
			// 呼び出し側の構造体サイズぶんだけ取り込む(将来の末尾追加に対する前方互換)。
			const uint32_t copySize{ descIn->size < sizeof(ZenTexture2DCookDesc)
				? descIn->size : static_cast<uint32_t>(sizeof(ZenTexture2DCookDesc)) };
			std::memcpy(&desc, descIn, copySize);
			desc.size = sizeof(ZenTexture2DCookDesc);
		}
		const uint32_t width{ desc.width };
		const uint32_t height{ desc.height };
		if (width == 0u || height == 0u)
		{
			sink.Write(2, "texcook: width/height unknown: %s", outputPath);
			return 6;
		}
		const auto sourceFormat{ static_cast<SourceFormat>(desc.sourceFormat) };
		const auto compression{ static_cast<ZenTextureCompression>(desc.compression) };
		const auto* pixels{ static_cast<const std::byte*>(pixelsIn) };
		const size_t expected{ static_cast<size_t>(width) * height * SourceBytesPerPixel(sourceFormat) };
		if (pixelBytes < expected)
		{
			sink.Write(2, "texcook: pixel bulk too small (%llu < %zu)",
				static_cast<unsigned long long>(pixelBytes), expected);
			return 4;
		}
		const zen::Guid guid{ DecodeGuid(desc.assetGuid) };
		const auto addressMode{ static_cast<uint8_t>(desc.addressMode) };
		const bool srgb{ desc.srgb != 0u };
		const uint32_t threads{ desc.threadCount };

		// ---- HDR: float ソース + compression=hdr は BC6H(UF16)へ焼く。 ----
		// ここだけ RGBA8 を経由しない(8bit へ落とすと HDR を保つ意味が無くなる)。
		if (compression == ZenTextureCompression_Hdr && IsFloatSource(sourceFormat))
		{
			const std::vector<float> hdrPixels{ SourceToRgba32f(pixels, width, height, sourceFormat) };
			const std::vector<zen::MipLevelRgba32F> hdrChain{ zen::BuildMipChainRgba32f(
				zen::Span<const float>{ hdrPixels.data(), hdrPixels.size() }, width, height,
				desc.mipGen == ZenTextureMipGen_None ? zen::MipGenMode::None : zen::MipGenMode::Average) };
			if (hdrChain.empty())
			{
				sink.Write(2, "texcook: hdr mip chain build failed");
				return 4;
			}
			std::vector<std::byte> hdrCooked{};
			for (const zen::MipLevelRgba32F& level : hdrChain)
			{
				AppendBytes(hdrCooked, EncodeBc6H2D(level.pixels.data(), level.width, level.height, threads));
			}
			// BC6H はアルファを持たず、値はリニア(sRGB SRV は存在しない)。
			if (!zen::WriteTextureProduct(AsU8(outputPath), guid, width, height,
					static_cast<uint32_t>(hdrChain.size()), zen::TextureProductFormat::Bc6HUfloat,
					/*srgb*/ false, addressMode,
					zen::Span<const std::byte>{ hdrCooked.data(), hdrCooked.size() }))
			{
				sink.Write(2, "texcook: write failed: %s", outputPath);
				return 5;
			}
			sink.Write(0, "texcook: -> %s (%ux%u mips=%zu, cookedFormat=%u srgb=0 mipgen=%s, %zu bytes, src=%u)",
				outputPath, width, height, hdrChain.size(),
				static_cast<uint32_t>(zen::TextureProductFormat::Bc6HUfloat),
				desc.mipGen == ZenTextureMipGen_None ? "none" : "average",
				hdrCooked.size(), desc.sourceFormat);
			return 0;
		}

		// ---- LDR 経路: ソース形式を RGBA8 へ正規化してから既存のコーデックへ渡す。 ----
		// RGBA8 ソースはコピーを避けて入力を直接指す(従来と同じ経路・同じバイト)。
		std::vector<uint8_t> converted{};
		if (sourceFormat != ZenTextureSourceFormat_Rgba8)
		{
			converted = SourceToRgba8(pixels, width, height, sourceFormat);
		}
		const uint8_t* rgba{ converted.empty() ? reinterpret_cast<const uint8_t*>(pixels) : converted.data() };

		// フォーマット選択: forceRgba8 は明示 override(テスト用)。それ以外は compression で決める:
		//   normalmap→BC5 / uncompressed→RGBA8 / basecolor・packedmask→BC1(不透明) or BC3(アルファ) / hdr・他→BC7。
		// フォーマットは mip0 で決める(mip 間で変えない = 1 テクスチャ 1 フォーマット)。
		zen::TextureProductFormat cookedFormat{ zen::TextureProductFormat::Bc7Unorm };
		bool hasAlpha{ false };
		bool hasAlphaEvaluated{ false };
		if (desc.forceRgba8 != 0u || compression == ZenTextureCompression_Uncompressed)
		{
			cookedFormat = zen::TextureProductFormat::Rgba8Unorm;
		}
		else if (compression == ZenTextureCompression_NormalMap)
		{
			cookedFormat = zen::TextureProductFormat::Bc5Unorm;
		}
		else if (compression == ZenTextureCompression_Hdr)
		{
			// float ソースなら上の BC6H 経路で処理済み。ここへ来るのは 8/16bit 整数ソースに HDR 役割が
			// 付いている場合で、値域が 0..1 しか無いので BC7 が妥当。
			cookedFormat = zen::TextureProductFormat::Bc7Unorm;
		}
		else // basecolor / packedmask: RGB(A)。sRGB は srgb 側(basecolor のみ)で決まる。
		{
			hasAlpha = HasAlpha(rgba, width, height);
			hasAlphaEvaluated = true;
			cookedFormat = hasAlpha ? zen::TextureProductFormat::Bc3Unorm : zen::TextureProductFormat::Bc1Unorm;
		}

		// mip チェーン(Foliage.md M2)。none = mip0 のみ(従来)。
		// カバレッジ保存はアルファ付きのときだけ意味がある(不透明 = 平均に縮退)。
		zen::MipChainOptions mipOptions{};
		mipOptions.mode = desc.mipGen == ZenTextureMipGen_None ? zen::MipGenMode::None
			: desc.mipGen == ZenTextureMipGen_Coverage ? zen::MipGenMode::PreserveAlphaCoverage : zen::MipGenMode::Average;
		if (mipOptions.mode == zen::MipGenMode::PreserveAlphaCoverage)
		{
			if (!hasAlphaEvaluated)
			{
				hasAlpha = HasAlpha(rgba, width, height); // 走査は 1 回だけ(上で済んでいれば再利用)
			}
			if (!hasAlpha)
			{
				mipOptions.mode = zen::MipGenMode::Average;
			}
		}
		mipOptions.srgb = srgb;
		mipOptions.coverageThreshold = desc.alphaCoverageThreshold;
		mipOptions.renormalizeRgbAsNormal = compression == ZenTextureCompression_NormalMap;
		const std::vector<zen::MipLevelRgba8> mipChain{ zen::BuildMipChainRgba8(
			zen::Span<const uint8_t>{ rgba, static_cast<size_t>(width) * height * 4u }, width, height, mipOptions) };
		if (mipChain.empty())
		{
			sink.Write(2, "texcook: mip chain build failed");
			return 4;
		}

		// 各 mip を同じコーデックで圧縮して連結(D3D12 サブリソース順 = mip 0..N-1。BC は 4 未満の mip も 1 ブロック)。
		std::vector<std::byte> cookedPixels{};
		for (const zen::MipLevelRgba8& level : mipChain)
		{
			switch (cookedFormat)
			{
			case zen::TextureProductFormat::Rgba8Unorm:
				cookedPixels.insert(cookedPixels.end(),
					reinterpret_cast<const std::byte*>(level.pixels.data()),
					reinterpret_cast<const std::byte*>(level.pixels.data() + level.pixels.size()));
				break;
			case zen::TextureProductFormat::Bc7Unorm:
				AppendBytes(cookedPixels, EncodeBc7(level.pixels.data(), level.width, level.height, threads));
				break;
			default:
				AppendBytes(cookedPixels, EncodeIspc(cookedFormat, level.pixels.data(), level.width, level.height, threads));
				break;
			}
		}
		const uint32_t mipCount{ static_cast<uint32_t>(mipChain.size()) };

		if (!zen::WriteTextureProduct(AsU8(outputPath), guid, width, height, mipCount, cookedFormat, srgb,
				addressMode, zen::Span<const std::byte>{ cookedPixels.data(), cookedPixels.size() }))
		{
			sink.Write(2, "texcook: write failed: %s", outputPath);
			return 5;
		}
		sink.Write(0, "texcook: -> %s (%ux%u mips=%u, cookedFormat=%u srgb=%d mipgen=%u, %zu bytes)",
			outputPath, width, height, mipCount, static_cast<uint32_t>(cookedFormat), srgb ? 1 : 0,
			desc.mipGen, cookedPixels.size());
		return 0;
	}

	int ZenCookTextureCube(
		const float* equirectRgba32f, uint32_t width, uint32_t height, uint32_t faceSize,
		uint32_t uncompressed, uint32_t threadCount, const uint8_t assetGuid[16],
		const char* outputPath, ZenTexLogFn log, void* logUser)
	{
		const LogSink sink{ log, logUser };
		if (equirectRgba32f == nullptr || width == 0u || height == 0u || assetGuid == nullptr
			|| outputPath == nullptr || outputPath[0] == '\0')
		{
			sink.Write(2, "texcook: invalid arguments (cube)");
			return 1;
		}
		zen::CubeBuildResult cube{};
		if (!zen::BuildCubeFromEquirectRgba32f(equirectRgba32f, width, height, faceSize, /*generateMips*/ true, cube))
		{
			sink.Write(2, "texcook: equirect->cube conversion failed: %s", outputPath);
			return 8;
		}

		// 既定 = BC6H(UF16)。uncompressed で RGBA16F(A は BC6H に載らない=環境マップは不要)。
		zen::TextureProductFormat cubeFormat{ zen::TextureProductFormat::Bc6HUfloat };
		std::vector<std::byte> cubePixels{};
		if (uncompressed != 0u)
		{
			cubeFormat = zen::TextureProductFormat::Rgba16Float;
			cubePixels = std::move(cube.pixels);
		}
		else
		{
			cubePixels = EncodeCubeBc6H(cube, threadCount);
		}
		if (!zen::WriteTextureCubeProduct(AsU8(outputPath), DecodeGuid(assetGuid),
				cube.faceSize, cube.mipCount, cubeFormat,
				zen::Span<const std::byte>{ cubePixels.data(), cubePixels.size() }))
		{
			sink.Write(2, "texcook: write failed: %s", outputPath);
			return 5;
		}
		sink.Write(0, "texcook: -> %s (cube face=%u mips=%u fmt=%u, %zu bytes, equirect %ux%u)",
			outputPath, cube.faceSize, cube.mipCount, static_cast<uint32_t>(cubeFormat), cubePixels.size(), width, height);
		return 0;
	}
}
