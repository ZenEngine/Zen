#pragma once
#include <ZnNavigation/NavigationApi.h>
#include <ZnNavigation/NavigationTypes.h>
#include <ZnCore/Containers/Array.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Vector3.h>

#include <cstdint>

namespace zen::nav
{
	/**
	* 歩ける面どうしをつなぐリンク(ジャンプ・飛び降り・はしご・扉。Detour のオフメッシュ接続)。
	* 始点を含むタイルに焼かれる。始点・終点は歩ける面の近く(radius 以内)にあること。
	*/
	struct NavOffMeshLink final
	{
		Vector3f start{ 0.0f };
		Vector3f end{ 0.0f };
		float radius{ 0.5f };          // 始点・終点を歩ける面へ結ぶ探索半径
		bool bidirectional{ true };    // false = start → end の一方通行(飛び降り)
		NavAreaId area{ kNavAreaWalkable };
	};

	/**
	* ナビメッシュの入力 = ワールド座標の三角形の集まり(三角形ごとにエリア)。
	* 歩けるかの傾斜判定は構築側が行う(ここでは「形がある」ことだけを持つ)。
	* 地形の格子は三角形へ展開して足す(対角は (x, z) → (x+1, z+1)。描画・物理と同じ)。
	*/
	class ZNNAVIGATION_API NavGeometry final
	{
	public:
		/** 索引付きの三角形を足す。indices は 3 の倍数。 */
		void AddTriangles(Span<const Vector3f> vertices, Span<const uint32_t> indices, NavAreaId area = kNavAreaWalkable);

		/**
		* 高さの格子を足す(columns × rows 点。heights[row * columns + column]、ワールド位置 = origin + (column, 0, row) × spacing + (0, h, 0))。
		* 高さが holeHeight 以上の点を含むマス(穴)は足さない。
		*/
		void AddHeightGrid(const Vector3f& origin, float spacing, uint32_t columns, uint32_t rows, Span<const float> heights,
			NavAreaId area = kNavAreaWalkable, float holeHeight = 3.0e38f);

		/** 軸平行の箱(6 面)を足す。壁・障害物の試験と、単純な形の入力に使う。 */
		void AddBox(const Vector3f& center, const Vector3f& halfExtents, NavAreaId area = kNavAreaWalkable);

		/** リンクを足す(ジャンプ・飛び降りなど)。 */
		void AddOffMeshLink(const NavOffMeshLink& link) { _links.Add(link); }

		/**
		* エリアの箱(ワールドの軸平行)。中の歩ける面のエリアを塗り替える(通りやすさのコストを変える所)。
		* 三角形のエリアは重なった面で「番号の大きい方」が勝つ(Recast の規則 = 既定の 63 に負ける)ので、エリアはこの箱で塗る。
		* 塗る順: エリアの箱(足した順)→ 障害物の箱(常に最後 = 穴が勝つ)。
		*/
		void AddAreaBox(const Vector3f& min, const Vector3f& max, NavAreaId area) { _areaBoxes.Add(AreaBox{ min, max, area }); }

		/**
		* 障害物の箱(= エリア 0 の箱)。中の歩ける面を削る(その周りはエージェント半径ぶん離れる)。
		* 形(三角形)を足さずに穴だけ開ける = 動く障害物・一時的に塞ぐ所に使う。
		*/
		void AddObstacleBox(const Vector3f& min, const Vector3f& max) { _areaBoxes.Add(AreaBox{ min, max, kNavAreaNull }); }

		struct AreaBox final
		{
			Vector3f min{ 0.0f };
			Vector3f max{ 0.0f };
			NavAreaId area{ kNavAreaNull };
		};

		void Clear() noexcept;

		[[nodiscard]] bool IsEmpty() const noexcept { return _indices.Num() == 0; }
		[[nodiscard]] uint32_t GetTriangleCount() const noexcept { return static_cast<uint32_t>(_indices.Num() / 3); }
		[[nodiscard]] Span<const float> GetVertexComponents() const noexcept { return { _vertices.GetData(), _vertices.Num() }; }
		[[nodiscard]] Span<const int32_t> GetIndices() const noexcept { return { _indices.GetData(), _indices.Num() }; }
		[[nodiscard]] Span<const NavAreaId> GetAreas() const noexcept { return { _areas.GetData(), _areas.Num() }; }
		[[nodiscard]] const Vector3f& GetBoundsMin() const noexcept { return _boundsMin; }
		[[nodiscard]] const Vector3f& GetBoundsMax() const noexcept { return _boundsMax; }
		[[nodiscard]] Span<const NavOffMeshLink> GetOffMeshLinks() const noexcept { return { _links.GetData(), _links.Num() }; }
		[[nodiscard]] Span<const AreaBox> GetAreaBoxes() const noexcept { return { _areaBoxes.GetData(), _areaBoxes.Num() }; }

	private:
		uint32_t AddVertex(const Vector3f& position);
		void AddTriangle(uint32_t a, uint32_t b, uint32_t c, NavAreaId area);

		TArray<float> _vertices{};    // x, y, z の並び(Recast の入力形式)
		TArray<int32_t> _indices{};   // 3 つで 1 三角形
		TArray<NavAreaId> _areas{};   // 三角形ごと
		TArray<NavOffMeshLink> _links{};
		TArray<AreaBox> _areaBoxes{};
		Vector3f _boundsMin{ 3.0e38f };
		Vector3f _boundsMax{ -3.0e38f };
	};
}
