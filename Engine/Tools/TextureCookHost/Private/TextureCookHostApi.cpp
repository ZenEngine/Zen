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
#include <climits>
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

	// 品質(0..1)→ bc7e のプリセット。1 = 従来の既定(bc7e_compress_block_params_init)で、下げるほど速い段へ落とす。
	// 既定より遅い段(slow 以降)は割り当てない: アセットの既定値が 1 なので、割り当てると全テクスチャの cook が
	// 黙って何倍も遅くなる。
	void InitBc7Params(ispc::bc7e_compress_block_params& params, float quality)
	{
		constexpr bool kPerceptual{ false };
		if (quality >= 0.875f) { ispc::bc7e_compress_block_params_init(&params, kPerceptual); }
		else if (quality >= 0.625f) { ispc::bc7e_compress_block_params_init_basic(&params, kPerceptual); }
		else if (quality >= 0.375f) { ispc::bc7e_compress_block_params_init_fast(&params, kPerceptual); }
		else if (quality >= 0.125f) { ispc::bc7e_compress_block_params_init_veryfast(&params, kPerceptual); }
		else { ispc::bc7e_compress_block_params_init_ultrafast(&params, kPerceptual); }
	}

	[[nodiscard]] std::vector<std::byte> EncodeBc7(
		const uint8_t* rgba, uint32_t width, uint32_t height, uint32_t threadCount, float quality)
	{
		std::call_once(g_bc7eInit, []() { ispc::bc7e_compress_block_init(); });
		ispc::bc7e_compress_block_params params{};
		InitBc7Params(params, quality);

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

	// ---- BC1 の 1bit アルファ(punch-through) ----
	// ispc_texcomp の BC1 は不透明 4 色モードしか出さない。透明ピクセルを含むブロックだけ、ここで 3 色モード
	// (color0 <= color1。index 3 = 透明)へ符号化し直す。端点は不透明ピクセルの RGB 包囲箱(カットアウトの縁は
	// 色数が少ないので十分)。アルファは 128 で二値化する(下位 mip は平均でアルファが中間値になる)。
	constexpr uint8_t kPunchThroughAlpha{ 128u };

	[[nodiscard]] uint16_t PackRgb565(const uint8_t rgb[3])
	{
		return static_cast<uint16_t>(((rgb[0] >> 3) << 11) | ((rgb[1] >> 2) << 5) | (rgb[2] >> 3));
	}

	void UnpackRgb565(uint16_t color, int32_t out[3])
	{
		const int32_t r{ (color >> 11) & 31 };
		const int32_t g{ (color >> 5) & 63 };
		const int32_t b{ color & 31 };
		out[0] = (r << 3) | (r >> 2);
		out[1] = (g << 2) | (g >> 4);
		out[2] = (b << 3) | (b >> 2);
	}

	// block = 4x4 RGBA8(行優先 16 ピクセル)。透明ピクセルが無ければ false(呼び出し側は ispc の結果を使う)。
	[[nodiscard]] bool EncodeBc1PunchThroughBlock(const uint8_t block[64], uint8_t out[8])
	{
		uint8_t lo[3]{ 255u, 255u, 255u };
		uint8_t hi[3]{ 0u, 0u, 0u };
		uint32_t opaque{ 0 };
		for (uint32_t i{ 0 }; i < 16u; ++i)
		{
			const uint8_t* p{ block + i * 4u };
			if (p[3] < kPunchThroughAlpha)
			{
				continue;
			}
			++opaque;
			for (uint32_t c{ 0 }; c < 3u; ++c)
			{
				lo[c] = std::min(lo[c], p[c]);
				hi[c] = std::max(hi[c], p[c]);
			}
		}
		if (opaque == 16u)
		{
			return false;
		}
		if (opaque == 0u)
		{
			lo[0] = lo[1] = lo[2] = 0u;
			hi[0] = hi[1] = hi[2] = 0u;
		}
		uint16_t color0{ PackRgb565(lo) };
		uint16_t color1{ PackRgb565(hi) };
		if (color0 > color1)
		{
			std::swap(color0, color1); // 3 色モードの条件(color0 <= color1)。成分ごとの min/max でも 565 の大小は逆転し得る
		}
		int32_t palette[3][3]{};
		UnpackRgb565(color0, palette[0]);
		UnpackRgb565(color1, palette[1]);
		for (uint32_t c{ 0 }; c < 3u; ++c)
		{
			palette[2][c] = (palette[0][c] + palette[1][c]) / 2;
		}
		uint32_t indices{ 0 };
		for (uint32_t i{ 0 }; i < 16u; ++i)
		{
			const uint8_t* p{ block + i * 4u };
			uint32_t best{ 3u };
			if (p[3] >= kPunchThroughAlpha)
			{
				int32_t bestError{ INT32_MAX };
				for (uint32_t k{ 0 }; k < 3u; ++k)
				{
					int32_t error{ 0 };
					for (uint32_t c{ 0 }; c < 3u; ++c)
					{
						const int32_t d{ static_cast<int32_t>(p[c]) - palette[k][c] };
						error += d * d;
					}
					if (error < bestError)
					{
						bestError = error;
						best = k;
					}
				}
			}
			indices |= best << (i * 2u);
		}
		out[0] = static_cast<uint8_t>(color0 & 0xFFu);
		out[1] = static_cast<uint8_t>(color0 >> 8);
		out[2] = static_cast<uint8_t>(color1 & 0xFFu);
		out[3] = static_cast<uint8_t>(color1 >> 8);
		std::memcpy(out + 4, &indices, sizeof(indices));
		return true;
	}

	// ispc_texcomp(BC1/BC3/BC4/BC5)。dst は blocksX*blocksY*blockBytes(BC1・BC4=8 / BC3・BC5=16)。
	// ブロック行の区間ごとに部分サーフェス(ptr/height をずらす)で呼ぶ = 出力は行優先で連続。
	// bc1PunchThrough: BC1 で透明ピクセルを含むブロックを 1bit アルファへ符号化し直す。
	[[nodiscard]] std::vector<std::byte> EncodeIspc(
		zen::TextureProductFormat format, const uint8_t* rgba, uint32_t width, uint32_t height, uint32_t threadCount,
		bool bc1PunchThrough = false)
	{
		const uint32_t padW{ (width + 3u) & ~3u };
		const uint32_t padH{ (height + 3u) & ~3u };
		const uint32_t blocksX{ padW / 4u };
		const uint32_t blocksY{ padH / 4u };
		const std::vector<uint8_t> padded{ PadRgba(rgba, width, height, padW, padH) };

		const uint32_t blockBytes{ (format == zen::TextureProductFormat::Bc1Unorm
			|| format == zen::TextureProductFormat::Bc4Unorm) ? 8u : 16u };
		std::vector<std::byte> blocks(static_cast<size_t>(blocksX) * blocksY * blockBytes);

		std::vector<uint8_t> rg{}; // BC5 用 RG8(16bit/pixel)/ BC4 用 R8(8bit/pixel)
		const uint8_t* surfacePtr{ padded.data() };
		uint32_t stride{ padW * 4u };
		if (format == zen::TextureProductFormat::Bc4Unorm)
		{
			rg.resize(static_cast<size_t>(padW) * padH);
			for (size_t i{ 0 }, n{ static_cast<size_t>(padW) * padH }; i < n; ++i)
			{
				rg[i] = padded[i * 4u];
			}
			surfacePtr = rg.data();
			stride = padW;
		}
		else if (format == zen::TextureProductFormat::Bc5Unorm)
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
				case zen::TextureProductFormat::Bc4Unorm: CompressBlocksBC4(&surface, dst); break;
				case zen::TextureProductFormat::Bc5Unorm: CompressBlocksBC5(&surface, dst); break;
				default: break;
				}
				if (format == zen::TextureProductFormat::Bc1Unorm && bc1PunchThrough)
				{
					uint8_t block[64];
					for (uint32_t by{ beginRow }; by < endRow; ++by)
					{
						for (uint32_t bx{ 0 }; bx < blocksX; ++bx)
						{
							for (uint32_t py{ 0 }; py < 4u; ++py)
							{
								std::memcpy(block + py * 16u,
									padded.data() + (static_cast<size_t>(by * 4u + py) * padW + bx * 4u) * 4u, 16u);
							}
							uint8_t* out{ reinterpret_cast<uint8_t*>(blocks.data())
								+ (static_cast<size_t>(by) * blocksX + bx) * 8u };
							uint8_t encoded[8];
							if (EncodeBc1PunchThroughBlock(block, encoded))
							{
								std::memcpy(out, encoded, sizeof(encoded));
							}
						}
					}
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

	// アルファの種類。不透明 → BC1 / 0 と 255 だけ(カットアウト)→ BC1 の 1bit アルファ / 中間値あり → BC3。
	enum class AlphaKind : uint8_t
	{
		Opaque,
		Binary,
		Gradient,
	};

	[[nodiscard]] AlphaKind ClassifyAlpha(const uint8_t* rgba, uint32_t width, uint32_t height)
	{
		AlphaKind kind{ AlphaKind::Opaque };
		for (size_t i{ 0 }, n{ static_cast<size_t>(width) * height }; i < n; ++i)
		{
			const uint8_t alpha{ rgba[i * 4u + 3u] };
			if (alpha == 255u)
			{
				continue;
			}
			if (alpha != 0u)
			{
				return AlphaKind::Gradient; // 1 つでも中間値があれば確定
			}
			kind = AlphaKind::Binary;
		}
		return kind;
	}

	// 長辺が maxSize 以下になる最初の mip の番号(0 = 縮めない)。mip チェーンの先頭を落とす = 焼く前のダウンスケール。
	[[nodiscard]] uint32_t FirstMipWithin(uint32_t width, uint32_t height, uint32_t maxSize)
	{
		uint32_t skip{ 0 };
		if (maxSize != 0u)
		{
			while (std::max(width, height) > maxSize && (width > 1u || height > 1u))
			{
				width = std::max(1u, width >> 1);
				height = std::max(1u, height >> 1);
				++skip;
			}
		}
		return skip;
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
		desc.compressionQuality = 1.0f; // 旧サイズの呼び出し側(この欄を持たない)= 既定の品質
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
		const float quality{ std::clamp(desc.compressionQuality, 0.0f, 1.0f) };
		// 焼く前のダウンスケールは「mip チェーンの先頭を落とす」で実現する(縮小フィルタ = mip 生成と同じもの)。
		const uint32_t skipMips{ FirstMipWithin(width, height, desc.maxSize) };
		const bool wantsMips{ desc.mipGen != ZenTextureMipGen_None };

		// ---- HDR: float ソース + compression=hdr は BC6H(UF16)へ焼く。 ----
		// ここだけ RGBA8 を経由しない(8bit へ落とすと HDR を保つ意味が無くなる)。
		if (compression == ZenTextureCompression_Hdr && IsFloatSource(sourceFormat))
		{
			const std::vector<float> hdrPixels{ SourceToRgba32f(pixels, width, height, sourceFormat) };
			// ダウンスケールが要るなら、mip 無し指定でもチェーンは作る(落とす先頭ぶんが縮小そのもの)。
			const std::vector<zen::MipLevelRgba32F> hdrChain{ zen::BuildMipChainRgba32f(
				zen::Span<const float>{ hdrPixels.data(), hdrPixels.size() }, width, height,
				(wantsMips || skipMips != 0u) ? zen::MipGenMode::Average : zen::MipGenMode::None) };
			if (hdrChain.size() <= skipMips)
			{
				sink.Write(2, "texcook: hdr mip chain build failed");
				return 4;
			}
			const size_t hdrEnd{ wantsMips ? hdrChain.size() : static_cast<size_t>(skipMips) + 1u };
			std::vector<std::byte> hdrCooked{};
			for (size_t i{ skipMips }; i < hdrEnd; ++i)
			{
				const zen::MipLevelRgba32F& level{ hdrChain[i] };
				AppendBytes(hdrCooked, EncodeBc6H2D(level.pixels.data(), level.width, level.height, threads));
			}
			// BC6H はアルファを持たず、値はリニア(sRGB SRV は存在しない)。
			if (!zen::WriteTextureProduct(AsU8(outputPath), guid, hdrChain[skipMips].width, hdrChain[skipMips].height,
					static_cast<uint32_t>(hdrEnd - skipMips), zen::TextureProductFormat::Bc6HUfloat,
					/*srgb*/ false, addressMode,
					zen::Span<const std::byte>{ hdrCooked.data(), hdrCooked.size() }))
			{
				sink.Write(2, "texcook: write failed: %s", outputPath);
				return 5;
			}
			sink.Write(0, "texcook: -> %s (%ux%u mips=%zu, cookedFormat=%u srgb=0 mipgen=%s, %zu bytes, src=%u)",
				outputPath, hdrChain[skipMips].width, hdrChain[skipMips].height, hdrEnd - skipMips,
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
		// Flip Green Channel: mip 生成・圧縮より前に G を反転する(以降の全 mip・全形式に効く)。
		if (desc.flipGreenChannel != 0u)
		{
			if (converted.empty())
			{
				const auto* source{ reinterpret_cast<const uint8_t*>(pixels) };
				converted.assign(source, source + static_cast<size_t>(width) * height * 4u);
			}
			for (size_t i{ 1 }; i < converted.size(); i += 4u)
			{
				converted[i] = static_cast<uint8_t>(255u - converted[i]);
			}
		}
		const uint8_t* rgba{ converted.empty() ? reinterpret_cast<const uint8_t*>(pixels) : converted.data() };

		// フォーマット選択: forceRgba8 は明示 override(テスト用)。それ以外は compression で決める:
		//   normalmap→BC5 / grayscale→BC4 / uncompressed→RGBA8 / hdr・他→BC7 /
		//   basecolor→BC1(不透明・0/255 のカットアウトは 1bit アルファ) or BC3(中間アルファ) /
		//   packedmask→BC1(不透明) or BC3(A が 255 以外を含む)。
		// packedmask の A はデータなので 1bit アルファにしない(BC1 の透明テクセルは RGB が 0 で読める = RGB が壊れる)。
		// フォーマットは mip0 で決める(mip 間で変えない = 1 テクスチャ 1 フォーマット)。
		zen::TextureProductFormat cookedFormat{ zen::TextureProductFormat::Bc7Unorm };
		bool hasAlpha{ false };
		bool hasAlphaEvaluated{ false };
		bool bc1PunchThrough{ false };
		if (desc.forceRgba8 != 0u || compression == ZenTextureCompression_Uncompressed)
		{
			cookedFormat = zen::TextureProductFormat::Rgba8Unorm;
		}
		else if (compression == ZenTextureCompression_NormalMap)
		{
			cookedFormat = zen::TextureProductFormat::Bc5Unorm;
		}
		else if (compression == ZenTextureCompression_Grayscale)
		{
			cookedFormat = zen::TextureProductFormat::Bc4Unorm;
		}
		else if (compression == ZenTextureCompression_Hdr)
		{
			// float ソースなら上の BC6H 経路で処理済み。ここへ来るのは 8/16bit 整数ソースに HDR 役割が
			// 付いている場合で、値域が 0..1 しか無いので BC7 が妥当。
			cookedFormat = zen::TextureProductFormat::Bc7Unorm;
		}
		else // basecolor / packedmask: RGB(A)。sRGB は srgb 側(basecolor のみ)で決まる。
		{
			const AlphaKind alpha{ ClassifyAlpha(rgba, width, height) };
			hasAlpha = alpha != AlphaKind::Opaque;
			hasAlphaEvaluated = true;
			bc1PunchThrough = alpha == AlphaKind::Binary && compression == ZenTextureCompression_BaseColor;
			cookedFormat = (hasAlpha && !bc1PunchThrough)
				? zen::TextureProductFormat::Bc3Unorm : zen::TextureProductFormat::Bc1Unorm;
		}

		// mip チェーン(Foliage.md M2)。none = mip0 のみ(従来)。
		// カバレッジ保存はアルファ付きのときだけ意味がある(不透明 = 平均に縮退)。
		zen::MipChainOptions mipOptions{};
		// ダウンスケールが要るなら、mip 無し指定でもチェーンは作る(落とす先頭ぶんが縮小そのもの)。
		mipOptions.mode = desc.mipGen == ZenTextureMipGen_None
			? (skipMips != 0u ? zen::MipGenMode::Average : zen::MipGenMode::None)
			: desc.mipGen == ZenTextureMipGen_Coverage ? zen::MipGenMode::PreserveAlphaCoverage : zen::MipGenMode::Average;
		if (mipOptions.mode == zen::MipGenMode::PreserveAlphaCoverage)
		{
			if (!hasAlphaEvaluated)
			{
				hasAlpha = ClassifyAlpha(rgba, width, height) != AlphaKind::Opaque; // 走査は 1 回だけ(上で済んでいれば再利用)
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
		if (mipChain.size() <= skipMips)
		{
			sink.Write(2, "texcook: mip chain build failed");
			return 4;
		}
		const size_t mipEnd{ wantsMips ? mipChain.size() : static_cast<size_t>(skipMips) + 1u };

		// 各 mip を同じコーデックで圧縮して連結(D3D12 サブリソース順 = mip 0..N-1。BC は 4 未満の mip も 1 ブロック)。
		std::vector<std::byte> cookedPixels{};
		for (size_t mipIndex{ skipMips }; mipIndex < mipEnd; ++mipIndex)
		{
			const zen::MipLevelRgba8& level{ mipChain[mipIndex] };
			switch (cookedFormat)
			{
			case zen::TextureProductFormat::Rgba8Unorm:
				cookedPixels.insert(cookedPixels.end(),
					reinterpret_cast<const std::byte*>(level.pixels.data()),
					reinterpret_cast<const std::byte*>(level.pixels.data() + level.pixels.size()));
				break;
			case zen::TextureProductFormat::Bc7Unorm:
				AppendBytes(cookedPixels, EncodeBc7(level.pixels.data(), level.width, level.height, threads, quality));
				break;
			default:
				AppendBytes(cookedPixels, EncodeIspc(
					cookedFormat, level.pixels.data(), level.width, level.height, threads, bc1PunchThrough));
				break;
			}
		}
		const uint32_t mipCount{ static_cast<uint32_t>(mipEnd - skipMips) };
		const uint32_t cookedWidth{ mipChain[skipMips].width };
		const uint32_t cookedHeight{ mipChain[skipMips].height };
		// BC4 に sRGB SRV は存在しない(単チャンネルはデータ)。
		const bool cookedSrgb{ srgb && cookedFormat != zen::TextureProductFormat::Bc4Unorm };

		if (!zen::WriteTextureProduct(AsU8(outputPath), guid, cookedWidth, cookedHeight, mipCount, cookedFormat, cookedSrgb,
				addressMode, zen::Span<const std::byte>{ cookedPixels.data(), cookedPixels.size() }))
		{
			sink.Write(2, "texcook: write failed: %s", outputPath);
			return 5;
		}
		sink.Write(0, "texcook: -> %s (%ux%u mips=%u, cookedFormat=%u srgb=%d mipgen=%u, %zu bytes)",
			outputPath, cookedWidth, cookedHeight, mipCount, static_cast<uint32_t>(cookedFormat), cookedSrgb ? 1 : 0,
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
