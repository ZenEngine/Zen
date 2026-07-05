#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnCore/Logging/Log.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/TaggedBinaryReader.h>
#include <cstring>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogResMaterial, Info, All);

		// v1 payload(固定 8 スカラ)を既定マテリアルのブロック(32B GpuMaterial)として読む。
		// 旧 cooked が残っている間の後方互換(ソース更新で v2 へ再 cook される)。
		bool ReadLegacyFixedPbr(const TaggedValue& root, std::vector<std::byte>& outBlock, Guid& outAlbedo)
		{
			GpuMaterial record{};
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

			// テクスチャ参照: { Offset(ブロック内 bytes), GuidLow, GuidHigh }。解決は PostLoad。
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

		// ---- v1(固定 PBR)フォールバック: 既定マテリアルのブロックとして読む。 ----
		Guid albedo{};
		if (!ReadLegacyFixedPbr(*root, _paramBlock, albedo))
		{
			return false;
		}
		if (albedo.IsValid())
		{
			// GpuMaterial.albedoTextureIndex(+24)を PostLoad で解決する。
			_textures.push_back(TextureRef{ 24u, albedo });
		}
		return true;
	}

	void ResMaterial::PostLoad(const ResourceInitContext& ctx)
	{
		// 参照テクスチャ Guid → bindless SRV index をパラメータブロックへ書き込む。
		// 被参照テクスチャのロードはコンテナの Imports 宣言経由で汎用ローダが済ませている
		// (ResourceManager::LoadResource ⓪)。ここで未解決なら invalid のまま=定数のみで描き、
		// 後着の RegisterAssetPath 時に applier が本マテリアルを evict → 再ロードで再解決する。
		for (const TextureRef& ref : _textures)
		{
			if (!ref.guid.IsValid())
			{
				continue;
			}
			const uint32_t srv{ ctx.resources.ResolveTextureSrv(ref.guid) };
			if (srv == kInvalidBindlessIndex)
			{
				// どの参照がどの段で落ちているかの一次情報(エディタの Output Log へ転送される)。
				ZEN_LOG(LogResMaterial, Warning,
					u8"テクスチャ未解決: material={MatLow}, texture={TexLow}(パス未登録 or ロード失敗。後着パスで再解決予定)",
					SourceGuid().low, ref.guid.low);
			}
			if (srv != kInvalidBindlessIndex && ref.offsetInBlock + sizeof(uint32_t) <= _paramBlock.size())
			{
				std::memcpy(_paramBlock.data() + ref.offsetInBlock, &srv, sizeof(srv));
			}
		}
	}
}
