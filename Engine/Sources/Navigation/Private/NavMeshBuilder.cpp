#include <ZnNavigation/NavMeshBuilder.h>
#include <ZnNavigation/NavGeometry.h>

#include "NavMeshBuilderInternal.h"
#include "NavMeshFormat.h"
#include <ZnCore/Misc/ThirdPartyWarnings.h>

ZEN_THIRD_PARTY_INCLUDES_START
#include <DetourAlloc.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshBuilder.h>
#include <Recast.h>
ZEN_THIRD_PARTY_INCLUDES_END

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <utility>
#include <vector>

namespace zen::nav
{
	namespace
	{
		// 1 ポリゴンの最大頂点数(Detour の上限 DT_VERTS_PER_POLYGON = 6)。
		constexpr int32_t kMaxVertsPerPoly{ 6 };
		// 32bit の polyRef: salt に 10 bit 以上を残す(tileBits + polyBits ≤ 22。dtNavMesh::init が検査する)。
		constexpr uint32_t kMaxTileAndPolyBits{ 22 };
		constexpr uint32_t kMinPolyBits{ 6 }; // 1 タイル 64 ポリゴン以上

		[[nodiscard]] uint32_t CeilLog2(uint32_t value)
		{
			uint32_t bits{ 0 };
			while ((1u << bits) < value)
			{
				++bits;
			}
			return bits;
		}

		/** Recast の作業データを 1 タイル分まとめて持ち、抜けるときに解放する。 */
		struct TileWork final
		{
			rcHeightfield* heightfield{ nullptr };
			rcCompactHeightfield* compact{ nullptr };
			rcContourSet* contours{ nullptr };
			rcPolyMesh* polyMesh{ nullptr };
			rcPolyMeshDetail* detailMesh{ nullptr };

			TileWork() = default;
			TileWork(const TileWork&) = delete;
			TileWork& operator=(const TileWork&) = delete;
			~TileWork()
			{
				rcFreeHeightField(heightfield);
				rcFreeCompactHeightfield(compact);
				rcFreeContourSet(contours);
				rcFreePolyMesh(polyMesh);
				rcFreePolyMeshDetail(detailMesh);
			}
		};

		enum class TileOutcome : uint8_t
		{
			Built,
			Empty,  // 形はあるが歩ける面ができなかった
			Failed,
		};

		/** リンクの識別子 = 中身(始点・終点・半径・向き・エリア)のハッシュ(FNV-1a)。入力の並び順に依存しない。 */
		[[nodiscard]] uint32_t StableLinkId(const NavOffMeshLink& link)
		{
			uint32_t hash{ 2166136261u };
			const auto mix = [&hash](const void* data, const size_t size)
			{
				const uint8_t* bytes{ static_cast<const uint8_t*>(data) };
				for (size_t i{ 0 }; i < size; ++i)
				{
					hash = (hash ^ bytes[i]) * 16777619u;
				}
			};
			const float values[7]{ link.start.GetX(), link.start.GetY(), link.start.GetZ(), link.end.GetX(), link.end.GetY(), link.end.GetZ(), link.radius };
			mix(values, sizeof(values));
			const uint8_t flags[2]{ static_cast<uint8_t>(link.bidirectional ? 1 : 0), link.area };
			mix(flags, sizeof(flags));
			return hash;
		}

		/** 範囲の箱のどれにも入らないスパンを歩けなくする(タイルの余白で範囲外に出た所も含む)。 */
		void ClearOutsideBounds(rcCompactHeightfield& compact, const Span<const NavBounds> bounds)
		{
			for (int32_t z{ 0 }; z < compact.height; ++z)
			{
				for (int32_t x{ 0 }; x < compact.width; ++x)
				{
					const rcCompactCell& cell{ compact.cells[x + z * compact.width] };
					const float worldX{ compact.bmin[0] + (static_cast<float>(x) + 0.5f) * compact.cs };
					const float worldZ{ compact.bmin[2] + (static_cast<float>(z) + 0.5f) * compact.cs };
					for (uint32_t i{ cell.index }; i < cell.index + cell.count; ++i)
					{
						const float worldY{ compact.bmin[1] + static_cast<float>(compact.spans[i].y) * compact.ch };
						bool inside{ false };
						for (const NavBounds& box : bounds)
						{
							if (worldX >= box.min.GetX() && worldX <= box.max.GetX() && worldZ >= box.min.GetZ() && worldZ <= box.max.GetZ()
								&& worldY >= box.min.GetY() && worldY <= box.max.GetY())
							{
								inside = true;
								break;
							}
						}
						if (!inside)
						{
							compact.areas[i] = RC_NULL_AREA;
						}
					}
				}
			}
		}

