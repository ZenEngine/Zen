#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/TaggedBinaryReader.h>
#include <cstring>

namespace zen
{
	namespace
	{
		// 既定マテリアルレイアウト(Renderer 側 GpuMaterial=32B)の v1 互換ミラー。Engine は Renderer を
		// 知らないため、v1 読みに必要なフィールドだけをここで再現する(レイアウトの正は Renderer/GpuMaterial.h。
		// v1 は消えゆく後方互換なので、ずれても新規 cook で v2 になれば影響しない)。
		struct LegacyFixedPbrBlock final
		{
			float baseColor[4]{ 1.0f, 1.0f, 1.0f, 1.0f };
			float roughness{ 0.8f };
			float metallic{ 0.0f };
			uint32_t albedoTextureIndex{ 0xFFFFFFFFu };
			uint32_t normalTextureIndex{ 0xFFFFFFFFu };
		};
		static_assert(sizeof(LegacyFixedPbrBlock) == 32, "既定マテリアルブロックは 32B(GpuMaterial と一致)");

		// v1 payload(固定 8 スカラ)を既定マテリアルレイアウトのブロックとして読む。
		// 旧 cooked が残っている間の後方互換(ソース更新で v2 へ再 cook される)。
		bool ReadLegacyFixedPbr(const TaggedValue& root, std::vector<std::byte>& outBlock, Guid& outAlbedo)
		{
			LegacyFixedPbrBlock record{};
			float f{};
			if (root.TryGetFloat(u8"BaseColorR", f)) { record.baseColor[0] = f; }
			if (root.TryGetFloat(u8"BaseColorG", f)) { record.baseColor[1] = f; }
			if (root.TryGetFloat(u8"BaseColorB", f)) { record.baseColor[2] = f; }
			if (root.TryGetFloat(u8"BaseColorA", f)) { record.baseColor[3] = f; }
			if (root.TryGetFloat(u8"Roughness", f)) { record.roughness = f; }
			if (root.TryGetFloat(u8"Metallic", f)) { record.metallic = f; }

			uint64_t low{ 0 };
			uint64_t high{ 0 };
			(void)root.TryGetUInt(u8"AlbedoTexLow", low);
			(void)root.TryGetUInt(u8"AlbedoTexHigh", high);
			outAlbedo = Guid{ low, high };

			const auto* bytes{ reinterpret_cast<const std::byte*>(&record) };
			outBlock.assign(bytes, bytes + sizeof(record));
			return true;
		}
	}

	ResMaterial ResMaterial::FromParamBlock(const Guid& guid, Span<const std::byte> block)
	{
		ResMaterial asset{};
		asset.SetSourceGuid(guid);
		asset._paramBlock.assign(block.begin(), block.end());
		return asset;
	}

	bool ResMaterial::Serialize(const ResourceLoadContext& ctx)
	{
		const std::optional<TaggedValue> root{ ParseTaggedBinary(ctx.payload) };
		if (!root)
		{
			return false;
		}

		// ---- v2(生成シェーダ): SourceHash + bulk(パラメータブロック / PS DXIL) + テクスチャ表。 ----
		if (const TaggedValue* hash{ root->Field(u8"SourceHash") })
		{
			_sourceHash.assign(reinterpret_cast<const char*>(hash->AsString().c_str()),
				hash->AsString().size());

			uint64_t paramChunk{ 0 };
			uint64_t pixelChunk{ 0 };
			if (!root->TryGetUInt(u8"ParamBlockChunk", paramChunk) ||
				!root->TryGetUInt(u8"PixelShaderChunk", pixelChunk) ||
				paramChunk >= ctx.header.bulkChunks.size() ||
				pixelChunk >= ctx.header.bulkChunks.size())
			{
				return false;
			}
			if (!ReadAssetBulkChunk(ctx.path, ctx.header.bulkChunks[paramChunk], _paramBlock) ||
				!ReadAssetBulkChunk(ctx.path, ctx.header.bulkChunks[pixelChunk], _pixelShader))
			{
				return false;
			}

			// v3: VisBuffer リゾルブ用 PS(任意。旧 cook は空のまま=レガシー描画へフォールバック)。
			uint64_t resolveChunk{ 0 };
			if (root->TryGetUInt(u8"ResolveShaderChunk", resolveChunk)
				&& resolveChunk < ctx.header.bulkChunks.size())
			{
				(void)ReadAssetBulkChunk(ctx.path, ctx.header.bulkChunks[resolveChunk], _resolveShader);
			}

			// テクスチャ参照: { Offset(ブロック内 bytes), GuidLow, GuidHigh }。解決・焼き込みはブリッジ層。
			if (const TaggedValue* textures{ root->Field(u8"Textures") })
			{
				for (const TaggedValue& item : textures->Items())
				{
					uint64_t offset{ 0 };
					uint64_t low{ 0 };
					uint64_t high{ 0 };
					(void)item.TryGetUInt(u8"Offset", offset);
					(void)item.TryGetUInt(u8"GuidLow", low);
					(void)item.TryGetUInt(u8"GuidHigh", high);
					if (offset + sizeof(uint32_t) <= _paramBlock.size())
					{
						_textures.push_back(TextureRef{ static_cast<uint32_t>(offset), Guid{ low, high } });
					}
				}
			}
			return true;
		}

		// ---- v1(固定 PBR)フォールバック: 既定マテリアルレイアウトのブロックとして読む。 ----
		Guid albedo{};
		if (!ReadLegacyFixedPbr(*root, _paramBlock, albedo))
		{
			return false;
		}
		if (albedo.IsValid())
		{
			// albedoTextureIndex(ブロック内 +24)はブリッジ層(MaterialBindingCache)が SRV を焼き込む。
			_textures.push_back(TextureRef{ 24u, albedo });
		}
		return true;
	}
}
