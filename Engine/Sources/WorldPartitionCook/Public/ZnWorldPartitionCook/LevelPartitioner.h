#pragma once
#include <ZnWorldPartitionCook/WorldPartitionCookApi.h>
#include <ZnWorldPartition/WorldPartitionManifest.h>

#include <cstddef>
#include <unordered_map>
#include <vector>

namespace zen::wp
{
	/** cook の分割の設定(レベルの World Partition の拡張から来る)。 */
	struct LevelPartitionSettings final
	{
		float originX{ 0.0f };
		float originZ{ 0.0f };
		std::vector<GridDesc> grids{};
		/** 静的ジオメトリの塊(Entity を作らない)へ回すか。false = 全部をエンティティの塊へ(同等性の試験・切り分け用)。 */
		bool staticGeometry{ true };
		/** メッシュのローカルの bounds(Guid → 箱)。無いメッシュは位置の点で数える(大きさの分からない個体 = 最も細かい格子)。 */
		std::unordered_map<Guid, Aabb> meshBounds{};
		/**
		* ルートのまとまり(ルートの local id → そのまとまりが参照する全資産。子孫・スクリプトの値を含む)。C# の cook が
		* エンティティの参照から集めて渡す。セルの依存(§15)と、常時常駐の依存(レベルの Hard)の振り分けに使う。
		* 無いまとまりは、StaticMesh のメッシュとマテリアルの上書きだけを数える(cook の読み取りで分かる分)。
		*/
		std::unordered_map<uint64_t, std::vector<Guid>> rootAssets{};
	};

	/** 常時常駐にした理由(個体のまとまり = ルートとその子孫ごと)。 */
	enum class AlwaysLoadedReason : uint8_t
	{
		None = 0,
		Script,               // スクリプトを持つ(ゲームプレイの個体。セルをまたぐ参照を解けないので常駐)
		Reference,            // 参照プロパティを持つ・参照されている(セルをまたぐ参照は未対応)
		UnsupportedComponent, // セルへ入れてよい型の許可リストに無いコンポーネント
		MovableBody,          // Static でない剛体(セルの外へ動き得る)
		TooLarge,             // どの格子のセルにも収まらない大きさ
		NoTransform,          // 位置が無い
	};

	[[nodiscard]] ZNWORLDPARTITIONCOOK_API const char8_t* ToString(AlwaysLoadedReason reason) noexcept;

	struct LevelPartitionReportEntry final
	{
		uint64_t rootLocalId{ 0 };
		String rootName{};
		AlwaysLoadedReason reason{ AlwaysLoadedReason::None };
		String detail{}; // 型名など
	};

	struct LevelPartitionResult final
	{
		bool succeeded{ false };
		String error{};
		std::vector<std::byte> alwaysLoaded{}; // 常時常駐のエンティティ列('ZPFB'。LevelProduct::entities へ)
		WorldPartitionManifest manifest{};     // セル(LevelProduct::partition へ)
		uint32_t entityChunkRoots{ 0 };        // セルのエンティティの塊へ入れたまとまりの数
		uint32_t staticInstances{ 0 };         // 静的ジオメトリへ変換した個体の数
		std::vector<Guid> alwaysLoadedDependencies{}; // 常時常駐の個体が参照する資産(レベルの ImportMap で Hard。それ以外の依存は Streaming)
		std::vector<LevelPartitionReportEntry> alwaysLoadedReport{}; // 常時常駐にしたまとまりと理由(全件)
	};

	/**
	* cook 済みのレベルのエンティティ列('ZPFB')を分ける(Docs/Design/WorldPartition.md §14.2)。
	* 単位 = ルートとその子孫(まとまりごと 1 か所へ)。所属のセル = まとまりの bounds の中心。格子 = 水平の大きさが
	* cellSize 以下の最も細かい格子。静的ジオメトリ = 子を持たない個体で、コンポーネントが Transform + StaticMesh だけ・
	* 表示・参照なし(許可リスト。表に無い機能を 1 つでも使えばエンティティのまま = 黙って落とさない)。
	* 個体の local id(安定キー)は分けても変わらない。
	*/
	[[nodiscard]] ZNWORLDPARTITIONCOOK_API LevelPartitionResult PartitionCookedLevel(
		Span<const std::byte> cookedEntities, const LevelPartitionSettings& settings);
}