		/** 1 タイル分を作る。成功すると outData / outSize に Detour のタイルデータ(dtAlloc 確保)を返す。 */
		TileOutcome BuildTile(const NavGeometry& geometry, const std::vector<int32_t>& triangles, const rcConfig& baseConfig,
			const NavBuildSettings& settings, const Span<const NavBounds> bounds, const int32_t tileX, const int32_t tileZ,
			const float* tileMin, const float* tileMax, unsigned char*& outData, int32_t& outSize, uint32_t& outPolyCount, String& error)
		{
			outData = nullptr;
			outSize = 0;
			outPolyCount = 0;

			rcConfig config{ baseConfig };
			rcVcopy(config.bmin, tileMin);
			rcVcopy(config.bmax, tileMax);
			// 周囲に borderSize セル分の余白を足して作る(タイル境界でも壁からの距離が正しく出る)。
			config.bmin[0] -= static_cast<float>(config.borderSize) * config.cs;
			config.bmin[2] -= static_cast<float>(config.borderSize) * config.cs;
			config.bmax[0] += static_cast<float>(config.borderSize) * config.cs;
			config.bmax[2] += static_cast<float>(config.borderSize) * config.cs;

			rcContext context{ /*state*/ false }; // ログ・計時なし
			TileWork work{};

			// 1) このタイルにかかる三角形だけを集めて、エリアを付ける(急な傾斜は歩けない = 0)。
			const Span<const float> vertices{ geometry.GetVertexComponents() };
			const Span<const int32_t> allIndices{ geometry.GetIndices() };
			const Span<const NavAreaId> allAreas{ geometry.GetAreas() };
			std::vector<int32_t> indices(triangles.size() * 3);
			std::vector<unsigned char> areas(triangles.size());
			for (size_t i{ 0 }; i < triangles.size(); ++i)
			{
				const size_t triangle{ static_cast<size_t>(triangles[i]) };
				indices[i * 3 + 0] = allIndices[triangle * 3 + 0];
				indices[i * 3 + 1] = allIndices[triangle * 3 + 1];
				indices[i * 3 + 2] = allIndices[triangle * 3 + 2];
				areas[i] = allAreas[triangle];
			}
			const int32_t vertexCount{ static_cast<int32_t>(vertices.size() / 3) };
			const int32_t triangleCount{ static_cast<int32_t>(triangles.size()) };
			rcClearUnwalkableTriangles(&context, settings.agent.maxSlopeDegrees, vertices.data(), vertexCount,
				indices.data(), triangleCount, areas.data());

			// 2) ボクセル化と、歩けない所の除去(低い障害物は乗り越えられる・崖の縁・頭がつかえる所)。
			work.heightfield = rcAllocHeightfield();
			if (work.heightfield == nullptr
				|| !rcCreateHeightfield(&context, *work.heightfield, config.width, config.height, config.bmin, config.bmax, config.cs, config.ch))
			{
				error = u8"高さ場を作れない";
				return TileOutcome::Failed;
			}
			if (!rcRasterizeTriangles(&context, vertices.data(), vertexCount, indices.data(), areas.data(), triangleCount,
				*work.heightfield, config.walkableClimb))
			{
				error = u8"三角形のボクセル化に失敗";
				return TileOutcome::Failed;
			}
			rcFilterLowHangingWalkableObstacles(&context, config.walkableClimb, *work.heightfield);
			rcFilterLedgeSpans(&context, config.walkableHeight, config.walkableClimb, *work.heightfield);
			rcFilterWalkableLowHeightSpans(&context, config.walkableHeight, *work.heightfield);

			// 3) 詰めた高さ場 → 範囲の外・障害物の箱の中を消す → エージェント半径ぶん縁を削る → 領域。
			work.compact = rcAllocCompactHeightfield();
			if (work.compact == nullptr
				|| !rcBuildCompactHeightfield(&context, config.walkableHeight, config.walkableClimb, *work.heightfield, *work.compact))
			{
				error = u8"詰めた高さ場を作れない";
				return TileOutcome::Failed;
			}
			rcFreeHeightField(work.heightfield);
			work.heightfield = nullptr;
			if (!bounds.empty())
			{
				ClearOutsideBounds(*work.compact, bounds);
			}
			// エリアの箱(足した順)→ 障害物の箱(最後 = 穴が勝つ)。歩けない所(エリア 0)は塗り替えない(rcMarkBoxArea の規則)。
			for (const bool obstaclePass : { false, true })
			{
				for (const NavGeometry::AreaBox& box : geometry.GetAreaBoxes())
				{
					if ((box.area == kNavAreaNull) != obstaclePass)
					{
						continue;
					}
					const float boxMin[3]{ box.min.GetX(), box.min.GetY(), box.min.GetZ() };
					const float boxMax[3]{ box.max.GetX(), box.max.GetY(), box.max.GetZ() };
					rcMarkBoxArea(&context, boxMin, boxMax, box.area, *work.compact);
				}
			}
			if (!rcErodeWalkableArea(&context, config.walkableRadius, *work.compact))
			{
				error = u8"縁の削り込みに失敗";
				return TileOutcome::Failed;
			}
			if (!rcBuildDistanceField(&context, *work.compact)
				|| !rcBuildRegions(&context, *work.compact, config.borderSize, config.minRegionArea, config.mergeRegionArea))
			{
				error = u8"領域の分割に失敗";
				return TileOutcome::Failed;
			}

			// 4) 輪郭 → ポリゴン → 高さの詳細。
			work.contours = rcAllocContourSet();
			if (work.contours == nullptr
				|| !rcBuildContours(&context, *work.compact, config.maxSimplificationError, config.maxEdgeLen, *work.contours))
			{
				error = u8"輪郭を作れない";
				return TileOutcome::Failed;
			}
			if (work.contours->nconts == 0)
			{
				return TileOutcome::Empty;
			}
			work.polyMesh = rcAllocPolyMesh();
			if (work.polyMesh == nullptr || !rcBuildPolyMesh(&context, *work.contours, config.maxVertsPerPoly, *work.polyMesh))
			{
				error = u8"ポリゴンを作れない";
				return TileOutcome::Failed;
			}
			work.detailMesh = rcAllocPolyMeshDetail();
			if (work.detailMesh == nullptr
				|| !rcBuildPolyMeshDetail(&context, *work.polyMesh, *work.compact, config.detailSampleDist, config.detailSampleMaxError,
					*work.detailMesh))
			{
				error = u8"高さの詳細メッシュを作れない";
				return TileOutcome::Failed;
			}
			if (work.polyMesh->npolys == 0)
			{
				return TileOutcome::Empty;
			}
			if (work.polyMesh->nverts >= 0xffff)
			{
				error = u8"1 タイルの頂点が多すぎる(tileSize を小さくする)";
				return TileOutcome::Failed;
			}

			// 5) リンク: 始点がこのタイル(余白を除く)にあるものだけ焼く。
			std::vector<float> linkVerts{};
			std::vector<float> linkRadii{};
			std::vector<uint16_t> linkFlags{};
			std::vector<uint8_t> linkAreas{};
			std::vector<uint8_t> linkDirections{};
			std::vector<uint32_t> linkIds{};
			const Span<const NavOffMeshLink> links{ geometry.GetOffMeshLinks() };
			for (size_t i{ 0 }; i < links.size(); ++i)
			{
				const NavOffMeshLink& link{ links[i] };
				if (link.start.GetX() < tileMin[0] || link.start.GetX() >= tileMax[0] || link.start.GetZ() < tileMin[2] || link.start.GetZ() >= tileMax[2])
				{
					continue;
				}
				linkVerts.insert(linkVerts.end(), { link.start.GetX(), link.start.GetY(), link.start.GetZ(), link.end.GetX(), link.end.GetY(), link.end.GetZ() });
				linkRadii.push_back(link.radius);
				linkFlags.push_back(detail::kNavPolyFlagWalk);
				linkAreas.push_back(link.area);
				linkDirections.push_back(link.bidirectional ? DT_OFFMESH_CON_BIDIR : 0);
				linkIds.push_back(StableLinkId(link)); // 入力の並び順に依存しない(区画ごとに集めても同じ値)
			}

			// 6) Detour のタイルデータ。歩けるエリアのポリゴンに歩行の印を付ける。
			for (int32_t i{ 0 }; i < work.polyMesh->npolys; ++i)
			{
				work.polyMesh->flags[i] = work.polyMesh->areas[i] != RC_NULL_AREA ? detail::kNavPolyFlagWalk : 0;
			}
			dtNavMeshCreateParams params{};
			params.verts = work.polyMesh->verts;
			params.vertCount = work.polyMesh->nverts;
			params.polys = work.polyMesh->polys;
			params.polyAreas = work.polyMesh->areas;
			params.polyFlags = work.polyMesh->flags;
			params.polyCount = work.polyMesh->npolys;
			params.nvp = work.polyMesh->nvp;
			params.detailMeshes = work.detailMesh->meshes;
			params.detailVerts = work.detailMesh->verts;
			params.detailVertsCount = work.detailMesh->nverts;
			params.detailTris = work.detailMesh->tris;
			params.detailTriCount = work.detailMesh->ntris;
			params.offMeshConVerts = linkVerts.empty() ? nullptr : linkVerts.data();
			params.offMeshConRad = linkRadii.empty() ? nullptr : linkRadii.data();
			params.offMeshConFlags = linkFlags.empty() ? nullptr : linkFlags.data();
			params.offMeshConAreas = linkAreas.empty() ? nullptr : linkAreas.data();
			params.offMeshConDir = linkDirections.empty() ? nullptr : linkDirections.data();
			params.offMeshConUserID = linkIds.empty() ? nullptr : linkIds.data();
			params.offMeshConCount = static_cast<int32_t>(linkRadii.size());
			params.walkableHeight = settings.agent.height;
			params.walkableRadius = settings.agent.radius;
			params.walkableClimb = settings.agent.maxClimb;
			params.tileX = tileX;
			params.tileY = tileZ;
			params.tileLayer = 0;
			rcVcopy(params.bmin, work.polyMesh->bmin);
			rcVcopy(params.bmax, work.polyMesh->bmax);
			params.cs = config.cs;
			params.ch = config.ch;
			params.buildBvTree = true;
			unsigned char* data{ nullptr };
			int32_t size{ 0 };
			if (!dtCreateNavMeshData(&params, &data, &size))
			{
				error = u8"Detour のタイルデータを作れない";
				return TileOutcome::Failed;
			}
			outData = data;
			outSize = size;
			outPolyCount = static_cast<uint32_t>(work.polyMesh->npolys);
			return TileOutcome::Built;
		}

