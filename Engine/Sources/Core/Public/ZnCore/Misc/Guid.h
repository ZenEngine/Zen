#pragma once

#include <ZnCore/CoreApi.h>
#include <ZnCore/Strings/String.h>
#include <cstdint>
#include <cstring>
#include <functional> // std::hash 特殊化(unordered_map キー対応)
#include <optional>
#include <string_view>

namespace zen
{
	/**
	* 128bitのグローバル一意ID。アセットの一次identityとして使う
	* (パスは可変メタデータで、参照はGuidで解決する方針)。
	*
	* アセットファイルに埋め込まれるため、ファイルコピーでGuidが複製される。
	* アセットレジストリ側で「同一Guidが複数パスに存在したら再発行」を必須ルールとすること。
	*/
	struct ZNCORE_API Guid final
	{
		uint64_t low{ 0 };
		uint64_t high{ 0 };

		/** ランダム(version 4)のGuidを生成する。 */
		[[nodiscard]] static Guid Generate();

		[[nodiscard]] constexpr bool IsValid() const noexcept { return low != 0 || high != 0; }
		[[nodiscard]] constexpr bool operator==(const Guid&) const noexcept = default;

		/** "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx" 形式。 */
		[[nodiscard]] String ToString() const;
		/** ToString の逆(ハイフンの有無・大文字小文字は問わない。16 進 32 桁でなければ nullopt)。 */
		[[nodiscard]] static std::optional<Guid> TryParse(std::u8string_view text) noexcept;

		/** バイナリシリアライズ(Archive.h / どちらのアーカイブでも使える)。 */
		template<typename TArchive>
		void Serialize(TArchive& archive)
		{
			archive.SerializeBytes(this, sizeof(Guid));
		}
	};
	static_assert(sizeof(Guid) == 16);
}

/** unordered_map/set のキーにそのまま使えるようにする(`std::hash` 特殊化)。 */
template<>
struct std::hash<zen::Guid>
{
	[[nodiscard]] size_t operator()(const zen::Guid& g) const noexcept
	{
		return static_cast<size_t>(g.low ^ (g.high * 0x9E3779B97F4A7C15ull));
	}
};
