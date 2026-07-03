#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnRenderer/GpuMaterial.h>
#include <ZnCore/Misc/Guid.h>
#include <cstdint>

namespace zen
{
	/** materialId(共有マテリアルバッファ内 index)の無効値。MaterialSystem 登録前。 */
	inline constexpr uint32_t kInvalidMaterialId{ 0xFFFFFFFFu };

	/**
	* 固定 PBR マテリアル資産(Resource 層)。per-material の **`GpuMaterial` レコード(1:1 resource)** を産出する。
	* 共有リソース(PSO / shader / sampler)は持たない。テクスチャ参照は後段(現状 invalid index)。
	* GPU 上のレコード実体は MaterialSystem の共有バッファに置かれ、その index が `_materialId`。
	*
	* GPU リソースを持たない data-only 資産なので `Destroy` は基底の no-op のまま。cooked payload(C#
	* `MaterialCooker` 出力の ZTBS tagged)は `Serialize` で名前引きして GpuMaterial を復元する
	* (ResourceManager の汎用 Load が assetTypeId=kTypeId で本型を生成し ①Serialize→②PostLoad を駆動)。
	*/
	class ResMaterial final : public Resource
	{
	public:
		/** wire 型 ID(.znasset ヘッダ assetTypeId)。C# `[AssetType(0x4D41544Cu)]` と一致('MATL')。 */
		static constexpr uint32_t kTypeId{ 0x4D41544Cu };

		/** GpuMaterial レコードから資産を作る(palette/procedural 等・ファイル無し)。 */
		[[nodiscard]] static ResMaterial FromRecord(const Guid& guid, const GpuMaterial& record)
		{
			ResMaterial asset{};
			asset.SetSourceGuid(guid);
			asset._record = record;
			return asset;
		}

		[[nodiscard]] uint32_t TypeId() const noexcept override { return kTypeId; }

		/**
		* cooked payload(C# `MaterialCooker` 出力の ZTBS tagged)を `ParseTaggedBinary` で復号し、固定 GpuMaterial
		* を復元する。BaseColorR/G/B/A・Roughness・Metallic を名前で引き、albedo テクスチャ参照 Guid
		* (AlbedoTexLow/High)を保持する(bindless index への解決は `PostLoad`)。
		*/
		ZNENGINE_API bool Serialize(const ResourceLoadContext& ctx) override;

		/**
		* albedo テクスチャ参照 Guid を bindless SRV index へ解決して `_record.albedoTextureIndex` に載せる
		* (ResourceManager の Guid→texture 索引を使う)。未参照(Guid 無効)/未解決なら invalid のまま=定数色。
		*/
		ZNENGINE_API void PostLoad(const ResourceInitContext& ctx) override;

		[[nodiscard]] const GpuMaterial& Record() const { return _record; }

		/** MaterialSystem 登録で得た materialId(共有バッファ index)。 */
		[[nodiscard]] uint32_t MaterialId() const { return _materialId; }
		void SetMaterialId(uint32_t id) { _materialId = id; }

	private:
		GpuMaterial _record{};
		Guid _albedoTextureGuid{}; // 参照テクスチャ Guid(cook 由来)。PostLoad で SRV index へ解決。
		uint32_t _materialId{ kInvalidMaterialId };
	};
}