		template<typename T>
		void AppendBytes(TArray<uint8_t>& bytes, const T& value)
		{
			const size_t offset{ bytes.Num() };
			bytes.Resize(offset + sizeof(T));
			std::memcpy(bytes.GetData() + offset, &value, sizeof(T));
		}

		/** 三角形をタイルへ振り分けた結果(キー = (z, x) の順 = 作る順)。 */
		struct TileBucket final
		{
			std::vector<int32_t> triangles{};
			float minY{ 3.0e38f };
			float maxY{ -3.0e38f };
		};
		using TileBuckets = std::map<std::pair<int32_t, int32_t>, TileBucket>;

		[[nodiscard]] bool OverlapsBounds(const Span<const NavBounds> bounds, const float minX, const float maxX, const float minZ, const float maxZ)
		{
			if (bounds.empty())
			{
				return true;
			}
			for (const NavBounds& box : bounds)
			{
				if (minX <= box.max.GetX() && maxX >= box.min.GetX() && minZ <= box.max.GetZ() && maxZ >= box.min.GetZ())
				{
					return true;
				}
			}
			return false;
		}

		/** 三角形を、かかるタイル(余白込み)へ振り分ける。only が空でなければそのタイルだけ。範囲の外のタイルは作らない。 */
		void BucketTriangles(const NavGeometry& geometry, const detail::NavBuildGrid& grid, const Span<const NavBounds> bounds,
			const Span<const NavTileCoord> only, TileBuckets& buckets)
		{
			const Span<const float> vertices{ geometry.GetVertexComponents() };
			const Span<const int32_t> indices{ geometry.GetIndices() };
			const uint32_t triangleCount{ geometry.GetTriangleCount() };
			for (uint32_t t{ 0 }; t < triangleCount; ++t)
			{
				float minX{ 3.0e38f };
				float maxX{ -3.0e38f };
				float minY{ 3.0e38f };
				float maxY{ -3.0e38f };
				float minZ{ 3.0e38f };
				float maxZ{ -3.0e38f };
				for (uint32_t k{ 0 }; k < 3; ++k)
				{
					const size_t v{ static_cast<size_t>(indices[static_cast<size_t>(t) * 3 + k]) * 3 };
					minX = (std::min)(minX, vertices[v + 0]);
					maxX = (std::max)(maxX, vertices[v + 0]);
					minY = (std::min)(minY, vertices[v + 1]);
					maxY = (std::max)(maxY, vertices[v + 1]);
					minZ = (std::min)(minZ, vertices[v + 2]);
					maxZ = (std::max)(maxZ, vertices[v + 2]);
				}
				for (int32_t z{ grid.TileOf(minZ - grid.border) }; z <= grid.TileOf(maxZ + grid.border); ++z)
				{
					for (int32_t x{ grid.TileOf(minX - grid.border) }; x <= grid.TileOf(maxX + grid.border); ++x)
					{
						if (!only.empty() && std::find(only.begin(), only.end(), NavTileCoord{ x, z }) == only.end())
						{
							continue;
						}
						const float tileMinX{ static_cast<float>(x) * grid.tileWorld };
						const float tileMinZ{ static_cast<float>(z) * grid.tileWorld };
						if (!OverlapsBounds(bounds, tileMinX, tileMinX + grid.tileWorld, tileMinZ, tileMinZ + grid.tileWorld))
						{
							continue; // 範囲の外のタイルは作らない
						}
						TileBucket& bucket{ buckets[{ z, x }] };
						bucket.triangles.push_back(static_cast<int32_t>(t));
						bucket.minY = (std::min)(bucket.minY, minY);
						bucket.maxY = (std::max)(bucket.maxY, maxY);
					}
				}
			}
		}

