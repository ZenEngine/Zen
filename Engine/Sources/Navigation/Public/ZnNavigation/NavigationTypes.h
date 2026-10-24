#pragma once
#include <cstdint>

// ナビゲーションメッシュの設定と共通の型(Docs/Design/Navigation.md)。単位はメートル・Y が上。
namespace zen::nav
{
	/** 三角形 / ポリゴンのエリア。0 = 歩けない(Recast の RC_NULL_AREA)。1..62 = ゲームが決める。63 = 既定の歩ける面。 */
	using NavAreaId = uint8_t;
	inline constexpr NavAreaId kNavAreaNull{ 0 };
	inline constexpr NavAreaId kNavAreaWalkable{ 63 };

	/** 歩くもの(エージェント)の寸法。既定 = CharacterControllerComponent の既定(半径 0.3・全高 1.8・最大傾斜 50°)。 */
	struct NavAgentSettings final
	{
		float radius{ 0.3f };          // 壁から離す距離
		float height{ 1.8f };          // 頭上に必要な高さ
		float maxClimb{ 0.45f };       // 登り降りできる段差
		float maxSlopeDegrees{ 50.0f }; // 歩ける最大の傾斜
	};

	/**
	* 構築の設定。ボクセルの大きさとタイルの大きさ。tileSize は cellSize で**割り切れること**(割り切れないと格子の幅が
	* ずれ、地形セクタ 128 m = タイル 4 枚に揃わない。BuildNavMesh が失敗にする)。既定 = 32 m / 0.16 m = 200 セル。
	*/
	struct NavBuildSettings final
	{
		NavAgentSettings agent{};
		float cellSize{ 0.16f };           // XZ のボクセル幅(エージェント半径 0.3 m = 2 セル)
		float cellHeight{ 0.1f };          // Y のボクセル幅
		float tileSize{ 32.0f };           // タイルの一辺(m)。cellSize で割り切れる値にする
		float minRegionArea{ 2.0f };       // これより小さい孤立した島は捨てる(m²)
		float mergeRegionArea{ 8.0f };     // これより小さい領域は隣とまとめる(m²)
		float maxEdgeLength{ 6.0f };       // 輪郭の辺の最大長(m)。0 = 制限なし
		float maxEdgeError{ 1.3f };        // 輪郭を単純化するときの誤差(セル)
		float detailSampleDistance{ 6.0f }; // 高さの詳細メッシュのサンプル間隔(セル)。0 = 詳細なし
		float detailSampleMaxError{ 1.0f }; // 詳細メッシュの高さ誤差(セル)
		// 同時に持てるタイルの上限(2 の冪に切り上げる)。32bit の polyRef を分け合う: タイル 4096(12 bit)なら 1 タイルの
		// ポリゴンは 1024(10 bit)まで。格子はワールド原点に固定(タイル = floor(座標 / tileSize))なので、形を足しても
		// 他のタイルの位置は動かない。
		uint32_t maxTiles{ 4096 };
	};

	/** 経路・クエリの結果。 */
	enum class NavQueryStatus : uint8_t
	{
		Success,        // 目的地まで届いた
		Partial,        // 目的地に届かず、途中の最も近い点まで
		NoStartPoly,    // 始点の近くに歩ける面が無い
		NoEndPoly,      // 終点の近くに歩ける面が無い
		Failed,         // その他(容量不足・ナビメッシュ未読込)
	};
}
