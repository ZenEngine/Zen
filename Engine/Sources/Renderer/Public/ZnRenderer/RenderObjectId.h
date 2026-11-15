#pragma once
#include <cstdint>

namespace zen
{
	/**
	* 描画物の ID。**ゲーム側(結線層)が採番する**: 描画側のデータに触らずに振れるので、sim と描画を重ねても
	* 「作る」と同じ同期点で ID が決まる。描画側は、種類ごとの Feature が ID → 自分の内部ハンドルの表(RenderObjectTable)を持つ。
	* ID の空間は**種類ごと**(ポイントライト / スポットライト / ディレクショナルライト / 静的メッシュ / スキンメッシュ)。
	* generation は index の再利用への遅着を弾くための世代(0 = 無効)。
	*/
	struct RenderObjectId final
	{
		uint32_t index{ 0 };
		uint32_t generation{ 0 };

		[[nodiscard]] bool IsValid() const noexcept { return generation != 0; }
		[[nodiscard]] bool operator==(const RenderObjectId& other) const noexcept
		{
			return index == other.index && generation == other.generation;
		}
	};
}
