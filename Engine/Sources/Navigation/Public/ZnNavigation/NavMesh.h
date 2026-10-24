#pragma once
#include <ZnNavigation/NavigationApi.h>
#include <ZnNavigation/NavigationTypes.h>
#include <ZnNavigation/NavMeshBuilder.h>
#include <ZnCore/Containers/Array.h>
#include <ZnCore/Math/Vector3.h>

#include <cstdint>
#include <memory>

namespace zen::nav
{
	/** 経路(角の点の列。始点と終点を含む)。 */
	struct NavPath final
	{
		TArray<Vector3f> points{};
		NavQueryStatus status{ NavQueryStatus::Failed };

		/** 折れ線の長さ。 */
		[[nodiscard]] ZNNAVIGATION_API float Length() const noexcept;
	};

	/** 歩ける面に沿ったレイの結果。 */
	struct NavRaycastHit final
	{
		bool hit{ false };         // 途中で歩ける面の縁に当たった
		float fraction{ 1.0f };    // 当たった位置 = start + (end − start) × fraction(当たらなければ 1)
		Vector3f normal{ 0.0f };   // 当たった縁の法線(XZ 平面)
		NavQueryStatus status{ NavQueryStatus::Failed };
	};

	/**
	* 読み込んだナビメッシュ(Detour の dtNavMesh を持つ)。クエリは NavMeshQuery 経由。
	* スレッド: 読み込み・破棄は 1 スレッド。読み込み後のクエリは NavMeshQuery ごとに別スレッドから使ってよい。
	*/
	class ZNNAVIGATION_API NavMesh final
	{
	public:
		NavMesh();
		~NavMesh();
		NavMesh(const NavMesh&) = delete;
		NavMesh& operator=(const NavMesh&) = delete;

		/** 直列化したデータを読む。既に読んでいれば捨ててから読む。形式や版が合わなければ false(中身は空)。 */
		bool Load(const NavMeshData& data);
		void Reset() noexcept;

		/** タイルの無い空のナビメッシュを、設定の格子(原点・タイル幅・容量)で用意する(部分更新で埋める)。 */
		bool InitializeEmpty(const NavBuildSettings& settings);

		/**
		* タイルを差し替える(同じ番号のタイルを外してから足す。bytes が空なら外すだけ)。格子の設定が違うタイル・壊れたタイルは
		* 足さずに false(他のタイルは差し替える)。ゲームスレッド(クエリと同時に呼ばない)。
		*/
		bool ReplaceTiles(Span<const NavBuiltTile> tiles);

		/** 今のタイルを直列化する(Load で読める形。タイルは番号 (z, x) の順 = 全体構築と同じ並び)。 */
		[[nodiscard]] NavMeshData Save() const;

		[[nodiscard]] bool IsLoaded() const noexcept;
		[[nodiscard]] uint32_t GetTileCount() const noexcept;
		[[nodiscard]] uint32_t GetPolygonCount() const noexcept;

		/** デバッグ表示用: 全ポリゴンの辺を線分の端点の対で返す(境界の辺は boundaryEdges、内部の辺は innerEdges)。 */
		void CollectDebugEdges(TArray<Vector3f>& boundaryEdges, TArray<Vector3f>& innerEdges) const;

		struct Impl;
		[[nodiscard]] const Impl* GetImpl() const noexcept { return _impl.get(); }

	private:
		std::unique_ptr<Impl> _impl;
	};

	/**
	* ナビメッシュへのクエリ(Detour の dtNavMeshQuery を持つ)。スレッドごとに 1 つ作る。
	* searchExtents = 点から歩ける面を探す範囲の半分(既定: 水平 2 m・上下 4 m)。
	*/
	class ZNNAVIGATION_API NavMeshQuery final
	{
	public:
		explicit NavMeshQuery(const NavMesh& navMesh, uint32_t maxSearchNodes = 2048);
		~NavMeshQuery();
		NavMeshQuery(const NavMeshQuery&) = delete;
		NavMeshQuery& operator=(const NavMeshQuery&) = delete;

		[[nodiscard]] bool IsValid() const noexcept;

		/** エリアの通りにくさ(経路の長さに掛ける。既定 1)。大きくすると避ける(通れなくはしない)。 */
		void SetAreaCost(NavAreaId area, float cost);
		[[nodiscard]] float GetAreaCost(NavAreaId area) const;

		/** 点に最も近い歩ける面上の点。見つからなければ false。 */
		bool FindNearestPoint(const Vector3f& point, Vector3f& outPoint,
			const Vector3f& searchExtents = Vector3f{ 2.0f, 4.0f, 2.0f }) const;

		/** start → end の経路(角の点の列)。届かないときは status = Partial で、終点に最も近い所まで。 */
		[[nodiscard]] NavPath FindPath(const Vector3f& start, const Vector3f& end,
			const Vector3f& searchExtents = Vector3f{ 2.0f, 4.0f, 2.0f }) const;

		/** start から end へ歩ける面に沿って進み、縁に当たるかを調べる(視線・直進可否)。 */
		[[nodiscard]] NavRaycastHit Raycast(const Vector3f& start, const Vector3f& end,
			const Vector3f& searchExtents = Vector3f{ 2.0f, 4.0f, 2.0f }) const;

	private:
		struct Impl;
		std::unique_ptr<Impl> _impl;
	};
}
