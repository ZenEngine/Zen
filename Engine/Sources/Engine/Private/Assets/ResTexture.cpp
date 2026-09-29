#include <ZnEngine/Assets/ResTexture.h>
#include <ZnTextureCook/TextureProduct.h>
#include <ZnTextureCook/TextureCook.products.generated.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/ProductBlob.h>
#include <cstring>
#include <optional>

namespace zen
{
	ResTexture ResTexture::FromPixels(
		uint32_t width, uint32_t height, rhi::TextureFormat format,
		Span<const std::byte> pixels, const Guid& sourceGuid)
	{
		ResTexture asset{};
		asset.SetSourceGuid(sourceGuid);
		asset._width = width;
		asset._height = height;
		asset._format = format;
		asset._pixels.assign(pixels.begin(), pixels.end());
		return asset;
	}

	bool ResTexture::LoadProduct(ResourceLoadContext& ctx)
	{
		// product blob('ZPRB' + TextureProduct)を直読みする(中間構造体なし)。version 不一致(レイアウト
		// 変更/旧形式)は Open 失敗 = 再 cook 対象。ピクセルは bulk チャンク参照(payload に埋めない)。
		// blob 内 view は持たない(スカラのみ=契約の「型固有の軽い正規化」)ため payload は保持しない。
		const std::optional<ProductView<TextureProduct>> view{
			ProductView<TextureProduct>::Open(ctx.payload.Bytes()) };
		if (!view)
		{
			return false;
		}
		const TextureProduct& product{ view->Root() };
		// ピクセルは mip ごとのチャンク(チャンク pixelChunk + i = mip i)。CAS なら**ピクセルを読まない**(メタデータと
		// 取り出し口だけ)。初期常駐(mip tail)は描画側が GPU のタイリングで決めて非同期に読む。
		const uint32_t chunkCount{ product.mipChunkCount };
		if (chunkCount == 0 || product.pixelChunk + static_cast<size_t>(chunkCount) > ctx.header.bulkChunks.size())
		{
			return false;
		}
		_mipChunks.assign(ctx.header.bulkChunks.begin() + product.pixelChunk,
			ctx.header.bulkChunks.begin() + product.pixelChunk + chunkCount);
		// mip が CAS(内容アドレス)にあれば、その blob をこの世代で開いたまま持つ = 後からの ReadMip が同じ内容を読み、
		// 読み込みが残る間は blob が消えない。ファイル内(旧形式)のチャンクは、再 cook で同じパスが書き換わると
		// 別の世代の内容を読みうるので後から読まない(= ロード時に全 mip を読む)。
		_mipSources.clear();
		bool allCas{ chunkCount > 0 };
		for (const BulkChunkRef& chunk : _mipChunks)
		{
			allCas = allCas && chunk.kind == BulkChunkKind::ContentHash && chunk.rawSize > 0;
		}
		if (allCas && ctx.path != nullptr)
		{
			_mipSources.reserve(chunkCount);
			for (const BulkChunkRef& chunk : _mipChunks)
			{
				std::shared_ptr<AssetChunkSource> source{ AssetChunkSource::OpenCas(ctx.path, chunk) };
				if (!source)
				{
					return false; // ストア欠落 = fail-loud(再 cook で復旧)
				}
				_mipSources.push_back(std::move(source));
			}
		}
		_firstLoadedMip = _mipSources.empty() ? 0u : chunkCount;
		_pixels.clear();
		std::vector<std::byte> mipBytes{};
		for (uint32_t mip{ _firstLoadedMip }; mip < chunkCount; ++mip)
		{
			const bool read{ _mipSources.empty()
				? ReadAssetBulkChunk(ctx.path, _mipChunks[mip], mipBytes)
				: _mipSources[mip]->Read(mipBytes) };
			if (!read || mipBytes.empty())
			{
				return false;
			}
			_pixels.insert(_pixels.end(), mipBytes.begin(), mipBytes.end());
		}
		_width = product.width;
		_height = product.height;
		_mipCount = product.mipCount > 0 ? product.mipCount : 1u; // 旧 cooked(0/1)= mip0 のみ
		_srgb = product.srgb;
		// 範囲外の wire 値は Wrap へ縮退(前方互換ではなく防御。正道は再 cook — blendMode と同じ流儀)。
		_addressMode = product.addressMode <= static_cast<uint8_t>(TextureAddress::Mirror)
			? static_cast<TextureAddress>(product.addressMode) : TextureAddress::Wrap;
		switch (static_cast<TextureProductFormat>(product.format))
		{
		case TextureProductFormat::Bc7Unorm: _format = rhi::TextureFormat::Bc7Rgba_Unorm; break;
		case TextureProductFormat::Bc1Unorm: _format = rhi::TextureFormat::Bc1Rgba_Unorm; break;
		case TextureProductFormat::Bc3Unorm: _format = rhi::TextureFormat::Bc3Rgba_Unorm; break;
		case TextureProductFormat::Bc5Unorm: _format = rhi::TextureFormat::Bc5Rg_Unorm; break;
		// 単チャンネル(R のみ)。BC4 に sRGB SRV は存在しない。
		case TextureProductFormat::Bc4Unorm: _format = rhi::TextureFormat::Bc4R_Unorm; _srgb = false; break;
		// HDR(float ソース)の 2D。BC6H はアルファを持たず、値はリニア(sRGB SRV が存在しない)。
		case TextureProductFormat::Bc6HUfloat: _format = rhi::TextureFormat::Bc6HRgb_Ufloat; _srgb = false; break;
		case TextureProductFormat::Rgba16Float: _format = rhi::TextureFormat::R16G16B16A16_Float; _srgb = false; break;
		default:                             _format = rhi::TextureFormat::R8G8B8A8_Unorm; break;
		}
		return true;
	}

	bool ResTexture::ReadMip(const uint32_t mip, std::vector<std::byte>& outBytes) const
	{
		if (mip >= _mipSources.size())
		{
			return false;
		}
		return _mipSources[mip]->Read(outBytes) && !outBytes.empty();
	}

	bool ResTexture::HasSameMipContent(const ResTexture& other) const noexcept
	{
		if (_mipChunks.size() != other._mipChunks.size())
		{
			return false;
		}
		for (size_t mip{ 0 }; mip < _mipChunks.size(); ++mip)
		{
			const BulkChunkRef& a{ _mipChunks[mip] };
			const BulkChunkRef& b{ other._mipChunks[mip] };
			if (a.kind != b.kind || a.rawSize != b.rawSize)
			{
				return false;
			}
			if (a.kind == BulkChunkKind::ContentHash && std::memcmp(a.hash, b.hash, sizeof(a.hash)) != 0)
			{
				return false;
			}
		}
		return true;
	}
}
