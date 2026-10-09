#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/RenderAssetKey.h>
#include <ZnRenderer/TextureStreamer.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Containers/Span.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace zen
{
	class GpuUploadManager; // ZnRenderCore/GpuUploadManager.h

	/** 所有するテクスチャ GPU 実体(RHI テクスチャ + bindless SRV)。 */
	struct RenderTexture final
	{
		rhi::TextureHandle texture{};
		uint32_t srvIndex{ rhi::InvalidBindlessIndex };
		bool streamed{ false }; // TextureStreamer の予約テクスチャ(破棄は TextureStreamer::Release 経由)
		// このテクスチャの寿命に結び付けた常駐要求(AttachResidency。テクスチャの retire で返す)。
		TextureResidencyRequest attachedResidency{};
		uint8_t attachedFinestMip{ 0xFF };
		// 再ロードで置き換え予定(Supersede)。新しい世代が表示できるまで代わりに使われ、表示できてから退役する。
		bool superseded{ false };
		uint32_t successorDisplayableFrames{ 0 }; // 新しい世代が使えるようになってからのフレーム数
		// この世代の SRV を結線に焼き込んで持っている数(材質の結線など。AddGenerationHold)。0 になるまで退役させない。
		uint32_t holders{ 0 };
	};

	/**
	* テクスチャの **renderer 側ランタイム所有者**(プロセスで 1 個。RenderSystem 配下)。
	* Engine の Res* は純 CPU データのままで GPU 状態を一切持たず、GPU 実体はここが identity+世代
	* キーで所有し**全シーンが共有**する(per-scene キャッシュではない=シーン間の VRAM 重複と
	* eviction 競合が構造的に無い)。UE の FTextureResource / O3DE の runtime image system と同じ位置。
	*
	* hot-reload: 新世代リソースは新キーで自然に別実体になる。旧世代は Invalidate(reload 経路)で
	* retire → DrainRetired(フレーム末)で実破棄(in-flight は RHI の遅延破棄が守る)。
	* Engine 型は受けない(Desc 渡し)= Renderer→Engine 依存を作らない。
	*/
	class ZNRENDERER_API RenderTextureSystem final
	{
	public:
		RenderTextureSystem(rhi::Device& device, GpuUploadManager& uploads);
		~RenderTextureSystem();

		RenderTextureSystem(const RenderTextureSystem&) = delete;
		RenderTextureSystem& operator=(const RenderTextureSystem&) = delete;

		struct Desc final
		{
			uint32_t width{ 0 };
			uint32_t height{ 0 };
			uint32_t mipCount{ 1 };         // 全 mip 数。pixels = mip firstMip..mipCount-1 の密パック連結(BC は 4 未満も 1 ブロック)
			rhi::TextureFormat format{ rhi::TextureFormat::R8G8B8A8_Unorm };
			bool srgb{ false };
			Span<const std::byte> pixels{}; // 空 + mipSource = ピクセルは全て mipSource から非同期に読む(メタデータだけの資産)
			const char8_t* debugName{ nullptr }; // GPU リソース名(PIX/DRED・gpu.memory の内訳用)。null = "Texture"
			/** pixels の先頭 mip(= mipCount ならピクセル無し。足りない mip は mipSource から非同期に読む)。 */
			uint32_t firstMip{ 0 };
			/** 細かい mip をあとから取り出す口(無ければ pixels が全 mip であること)。 */
			std::shared_ptr<ITextureMipSource> mipSource{};
		};

		struct CubeDesc final
		{
			uint32_t faceSize{ 0 };
			uint32_t mipCount{ 1 };
			rhi::TextureFormat format{ rhi::TextureFormat::R16G16B16A16_Float };
			Span<const std::byte> pixels{}; // face-major(+X..-Z 外側 × mip 内側)
		};

		/**
		* 常駐化して bindless SRV を返す。**表示できるまでは InvalidBindlessIndex**(呼び出し側は代替 = マテリアルは既定値、
		* 他の結線は未解決として扱う)。ピクセルが足りない資産は mipSource から非同期に読む(初期常駐 = GPU のタイリングが
		* 決める mip tail。ストリーミング対象外は全 mip)。表示できるようになった / 失敗が確定したことは
		* CollectResidencyChangesSince で届く(結線層が引き直す)。同期の読み込みはしない。
		* 常駐済みキーは既存 SRV を返すだけ。ストリーミング中のテクスチャは細かい mip がまだ無いことがある
		* (読み出しがクランプを通る利用はそのまま使える。全 mip が要る利用は AttachResidency で求め、Ready になってから使う)。
		*/
		[[nodiscard]] uint32_t Resolve(const RenderAssetKey& key, const Desc& desc);
		/**
		* Resolve と同じだが、表示できない間は置き換え予定の旧世代(Supersede)の SRV を代わりに返す(outProvisional = true。
		* 呼び出し側は表示できるようになった通知 = CollectResidencyChangesSince で引き直す)。旧世代が無ければ Invalid。
		*/
		[[nodiscard]] uint32_t ResolveWithFallback(const RenderAssetKey& key, const Desc& desc, bool& outProvisional,
			RenderAssetKey* outUsedKey = nullptr);

		/**
		* 世代の保持: 結線がこの世代の SRV を焼き込んで持つ間、置き換え予定になっても退役させない(旧世代の組を保持する。
		* 再ロードで新しい材質が使えるまで旧い材質の結線が旧テクスチャを指し続けるため)。未登録のキーは何もしない。
		*/
		void AddGenerationHold(const RenderAssetKey& key);
		void RemoveGenerationHold(const RenderAssetKey& key);
		/** key に結び付けた常駐要求(無ければ無効)。 */
		[[nodiscard]] TextureResidencyRequest GetAttachedResidency(const RenderAssetKey& key) const noexcept;

		/**
		* srv のテクスチャに常駐要求(finestMip まで。0 = 全 mip)を結び付ける。要求の寿命はテクスチャの寿命と同じ
		* (Invalidate / 破棄で返す)。既に同じか細かい要求が結び付いていればそれを返す(失敗済みなら取り直す =
		* 予算が空いていれば今度は受け入れられる)。srv が未登録なら無効を返す。受け入れ判定・状態は TextureStreamer。
		*/
		[[nodiscard]] TextureResidencyRequest AttachResidency(uint32_t srvIndex, uint8_t finestMip);
		/**
		* 登録済みの SRV(表示できる前でも返す。常駐要求を先に結び付けるため。読んではいけない)。未登録・作成待ちは Invalid。
		*/
		[[nodiscard]] uint32_t FindRegisteredSrv(const RenderAssetKey& key) const noexcept;
		/** 常駐要求の状態(無効 = Failed)。 */
		[[nodiscard]] TextureResidencyState GetResidencyState(TextureResidencyRequest request) const noexcept;

		/** キューブ版(6-slice + TextureCube ビュー SRV)。 */
		[[nodiscard]] uint32_t ResolveCube(const RenderAssetKey& key, const CubeDesc& desc);

		/** 指定 identity の全世代を retire する(即時回収。新世代は次の Resolve で常駐)。 */
		void Invalidate(const Guid& id);

		/**
		* 再ロード: 指定 identity の今ある世代を「置き換え予定」にする(すぐには退役させない)。新しい世代が表示できる
		* (mip tail / 全 mip を GPU で書き終えた)までは、新しい世代の Resolve が**旧世代の SRV を代わりに返す**
		* (ResolveWithFallback の provisional)。表示できてから数フレーム(結線層が引き直す猶予)後に旧世代を退役させる。
		* 新しい世代が読めなかった(失敗)なら旧世代を使い続ける。ロード画面・暗転は要らない。
		*/
		void Supersede(const Guid& id);

		/** retire 済みの実破棄(フレーム末に 1 回。複数回/複数呼び出し元でも安全)。 */
		void DrainRetired();

		[[nodiscard]] size_t Count() const noexcept { return _textures.size(); }

		/** 描画フレームの先頭(RenderSystem::BeginRenderFrame)。ストリーミングの決定と、常駐要求の状態変化の記録。 */
		void BeginFrame();

		/**
		* sinceSequence より後に状態が変わった(表示できるようになった / 失敗が確定した / 常駐要求が Ready・Failed)
		* テクスチャの identity を outIds へ足し、最新の通し番号を返す(呼び出し側が次回の sinceSequence に使う。
		* 複数の結線層がそれぞれ読める)。
		*/
		[[nodiscard]] uint64_t CollectResidencyChangesSince(uint64_t sinceSequence, std::vector<Guid>& outIds) const;

		/** まだ表示できないテクスチャの数(非同期の読み込み中。撮影・ゲートの待ち合わせ用)。 */
		[[nodiscard]] uint32_t PendingTextureCount() const noexcept;

		/** テクスチャストリーミング(マテリアルのテクスチャの mip 常駐管理)。 */
		[[nodiscard]] TextureStreamer& GetStreamer() noexcept { return _streamer; }
		[[nodiscard]] const TextureStreamer& GetStreamer() const noexcept { return _streamer; }

		/**
		* 既定テクスチャ(1x1 RGBA8 リニア。構築時に作り、破棄まで常駐)。マテリアルのテクスチャ欄が未指定・読み込み中・
		* 未解決のあいだ、無効な index の代わりに結線する(シェーダへ 0xFFFFFFFF を渡さない = 範囲外の bindless 参照を作らない)。
		*  - Gray       : (0.5, 0.5, 0.5, 1)。カラー/リニア欄の読み込み中・未指定
		*  - FlatNormal : (0.5, 0.5, 1, 1)。法線欄(接空間の +Z。BC5 の xy 復元でも平ら)
		*  - Magenta    : (1, 0, 1, 1)。カラー欄の欠落(未解決・読み込み失敗)を目立たせる
		*  - GrayCube / MagentaCube : 同じ値の 1x1 キューブ(RGBA16F × 6 面)。マテリアルのキューブ欄(TextureCube Sample)用
		*/
		enum class DefaultTexture : uint8_t
		{
			Gray,
			FlatNormal,
			Magenta,
			GrayCube,
			MagentaCube,
			Count,
		};
		[[nodiscard]] uint32_t GetDefaultTextureSrv(DefaultTexture texture) const noexcept;

		/** key の読み込みが失敗で確定したか(作成用の mip が読めない / ストリーミングの mip tail が読めない)。再ロードで解ける。 */
		[[nodiscard]] bool HasFailed(const RenderAssetKey& key) const noexcept;

	private:
		rhi::Device& _device;
		GpuUploadManager& _uploads;
		TextureStreamer _streamer; // _textures より前に宣言 = 後に破棄(dtor 本体でストリーミング分を返してから)
		std::array<rhi::TextureHandle, static_cast<size_t>(DefaultTexture::Count)> _defaultTextures{};
		std::array<uint32_t, static_cast<size_t>(DefaultTexture::Count)> _defaultTextureSrvs{};
		std::unordered_map<RenderAssetKey, RenderTexture, RenderAssetKeyHash> _textures{};
		std::vector<RenderTexture> _retired{};
		/** ストリーミング対象外で、足りない mip を非同期に読んでから通常テクスチャとして作るもの。 */
		struct PendingCreation final
		{
			uint32_t width{ 0 };
			uint32_t height{ 0 };
			uint32_t mipCount{ 1 };
			rhi::TextureFormat format{ rhi::TextureFormat::R8G8B8A8_Unorm };
			bool srgb{ false };
			std::u8string debugName{};
			uint32_t firstMip{ 0 };
			std::vector<std::byte> pixels{}; // firstMip 以降(あれば)
			std::shared_ptr<ITextureMipSource> mipSource{};
		};
		/** 足りない mip が揃ったものを作る(失敗は確定させる)。 */
		void ProcessPendingCreations();
		/** 置き換え予定の旧世代のうち、新しい世代が表示できて猶予を過ぎたものを退役させる。 */
		void RetireSupersededGenerations();
		/** key が表示できる(登録済みで、ストリーミング中なら mip tail を書き終えた)。 */
		[[nodiscard]] bool IsDisplayable(const RenderAssetKey& key) const noexcept;
		void LogChange(const Guid& id);

		/** srv の登録を探す(無ければ null)。 */
		[[nodiscard]] std::pair<const RenderAssetKey, RenderTexture>* FindBySrv(uint32_t srvIndex);
		/** 結び付けた常駐要求を返す(retire / 破棄の前)。 */
		void ReleaseAttached(RenderTexture& entry);

		struct ResidencyChangeRecord final
		{
			uint64_t sequence{ 0 };
			Guid id{};
		};
		std::unordered_map<RenderAssetKey, PendingCreation, RenderAssetKeyHash> _pendingCreations{};
		std::unordered_set<RenderAssetKey, RenderAssetKeyHash> _failedKeys{}; // 読めなかった(再ロードまで作らない)
		std::vector<ResidencyChangeRecord> _residencyChangeLog{}; // 直近の状態変化(古いものから捨てる)
		uint64_t _residencyChangeSequence{ 0 };
	};
}
