#pragma once
#include <ZnAsset/AssetTypeIds.h> // kTypeId の単一真実
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/Guid.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace zen
{
	/**
	* マテリアル資産(Resource 層・純 CPU データ)。cook 済み .znasset(MATL v2)から以下を復元する:
	*  - 生成 PS の DXIL(bulk)     … MaterialShaderCache が PSO 化する。空なら既定マテリアルで描く
	*  - パラメータブロック(bulk)  … 生成シェーダの GeneratedMaterialParams と同レイアウトのブロブ。
	*                                テクスチャ SRV の焼き込みと MaterialSystem 登録は**ブリッジ層**
	*                                (RenderIntegration の MaterialBindingCache)が行う(Engine は
	*                                Renderer を知らない。ここは未焼き込みの生バイトを保持するだけ)
	*  - 生成ソースハッシュ        … PSO 共有のキー(同一グラフ構造のマテリアルは PSO を共有)
	*  - テクスチャ参照            … {ブロック内オフセット, Guid}。解決・焼き込みはブリッジ層
	*
	* 旧 v1 payload(固定 8 スカラ)は既定マテリアルレイアウト(32B)のブロックへフォールバックして読む。
	*/
	class ResMaterial final : public Resource
	{
	public:
		/** wire 型 ID(.znasset ヘッダ assetTypeId)。C# `[AssetType(0x4D41544Cu)]` と一致('MATL')。 */
		static constexpr uint32_t kTypeId{ kMaterialAssetTypeId };

		/** パラメータブロック内のテクスチャ参照(ブリッジ層が Guid → bindless SRV に解決して焼き込む)。 */
		struct TextureRef final
		{
			uint32_t offsetInBlock{ 0 };
			Guid guid{};
		};

		/** 生のパラメータブロックから資産を作る(palette/procedural 等・ファイル無し)。既定シェーダで描かれる。 */
		[[nodiscard]] ZNENGINE_API static ResMaterial FromParamBlock(const Guid& guid, Span<const std::byte> block);

		[[nodiscard]] uint32_t TypeId() const noexcept override { return kTypeId; }

		/** cooked payload(C# `MaterialCooker` 出力)を復号する。v2=生成シェーダ、v1=固定 PBR フォールバック。 */
		ZNENGINE_API bool Serialize(const ResourceLoadContext& ctx) override;

		/** 生成 PS の DXIL(空なら既定マテリアルで描く)。 */
		[[nodiscard]] Span<const std::byte> PixelShader() const
		{
			return Span<const std::byte>{ _pixelShader.data(), _pixelShader.size() };
		}

		/**
		* VisBuffer マテリアルリゾルブ用の生成 PS DXIL(VisBufferResolvePixelStage&lt;GeneratedMaterial&gt;)。
		* 空 = 旧 cook(v2 以前)。その場合このマテリアルのメッシュは VisBuffer 経路に乗らずレガシー描画。
		*/
		[[nodiscard]] Span<const std::byte> ResolveShader() const
		{
			return Span<const std::byte>{ _resolveShader.data(), _resolveShader.size() };
		}

		/** 生成ソースのハッシュ(PSO 共有キー)。既定マテリアルは空。 */
		[[nodiscard]] const std::string& SourceHash() const noexcept { return _sourceHash; }

		/** パラメータブロック(**テクスチャ SRV 未焼き込み**の生バイト)。焼き込み+登録はブリッジ層。 */
		[[nodiscard]] Span<const std::byte> ParamBlock() const
		{
			return Span<const std::byte>{ _paramBlock.data(), _paramBlock.size() };
		}

		/** テクスチャ参照(SRV 焼き込み+後着 RegisterAssetPath 時の逆引き detach に使う)。 */
		[[nodiscard]] Span<const TextureRef> Textures() const noexcept
		{
			return Span<const TextureRef>{ _textures.data(), _textures.size() };
		}

	private:
		std::vector<std::byte> _pixelShader{};
		std::vector<std::byte> _resolveShader{};
		std::vector<std::byte> _paramBlock{};
		std::vector<TextureRef> _textures{};
		std::string _sourceHash{};
	};
}
