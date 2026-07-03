#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnAsset/TaggedBinaryReader.h>

namespace zen
{
	bool ResMaterial::Serialize(const ResourceLoadContext& ctx)
	{
		// payload は C# MaterialCooker が出力した CookedMaterial の tagged binary(ZTBS)。自分で parse して名前で引く。
		const std::optional<TaggedValue> root{ ParseTaggedBinary(ctx.payload) };
		if (!root)
		{
			return false;
		}

		// 欠落フィールドは GpuMaterial の既定のまま(cooker は OmitDefaultValues=false で全フィールド出力)。
		float f{};
		if (root->TryGetFloat(u8"BaseColorR", f)) { _record.baseColor[0] = f; }
		if (root->TryGetFloat(u8"BaseColorG", f)) { _record.baseColor[1] = f; }
		if (root->TryGetFloat(u8"BaseColorB", f)) { _record.baseColor[2] = f; }
		if (root->TryGetFloat(u8"BaseColorA", f)) { _record.baseColor[3] = f; }
		if (root->TryGetFloat(u8"Roughness", f)) { _record.roughness = f; }
		if (root->TryGetFloat(u8"Metallic", f)) { _record.metallic = f; }

		// albedo テクスチャ参照 Guid(AssetId=Low,High)。解決は PostLoad(device/ResourceManager が要る)。
		uint64_t low{ 0 };
		uint64_t high{ 0 };
		(void)root->TryGetUInt(u8"AlbedoTexLow", low);   // 欠落は 0(=テクスチャ無し)のまま。
		(void)root->TryGetUInt(u8"AlbedoTexHigh", high);
		_albedoTextureGuid = Guid{ low, high };

		// bindless index は PostLoad で解決するまで未割当。
		_record.albedoTextureIndex = kInvalidBindlessIndex;
		_record.normalTextureIndex = kInvalidBindlessIndex;
		return true;
	}

	void ResMaterial::PostLoad(const ResourceInitContext& ctx)
	{
		// 参照テクスチャ Guid → bindless SRV index。索引に無い(未ロード/未 cook)場合は invalid のまま=定数色。
		if (_albedoTextureGuid.IsValid())
		{
			const uint32_t srv{ ctx.resources.ResolveTextureSrv(_albedoTextureGuid) };
			if (srv != kInvalidBindlessIndex)
			{
				_record.albedoTextureIndex = srv;
			}
		}
	}
}
