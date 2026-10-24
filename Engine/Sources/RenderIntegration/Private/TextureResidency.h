#pragma once
#include <ZnEngine/Assets/ResTexture.h>
#include <ZnEngine/Assets/ResTextureCube.h>
#include <ZnRenderer/RenderTextureSystem.h>
#include <memory>
#include <vector>

namespace zen
{
	class RenderTextureSystem; // ZnRenderer/RenderTextureSystem.h
	class TextureMipReader;    // TextureMipReader.h(ストリーミングの mip 読み込みスレッド)

	/**
	* Engine の Res*(純 CPU データ)→ RenderTextureSystem(renderer 側 GPU 実体所有者)の薄い翻訳層。
	* リソースの identity(Guid+世代)からキーを、CPU フィールドから Desc を組んで委譲するだけで、
	* 状態は持たない(GPU 実体の所有・retire は全て RenderTextureSystem 側)。
	* Renderer が Engine 型を知らずに済むための片方向アダプタ(依存は Integration→両者のみ)。
	*/
	class TextureResidency final
	{
	public:
		explicit TextureResidency(RenderTextureSystem& textures);
		~TextureResidency();

		TextureResidency(const TextureResidency&) = delete;
		TextureResidency& operator=(const TextureResidency&) = delete;

		/**
		* mip の要り方(常駐要求をどう出すか。Docs/Design/VideoMemoryBudget.md §8.2)。
		*  - OnDemand        : マテリアル経由(サンプルが ZenMaterial のクランプを通り、見積もりの要求が届く)= 要求を出さない
		*  - AllMipsClamped  : クランプは通るが見積もりの要求が届かない(動的インスタンスの上書き・マテリアルの 9 枚目以降)
		*                      = 全 mip の常駐要求を結び付け、SRV はすぐ渡す(揃うまで粗いだけ。予算に入らなければ粗いまま)
		*  - AllMipsRequired : クランプを通らない(植生の密度マップ等)= 全 mip の常駐要求を結び付け、Ready になるまで SRV を渡さない
		*                      (揃うのは非同期。状態の変化は CollectResidencyChangesSince で届き、結線層が引き直す。
		*                      Failed なら渡さない = 呼び出し側は未解決として扱う)。バインドで同期の読み込みはしない
		*/
		enum class MipUse : uint8_t
		{
			OnDemand,
			AllMipsClamped,
			AllMipsRequired,
		};

		/**
		* 常駐化して bindless SRV を返す(失敗/CPU ピクセル無し/全 mip が要る利用で未完了は InvalidBindlessIndex)。
		* 常駐済み(同 Guid+世代)なら既存 SRV を返すだけ(アップロードなし)。
		*/
		[[nodiscard]] uint32_t Ensure(const ResTexture& texture, MipUse use = MipUse::AllMipsRequired);
		/**
		* Ensure と同じだが、新しい世代(再ロード)が表示できない間は置き換え予定の旧世代の SRV を代わりに返す
		* (outProvisional = true。表示できるようになった通知で引き直すこと)。
		*/
		[[nodiscard]] uint32_t EnsureWithFallback(const ResTexture& texture, MipUse use, bool& outProvisional,
			RenderAssetKey* outUsedKey = nullptr);
		/** 世代の保持(RenderTextureSystem::AddGenerationHold / RemoveGenerationHold)。 */
		void AddGenerationHold(const RenderAssetKey& key);
		void RemoveGenerationHold(const RenderAssetKey& key);

		/** キューブ版(6-slice + TextureCube ビュー SRV)。 */
		[[nodiscard]] uint32_t EnsureCube(const ResTextureCube& texture);

		/** 既に解決済みの srv に全 mip の常駐要求を結び付ける(AllMipsClamped と同じ。マテリアルの 9 枚目以降)。 */
		void RequestAllMipsClamped(uint32_t srvIndex);

		/** まだ表示できないテクスチャの数(RenderTextureSystem::PendingTextureCount)。 */
		[[nodiscard]] uint32_t PendingTextureCount() const noexcept;

		/** sinceSequence より後に常駐要求の状態が変わったテクスチャの identity(RenderTextureSystem::CollectResidencyChangesSince)。 */
		[[nodiscard]] uint64_t CollectResidencyChangesSince(uint64_t sinceSequence, std::vector<Guid>& outIds) const;

		/** 実体(既定テクスチャ RenderTextureSystem::GetDefaultTextureSrv など、常駐化を介さない参照用)。 */
		[[nodiscard]] const RenderTextureSystem& System() const noexcept { return _textures; }

	private:
		RenderTextureSystem& _textures;
		// ストリーミングの mip 読み込みスレッド(最初にストリーミング候補を作るときに起こす)。mip の取り出し口
		// (CookedTextureMipSource)が共有で持つので、TextureResidency より長く生きうる。
		std::shared_ptr<TextureMipReader> _mipReader{};
	};
}
