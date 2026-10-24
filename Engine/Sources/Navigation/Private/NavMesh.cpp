#include <ZnNavigation/NavMesh.h>

#include "NavMeshBuilderInternal.h"
#include "NavMeshFormat.h"
#include <ZnCore/Misc/ThirdPartyWarnings.h>

ZEN_THIRD_PARTY_INCLUDES_START
#include <DetourAlloc.h>
#include <DetourCommon.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshQuery.h>
#include <DetourStatus.h>
ZEN_THIRD_PARTY_INCLUDES_END

#include <algorithm>
#include <cfloat>
#include <cstring>
#include <map>
#include <utility>
#include <vector>

namespace zen::nav
{
	struct NavMesh::Impl final
	{
		dtNavMesh* navMesh{ nullptr };
		// タイルの元のバイト列((z, x) → bytes)。Detour は addTile したデータをその場で書き換える(リンク等)ので、
		// 保存はこちらから書く(読み込んだもの・差し替えたものと同じバイト列になる)。
		std::map<std::pair<int32_t, int32_t>, std::vector<uint8_t>> sources{};

		~Impl() { dtFreeNavMesh(navMesh); }
	};

	namespace
	{
		constexpr int32_t kMaxPathPolys{ 512 };
		constexpr int32_t kMaxStraightPoints{ 512 };

		void ToFloat3(const Vector3f& v, float* out)
		{
			out[0] = v.GetX();
			out[1] = v.GetY();
			out[2] = v.GetZ();
		}
		[[nodiscard]] Vector3f FromFloat3(const float* v)
		{
			return Vector3f{ v[0], v[1], v[2] };
		}
	}

	float NavPath::Length() const noexcept
	{
		float length{ 0.0f };
		for (size_t i{ 1 }; i < points.Num(); ++i)
		{
			length += (points[i] - points[i - 1]).Length();
		}
		return length;
	}

	NavMesh::NavMesh() : _impl{ std::make_unique<Impl>() } {}
	NavMesh::~NavMesh() = default;

	void NavMesh::Reset() noexcept
	{
		dtFreeNavMesh(_impl->navMesh);
		_impl->navMesh = nullptr;
		_impl->sources.clear();
	}

	bool NavMesh::Load(const NavMeshData& data)
	{
		Reset();
		const size_t total{ data.bytes.Num() };
		if (total < sizeof(detail::NavMeshFileHeader))
		{
			return false;
		}
		detail::NavMeshFileHeader header{};
		std::memcpy(&header, data.bytes.GetData(), sizeof(header));
		if (header.magic != detail::kNavMeshFileMagic || header.version != detail::kNavMeshFileVersion)
		{
			return false;
		}

		dtNavMeshParams params{};
		params.orig[0] = header.origin[0];
		params.orig[1] = header.origin[1];
		params.orig[2] = header.origin[2];
		params.tileWidth = header.tileWidth;
		params.tileHeight = header.tileHeight;
		params.maxTiles = static_cast<int32_t>(header.maxTiles);
		params.maxPolys = static_cast<int32_t>(header.maxPolysPerTile);
		dtNavMesh* navMesh{ dtAllocNavMesh() };
		if (navMesh == nullptr || dtStatusFailed(navMesh->init(&params)))
		{
			dtFreeNavMesh(navMesh);
			return false;
		}

		size_t offset{ sizeof(header) };
		for (uint32_t i{ 0 }; i < header.tileCount; ++i)
		{
			detail::NavMeshTileHeader tile{};
			if (offset + sizeof(tile) > total)
			{
				dtFreeNavMesh(navMesh);
				return false;
			}
			std::memcpy(&tile, data.bytes.GetData() + offset, sizeof(tile));
			offset += sizeof(tile);
			if (tile.dataSize == 0 || offset + tile.dataSize > total)
			{
				dtFreeNavMesh(navMesh);
				return false;
			}
			// Detour はタイルデータを所有して dtFree で解放する(DT_TILE_FREE_DATA)= dtAlloc の領域へ写す。
			unsigned char* copy{ static_cast<unsigned char*>(dtAlloc(tile.dataSize, DT_ALLOC_PERM)) };
			if (copy == nullptr)
			{
				dtFreeNavMesh(navMesh);
				return false;
			}
			std::memcpy(copy, data.bytes.GetData() + offset, tile.dataSize);
			_impl->sources[{ tile.tileZ, tile.tileX }].assign(data.bytes.GetData() + offset, data.bytes.GetData() + offset + tile.dataSize);
			offset += tile.dataSize;
			if (dtStatusFailed(navMesh->addTile(copy, static_cast<int32_t>(tile.dataSize), DT_TILE_FREE_DATA, 0, nullptr)))
			{
				dtFree(copy); // 失敗時は所有が移らない
				dtFreeNavMesh(navMesh);
				_impl->sources.clear();
				return false;
			}
		}
		_impl->navMesh = navMesh;
		return true;
	}

