#pragma once
// 焼き込み配置の差分反映(ProceduralLandscape.md §13.17.1)の同一性と差分。**純関数**(描画・物理の結線層が共有)。
// 同一性 = セクタの**結果**(個体列の中身 = ResPlacedInstances::SectorResultHash)× そのセクタに現れる型の署名
// (型の参照先 = メッシュ / マテリアルの資産 ID と**世代**・当たりのハッシュ・品質 tier など、消費者ごとに決める)。
// 入力ハッシュ(焼きの dirty 判定)は使わない = 台帳や型の参照先の差し替えで結果だけ変わる場合も拾う。
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Hash.h>
#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace zen
{
	/** セクタ鍵 (sectorX, sectorZ) → 64bit。 */
	[[nodiscard]] constexpr uint64_t PlacedSectorKey(const int32_t sectorX, const int32_t sectorZ) noexcept
	{
		return (static_cast<uint64_t>(static_cast<uint32_t>(sectorX)) << 32) | static_cast<uint32_t>(sectorZ);
	}

	/** 型集合のビット(bit t = 型 t。t ≥ 63 は bit 63 に畳む = 「63 以上のどれか」)。 */
	[[nodiscard]] constexpr uint64_t PlacedTypeBit(const uint32_t type) noexcept
	{
		return 1ull << (type < 63u ? type : 63u);
	}

	/**
	* セクタの署名 = 結果ハッシュ × salt(消費者全体に効く値: entity の平行移動・品質 tier 等)× そのセクタに現れる型の署名。
	* typeMask のビットに対応する型の署名だけを混ぜる(ビット 63 = 63 以上の型を全部混ぜる)。
	*/
	[[nodiscard]] inline uint64_t PlacedSectorSignatureOf(const uint64_t resultHash, const uint64_t typeMask, const uint64_t salt,
		const Span<const uint64_t> typeSignatures) noexcept
	{
		uint64_t signature{ Hash::Combine64(resultHash, salt) };
		for (uint32_t t = 0; t < typeSignatures.size(); ++t)
		{
			if ((typeMask & PlacedTypeBit(t)) != 0)
			{
				signature = Hash::Combine64(signature, Hash::Combine64(t, typeSignatures[t]));
			}
		}
		return signature;
	}

	/** 前回と今回の署名表の差分。changed = 新しい / 署名が違うセクタ(作り直す)、removed = 今回無いセクタ(外す)。昇順。 */
	struct PlacedSectorDelta final
	{
		std::vector<uint64_t> changed{};
		std::vector<uint64_t> removed{};
		[[nodiscard]] bool Empty() const noexcept { return changed.empty() && removed.empty(); }
	};

	[[nodiscard]] inline PlacedSectorDelta DiffPlacedSectors(const std::unordered_map<uint64_t, uint64_t>& previous,
		const std::unordered_map<uint64_t, uint64_t>& next)
	{
		PlacedSectorDelta delta{};
		for (const auto& [key, signature] : next)
		{
			const auto it{ previous.find(key) };
			if (it == previous.end() || it->second != signature)
			{
				delta.changed.push_back(key);
			}
		}
		for (const auto& [key, signature] : previous)
		{
			if (!next.contains(key))
			{
				delta.removed.push_back(key);
			}
		}
		std::sort(delta.changed.begin(), delta.changed.end());
		std::sort(delta.removed.begin(), delta.removed.end());
		return delta;
	}
}
