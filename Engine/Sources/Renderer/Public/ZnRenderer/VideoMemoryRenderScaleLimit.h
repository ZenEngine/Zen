#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	/**
	* ビデオメモリ予算に応じた内部解像度比の上限(r.RenderScale の自動制限)。
	*
	* 使用量が OS の予算を超えると、OS はこのプロセスのメモリをシステムメモリへ退避し、GPU は PCIe 越しに
	* 読み書きするようになる(巨大窓の最大化で GPU 時間が数十倍になった実例がある)。内部解像度を下げれば
	* RenderGraph のトランジェントと解像度追従の履歴テクスチャが縮み、作業セットを予算内へ戻せる。
	*
	* 挙動(1 描画フレームに 1 回 Update):
	*  - 予算超過が続く → LowerCooldownFrames ごとに上限を StepFactor 倍へ下げる(下限 minScale)。
	*    待つのは、下げた効果(使われなくなった RenderGraph ヒープの破棄 = FramesUntilHeapRelease)が
	*    使用量に現れるまで次を下げないため。
	*  - 予算に RaiseHeadroomRatio 以上の空きがある状態で raise の待ちが過ぎた → 上限を 1 段戻す。
	*    戻した直後(RaiseProbationFrames 以内)にまた超過したら、次に戻すまでの待ちを倍にする(振動の抑止)。
	*  - 予算が不明(Null デバイス等)/無効化 → 上限 1(制限なし)。
	*
	* 状態を持つだけの純ロジック(GPU に触れない)。所有者は RenderSystem。
	*/
	class ZNRENDERER_API VideoMemoryRenderScaleLimit final
	{
	public:
		struct Settings final
		{
			bool enabled{ true };
			float minScale{ 0.5f };
		};

		static constexpr float StepFactor{ 0.85f };
		static constexpr uint64_t LowerCooldownFrames{ 120 };
		static constexpr uint64_t InitialRaiseCooldownFrames{ 300 };
		static constexpr uint64_t MaxRaiseCooldownFrames{ 300 * 16 };
		static constexpr uint64_t RaiseProbationFrames{ 600 };
		static constexpr float RaiseHeadroomRatio{ 0.10f };

		/** 今フレームの状況で上限を更新し、更新後の上限を返す。frameIndex は単調増加の描画フレーム番号。 */
		float Update(const rhi::VideoMemoryStatus& status, uint64_t frameIndex, const Settings& settings);

		/** 現在の上限(1 = 制限なし)。 */
		[[nodiscard]] float Limit() const noexcept { return _limit; }

	private:
		void Reset() noexcept;

		float _limit{ 1.0f };
		bool _hasChanged{ false };
		uint64_t _lastChangeFrame{ 0 };
		bool _hasRaised{ false };
		uint64_t _lastRaiseFrame{ 0 };
		uint64_t _raiseCooldownFrames{ InitialRaiseCooldownFrames };
	};
}