	bool NavMesh::InitializeEmpty(const NavBuildSettings& settings)
	{
		Reset();
		detail::NavBuildGrid grid{};
		String error{};
		if (!grid.Prepare(settings, error))
		{
			return false;
		}
		dtNavMeshParams params{};
		params.tileWidth = grid.tileWorld;
		params.tileHeight = grid.tileWorld;
		params.maxTiles = static_cast<int32_t>(grid.maxTiles);
		params.maxPolys = static_cast<int32_t>(grid.maxPolysPerTile);
		dtNavMesh* navMesh{ dtAllocNavMesh() };
		if (navMesh == nullptr || dtStatusFailed(navMesh->init(&params)))
		{
			dtFreeNavMesh(navMesh);
			return false;
		}
		_impl->navMesh = navMesh;
		return true;
	}

	bool NavMesh::ReplaceTiles(const Span<const NavBuiltTile> tiles)
	{
		dtNavMesh* navMesh{ _impl->navMesh };
		if (navMesh == nullptr)
		{
			return false;
		}
		bool allAdded{ true };
		for (const NavBuiltTile& tile : tiles)
		{
			// 同じ番号のタイルを外す(DT_TILE_FREE_DATA なのでデータも解放される)。新しいタイルを足せなかったら元のタイルへ戻す。
			const std::pair<int32_t, int32_t> key{ tile.coord.z, tile.coord.x };
			std::vector<uint8_t> previous{};
			if (const auto found{ _impl->sources.find(key) }; found != _impl->sources.end())
			{
				previous = std::move(found->second);
				_impl->sources.erase(found);
			}
			// 必要な確保(新しいタイル・戻すための元のタイル)を、元のタイルを外す前に全部済ませる(戻す処理が確保に失敗しない)。
			const auto allocateCopy = [](const uint8_t* bytes, const size_t size) -> unsigned char*
			{
				unsigned char* copy{ static_cast<unsigned char*>(dtAlloc(size, DT_ALLOC_PERM)) };
				if (copy != nullptr)
				{
					std::memcpy(copy, bytes, size);
				}
				return copy;
			};
			// 見出しが Detour のタイルでない・番号が違うタイルは、元のタイルを外す前に断る(別の枠へ入る・見出しの外を読むのを防ぐ)。
			bool headerMatches{ tile.bytes.Num() == 0 };
			if (tile.bytes.Num() >= sizeof(dtMeshHeader))
			{
				dtMeshHeader header{};
				std::memcpy(&header, tile.bytes.GetData(), sizeof(header));
				headerMatches = header.magic == DT_NAVMESH_MAGIC && header.x == tile.coord.x && header.y == tile.coord.z && header.layer == 0;
			}
			if (!headerMatches)
			{
				if (!previous.empty())
				{
					_impl->sources[key] = std::move(previous);
				}
				allAdded = false;
				continue;
			}
			unsigned char* fresh{ tile.bytes.Num() > 0 ? allocateCopy(tile.bytes.GetData(), tile.bytes.Num()) : nullptr };
			unsigned char* restore{ !previous.empty() ? allocateCopy(previous.data(), previous.size()) : nullptr };
			if ((tile.bytes.Num() > 0 && fresh == nullptr) || (!previous.empty() && restore == nullptr))
			{
				dtFree(fresh);
				dtFree(restore);
				if (!previous.empty())
				{
					_impl->sources[key] = std::move(previous); // 何も変えない
				}
				allAdded = false;
				continue;
			}
			const dtTileRef existing{ navMesh->getTileRefAt(tile.coord.x, tile.coord.z, 0) };
			if (existing != 0)
			{
				(void)navMesh->removeTile(existing, nullptr, nullptr);
			}
			if (fresh == nullptr)
			{
				dtFree(restore); // 空 = 外すだけ
				continue;
			}
			if (dtStatusSucceed(navMesh->addTile(fresh, static_cast<int32_t>(tile.bytes.Num()), DT_TILE_FREE_DATA, 0, nullptr)))
			{
				_impl->sources[key].assign(tile.bytes.GetData(), tile.bytes.GetData() + tile.bytes.Num());
				dtFree(restore);
				continue;
			}
			dtFree(fresh); // 失敗時は所有が移らない
			allAdded = false;
			// 元のタイルへ戻す(外した直後なので同じ枠に入る。確保は済んでいる)。
			if (restore != nullptr)
			{
				if (dtStatusSucceed(navMesh->addTile(restore, static_cast<int32_t>(previous.size()), DT_TILE_FREE_DATA, 0, nullptr)))
				{
					_impl->sources[key] = std::move(previous);
				}
				else
				{
					dtFree(restore);
				}
			}
		}
		return allAdded;
	}

