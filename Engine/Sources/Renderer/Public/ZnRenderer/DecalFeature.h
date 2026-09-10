#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnCore/Containers/SlotMap.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>
#include <vector>

namespace zen
{
	/**
	* デカール 1 個の記述(binder が component + transform から充填する純データ)。
	* SRV は binder が bridge で解決済みの bindless index(未解決 = 0xFFFFFFFF。Renderer は Res* を知らない)。
	*/
	struct DecalDesc final
	{
		Vector3f position{ 0.0f, 0.0f, 0.0f };
		Quaternion rotation{ Quaternion::Identity }; // ボックスの向き(投影はローカル -Z)
		Vector3f halfExtents{ 0.5f, 0.5f, 0.5f };
		float opacity{ 1.0f };
		float edgeFade{ 0.1f };          // 縁フェード幅(m)
		float angleFadeStartDeg{ 45.0f };
		float angleFadeEndDeg{ 80.0f };
		float tint[4]{ 1.0f, 1.0f, 1.0f, 1.0f };
		int32_t sortOrder{ 0 };          // 昇順=後勝ち(CPU ソートのみ。GPU レコードには載らない)
		uint32_t albedoSrv{ 0xFFFFFFFFu };
		uint32_t normalSrv{ 0xFFFFFFFFu };
		uint32_t ormSrv{ 0xFFFFFFFFu };
	};

	/**
	* GPU デカールレコード(112B。DecalPass が raw バッファで読む。レイアウトはシェーダ
	* Decal.slang の LoadDecal と一致必須)。basis* はデカールローカル軸のワールド表現(投影 = -forward)。
	*/
	struct GpuDecal final
	{
		float position[3];
		float opacity;
		float basisRight[3];
		float invEdgeFade;    // 1 / max(edgeFade, 1cm)
		float basisUp[3];
		float cosAngleStart;  // cos(angleFadeStartDeg)
		float basisForward[3];
		float cosAngleEnd;    // cos(angleFadeEndDeg)
		float halfExtents[3];
		uint32_t albedoSrv;
		float tint[4];
		uint32_t normalSrv;
		uint32_t ormSrv;
		float _pad0;
		float _pad1;
	};
	static_assert(sizeof(GpuDecal) == 112);

	struct DecalEntry final
	{
		DecalDesc desc{};
	};

	using DecalHandle = dod::slot_map_key64<DecalEntry>;

	/**
	* デカールの feature(Acquire/Update/Release ハンドル API。ライト/ReflectionProbe と同型)。
	* CPU 側の sortOrder 昇順配列(Packed)を保持するだけの純データコンテナで、GPU upload と
	* per-view のカリング/分割は DecalPass 側の責務(per-view で可視集合が変わるため)。
	*/
	class ZNRENDERER_API DecalFeature final
	{
	public:
		/** RenderScene の型キー登録名(RenderScene::Get<T>/Find<T>)。 */
		static constexpr const char8_t* kFeatureName{ u8"DecalFeature" };

		DecalFeature() = default;
		~DecalFeature() = default;

		DecalFeature(const DecalFeature&) = delete;
		DecalFeature& operator=(const DecalFeature&) = delete;

		[[nodiscard]] DecalHandle AcquireDecal(const DecalDesc& desc);
		void UpdateDecal(DecalHandle handle, const DecalDesc& desc);
		/** デカールを外す。無効ハンドルは no-op(冪等)。 */
		void ReleaseDecal(DecalHandle handle);

		/** 毎フレーム(DecalPass が pull 時に)呼ぶ: sortOrder 昇順の GPU レコード配列を再構築する。 */
		/**
		* GPU レコード配列(sortOrder 昇順)を作り直す。内容は view 非依存なので、frameIndex
		* (device のフレーム番号)で 1 フレーム 1 回に絞る = view が増えても作り直しは 1 回。
		*/
		void UpdateReady(uint64_t frameIndex);

		/** sortOrder 昇順の GPU レコード配列(UpdateReady 後に有効)。 */
		[[nodiscard]] Span<const GpuDecal> Packed() const noexcept
		{
			return Span<const GpuDecal>{ _packed.data(), _packed.size() };
		}

		[[nodiscard]] uint32_t DecalCount() const noexcept { return static_cast<uint32_t>(_decals.size()); }

	private:
		dod::slot_map<DecalEntry> _decals{};
		uint64_t _readyUpdatedFrame{ 0 };  // このフレームで作り直し済み(0 = 未実施。frameIndex + 1 を格納)
		std::vector<GpuDecal> _packed{}; // sortOrder 昇順(描画順=合成順)
	};
}
