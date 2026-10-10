#pragma once
#include <ZnWorldPartition/WorldPartitionApi.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Strings/String.h>

#include <cstdint>
#include <vector>

// World Partition の基本の型(Docs/Design/WorldPartition.md §14)。
namespace zen::wp
{
	/** 軸に沿った箱(ワールド座標・m)。 */
	struct Aabb final
	{
		Vector3f min{ 0.0f, 0.0f, 0.0f };
		Vector3f max{ 0.0f, 0.0f, 0.0f };

		[[nodiscard]] static Aabb Point(const Vector3f& p) noexcept { return Aabb{ p, p }; }
		[[nodiscard]] Vector3f Center() const noexcept { return (min + max) * 0.5f; }
		[[nodiscard]] Vector3f Extent() const noexcept { return max - min; }
		ZNWORLDPARTITION_API void Merge(const Aabb& other) noexcept;
	};

	/**
	* 格子 1 枚(距離帯ごとに重ねる。小さい物は細かい格子・短い距離、大きい物は粗い格子・長い距離)。
	* 個体は「水平の大きさが cellSize 以下の、最も細かい格子」に入る(格子は cellSize の昇順で並べる)。
	*/
	struct GridDesc final
	{
		String name{};
		float cellSize{ 128.0f };       // セルの一辺(m)
		float loadingRange{ 256.0f };   // source からこの距離(水平)以内のセルを要る扱いにする
		bool blockOnSlowStreaming{ false }; // この格子のセルが遅れたら、止める指定の source を止める(§14.5)
	};

	/** セルの番号(格子の番号 + 格子内の座標)。座標 = floor((位置 - 原点) / cellSize)。 */
	struct CellKey final
	{
		uint16_t grid{ 0 };
		int32_t x{ 0 };
		int32_t z{ 0 };
		[[nodiscard]] bool operator==(const CellKey&) const noexcept = default;
	};

	/** source が求める状態。Loaded = 準備まで(メモリにある・World には出さない)/ Activated = World に出す。 */
	enum class CellTargetState : uint8_t
	{
		Unloaded = 0,
		Loaded = 1,
		Activated = 2,
	};

	/** セルの状態(§14.3)。Preparing 中の取り消しは結果を捨てるだけ(公開済みのものを外す処理は走らない)。 */
	enum class CellState : uint8_t
	{
		Unloaded = 0,
		Preparing = 1, // 準備中(失敗し得る段。まだ何も公開していない)
		Prepared = 2,  // 準備済み(公開は失敗しない)
		Active = 3,    // World に出ている(描画・物理・Entity)
		Failed = 4,    // 準備に失敗(目標が Unloaded になるまでやり直さない)
	};

	[[nodiscard]] ZNWORLDPARTITION_API const char8_t* ToString(CellState state) noexcept;

	/**
	* ストリーミングの入力(ゲーム側が登録する。プレイヤー・カメラ・先回りの地点)。複数の source は最大値で合成する
	* (目標の状態は高い方・優先度は高い方)。
	*/
	struct StreamingSource final
	{
		Vector3f position{ 0.0f, 0.0f, 0.0f };
		Vector3f velocity{ 0.0f, 0.0f, 0.0f };   // 優先度に使う(進行方向のセルが先)
		CellTargetState target{ CellTargetState::Activated };
		float rangeScale{ 1.0f };                // 格子の loadingRange に掛ける
		int32_t priority{ 0 };                   // 大きいほど先(同じ優先度の中は到達までの時間の短い順)
		bool blockOnSlowStreaming{ false };      // 足元のセル(止める指定の格子)が Active でなければ止める(§14.5)
	};

	/**
	* 静的ジオメトリの個体(FastGeo 相当。Entity を作らず描画へ直接登録する)。cook がコンポーネントの定義から 1 回だけ求めた値。
	* メッシュ・マテリアルは塊の依存表の索引。transform はワールドの TRS(親の合成済み)。
	*/
	struct StaticGeometryInstance final
	{
		uint32_t mesh{ 0 };                       // StaticGeometryChunk::assets の索引
		std::vector<uint32_t> materialOverrides{}; // slot ごと。UINT32_MAX = 既定のマテリアル
		Vector3f translation{ 0.0f, 0.0f, 0.0f };
		Quaternion rotation{ Quaternion::Identity };
		Vector3f scale{ 1.0f, 1.0f, 1.0f };
		uint64_t stableId{ 0 };                   // 編集データの個体の id(cooked の local id)。ピッキング・昇格・同等性の照合
	};

	inline constexpr uint32_t kDefaultMaterial{ 0xFFFFFFFFu };

	/** セル 1 個ぶんの静的ジオメトリ。 */
	struct StaticGeometryChunk final
	{
		std::vector<Guid> assets{};                  // メッシュとマテリアルの依存表(重複なし)
		std::vector<StaticGeometryInstance> instances{};
		[[nodiscard]] bool Empty() const noexcept { return instances.empty(); }
	};
}
