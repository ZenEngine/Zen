#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/PostProcess/PostProcessRegistry.h>
#include <ZnCore/AssertionMacros.h>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

/**
* 登録された全 Effect の Params を 1 つのバッファに持つ値の器(Docs/Design/PostProcessRegistry.md §5)。
*
* 2 つの用途で同じ型を使う:
*  - **基底 / レイヤ**: 書き手が Override フラグ付きで Params を入れる(ViewState.postProcessBase 等)
*  - **解決結果**: Reset(既定値)の上にレイヤを Blend した最終値。描画はこれだけを読む(RenderView が指す)
* 描画中は不変。書くのは同期点(ViewportRenderer の解決)だけ。
* 作った時点で全 slot が既定値(T{})で構築済み(Reset は「既定値へ戻す」ためだけに使う)。ムーブ元は空(IsValid = false)。
* 持つのは「構築した時点で登録済みの slot」だけ(_slotCount)。後から登録された型(プラグイン)は Reset するまで持たない
* (TryGet = null / Edit = false / Get = ZEN_CHECK)。slot の配置は追加だけなので、既存の slot はそのまま使える。
* Params の実体は TypeInfo の ConstructAt / DestructAt で扱う(非 POD メンバを持つ Params も可)。
*/
namespace zen
{
	class ZNRENDERER_API PostProcessSnapshot final
	{
	public:
		PostProcessSnapshot(); // 全 slot を既定値で構築する
		~PostProcessSnapshot();
		PostProcessSnapshot(const PostProcessSnapshot&) = delete;
		PostProcessSnapshot& operator=(const PostProcessSnapshot&) = delete;
		PostProcessSnapshot(PostProcessSnapshot&& other) noexcept;
		PostProcessSnapshot& operator=(PostProcessSnapshot&& other) noexcept;

		/** 全 slot を登録既定値(T{})へ戻す(構築し直す)。バッファは再利用。登録簿が空でも呼べる(何も持たない Snapshot)。 */
		void Reset();
		/** 1 slot だけ登録既定値に戻す(Effect が外れた / active=false になったレイヤ用)。 */
		void ResetSlot(int32_t slot);
		/**
		* src の全 slot の値を、Override フラグごとそのまま写す(Blend と違い、フラグの立っていない項目も写る)。
		* バッファは再利用する。src が持たない slot は既定値になる。src がムーブ元(IsValid = false)なら既定値だけになる。
		*/
		void CopyFrom(const PostProcessSnapshot& src);
		/** 構築済みか(ムーブ元でなければ常に true)。 */
		[[nodiscard]] bool IsValid() const noexcept { return _constructed; }

		/** レイヤ 1 段を重ねる: src(その型の Params)のフラグが立った項目だけ、この Snapshot の値を src へ alpha ぶん寄せる。 */
		void Blend(int32_t slot, const void* params, float alpha);
		/** 全 slot について layer の値を重ねる(layer も Reset 済みであること)。 */
		void BlendAll(const PostProcessSnapshot& layer, float alpha);

		template<PostProcessParams T>
		[[nodiscard]] const T& Get() const noexcept
		{
			const int32_t slot{ SlotOf<T>() };
			ZEN_CHECK(Holds(slot)); // 未登録(プラグインの登録忘れ)/ この Snapshot の構築より後に登録された / ムーブ元
			return *static_cast<const T*>(Data(slot));
		}

		template<PostProcessParams T>
		[[nodiscard]] const T* TryGet() const noexcept
		{
			const int32_t slot{ SlotOf<T>() };
			return Holds(slot) ? static_cast<const T*>(Data(slot)) : nullptr;
		}

		/** 型付きの編集口(基底 / レイヤを書く側用。fn(T&))。未登録は no-op で false。 */
		template<PostProcessParams T, typename F>
		bool Edit(F&& fn)
		{
			const int32_t slot{ SlotOf<T>() };
			if (!Holds(slot))
			{
				return false;
			}
			fn(*static_cast<T*>(Data(slot)));
			return true;
		}

		/** 登録既定値だけの Snapshot(Snapshot を持たない RenderView(ミニ view / テスト)が読むフォールバック)。 */
		[[nodiscard]] static const PostProcessSnapshot& Defaults();

	private:
		template<PostProcessParams T>
		[[nodiscard]] static int32_t SlotOf() noexcept
		{
			return PostProcessRegistry::Get().SlotOf<T>();
		}
		/** この Snapshot がその slot を構築済みで持っているか。 */
		[[nodiscard]] bool Holds(const int32_t slot) const noexcept
		{
			return _constructed && slot >= 0 && static_cast<uint32_t>(slot) < _slotCount;
		}
		[[nodiscard]] void* Data(int32_t slot) noexcept;
		[[nodiscard]] const void* Data(int32_t slot) const noexcept;
		void Destroy() noexcept;

		std::vector<std::byte> _storage{}; // 16 バイト余分に取り、_base を整列させる
		std::byte* _base{ nullptr };
		uint32_t _slotCount{ 0 }; // 構築した slot の数(登録簿の先頭からこの数だけ)
		bool _constructed{ false };
	};
}
