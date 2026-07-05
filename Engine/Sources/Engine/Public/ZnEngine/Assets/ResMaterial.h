#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnRenderer/GpuMaterial.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/Guid.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace zen
{
	/** マテリアルパラメータオフセット(共有パラメータバッファ内 bytes)の無効値。MaterialSystem 登録前。 */
	inline constexpr uint32_t kInvalidMaterialParamOffset{ 0xFFFFFFFFu };

	/**
	* マテリアル資産(Resource 層)。cook 済み .znasset(MATL v2)から以下を復元する:
	*  - 生成 PS の DXIL(bulk)     … MaterialShaderCache が PSO 化する。空なら既定マテリアルで描く
	*  - パラメータブロック(bulk)  … 生成シェーダの GeneratedMaterialParams と同レイアウトのブロブ。
	*                                MaterialSystem へ登録され、シェーダが offset で Load する
	*  - 生成ソースハッシュ        … PSO 共有のキー(同一グラフ構造のマテリアルは PSO を共有)
	*  - テクスチャ参照            … {ブロック内オフセット, Guid}。PostLoad で bindless SRV へ解決し
	*                                ブロックへ書き込む(未解決は invalid=定数のみ)
	*
	* GPU リソースを持たない data-only 資産なので `Destroy` は基底の no-op のまま。
	* 旧 v1 payload(固定 8 スカラ)は既定マテリアルのブロック(32B GpuMaterial)へフォールバックして読む。
	*/
	class ResMaterial final : public Resource
	{
	public:
		/** wire 型 ID(.znasset ヘッダ assetTypeId)。C# `[AssetType(0x4D41544Cu)]` と一致('MATL')。 */
		static constexpr uint32_t kTypeId{ 0x4D41544Cu };

		/** パラメータブロック内のテクスチャ参照(PostLoad で Guid → bindless SRV に解決して書き込む)。 */
		struct TextureRef final
		{
			uint32_t offsetInBlock{ 0 };
			Guid guid{};
		};

		/** GpuMaterial レコードから資産を作る(palette/procedural 等・ファイル無し)。既定シェーダで描かれる。 */
		[[nodiscard]] static ResMaterial FromRecord(const Guid& guid, const GpuMaterial& record)
		{
			ResMaterial asset{};
			asset.SetSourceGuid(guid);
			const auto* bytes{ reinterpret_cast<const std::byte*>(&record) };
			asset._paramBlock.assign(bytes, bytes + sizeof(record));
			return asset;
		}

		[[nodiscard]] uint32_t TypeId() const noexcept override { return kTypeId; }

		/** cooked payload(C# `MaterialCooker` 出力)を復号する。v2=生成シェーダ、v1=固定 PBR フォールバック。 */
		ZNENGINE_API bool Serialize(const ResourceLoadContext& ctx) override;

		/** テクスチャ参照 Guid を bindless SRV index へ解決し、パラメータブロックへ書き込む。 */
		ZNENGINE_API void PostLoad(const ResourceInitContext& ctx) override;

		/** 生成 PS の DXIL(空なら既定マテリアルで描く)。 */
		[[nodiscard]] Span<const std::byte> PixelShader() const
		{
			return Span<const std::byte>{ _pixelShader.data(), _pixelShader.size() };
		}

		/** 生成ソースのハッシュ(PSO 共有キー)。既定マテリアルは空。 */
		[[nodiscard]] const std::string& SourceHash() const noexcept { return _sourceHash; }

		/** パラメータブロック(テクスチャ解決済み)。MaterialSystem::RegisterBlock へ渡す。 */
		[[nodiscard]] Span<const std::byte> ParamBlock() const
		{
			return Span<const std::byte>{ _paramBlock.data(), _paramBlock.size() };
		}

		/** MaterialSystem 登録で得たパラメータオフセット(共有バッファ内 bytes)。 */
		[[nodiscard]] uint32_t ParamOffset() const noexcept { return _paramOffset; }
		void SetParamOffset(uint32_t offset) noexcept { _paramOffset = offset; }

		/** テクスチャ参照(後着 RegisterAssetPath 時の逆引き evict 用。ResourceManager が使う)。 */
		[[nodiscard]] Span<const TextureRef> Textures() const noexcept
		{
			return Span<const TextureRef>{ _textures.data(), _textures.size() };
		}

	private:
		std::vector<std::byte> _pixelShader{};
		std::vector<std::byte> _paramBlock{};
		std::vector<TextureRef> _textures{};
		std::string _sourceHash{};
		uint32_t _paramOffset{ kInvalidMaterialParamOffset };
	};
}
