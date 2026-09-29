#pragma once
#include <ZnAsset/AssetTypeNames.h> // 正典型名(cooker と共有)
#include <ZnAsset/AssetFile.h>      // BulkChunkRef(mip ごとのチャンク参照)
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace zen
{
	/**
	* サンプラのアドレスモード(アセット既定値)。cooked product(TextureProduct::addressMode)の
	* wire 数値と一致させる(0=Wrap が従来挙動)。マテリアル側の per-sample override が Inherit の
	* ときにブリッジ層(MaterialBindingCache)がこの値を採用してサンプラを選ぶ。
	*/
	enum class TextureAddress : uint8_t
	{
		Wrap = 0,
		Clamp = 1,
		Mirror = 2,
	};

	/**
	* テクスチャ資産(Resource 層。**純 CPU データ**)。identity(基底 Guid+世代)+ CPU ピクセル
	* (復号済み)のみを持ち、GPU 状態は一切持たない — GPU 実体は renderer 側の
	* RenderTextureSystem が Guid+世代キーで所有する(全シーン共有。RenderIntegration の
	* TextureResidency が橋渡し)。ヘッドレス/cook では GPU 化が起きないだけ=device 無しで動く。
	*
	* `Serialize` が cooked `.znasset`(texcook 出力の product blob `TextureProduct`)を直読みして CPU ピクセルへ
	* 復号し保持する(中間構造体なし=Res 直読み)。手続き生成は `FromPixels`(CPU のみ)。
	* 正典型名は C# `Texture2DAsset` の `[AssetType]` と一致させること(`ZN_ASSET_TYPE` 参照)。
	*/
	class ResTexture final : public Resource
	{
	public:
		ZN_ASSET_TYPE(AssetTypeNames::kTexture2D);

		ResTexture() = default;
		ResTexture(ResTexture&&) noexcept = default;
		ResTexture& operator=(ResTexture&&) noexcept = default;
		ResTexture(const ResTexture&) = delete;
		ResTexture& operator=(const ResTexture&) = delete;

		/** in-memory ピクセルから生成する(手続き・CPU のみ。GPU 化はブリッジ層)。 */
		[[nodiscard]] ZNENGINE_API static ResTexture FromPixels(
			uint32_t width, uint32_t height, rhi::TextureFormat format,
			Span<const std::byte> pixels, const Guid& sourceGuid);


		/** cooked `.znasset`(`TextureProduct` blob)を CPU ピクセルへ直読み復号する(device 非依存)。 */
		ZNENGINE_API bool LoadProduct(ResourceLoadContext& ctx) override;

		//--- residency: ピクセルが CPU bulk(GPU upload 後は Evict でき、ChunkRef から再取得できる)。
		[[nodiscard]] bool SupportsBulkEviction() const override { return true; }
		void EvictBulk() override
		{
			_pixels.clear();
			_pixels.shrink_to_fit();
			_bulkEvicted = true;
		}
		// CAS の mip を読める資産はピクセルを持たない(描画側が取り出し口から読む)= 常に「読める」。
		[[nodiscard]] bool HasBulkResident() const override { return !_bulkEvicted || !_mipSources.empty(); }
		void AdoptBulk(Resource& fresh) override
		{
			// EnsureCpuBulk が decode した同 id の新インスタンスからピクセルだけ引き取る(メタは不変)。
			// 読み直した先が別の世代(再 cook で mip の内容 = CAS の参照が変わった)なら引き取らない(世代を混ぜない)。
			if (fresh.TypeId() == kTypeId && static_cast<ResTexture&>(fresh).HasSameMipContent(*this))
			{
				_pixels = std::move(static_cast<ResTexture&>(fresh)._pixels);
				_firstLoadedMip = static_cast<ResTexture&>(fresh)._firstLoadedMip;
				_bulkEvicted = false;
			}
		}

		[[nodiscard]] uint32_t Width() const noexcept { return _width; }
		[[nodiscard]] uint32_t Height() const noexcept { return _height; }
		/** mip 数(cooked の全 mip 連結。旧 cooked / FromPixels = 1)。 */
		[[nodiscard]] uint32_t MipCount() const noexcept { return _mipCount; }
		[[nodiscard]] rhi::TextureFormat Format() const noexcept { return _format; }
		[[nodiscard]] bool Srgb() const noexcept { return _srgb; }
		[[nodiscard]] TextureAddress AddressMode() const noexcept { return _addressMode; }
		/**
		* CPU に読んだピクセル: mip FirstLoadedMip()..MipCount()-1 の密パック連結。
		* mip ごとに CAS のチャンクを持つ cooked は**ピクセルを読まない**(メタデータだけ。FirstLoadedMip = MipCount・空)。
		* 描画側が GPU のタイリングで初期常駐(mip tail)を決め、取り出し口(MipSources)から非同期に読む(§8)。
		* 旧形式(ファイル内チャンク)と手続き生成(FromPixels)は全 mip(FirstLoadedMip = 0)。
		*/
		[[nodiscard]] Span<const std::byte> Pixels() const noexcept
		{
			return Span<const std::byte>{ _pixels.data(), _pixels.size() };
		}
		/** Pixels() の先頭 mip(0 = 全 mip を読んでいる。MipCount = ピクセルを持たない)。 */
		[[nodiscard]] uint32_t FirstLoadedMip() const noexcept { return _firstLoadedMip; }

		/**
		* mip 1 枚をあとから読めるか(cooked が mip ごとに CAS のチャンクを持ち、その blob をこの世代が開いて持っている)。
		* テクスチャストリーミングが CPU に全 mip を持たず、要る mip だけ後から読むのに使う(FromPixels / 旧形式 = false)。
		*/
		[[nodiscard]] bool CanReadMip() const noexcept { return !_mipSources.empty(); }
		/**
		* mip 1 枚を読む(同期。呼び出し側がバックグラウンドのスレッドで呼ぶ)。読み先はこの世代が開いて持つ CAS の blob
		* (内容アドレス = 不変)= 同じパスが再 cook で書き換わっても、この世代の mip を返す。ゲームスレッドの Evict/Adopt と並行してよい。
		*/
		[[nodiscard]] ZNENGINE_API bool ReadMip(uint32_t mip, std::vector<std::byte>& outBytes) const;
		/**
		* mip i の読み出し元(index = mip)。共有所有 = 描画側の読み込み要求が持てば、資産の世代が破棄されても
		* 要求が残る間は blob が開いたまま(削除・置換されない)。VideoMemoryBudget.md §8.2 世代の契約。
		*/
		[[nodiscard]] Span<const std::shared_ptr<AssetChunkSource>> MipSources() const noexcept
		{
			return Span<const std::shared_ptr<AssetChunkSource>>{ _mipSources.data(), _mipSources.size() };
		}
		/** mip i のチャンク参照(index = mip。CAS なら内容ハッシュ = 世代の同一性)。 */
		[[nodiscard]] Span<const BulkChunkRef> MipChunks() const noexcept
		{
			return Span<const BulkChunkRef>{ _mipChunks.data(), _mipChunks.size() };
		}
		/** mip の内容が other と同じか(CAS の参照が全て一致。旧形式 = ファイル内オフセットは比較できないので一致とみなす)。 */
		[[nodiscard]] ZNENGINE_API bool HasSameMipContent(const ResTexture& other) const noexcept;

	private:
		uint32_t _width{ 0 };
		uint32_t _height{ 0 };
		uint32_t _mipCount{ 1 };
		rhi::TextureFormat _format{ rhi::TextureFormat::R8G8B8A8_Unorm };
		bool _srgb{ false }; // cooked の srgb フラグ(アルベド=true)。SRV を sRGB として読む。
		TextureAddress _addressMode{ TextureAddress::Wrap }; // アセット既定のアドレスモード(FromPixels も Wrap)
		bool _bulkEvicted{ false }; // EvictBulk 済み(空テクスチャと区別するため旗で持つ)
		std::vector<std::byte> _pixels{}; // 復号済み CPU ピクセル(GPU 常駐後は Evict 可)
		std::vector<BulkChunkRef> _mipChunks{};   // mip i のチャンク参照(TextureProduct::pixelChunk + i)
		std::vector<std::shared_ptr<AssetChunkSource>> _mipSources{}; // mip i の CAS blob(開いたまま = この世代の内容を保証)
		uint32_t _firstLoadedMip{ 0 };             // _pixels の先頭 mip
	};
}