		/** 1 タイルを作る(バケツから)。outTile.bytes が空 = 歩ける面が無い。失敗は false。 */
		[[nodiscard]] bool BuildBucket(const NavGeometry& geometry, const detail::NavBuildGrid& grid, const NavBuildSettings& settings,
			const Span<const NavBounds> bounds, const int32_t x, const int32_t z, const TileBucket& bucket, NavBuiltTile& outTile, String& error)
		{
			outTile.coord = NavTileCoord{ x, z };
			// 高さの範囲はこのタイルの三角形だけから決める(遠くの形で変わらない。上下に 1 セルの余裕)。
			const float tileMin[3]{ static_cast<float>(x) * grid.tileWorld, bucket.minY - grid.config.ch, static_cast<float>(z) * grid.tileWorld };
			const float tileMax[3]{ static_cast<float>(x + 1) * grid.tileWorld, bucket.maxY + grid.config.ch, static_cast<float>(z + 1) * grid.tileWorld };
			unsigned char* data{ nullptr };
			int32_t size{ 0 };
			uint32_t polyCount{ 0 };
			const TileOutcome outcome{ BuildTile(geometry, bucket.triangles, grid.config, settings, bounds, x, z, tileMin, tileMax,
				data, size, polyCount, error) };
			if (outcome == TileOutcome::Failed)
			{
				return false;
			}
			if (outcome == TileOutcome::Empty)
			{
				return true;
			}
			if (polyCount > grid.maxPolysPerTile)
			{
				dtFree(data);
				error = u8"1 タイルのポリゴンが多すぎる(tileSize を小さくするか、maxTiles を減らす)";
				return false;
			}
			outTile.bytes.Resize(static_cast<size_t>(size));
			std::memcpy(outTile.bytes.GetData(), data, static_cast<size_t>(size));
			outTile.polygonCount = polyCount;
			dtFree(data);
			return true;
		}
	}

