#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/Guid.h>
#include <array>
#include <cstdint>
#include <unordered_map>

namespace zen
{
	/**
	* サブサーフェスのプロファイル 1 個の GPU 表現(Docs/Design/SubsurfaceScattering.md §8.1)。80B(float4 × 5)の平らな struct
	* (配列メンバを持たない: 画素ごとに大きい struct を Load して配列メンバを動的 index すると遅くなる)。
	* シェーダ側のミラーと同じ並び。距離はメートル。
	*/
	struct SubsurfaceProfileGpu final
	{
		float diffusionDistance[3]{ 0.003f, 0.00105f, 0.0006f }; // Burley の d。r / g / b
		float transmission{ 1.0f };

		float thicknessScale{ 0.02f };
		float shadowThickness{ 1.0f };
		float roughness0{ 0.75f };
		float roughness1{ 1.3f };

		float boundaryBleed[3]{ 0.0f, 0.0f, 0.0f };
		float lobeMix{ 0.85f };

		float transmissionTint[3]{ 1.0f, 1.0f, 1.0f };
		float transmissionNormalScale{ 0.3f };

		uint32_t albedoMode{ 0 }; // 0 = Post / 1 = PrePost
		uint32_t pad0{ 0 };
		uint32_t pad1{ 0 };
		uint32_t pad2{ 0 };
	};
	static_assert(sizeof(SubsurfaceProfileGpu) == 80); // float4 × 5(256 枠で 20KB)

	/**
	* サブサーフェスのプロファイルの枠の表(シーンごと。Docs/Design/SubsurfaceScattering.md §8.1)。純 CPU の台帳で、
	* GPU バッファへの転送は別(表の中身と「変わった」印を提供するだけ)。
	*
	* - 枠は kCapacity 個固定。**枠 0 = 既定のプロファイル**(r.SSS.* の CVar。SetDefault で毎フレーム渡してよい)。
	*   プロファイル未指定のマテリアルは枠 0 を使う。
	* - 枠番号は G-Buffer の 8bit にそのまま入る(0..255)。
	* - Acquire / Release は参照数で数える(同じプロファイルを使うマテリアルの結線が複数あっても枠は 1 つ)。
	* - 参照が 0 になった枠を別のプロファイルへ使い回すのは**次のフレーム以降**(同じフレームの G-Buffer に古い番号が
	*   残っていても、そのフレームの間は元のプロファイルのまま読める)。
	* - 枠が足りなければ枠 0 を返す(既定のプロファイルで描く)。正規の経路では cook が資産の総数を 255 以下に保つので
	*   到達しない防御。到達したら OverflowCount で分かる(呼び出し側がログを出す)。
	*/
	class ZNRENDERER_API SubsurfaceProfileTable final
	{
	public:
		static constexpr uint32_t kCapacity{ 256 };
		static constexpr uint32_t kDefaultSlot{ 0 };

		SubsurfaceProfileTable();

		/** 枠 0(既定のプロファイル)の中身を置く。値が変わったときだけ「変わった」印が立つ。 */
		void SetDefault(const SubsurfaceProfileGpu& profile) noexcept;

		/**
		* プロファイルの参照を 1 つ増やし、枠番号を返す。初めての id なら空き枠を割り当てて中身を書く。
		* 既に枠を持つ id なら参照数を増やすだけ(中身は Update で変える)。無効な id・枠切れ = kDefaultSlot(参照数は数えない)。
		* frameIndex は「今のフレーム」(解放済みの枠を再利用してよいかの判定に使う)。
		*/
		[[nodiscard]] uint32_t Acquire(const Guid& id, const SubsurfaceProfileGpu& profile, uint64_t frameIndex);

		/** Acquire の対。参照が 0 になった枠は frameIndex のフレームの間は再利用されない。未登録の id は何もしない。 */
		void Release(const Guid& id, uint64_t frameIndex) noexcept;

		/** 登録済みのプロファイルの中身を差し替える(資産の再ロード)。未登録なら false。値が同じなら印は立てない。 */
		bool Update(const Guid& id, const SubsurfaceProfileGpu& profile) noexcept;

		/** 登録済みなら枠番号、無ければ kDefaultSlot。参照数は変えない。 */
		[[nodiscard]] uint32_t FindSlot(const Guid& id) const noexcept;
		/** その id の参照数(未登録 = 0)。 */
		[[nodiscard]] uint32_t ReferenceCount(const Guid& id) const noexcept;

		/** 表の中身(kCapacity 要素。GPU へそのまま転送する)。 */
		[[nodiscard]] Span<const SubsurfaceProfileGpu> Entries() const noexcept { return Span<const SubsurfaceProfileGpu>{ _entries.data(), _entries.size() }; }

		/** 前回 ClearDirty してから中身が変わったか(GPU への転送が要るか)。 */
		[[nodiscard]] bool IsDirty() const noexcept { return _dirty; }
		void ClearDirty() noexcept { _dirty = false; }

		/**
		* このシーンに、肌の拡散の分離が要るマテリアル(ResMaterial::UsesSubsurface)が結線されたことを記す(結線層が呼ぶ)。
		* 一度立ったらシーンの寿命の間立ったまま(結線が消えても下ろさない = 保守側。肌が一度も出ないシーンで
		* 分離バッファと SSS パスを省くのが目的。SubsurfaceScattering.md §8.2)。
		*/
		void MarkSubsurfaceMaterialBound() noexcept { _subsurfaceMaterialBound = true; }
		[[nodiscard]] bool HasSubsurfaceMaterials() const noexcept { return _subsurfaceMaterialBound; }

		/** 使用中の枠の数(枠 0 を含まない)。 */
		[[nodiscard]] uint32_t UsedCount() const noexcept { return static_cast<uint32_t>(_slots.size()); }
		/** 枠切れで枠 0 に落とした回数(累計)。 */
		[[nodiscard]] uint32_t OverflowCount() const noexcept { return _overflowCount; }

	private:
		struct SlotInfo final
		{
			uint32_t slot{ 0 };
			uint32_t referenceCount{ 0 };
		};

		static constexpr uint64_t kNeverReleased{ ~0ull };

		[[nodiscard]] uint32_t FindFreeSlot(uint64_t frameIndex) const noexcept;

		std::array<SubsurfaceProfileGpu, kCapacity> _entries{};
		std::array<uint8_t, kCapacity> _occupied{};          // 1 = 使用中(枠 0 は常に 1)
		std::array<uint64_t, kCapacity> _releasedFrame{};    // 最後に解放されたフレーム(未解放 = kNeverReleased)
		std::unordered_map<Guid, SlotInfo> _slots{};
		uint32_t _overflowCount{ 0 };
		bool _dirty{ true };
		bool _subsurfaceMaterialBound{ false };
	};
}