	NavMeshData NavMesh::Save() const
	{
		NavMeshData data{};
		const dtNavMesh* navMesh{ _impl->navMesh };
		if (navMesh == nullptr)
		{
			return data;
		}
		// タイルは元のバイト列を (z, x) の順に書く(全体構築と同じ並び = 同じ中身ならバイト一致)。
		const dtNavMeshParams* params{ navMesh->getParams() };
		detail::NavMeshFileHeader header{};
		header.origin[0] = params->orig[0];
		header.origin[1] = params->orig[1];
		header.origin[2] = params->orig[2];
		header.tileWidth = params->tileWidth;
		header.tileHeight = params->tileHeight;
		header.maxTiles = static_cast<uint32_t>(params->maxTiles);
		header.maxPolysPerTile = static_cast<uint32_t>(params->maxPolys);
		header.tileCount = static_cast<uint32_t>(_impl->sources.size());
		const auto append = [&data](const void* source, const size_t size)
		{
			const size_t offset{ data.bytes.Num() };
			data.bytes.Resize(offset + size);
			std::memcpy(data.bytes.GetData() + offset, source, size);
		};
		append(&header, sizeof(header));
		for (const auto& [key, bytes] : _impl->sources)
		{
			detail::NavMeshTileHeader tileHeader{};
			tileHeader.tileX = key.second;
			tileHeader.tileZ = key.first;
			tileHeader.dataSize = static_cast<uint32_t>(bytes.size());
			append(&tileHeader, sizeof(tileHeader));
			append(bytes.data(), bytes.size());
		}
		return data;
	}

	bool NavMesh::IsLoaded() const noexcept
	{
		return _impl->navMesh != nullptr;
	}

	uint32_t NavMesh::GetTileCount() const noexcept
	{
		const dtNavMesh* navMesh{ _impl->navMesh };
		if (navMesh == nullptr)
		{
			return 0;
		}
		uint32_t count{ 0 };
		for (int32_t i{ 0 }; i < navMesh->getMaxTiles(); ++i)
		{
			const dtMeshTile* tile{ navMesh->getTile(i) };
			if (tile != nullptr && tile->header != nullptr)
			{
				++count;
			}
		}
		return count;
	}