	bool detail::NavBuildGrid::Prepare(const NavBuildSettings& settings, String& error)
	{
		if (settings.cellSize <= 0.0f || settings.cellHeight <= 0.0f || settings.tileSize < settings.cellSize * 8.0f)
		{
			error = u8"設定が不正(cellSize / cellHeight は正、tileSize は cellSize の 8 倍以上)";
			return false;
		}
		const float cellsPerTile{ settings.tileSize / settings.cellSize };
		if (std::fabs(cellsPerTile - std::round(cellsPerTile)) > 1.0e-3f)
		{
			error = u8"tileSize が cellSize で割り切れない(格子の幅がずれる。例: 32 m / 0.16 m = 200)";
			return false;
		}
		const uint32_t tileBits{ CeilLog2((std::max)(settings.maxTiles, 1u)) };
		if (tileBits + kMinPolyBits > kMaxTileAndPolyBits)
		{
			error = u8"maxTiles が大きすぎる(1 タイルのポリゴンが 64 未満になる)";
			return false;
		}
		maxTiles = 1u << tileBits;
		maxPolysPerTile = 1u << (kMaxTileAndPolyBits - tileBits);

		// Recast の設定(セル単位)。
		config = rcConfig{};
		config.cs = settings.cellSize;
		config.ch = settings.cellHeight;
		config.walkableSlopeAngle = settings.agent.maxSlopeDegrees;
		config.walkableHeight = static_cast<int32_t>(std::ceil(settings.agent.height / config.ch));
		config.walkableClimb = static_cast<int32_t>(std::floor(settings.agent.maxClimb / config.ch));
		config.walkableRadius = static_cast<int32_t>(std::ceil(settings.agent.radius / config.cs));
		config.maxEdgeLen = static_cast<int32_t>(settings.maxEdgeLength / config.cs);
		config.maxSimplificationError = settings.maxEdgeError;
		config.minRegionArea = static_cast<int32_t>(settings.minRegionArea / (config.cs * config.cs));
		config.mergeRegionArea = static_cast<int32_t>(settings.mergeRegionArea / (config.cs * config.cs));
		config.maxVertsPerPoly = kMaxVertsPerPoly;
		config.tileSize = static_cast<int32_t>(std::lround(settings.tileSize / config.cs));
		config.borderSize = config.walkableRadius + 3; // 境界の外の形もボクセル化して、タイル境界の削り込みを正しくする
		config.width = config.tileSize + config.borderSize * 2;
		config.height = config.tileSize + config.borderSize * 2;
		config.detailSampleDist = settings.detailSampleDistance < 0.9f ? 0.0f : config.cs * settings.detailSampleDistance;
		config.detailSampleMaxError = config.ch * settings.detailSampleMaxError;

		// タイル格子はワールド原点に固定。タイル (x, z) の範囲 = [x, x+1) × tileWorld(余白 border を足して作る)。
		tileWorld = static_cast<float>(config.tileSize) * config.cs;
		border = static_cast<float>(config.borderSize) * config.cs;
		return true;
	}

