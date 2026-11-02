#include "MeshletProxyAlphaMask.h"

#include <ZnAsset/AssetFile.h>
#include <ZnAsset/ProductBlob.h>
#include <ZnEngine/Assets/Products/MaterialProduct.h>
#include <ZnEngine/Engine.products.generated.h>
#include <ZnMeshCook/MeshCook.products.generated.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnTextureCook/TextureCook.products.generated.h>
#include <ZnTextureCook/TextureProduct.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace zen::test
{
	std::string CookedFileStem(const Guid& guid)
	{
		// cooked のファイル名は C# の Guid.ToString()(16 バイトを Data1 u32 / Data2 u16 / Data3 u16 はリトルエンディアン、残り 8 バイトは並び順で書く)。
		uint8_t b[16]{};
		std::memcpy(b, &guid, sizeof(b));
		char text[37]{};
		std::snprintf(text, sizeof(text), "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", b[3], b[2], b[1], b[0], b[5], b[4], b[7],
			b[6], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
		return text;
	}

	namespace
	{
		struct LoadedProduct final
		{
			std::filesystem::path path{};
			AssetFileHeader header{};
			ProductStorage payload{};
		};

		[[nodiscard]] std::optional<LoadedProduct> LoadProductFile(const std::filesystem::path& file)
		{
			LoadedProduct out{};
			out.path = file;
			const std::u8string path{ out.path.u8string() };
			const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path.c_str()) };
			if (!header || !ReadAssetPayload(path.c_str(), *header, out.payload))
			{
				return std::nullopt;
			}
			out.header = *header;
			return out;
		}

		[[nodiscard]] std::optional<LoadedProduct> LoadProduct(const std::filesystem::path& cookedDir, const Guid& guid)
		{
			const std::string name{ CookedFileStem(guid) };
			return LoadProductFile(cookedDir / (std::u8string{ reinterpret_cast<const char8_t*>(name.c_str()) } + u8".znasset"));
		}

		[[nodiscard]] bool ReadChunk(const LoadedProduct& product, const uint32_t chunk, std::vector<std::byte>& bytes)
		{
			if (chunk >= product.header.bulkChunks.size())
			{
				return false;
			}
			const std::u8string path{ product.path.u8string() };
			return ReadAssetBulkChunk(path.c_str(), product.header.bulkChunks[chunk], bytes);
		}

		// RGB565 → RGB8。
		void Unpack565(const uint16_t c, uint8_t rgb[3])
		{
			const uint32_t r{ (c >> 11) & 31u }, g{ (c >> 5) & 63u }, b{ c & 31u };
			rgb[0] = static_cast<uint8_t>((r << 3) | (r >> 2));
			rgb[1] = static_cast<uint8_t>((g << 2) | (g >> 4));
			rgb[2] = static_cast<uint8_t>((b << 3) | (b >> 2));
		}

		// BC1 の色ブロック(8 バイト)。bc1Alpha = BC1 単体(c0 ≤ c1 で 3 色 + 透明)、false = BC3 の色部(常に 4 色)。
		void DecodeColorBlock(const uint8_t* block, const bool bc1Alpha, uint8_t out[16][4])
		{
			uint16_t c0{}, c1{};
			std::memcpy(&c0, block, 2);
			std::memcpy(&c1, block + 2, 2);
			uint8_t palette[4][4]{};
			Unpack565(c0, palette[0]);
			Unpack565(c1, palette[1]);
			palette[0][3] = palette[1][3] = 255;
			if (c0 > c1 || !bc1Alpha)
			{
				for (uint32_t k = 0; k < 3; ++k)
				{
					palette[2][k] = static_cast<uint8_t>((2u * palette[0][k] + palette[1][k]) / 3u);
					palette[3][k] = static_cast<uint8_t>((palette[0][k] + 2u * palette[1][k]) / 3u);
				}
				palette[2][3] = palette[3][3] = 255;
			}
			else
			{
				for (uint32_t k = 0; k < 3; ++k)
				{
					palette[2][k] = static_cast<uint8_t>((palette[0][k] + palette[1][k]) / 2u);
					palette[3][k] = 0;
				}
				palette[2][3] = 255;
				palette[3][3] = 0;
			}
			uint32_t indices{};
			std::memcpy(&indices, block + 4, 4);
			for (uint32_t i = 0; i < 16; ++i)
			{
				std::memcpy(out[i], palette[(indices >> (2 * i)) & 3u], 4);
			}
		}

		// BC4 の 1 成分(8 バイト)→ 16 値。
		void DecodeSingleChannel(const uint8_t* block, uint8_t out[16])
		{
			const uint32_t a0{ block[0] }, a1{ block[1] };
			uint8_t palette[8]{ static_cast<uint8_t>(a0), static_cast<uint8_t>(a1) };
			if (a0 > a1)
			{
				for (uint32_t i = 1; i < 7; ++i)
				{
					palette[i + 1] = static_cast<uint8_t>(((7u - i) * a0 + i * a1) / 7u);
				}
			}
			else
			{
				for (uint32_t i = 1; i < 5; ++i)
				{
					palette[i + 1] = static_cast<uint8_t>(((5u - i) * a0 + i * a1) / 5u);
				}
				palette[6] = 0;
				palette[7] = 255;
			}
			uint64_t bits{ 0 };
			for (uint32_t i = 0; i < 6; ++i)
			{
				bits |= static_cast<uint64_t>(block[2 + i]) << (8 * i);
			}
			for (uint32_t i = 0; i < 16; ++i)
			{
				out[i] = palette[(bits >> (3 * i)) & 7u];
			}
		}
	}

	bool DecodeTextureBlock(const uint32_t format, const uint8_t* block, uint8_t out[16][4])
	{
		switch (static_cast<TextureProductFormat>(format))
		{
		case TextureProductFormat::Bc1Unorm:
			DecodeColorBlock(block, true, out);
			return true;
		case TextureProductFormat::Bc3Unorm:
		{
			uint8_t alpha[16]{};
			DecodeSingleChannel(block, alpha);
			DecodeColorBlock(block + 8, false, out);
			for (uint32_t i = 0; i < 16; ++i)
			{
				out[i][3] = alpha[i];
			}
			return true;
		}
		case TextureProductFormat::Bc4Unorm:
		{
			uint8_t r[16]{};
			DecodeSingleChannel(block, r);
			for (uint32_t i = 0; i < 16; ++i)
			{
				out[i][0] = r[i];
				out[i][1] = out[i][2] = 0;
				out[i][3] = 255;
			}
			return true;
		}
		case TextureProductFormat::Bc5Unorm:
		{
			uint8_t r[16]{}, g[16]{};
			DecodeSingleChannel(block, r);
			DecodeSingleChannel(block + 8, g);
			for (uint32_t i = 0; i < 16; ++i)
			{
				out[i][0] = r[i];
				out[i][1] = g[i];
				out[i][2] = 0;
				out[i][3] = 255;
			}
			return true;
		}
		default:
			return false;
		}
	}

	bool ProxyAlphaMask::Passes(const float u, const float v, const float vertexAlpha) const
	{
		float value{ multiplyVertexAlpha ? scale * vertexAlpha : scale };
		if (!values.empty())
		{
			const auto address = [&](float t, const uint32_t size)
			{
				if (addressMode == 1)
				{
					t = std::clamp(t, 0.0f, 1.0f);
				}
				else if (addressMode == 2)
				{
					const float m{ std::fmod(std::abs(t), 2.0f) };
					t = m > 1.0f ? 2.0f - m : m;
				}
				else
				{
					t -= std::floor(t);
				}
				return std::min(size - 1, static_cast<uint32_t>(t * static_cast<float>(size)));
			};
			const uint32_t x{ address(u, width) };
			const uint32_t y{ address(v, height) };
			value *= static_cast<float>(values[size_t{ y } * width + x]) / 255.0f;
		}
		return value >= clip;
	}

	std::vector<Guid> LoadMeshDefaultMaterials(const std::filesystem::path& cookedDir, const Guid& mesh)
	{
		const std::string name{ CookedFileStem(mesh) };
		return LoadMeshDefaultMaterialsFromFile(cookedDir / (std::u8string{ reinterpret_cast<const char8_t*>(name.c_str()) } + u8".znasset"));
	}

	std::vector<Guid> LoadMeshDefaultMaterialsFromFile(const std::filesystem::path& file)
	{
		const std::optional<LoadedProduct> product{ LoadProductFile(file) };
		if (!product)
		{
			return {};
		}
		const std::optional<ProductView<MeshProduct>> view{ ProductView<MeshProduct>::Open(product->payload.Bytes()) };
		if (!view)
		{
			return {};
		}
		const Span<const Guid> materials{ view->Resolve(view->Root().defaultMaterials) };
		return std::vector<Guid>(materials.begin(), materials.end());
	}

	ProxyMaterial LoadProxyMaterial(const std::filesystem::path& cookedDir, const Guid& material, const uint32_t maxMaskSize)
	{
		ProxyMaterial out{};
		const std::optional<LoadedProduct> instance{ LoadProduct(cookedDir, material) };
		if (!instance)
		{
			out.note = "マテリアルが cooked に無い(" + CookedFileStem(material) + ")";
			return out;
		}
		const std::optional<ProductView<MaterialProduct>> instanceView{ ProductView<MaterialProduct>::Open(instance->payload.Bytes()) };
		if (!instanceView)
		{
			out.note = "マテリアルの product を開けない";
			return out;
		}
		// インスタンスなら根の表・ブレンド・式を使い、自分の上書きを当てる。
		std::optional<LoadedProduct> rootStorage{};
		std::optional<ProductView<MaterialProduct>> rootView{};
		const MaterialProduct& self{ instanceView->Root() };
		if (self.instanceRoot.IsValid())
		{
			rootStorage = LoadProduct(cookedDir, self.instanceRoot);
			if (rootStorage)
			{
				rootView = ProductView<MaterialProduct>::Open(rootStorage->payload.Bytes());
			}
			if (!rootView)
			{
				out.note = "インスタンスの根を開けない";
				return out;
			}
		}
		const ProductView<MaterialProduct>& view{ rootView ? *rootView : *instanceView };
		const LoadedProduct& rootProduct{ rootStorage ? *rootStorage : *instance };
		const MaterialProduct& root{ view.Root() };
		if (root.blendMode != static_cast<uint8_t>(MaterialBlendMode::Masked))
		{
			out.kind = ProxyMaterialKind::Opaque;
			return out;
		}
		const Span<const MaterialProductRtSource> rt{ view.Resolve(root.rtSources) };
		if (rt.size() <= kMaterialRtSourceClipValue)
		{
			out.kind = ProxyMaterialKind::MaskedUnanalyzed;
			out.note = "マスクの所在の表が無い";
			return out;
		}
		// glTF の取り込み(GltfMaterialGraph.cs)のマスクは BaseColor テクスチャの A × 頂点カラーの A(COLOR_0 を使うとき)。
		// cook の解析は 2026-11-01(§60)から頂点カラーの項を受ける(vertexColor = 1)。それより前の cooked では解析に通っていないので、
		// 解析が通らず「BaseColor」という名前のテクスチャを持つものを、この取り込みの形として読む(推定。アルファの係数 ≠ 1 の取り込みは
		// 定数に畳まれて product から読めないので 1 とみなす)。
		MaterialProductRtSource assumed{};
		bool assumedShape{ false };
		if (rt[kMaterialRtSourceOpacity].status == 0)
		{
			const Span<const MaterialProductTexture> textures{ view.Resolve(root.textures) };
			for (size_t i = 0; i < textures.size() && i < 0xFF; ++i)
			{
				if (view.Resolve(textures[i].name) == std::u8string_view{ u8"BaseColor" })
				{
					assumed.status = 1;
					assumed.textureIndex = static_cast<uint8_t>(i);
					assumed.textureChannel = 3;
					assumed.uvSet = 0;
					assumedShape = true;
					break;
				}
			}
			if (!assumedShape)
			{
				out.kind = ProxyMaterialKind::MaskedUnanalyzed;
				out.note = "マスクの式が解析できない形";
				return out;
			}
		}
		// パラメータブロック(根の既定値)にインスタンスの値の上書きを当てる。
		std::vector<std::byte> block{};
		if (!ReadChunk(rootProduct, root.paramBlockChunk, block))
		{
			out.note = "パラメータブロックを読めない";
			return out;
		}
		const Span<const MaterialProductParameter> parameters{ view.Resolve(root.parameters) };
		if (self.instanceRoot.IsValid())
		{
			for (const MaterialProductValueOverride& o : instanceView->Resolve(self.valueOverrides))
			{
				for (const MaterialProductParameter& p : parameters)
				{
					if (p.parameterId == o.parameterId)
					{
						const float values[4]{ o.x, o.y, o.z, o.w };
						const uint32_t count{ std::min<uint32_t>(o.componentCount, p.componentCount) };
						if (p.offsetInBlock + count * 4 <= block.size())
						{
							std::memcpy(block.data() + p.offsetInBlock, values, count * 4);
						}
					}
				}
			}
		}
		const auto parameterValue = [&](const Guid& id, const uint8_t component, float& value)
		{
			for (const MaterialProductParameter& p : parameters)
			{
				if (p.parameterId == id && component < p.componentCount && p.offsetInBlock + (component + 1u) * 4 <= block.size())
				{
					std::memcpy(&value, block.data() + p.offsetInBlock + component * 4, 4);
					return true;
				}
			}
			return false;
		};
		const MaterialProductRtSource& opacity{ assumedShape ? assumed : rt[kMaterialRtSourceOpacity] };
		const MaterialProductRtSource& clip{ rt[kMaterialRtSourceClipValue] };
		ProxyAlphaMask mask{};
		mask.multiplyVertexAlpha = assumedShape || opacity.vertexColor != 0;
		mask.uvSet = opacity.uvSet;
		mask.scale = opacity.constantScale.GetX();
		if (opacity.factorComponentCount > 0)
		{
			float factor{ 1.0f };
			if (parameterValue(opacity.factorParameterId, opacity.factorComponent, factor))
			{
				mask.scale *= factor;
			}
		}
		mask.clip = root.opacityMaskClipValue;
		if (clip.status != 0 && clip.factorComponentCount > 0)
		{
			float value{ mask.clip };
			if (parameterValue(clip.factorParameterId, clip.factorComponent, value))
			{
				mask.clip = value * clip.constantScale.GetX();
			}
		}
		if (opacity.textureIndex != 0xFF)
		{
			const Span<const MaterialProductTexture> textures{ view.Resolve(root.textures) };
			if (opacity.textureIndex >= textures.size())
			{
				out.note = "マスクのテクスチャの index が表の外";
				return out;
			}
			Guid textureGuid{ textures[opacity.textureIndex].texture };
			if (self.instanceRoot.IsValid())
			{
				for (const MaterialProductTextureOverride& o : instanceView->Resolve(self.textureOverrides))
				{
					if (o.parameterId == textures[opacity.textureIndex].parameterId)
					{
						textureGuid = o.texture;
					}
				}
			}
			const std::optional<LoadedProduct> texture{ LoadProduct(cookedDir, textureGuid) };
			const std::optional<ProductView<TextureProduct>> textureView{ texture ? ProductView<TextureProduct>::Open(texture->payload.Bytes())
				: std::nullopt };
			if (!textureView)
			{
				out.note = "マスクのテクスチャを開けない";
				return out;
			}
			const TextureProduct& t{ textureView->Root() };
			const uint8_t textureOverride{ textures[opacity.textureIndex].addressOverride };
			mask.addressMode = textureOverride != 0 ? static_cast<uint8_t>(textureOverride - 1) : t.addressMode;
			uint32_t mip{ 0 };
			while (mip + 1 < t.mipCount && std::max(t.width >> mip, t.height >> mip) > maxMaskSize)
			{
				++mip;
			}
			const uint32_t w{ std::max(1u, t.width >> mip) };
			const uint32_t h{ std::max(1u, t.height >> mip) };
			std::vector<std::byte> pixels{};
			if (!ReadChunk(*texture, t.pixelChunk + mip, pixels))
			{
				out.note = "マスクのテクスチャの mip を読めない";
				return out;
			}
			out.note = std::string{ assumedShape ? "取り込みの形(BaseColor.A × 頂点カラー.A)と推定・" : (opacity.vertexColor != 0 ? "× 頂点カラー.A・" : "") } + "形式 " + std::to_string(t.format) + "・" + std::to_string(w) + "x" + std::to_string(h) + "・成分 " + std::to_string(opacity.textureChannel);
			mask.width = w;
			mask.height = h;
			mask.values.assign(size_t{ w } * h, 255);
			const uint32_t channel{ std::min<uint32_t>(opacity.textureChannel, 3u) };
			if (t.format == static_cast<uint32_t>(TextureProductFormat::Rgba8Unorm))
			{
				if (pixels.size() < size_t{ w } * h * 4)
				{
					out.note += "・画素が足りない";
					return out;
				}
				for (size_t i = 0; i < size_t{ w } * h; ++i)
				{
					mask.values[i] = static_cast<uint8_t>(pixels[i * 4 + channel]);
				}
			}
			else
			{
				const uint32_t blockBytes{ (t.format == static_cast<uint32_t>(TextureProductFormat::Bc1Unorm)
					|| t.format == static_cast<uint32_t>(TextureProductFormat::Bc4Unorm)) ? 8u : 16u };
				const uint32_t bw{ (w + 3) / 4 };
				const uint32_t bh{ (h + 3) / 4 };
				if (pixels.size() < size_t{ bw } * bh * blockBytes)
				{
					out.note += "・画素が足りない";
					return out;
				}
				uint8_t decoded[16][4]{};
				for (uint32_t by = 0; by < bh; ++by)
				{
					for (uint32_t bx = 0; bx < bw; ++bx)
					{
						const uint8_t* src{ reinterpret_cast<const uint8_t*>(pixels.data()) + (size_t{ by } * bw + bx) * blockBytes };
						if (!DecodeTextureBlock(t.format, src, decoded))
						{
							out.note += "・展開できない形式";
							return out;
						}
						for (uint32_t i = 0; i < 16; ++i)
						{
							const uint32_t x{ bx * 4 + (i & 3u) };
							const uint32_t y{ by * 4 + (i >> 2) };
							if (x < w && y < h)
							{
								mask.values[size_t{ y } * w + x] = decoded[i][channel];
							}
						}
					}
				}
			}
		}
		else
		{
			out.note = "テクスチャ項なし(定数のマスク)";
		}
		out.kind = ProxyMaterialKind::Masked;
		out.mask = std::move(mask);
		return out;
	}
}