	uint32_t NavMesh::GetPolygonCount() const noexcept
	{
		const dtNavMesh* navMesh{ _impl->navMesh };
		if (navMesh == nullptr)
		{
			return 0;
		}
		uint32_t count{ 0 };
		for (int32_t i{ 0 }; i < navMesh->getMaxTiles(); ++i)
		{
			const dtMeshTile* tile{ navMesh->getTile(i) };
			if (tile != nullptr && tile->header != nullptr)
			{
				count += static_cast<uint32_t>(tile->header->polyCount);
			}
		}
		return count;
	}

	void NavMesh::CollectDebugEdges(TArray<Vector3f>& boundaryEdges, TArray<Vector3f>& innerEdges) const
	{
		const dtNavMesh* navMesh{ _impl->navMesh };
		if (navMesh == nullptr)
		{
			return;
		}
		for (int32_t t{ 0 }; t < navMesh->getMaxTiles(); ++t)
		{
			const dtMeshTile* tile{ navMesh->getTile(t) };
			if (tile == nullptr || tile->header == nullptr)
			{
				continue;
			}
			for (int32_t p{ 0 }; p < tile->header->polyCount; ++p)
			{
				const dtPoly& poly{ tile->polys[p] };
				if (poly.getType() == DT_POLYTYPE_OFFMESH_CONNECTION)
				{
					continue;
				}
				for (int32_t e{ 0 }; e < static_cast<int32_t>(poly.vertCount); ++e)
				{
					const uint16_t neighbour{ poly.neis[e] };
					const bool external{ (neighbour & DT_EXT_LINK) != 0 };
					// 内部の辺は両側のポリゴンから 2 回出るので、番号の小さい側だけ出す。
					if (neighbour != 0 && !external && static_cast<int32_t>(neighbour) - 1 < p)
					{
						continue;
					}
					const float* a{ &tile->verts[poly.verts[e] * 3] };
					const float* b{ &tile->verts[poly.verts[(e + 1) % poly.vertCount] * 3] };
					TArray<Vector3f>& target{ neighbour == 0 ? boundaryEdges : innerEdges };
					target.Add(FromFloat3(a));
					target.Add(FromFloat3(b));
				}
			}
		}
	}

	struct NavMeshQuery::Impl final
	{
		dtNavMeshQuery* query{ nullptr };
		dtQueryFilter filter{};

		~Impl() { dtFreeNavMeshQuery(query); }

		[[nodiscard]] dtPolyRef FindNearest(const Vector3f& point, const Vector3f& extents, float* outPoint) const
		{
			float center[3];
			float halfExtents[3];
			ToFloat3(point, center);
			ToFloat3(extents, halfExtents);
			dtPolyRef ref{ 0 };
			if (dtStatusFailed(query->findNearestPoly(center, halfExtents, &filter, &ref, outPoint)))
			{
				return 0;
			}
			return ref;
		}
	};

	NavMeshQuery::NavMeshQuery(const NavMesh& navMesh, const uint32_t maxSearchNodes) : _impl{ std::make_unique<Impl>() }
	{
		const NavMesh::Impl* mesh{ navMesh.GetImpl() };
		if (mesh == nullptr || mesh->navMesh == nullptr)
		{
			return;
		}
		dtNavMeshQuery* query{ dtAllocNavMeshQuery() };
		if (query == nullptr || dtStatusFailed(query->init(mesh->navMesh, static_cast<int32_t>(maxSearchNodes))))
		{
			dtFreeNavMeshQuery(query);
			return;
		}
		_impl->query = query;
	}

	NavMeshQuery::~NavMeshQuery() = default;

	bool NavMeshQuery::IsValid() const noexcept
	{
		return _impl->query != nullptr;
	}

	void NavMeshQuery::SetAreaCost(const NavAreaId area, const float cost)
	{
		if (area < DT_MAX_AREAS)
		{
			_impl->filter.setAreaCost(area, cost);
		}
	}

	float NavMeshQuery::GetAreaCost(const NavAreaId area) const
	{
		return area < DT_MAX_AREAS ? _impl->filter.getAreaCost(area) : 1.0f;
	}