	NavMeshBuildResult BuildNavMesh(const NavGeometry& geometry, const NavBuildSettings& settings, const Span<const NavBounds> bounds)
	{
		NavMeshBuildResult result{};
		if (geometry.IsEmpty())
		{
			result.error = u8"形状が空";
			return result;
		}
		detail::NavBuildGrid grid{};
		if (!grid.Prepare(settings, result.error))
		{
			return result;
		}
		TileBuckets buckets{};
		BucketTriangles(geometry, grid, bounds, {}, buckets);

		// タイルを順に作る(逐次 = 同じ入力ならバイト一致)。
		detail::NavMeshFileHeader header{};
		header.tileWidth = grid.tileWorld;
		header.tileHeight = grid.tileWorld;
		header.maxTiles = grid.maxTiles;
		header.maxPolysPerTile = grid.maxPolysPerTile;

		TArray<uint8_t> tileBytes{};
		for (const auto& [key, bucket] : buckets)
		{
			NavBuiltTile tile{};
			if (!BuildBucket(geometry, grid, settings, bounds, key.second, key.first, bucket, tile, result.error))
			{
				return result;
			}
			if (tile.bytes.Num() == 0)
			{
				++result.emptyTileCount;
				continue;
			}
			if (result.tileCount >= grid.maxTiles)
			{
				result.error = u8"タイルが maxTiles を超えた(範囲を絞るか、maxTiles / tileSize を大きくする)";
				return result;
			}
			detail::NavMeshTileHeader tileHeader{};
			tileHeader.tileX = tile.coord.x;
			tileHeader.tileZ = tile.coord.z;
			tileHeader.dataSize = static_cast<uint32_t>(tile.bytes.Num());
			AppendBytes(tileBytes, tileHeader);
			const size_t offset{ tileBytes.Num() };
			tileBytes.Resize(offset + tile.bytes.Num());
			std::memcpy(tileBytes.GetData() + offset, tile.bytes.GetData(), tile.bytes.Num());
			++result.tileCount;
			result.polygonCount += tile.polygonCount;
		}
		if (result.tileCount == 0)
		{
			result.error = bounds.empty() ? String{ u8"歩ける面が 1 つもできなかった" } : String{ u8"範囲の中に歩ける面が 1 つもできなかった" };
			return result;
		}

		header.tileCount = result.tileCount;
		result.data.bytes.Reserve(sizeof(header) + tileBytes.Num());
		AppendBytes(result.data.bytes, header);
		const size_t offset{ result.data.bytes.Num() };
		result.data.bytes.Resize(offset + tileBytes.Num());
		std::memcpy(result.data.bytes.GetData() + offset, tileBytes.GetData(), tileBytes.Num());
		result.succeeded = true;
		return result;
	}

