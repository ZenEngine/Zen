#pragma once
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Strings/String.h>
#include <array>
#include <cstdint>
#include <vector>

// ストランドの髪の cook(Docs/Design/StrandHair.md §2.2)。決定的な CPU 処理だけ(同じ入力 → 同じ出力のバイト列)。
//
//   ソース(曲線の集まり)
//     → 頂点 LOD(曲率で間引いた 3 段。粗い段の点は細かい段の点の部分集合 = 細かい段の曲線上にある)
//     → クラスタ(根の位置の格子。カリング・LOD・シミュレーションの単位)
//     → 並べ替え(クラスタごとにまとめ、クラスタの中は決定的な乱数順 = 「先頭 k% を描く」が一様な間引きになる)
//     → ガイド(クラスタごとの代表)と、各ストランドのガイド 3 本 + 重み
//     → 量子化(点 = 8B)
namespace zen
{
	/** 頂点 LOD の段数(0 = 最も細かい)。 */
	inline constexpr uint32_t kGroomVertexLodCount{ 3 };
	/** 1 ストランドの点数の上限(LOD0)。 */
	inline constexpr uint32_t kGroomMaxPointsPerStrand{ 64 };
	/** 1 グルームの上限(LOD0)。超えたら cook エラー(実行時に初めて分かる予算超過を作らない)。 */
	inline constexpr uint32_t kGroomMaxPoints{ 4'000'000 };
	inline constexpr uint32_t kGroomMaxStrands{ 200'000 };
	/** ストランドが持つガイドの本数。 */
	inline constexpr uint32_t kGroomGuidesPerStrand{ 3 };
	/** ガイド番号の「無し」。 */
	inline constexpr uint16_t kGroomNoGuide{ 0xFFFF };

	//---------------------------------------------------------------------------------------------
	// ソース(取り込み直後・手続き生成の出力)
	//---------------------------------------------------------------------------------------------

	/** ソースのストランド 1 本(点は GroomSource::positions / radii の連続した範囲。根 → 先の順)。 */
	struct GroomSourceStrand final
	{
		uint32_t firstPoint{ 0 };
		uint32_t pointCount{ 0 };
		float rootU{ 0.0f }; // 頭皮メッシュの UV(0..1)
		float rootV{ 0.0f };
		uint8_t group{ 0 };  // グループ(髪 / 眉 / まつ毛 …)= マテリアルスロット
	};

	/** 曲線の集まり(単位 = m)。 */
	struct GroomSource final
	{
		std::vector<Vector3f> positions{};
		std::vector<float> radii{}; // 点ごとの半径(m)。positions と同じ長さ
		std::vector<GroomSourceStrand> strands{};
	};

	/** テスト・検証用の手続き生成(球面から外向きに生える毛)。外部資産無しで cook〜描画を回すためのもの。 */
	struct ProceduralGroomDesc final
	{
		uint32_t strandCount{ 1000 };
		uint32_t pointsPerStrand{ 16 };
		float sphereRadius{ 0.1f };  // 根を置く球の半径(m)
		float length{ 0.15f };       // 毛の長さ(m)
		float lengthJitter{ 0.2f };  // 長さのばらつき(0..1。長さ × (1 ± jitter))
		float curl{ 0.0f };          // 巻きの振幅(m)。0 = まっすぐ
		float curlTurns{ 3.0f };     // 根から先までの巻き数
		float gravity{ 0.3f };       // 先ほど下へ垂れる量(0 = 垂れない)
		float rootRadius{ 0.00004f };// 根の半径(m)= 太さ 80µm
		float tipRadius{ 0.00001f }; // 先の半径(m)
		uint64_t seed{ 1 };
	};
	[[nodiscard]] GroomSource GenerateProceduralGroom(const ProceduralGroomDesc& desc);

	//---------------------------------------------------------------------------------------------
	// 頂点 LOD(1 本の曲線の間引き)
	//---------------------------------------------------------------------------------------------

	/**
	* 折れ線の点を「形への寄与が大きい順」に並べた番号列を返す(先頭 2 つは両端)。先頭 k 個を番号順に並べ直すと、
	* k 点での近似になる(Douglas-Peucker の分割順)。どの k でも元の点の部分集合なので、粗い近似の点は必ず細かい近似の
	* 曲線上にある(LOD の切り替えで形が跳ねない)。同じ入力なら同じ順(同点は番号の小さい方が先)。
	* outErrors[i] = 先頭 i+1 個を使ったときの最大誤差(元の折れ線からの距離・m)。単調非増加。
	*/
	void RankStrandPoints(Span<const Vector3f> points, std::vector<uint32_t>& outOrder, std::vector<float>& outErrors);

	//---------------------------------------------------------------------------------------------
	// cook の出力
	//---------------------------------------------------------------------------------------------

	/** 量子化した点(8B)。位置はクラスタの境界箱の中の 16bit、半径はグルームの最大半径に対する 8bit、u は根 0 → 先 255。 */
	struct GroomPackedPoint final
	{
		uint16_t x{ 0 };
		uint16_t y{ 0 };
		uint16_t z{ 0 };
		uint8_t radius{ 0 };
		uint8_t u{ 0 };
	};
	static_assert(sizeof(GroomPackedPoint) == 8);

	/** ストランド 1 本(40B)。点は頂点 LOD ごとの点バッファの連続した範囲。 */
	struct GroomStrand final
	{
		uint32_t pointOffset[kGroomVertexLodCount]{}; // 各 LOD の点バッファ内の開始位置
		float length{ 0.0f };                         // 根から先までの長さ(m。LOD0 の折れ線)
		uint16_t rootU{ 0 };                          // 頭皮の UV(0..65535)
		uint16_t rootV{ 0 };
		uint16_t cluster{ 0 };
		uint16_t seed{ 0 };                           // ストランドごとの乱数(シェーダの揺らぎ・間引きの判定)
		uint16_t guide[kGroomGuidesPerStrand]{ kGroomNoGuide, kGroomNoGuide, kGroomNoGuide }; // GroomCooked::guides の番号
		uint8_t guideWeight[kGroomGuidesPerStrand]{}; // 和 = 255
		uint8_t pointCount[kGroomVertexLodCount]{};   // 各 LOD の点数(2 以上)
		uint8_t group{ 0 };
		uint8_t pad[3]{};
	};
	static_assert(sizeof(GroomStrand) == 40);

	/** クラスタ(カリング・LOD・シミュレーションの単位)。ストランドは [firstStrand, firstStrand + strandCount) に並ぶ。 */
	struct GroomCluster final
	{
		Vector3f boundsMin{};   // 全点(LOD0)の境界箱。量子化の基準
		Vector3f boundsMax{};
		Vector3f rootCenter{};  // 根の重心
		float maxLength{ 0.0f };// クラスタ内の最長のストランド(シミュレーション後の境界の見積もりに使う)
		uint32_t firstStrand{ 0 };
		uint32_t strandCount{ 0 };
	};

	struct GroomCookSettings final
	{
		/** LOD0 の許容誤差(m)。この誤差に収まる最小の点数まで間引く(上限は kGroomMaxPointsPerStrand)。 */
		float lod0Tolerance{ 0.0002f };
		/** 1 クラスタの目標本数(根の格子の目の大きさをここから決める)。 */
		uint32_t targetStrandsPerCluster{ 128 };
		/** ガイドの割合(クラスタごとに少なくとも 1 本)。 */
		float guideRatio{ 0.02f };
		/** 並べ替えの乱数の種(資産の Guid から作る。同じ値なら同じ並び)。 */
		uint64_t seed{ 0 };
	};

	struct GroomCooked final
	{
		std::array<std::vector<GroomPackedPoint>, kGroomVertexLodCount> points{};
		std::vector<GroomStrand> strands{};   // クラスタ順。クラスタの中は決定的な乱数順
		std::vector<GroomCluster> clusters{};
		std::vector<uint32_t> guides{};       // ガイドのストランド番号(strands の添字)
		float maxRadius{ 0.0f };              // 半径の量子化の基準(m)
		Vector3f boundsMin{};                 // グルーム全体の境界箱
		Vector3f boundsMax{};
	};

	struct GroomCookResult final
	{
		bool ok{ false };
		String error{};       // ok == false のときの理由
		GroomCooked cooked{};
	};

	/** ソース → cook の出力。入力の不正(空・点数 2 未満・NaN・上限超過)は ok = false で理由を返す(黙って進まない)。 */
	[[nodiscard]] GroomCookResult CookGroom(const GroomSource& source, const GroomCookSettings& settings);

	/** 量子化した点を元の位置へ戻す(テストとランタイムの CPU 側の確認用)。 */
	[[nodiscard]] Vector3f UnpackGroomPosition(const GroomPackedPoint& point, const GroomCluster& cluster) noexcept;
	[[nodiscard]] float UnpackGroomRadius(const GroomPackedPoint& point, float maxRadius) noexcept;
}
