#pragma once
#include <ZnAsset/AssetTypeIds.h> // kTypeId の単一真実
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/Products/MaterialProduct.h> // wire 宣言をそのまま公開する(ミラー型を作らない)
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/Guid.h>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace zen
{
	/**
	* マテリアル資産(Resource 層・純 CPU データ)。cook 済み .znasset(MATL product)から以下を復元する:
	*  - 生成 PS の DXIL(bulk)     … MaterialShaderCache が PSO 化する。空なら既定マテリアルで描く
	*  - パラメータブロック(bulk)  … 生成シェーダの GeneratedMaterialParams と同レイアウトのブロブ。
	*                                テクスチャ SRV の焼き込みと MaterialSystem 登録は**ブリッジ層**
	*                                (RenderIntegration の MaterialBindingCache)が行う(Engine は
	*                                Renderer を知らない。ここは未焼き込みの生バイトを保持するだけ)
	*  - 生成ソースハッシュ        … PSO 共有のキー(同一グラフ構造のマテリアルは PSO を共有)
	*  - テクスチャ参照            … `MaterialProductTexture`。解決・焼き込みはブリッジ層
	*
	* product blob は本 Res が保持し(`AdoptProduct`)、テクスチャ参照と sourceHash は **blob 内を指す view**
	* として公開する(コピーせず wire 宣言のミラー型も作らない = AssetSystemV2 §5 の Res 契約)。
	* 参照の妥当性(offsetInBlock がパラメータブロック内に収まるか)は `LoadProduct` が**全件検証**するため、
	* 消費側は範囲チェック無しで使ってよい。
	*/
	class ResMaterial final : public Resource
	{
	public:
		/** wire 型 ID(.znasset ヘッダ assetTypeId)。C# `[AssetType(0x4D41544Cu)]` と一致('MATL')。 */
		static constexpr uint32_t kTypeId{ kMaterialAssetTypeId };

		/** 生のパラメータブロックから資産を作る(palette/procedural 等・ファイル無し)。既定シェーダで描かれる。 */
		[[nodiscard]] ZNENGINE_API static ResMaterial FromParamBlock(const Guid& guid, Span<const std::byte> block);

		[[nodiscard]] uint32_t TypeId() const noexcept override { return kTypeId; }

		/** cooked product(`MaterialProduct` blob + bulk)から立ち上げる(Open → 全参照検証 → bulk 束縛)。 */
		ZNENGINE_API bool LoadProduct(ResourceLoadContext& ctx) override;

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

		/**
		* シャドウ深度用の生成 PS DXIL(マスク評価+discard のみ。Masked cook のみ存在)。
		* 空 = Opaque または旧 cook(その場合シャドウは共通の不透明 depth PSO で描かれる)。
		*/
		[[nodiscard]] Span<const std::byte> ShadowPixelShader() const
		{
			return Span<const std::byte>{ _shadowShader.data(), _shadowShader.size() };
		}

		/**
		* ポイントライト距離マップ用の生成 PS DXIL(マスク discard + 正規化距離出力。Masked cook のみ)。
		* 空 = Opaque または旧 cook(距離マップは共通 PSO で不透明扱い)。
		*/
		[[nodiscard]] Span<const std::byte> ShadowDistancePixelShader() const
		{
			return Span<const std::byte>{ _shadowDistanceShader.data(), _shadowDistanceShader.size() };
		}

		/**
		* VisBuffer マスクラスタ用 PS(マスク評価+discard+payload 出力)DXIL。Masked のみ。
		* 空 = Opaque または旧 cook(メッシュレット経路に乗せずレガシー描画へフォールバック)。
		*/
		[[nodiscard]] Span<const std::byte> VisBufferMaskPixelShader() const
		{
			return Span<const std::byte>{ _visBufferMaskShader.data(), _visBufferMaskShader.size() };
		}

		/** 生成ソースのハッシュ(PSO 共有キー。blob 内 view)。既定マテリアルは空。 */
		[[nodiscard]] std::string_view SourceHash() const noexcept { return _sourceHash; }

		/** パラメータブロック(**テクスチャ SRV 未焼き込み**の生バイト)。焼き込み+登録はブリッジ層。 */
		[[nodiscard]] Span<const std::byte> ParamBlock() const
		{
			return Span<const std::byte>{ _paramBlock.data(), _paramBlock.size() };
		}

		/**
		* テクスチャ参照(SRV 焼き込み+後着 RegisterAssetPath 時の逆引き detach に使う)。
		* blob 内 view。`offsetInBlock + 4 <= ParamBlock().size()` は検証済み。
		*/
		[[nodiscard]] Span<const MaterialProductTexture> Textures() const noexcept { return _textures; }

		/**
		* パラメータ表(Guid → パラメータブロック内位置)。**同一性は parameterId**で、name は
		* 名前引きのための副索引にすぎない(オーサリング側のリネームは parameterId を変えない)。
		* マテリアルインスタンスはこの表を引いて override 値を offsetInBlock へ書く。
		* blob 内 view。`offsetInBlock + componentCount * 4 <= ParamBlock().size()` は検証済み。
		*/
		[[nodiscard]] Span<const MaterialProductParameter> Parameters() const noexcept { return _parameters; }

		/**
		* ブレンドモード。Masked のときは生成 PS に discard(opacityMask &lt; clip)が焼き込み済みで、
		* G-Buffer 描画は Opaque と同じ PSO/ステートのまま正しくマスクされる。生成 PS を使わない
		* 経路(シャドウ depth 等)がマスクを再現するための判定材料(現状シャドウは不透明扱い)。
		*/
		[[nodiscard]] MaterialBlendMode BlendMode() const noexcept { return _blendMode; }

		/**
		* マスクしきい値(cook 済みの現在値。インスタンスの override 反映済み)。生成 PS 自体は
		* パラメータブロック経由で読むため、これは生成 PS を使わない経路と診断表示のための複製。
		*/
		[[nodiscard]] float OpacityMaskClipValue() const noexcept { return _opacityMaskClipValue; }

		/**
		* 要素内 name(`Textures()`/`Parameters()` の StringRef)を引く。参照は `LoadProduct` が
		* 全件検証済みなので無検査の直読み(契約: 検証はロード時 1 回・以後は view)。
		* 手続き生成(FromParamBlock)の資産は表が空なので呼ばれない。
		*/
		[[nodiscard]] std::u8string_view Name(const ProductStringRef& name) const noexcept
		{
			return std::u8string_view{
				reinterpret_cast<const char8_t*>(ProductBytes().data() + name.offset), name.length };
		}

	private:
		std::vector<std::byte> _pixelShader{};   // bulk チャンク
		std::vector<std::byte> _resolveShader{}; // bulk チャンク
		std::vector<std::byte> _shadowShader{};         // bulk チャンク(Masked のみ)
		std::vector<std::byte> _shadowDistanceShader{}; // bulk チャンク(Masked のみ)
		std::vector<std::byte> _visBufferMaskShader{};  // bulk チャンク(Masked のみ)
		std::vector<std::byte> _paramBlock{};    // bulk チャンク
		Span<const MaterialProductTexture> _textures{};     // product blob 内 view(検証済み)
		Span<const MaterialProductParameter> _parameters{}; // product blob 内 view(検証済み)
		std::string_view _sourceHash{};                     // product blob 内 view
		MaterialBlendMode _blendMode{ MaterialBlendMode::Opaque };
		float _opacityMaskClipValue{ 0.3333f };
	};
}