	NavTileBuildResult BuildNavMeshTiles(const NavGeometry& geometry, const NavBuildSettings& settings, const Span<const NavBounds> bounds,
		const Span<const NavTileCoord> tiles)
	{
		NavTileBuildResult result{};
		detail::NavBuildGrid grid{};
		if (!grid.Prepare(settings, result.error))
		{
			return result;
		}
		TileBuckets buckets{};
		if (!tiles.empty())
		{
			BucketTriangles(geometry, grid, bounds, tiles, buckets);
		}
		// 頼まれたタイルは全部返す(形が無い・範囲の外 = bytes 空 = 差し替えで消える)。順序は頼まれた順。
		for (const NavTileCoord& coord : tiles)
		{
			NavBuiltTile tile{};
			tile.coord = coord;
			const auto found{ buckets.find({ coord.z, coord.x }) };
			if (found != buckets.end() && !BuildBucket(geometry, grid, settings, bounds, coord.x, coord.z, found->second, tile, result.error))
			{
				return result;
			}
			result.tiles.Add(std::move(tile));
		}
		result.succeeded = true;
		return result;
	}

	TArray<NavTileCoord> NavTilesOverlapping(const NavBuildSettings& settings, const NavBounds& area)
	{
		TArray<NavTileCoord> tiles{};
		detail::NavBuildGrid grid{};
		String error{};
		if (!grid.Prepare(settings, error))
		{
			return tiles;
		}
		for (int32_t z{ grid.TileOf(area.min.GetZ() - grid.border) }; z <= grid.TileOf(area.max.GetZ() + grid.border); ++z)
		{
			for (int32_t x{ grid.TileOf(area.min.GetX() - grid.border) }; x <= grid.TileOf(area.max.GetX() + grid.border); ++x)
			{
				tiles.Add(NavTileCoord{ x, z });
			}
		}
		return tiles;
	}

	TArray<NavMeshTileView> ListNavMeshTiles(const NavMeshData& data)
	{
		TArray<NavMeshTileView> tiles{};
		const size_t total{ data.bytes.Num() };
		if (total < sizeof(detail::NavMeshFileHeader))
		{
			return tiles;
		}
		detail::NavMeshFileHeader header{};
		std::memcpy(&header, data.bytes.GetData(), sizeof(header));
		if (header.magic != detail::kNavMeshFileMagic || header.version != detail::kNavMeshFileVersion)
		{
			return tiles;
		}
		size_t offset{ sizeof(header) };
		for (uint32_t i{ 0 }; i < header.tileCount; ++i)
		{
			detail::NavMeshTileHeader tile{};
			if (offset + sizeof(tile) > total)
			{
				return TArray<NavMeshTileView>{};
			}
			std::memcpy(&tile, data.bytes.GetData() + offset, sizeof(tile));
			offset += sizeof(tile);
			if (offset + tile.dataSize > total)
			{
				return TArray<NavMeshTileView>{};
			}
			tiles.Add(NavMeshTileView{ tile.tileX, tile.tileZ, Span<const uint8_t>{ data.bytes.GetData() + offset, tile.dataSize } });
			offset += tile.dataSize;
		}
		return tiles;
	}
}