	bool NavMeshQuery::FindNearestPoint(const Vector3f& point, Vector3f& outPoint, const Vector3f& searchExtents) const
	{
		if (!IsValid())
		{
			return false;
		}
		float nearest[3];
		if (_impl->FindNearest(point, searchExtents, nearest) == 0)
		{
			return false;
		}
		outPoint = FromFloat3(nearest);
		return true;
	}

	NavPath NavMeshQuery::FindPath(const Vector3f& start, const Vector3f& end, const Vector3f& searchExtents) const
	{
		NavPath path{};
		if (!IsValid())
		{
			return path;
		}
		float startPos[3];
		float endPos[3];
		const dtPolyRef startRef{ _impl->FindNearest(start, searchExtents, startPos) };
		if (startRef == 0)
		{
			path.status = NavQueryStatus::NoStartPoly;
			return path;
		}
		const dtPolyRef endRef{ _impl->FindNearest(end, searchExtents, endPos) };
		if (endRef == 0)
		{
			path.status = NavQueryStatus::NoEndPoly;
			return path;
		}

		dtPolyRef polys[kMaxPathPolys];
		int32_t polyCount{ 0 };
		const dtStatus status{ _impl->query->findPath(startRef, endRef, startPos, endPos, &_impl->filter, polys, &polyCount, kMaxPathPolys) };
		if (dtStatusFailed(status) || polyCount == 0)
		{
			path.status = NavQueryStatus::Failed;
			return path;
		}
		// 届かなかった(または容量で打ち切った)ときは、最後のポリゴン上で終点に最も近い点まで。
		const bool partial{ polys[polyCount - 1] != endRef || dtStatusDetail(status, DT_PARTIAL_RESULT) };
		if (partial)
		{
			float closest[3];
			if (dtStatusFailed(_impl->query->closestPointOnPoly(polys[polyCount - 1], endPos, closest, nullptr)))
			{
				path.status = NavQueryStatus::Failed;
				return path;
			}
			dtVcopy(endPos, closest);
		}

		float straight[kMaxStraightPoints * 3];
		int32_t straightCount{ 0 };
		if (dtStatusFailed(_impl->query->findStraightPath(startPos, endPos, polys, polyCount, straight, nullptr, nullptr,
			&straightCount, kMaxStraightPoints)))
		{
			path.status = NavQueryStatus::Failed;
			return path;
		}
		path.points.Reserve(static_cast<size_t>(straightCount));
		for (int32_t i{ 0 }; i < straightCount; ++i)
		{
			path.points.Add(FromFloat3(&straight[i * 3]));
		}
		path.status = partial ? NavQueryStatus::Partial : NavQueryStatus::Success;
		return path;
	}

	NavRaycastHit NavMeshQuery::Raycast(const Vector3f& start, const Vector3f& end, const Vector3f& searchExtents) const
	{
		NavRaycastHit hit{};
		if (!IsValid())
		{
			return hit;
		}
		float startPos[3];
		const dtPolyRef startRef{ _impl->FindNearest(start, searchExtents, startPos) };
		if (startRef == 0)
		{
			hit.status = NavQueryStatus::NoStartPoly;
			return hit;
		}
		float endPos[3];
		ToFloat3(end, endPos);
		float t{ 0.0f };
		float normal[3]{};
		dtPolyRef polys[kMaxPathPolys];
		int32_t polyCount{ 0 };
		if (dtStatusFailed(_impl->query->raycast(startRef, startPos, endPos, &_impl->filter, &t, normal, polys, &polyCount, kMaxPathPolys)))
		{
			hit.status = NavQueryStatus::Failed;
			return hit;
		}
		// t = FLT_MAX は「縁に当たらず終点まで届いた」。
		hit.hit = t < FLT_MAX;
		hit.fraction = hit.hit ? t : 1.0f;
		hit.normal = FromFloat3(normal);
		hit.status = NavQueryStatus::Success;
		return hit;
	}
}
