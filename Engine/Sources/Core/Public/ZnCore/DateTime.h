#pragma once

#include <ZnCore/CoreApi.h>
#include <compare>
#include <cstdint>

namespace zen
{
	/**
	* 壁時計(カレンダー)時刻を表す値型。C#の System.DateTime / UnrealのFDateTime 相当の最小版。
	*
	* 設計メモ:
	* - 経過時間の計測には使わない。単調増加クロックは [[PlatformInstant]] / [[Duration]] を使うこと
	*   (Rustの std::time::Instant に相当)。壁時計はNTP補正等で逆行しうるので用途を分ける。
	* - フィールドはカレンダー分解済み。std::chrono のような単位演算は意図的に持たない
	*   (ログのタイムスタンプ・ファイル名生成という用途には過剰なため)。
	*/
	struct ZNCORE_API DateTime final
	{
		int32_t  year{};         // 西暦 (例: 2026)
		uint8_t  month{};        // 1-12
		uint8_t  day{};          // 1-31
		uint8_t  hour{};         // 0-23
		uint8_t  minute{};       // 0-59
		uint8_t  second{};       // 0-60 (うるう秒)
		uint16_t millisecond{};  // 0-999

		auto operator<=>(const DateTime&) const = default;

		/** 端末ローカルのタイムゾーンでの現在時刻。 */
		[[nodiscard]] static DateTime Now() noexcept;

		/** 協定世界時(UTC)での現在時刻。 */
		[[nodiscard]] static DateTime UtcNow() noexcept;
	};
}
