#pragma once
#include <ZnWorldPartition/WorldPartitionTypes.h>
#include <ZnCore/Containers/Span.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen::wp
{
	/** セル 1 個の目録と中身(cook が確定する)。 */
	struct CellDesc final
	{
		CellKey key{};
		Aabb bounds{};                          // 中身の bounds の合併(セルの四角からはみ出し得る = 中心で所属を決めるため)
		std::vector<std::byte> entityChunk{};   // cooked エンティティ列('ZPFB'。空 = Entity なし)
		StaticGeometryChunk staticGeometry{};   // 静的ジオメトリ(Entity を作らない)
		/**
		* このセルの中身が参照する資産(重複なし)。準備の段で読み、セルを捨てたら貸し出しを返す(§15)。レベルの ImportMap では
		* Streaming(自動では読まない・cook の閉包には入る)。常時常駐の個体も使う資産は Hard のまま(ここにあっても外れない)。
		*/
		std::vector<Guid> dependencies{};
	};

	/**
	* レベルの分割の目録(LevelProduct::partition に入る。'ZNWP')。格子・原点・セル。
	* 常時常駐の個体は LevelProduct::entities のまま(ここには入らない)。
	*/
	struct WorldPartitionManifest final
	{
		float originX{ 0.0f };
		float originZ{ 0.0f };
		std::vector<GridDesc> grids{};
		std::vector<CellDesc> cells{};

		[[nodiscard]] bool Empty() const noexcept { return cells.empty(); }
		/** 格子の検査(1 枚以上・cellSize > 0 の昇順・loadingRange > 0)。違えば理由を返す。 */
		[[nodiscard]] ZNWORLDPARTITION_API bool ValidateGrids(String* outError = nullptr) const;
	};

	/** 位置が入るセルの座標(格子の原点からの floor)。 */
	[[nodiscard]] ZNWORLDPARTITION_API CellKey CellKeyAt(const WorldPartitionManifest& manifest, uint16_t grid, const Vector3f& position);
	/** セルの四角(水平。y は bounds のものを使う呼び手が埋める)。 */
	[[nodiscard]] ZNWORLDPARTITION_API Aabb CellSquare(const WorldPartitionManifest& manifest, const CellKey& key);

	[[nodiscard]] ZNWORLDPARTITION_API std::vector<std::byte> SaveManifest(const WorldPartitionManifest& manifest);
	/** 読めなければ false(マジック・版・長さ・格子の検査)。outManifest は失敗時に空。 */
	[[nodiscard]] ZNWORLDPARTITION_API bool LoadManifest(Span<const std::byte> bytes, WorldPartitionManifest& outManifest);
}
