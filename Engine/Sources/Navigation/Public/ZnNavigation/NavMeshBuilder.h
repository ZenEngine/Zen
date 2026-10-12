#pragma once
#include <ZnNavigation/NavigationApi.h>
#include <ZnNavigation/NavigationTypes.h>
#include <ZnCore/Containers/Array.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Strings/String.h>

#include <cstdint>

namespace zen::nav
{
	class NavGeometry;

	/**
	* 直列化したナビメッシュ(ヘッダ + タイル)。product・ファイル・テストで同じ形。
	* 中身(Detour のタイルデータ)は同じビルドで読むことが前提(版が違えば Load が失敗する)。
	*/
	struct NavMeshData final
	{
		TArray<uint8_t> bytes{};

		[[nodiscard]] bool IsEmpty() const noexcept { return bytes.Num() == 0; }
	};

	/** 構築の結果。失敗しても途中までのタイルは捨てる(data は空)。 */
	struct NavMeshBuildResult final
	{
		NavMeshData data{};
		uint32_t tileCount{ 0 };       // 歩ける面ができたタイルの数
		uint32_t polygonCount{ 0 };    // 全タイルのポリゴン数
		uint32_t emptyTileCount{ 0 };  // 形はあったが歩ける面ができなかったタイル
		bool succeeded{ false };
		String error{};
	};

	/** ナビを作る範囲(ワールドの軸平行な箱)。 */
	struct NavBounds final
	{
		Vector3f min{ 0.0f };
		Vector3f max{ 0.0f };
	};

	/**
	* Recast の標準手順(ボクセル化 → 歩けない所を削る → 領域 → 輪郭 → ポリゴン → 高さの詳細)をタイルごとに行い、
	* Detour のタイルデータを作る。
	* - タイル格子はワールド原点に固定(タイル (x, z) = [x, x+1) × tileSize)。各タイルは自分にかかる三角形だけ
	*   (高さの範囲もそのタイルの三角形から)で作るので、遠くに形を足しても他のタイルのバイト列は変わらない。
	* - bounds が空でなければ、どれかの箱にかかるタイルだけを作り、箱の外の歩ける面は捨てる。空なら形のある所全部。
	* 逐次処理なので、同じビルド・同じ入力なら結果はバイト一致する。
	*/
	[[nodiscard]] ZNNAVIGATION_API NavMeshBuildResult BuildNavMesh(const NavGeometry& geometry, const NavBuildSettings& settings,
		Span<const NavBounds> bounds = {});

	/** タイルの番号(ワールド原点に固定した格子)。 */
	struct NavTileCoord final
	{
		int32_t x{ 0 };
		int32_t z{ 0 };

		[[nodiscard]] friend bool operator==(const NavTileCoord&, const NavTileCoord&) = default;
	};

	/** 作り直した 1 タイル。bytes が空 = そのタイルには歩ける面が無い(置き換えると消える)。 */
	struct NavBuiltTile final
	{
		NavTileCoord coord{};
		TArray<uint8_t> bytes{};
		uint32_t polygonCount{ 0 };
	};

	struct NavTileBuildResult final
	{
		TArray<NavBuiltTile> tiles{};
		bool succeeded{ false };
		String error{};
	};

	/**
	* 指定したタイルだけを作る(部分更新。NavMesh::ReplaceTiles で差し替える)。各タイルは BuildNavMesh と同じ手順・同じ入力の
	* 扱いなので、全体を作り直したときと同じバイト列になる。範囲(bounds)の外のタイルは「歩ける面なし」として返る。
	* スレッド: 入力を読むだけの純関数(ワーカーで呼んでよい)。
	*/
	[[nodiscard]] ZNNAVIGATION_API NavTileBuildResult BuildNavMeshTiles(const NavGeometry& geometry, const NavBuildSettings& settings,
		Span<const NavBounds> bounds, Span<const NavTileCoord> tiles);

	/** ワールドの箱にかかるタイル(タイルの余白 = エージェント半径 + 3 セルぶん広げて数える = 影響を受けるタイル全部)。 */
	[[nodiscard]] ZNNAVIGATION_API TArray<NavTileCoord> NavTilesOverlapping(const NavBuildSettings& settings, const NavBounds& area);

	/** 直列化したナビメッシュの 1 タイル(データは NavMeshData を指す)。 */
	struct NavMeshTileView final
	{
		int32_t tileX{ 0 };
		int32_t tileZ{ 0 };
		Span<const uint8_t> bytes{};
	};

	/** 直列化したナビメッシュのタイル一覧(形式が壊れていれば空)。差分の検出・部分更新に使う。 */
	[[nodiscard]] ZNNAVIGATION_API TArray<NavMeshTileView> ListNavMeshTiles(const NavMeshData& data);
}
