#pragma once

#include <ZnInput/InputApi.h>
#include <ZnInput/PlayerInput.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace zen::input
{
	/**
	* ローカルプレイヤー入力の台帳(プロセスに 1 つ。合成ルート=EngineLoop が所有)。
	* 番号=配列位置(0=メインビューポート)。per-world 添付(WorldInputAttachment)は PlayerInputComponent の
	* playerIndex でここを引き、そのプレイヤーのマッピング集合へコンテキストを積む。
	* 実体は unique_ptr で保持しアドレスを動かさない(InputSystem を参照する側が生存中に無効化されない)。
	*/
	class ZNINPUT_API PlayerInputRegistry final
	{
	public:
		PlayerInputRegistry() = default;
		PlayerInputRegistry(const PlayerInputRegistry&) = delete;
		PlayerInputRegistry& operator=(const PlayerInputRegistry&) = delete;

		/** プレイヤーを追加し番号を返す。 */
		int32_t Add(const PlayerInputDesc& desc);
		[[nodiscard]] PlayerInput* Get(int32_t index) noexcept;
		[[nodiscard]] const PlayerInput* Get(int32_t index) const noexcept;
		[[nodiscard]] int32_t Count() const noexcept { return static_cast<int32_t>(_players.size()); }

		template<class TFn>
		void ForEach(TFn&& fn)
		{
			for (const std::unique_ptr<PlayerInput>& player : _players)
			{
				fn(*player);
			}
		}

	private:
		std::vector<std::unique_ptr<PlayerInput>> _players{};
	};
}
