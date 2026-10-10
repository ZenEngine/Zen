#include <ZnWorldPartition/WorldPartitionManifest.h>

#include "WorldPartitionBytes.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace zen::wp
{
	namespace
	{
		constexpr uint32_t kManifestMagic{ 0x50574E5Au }; // 'ZNWP'
		constexpr uint32_t kManifestVersion{ 2 }; // v2: セルの依存資産

		void WriteAabb(ByteWriter& out, const Aabb& box)
		{
			out.Vec3(box.min);
			out.Vec3(box.max);
		}

		[[nodiscard]] bool ReadAabb(ByteReader& in, Aabb& box)
		{
			return in.Vec3(box.min) && in.Vec3(box.max);
		}

		void WriteStaticGeometry(ByteWriter& out, const StaticGeometryChunk& chunk)
		{
			out.U32(static_cast<uint32_t>(chunk.assets.size()));
			for (const Guid& asset : chunk.assets)
			{
				out.U64(asset.low);
				out.U64(asset.high);
			}
			out.U32(static_cast<uint32_t>(chunk.instances.size()));
			for (const StaticGeometryInstance& instance : chunk.instances)
			{
				out.U32(instance.mesh);
				out.U32(static_cast<uint32_t>(instance.materialOverrides.size()));
				for (const uint32_t material : instance.materialOverrides)
				{
					out.U32(material);
				}
				out.Vec3(instance.translation);
				out.F32(instance.rotation.GetX());
				out.F32(instance.rotation.GetY());
				out.F32(instance.rotation.GetZ());
				out.F32(instance.rotation.GetW());
				out.Vec3(instance.scale);
				out.U64(instance.stableId);
			}
		}

		[[nodiscard]] bool ReadStaticGeometry(ByteReader& in, StaticGeometryChunk& chunk)
		{
			uint32_t assetCount{ 0 };
			if (!in.U32(assetCount) || !in.CanHold(assetCount, 16))
			{
				return false;
			}
			chunk.assets.resize(assetCount);
			for (Guid& asset : chunk.assets)
			{
				if (!in.U64(asset.low) || !in.U64(asset.high))
				{
					return false;
				}
			}
			uint32_t instanceCount{ 0 };
			if (!in.U32(instanceCount) || !in.CanHold(instanceCount, 4 + 4 + 40 + 8))
			{
				return false;
			}
			chunk.instances.resize(instanceCount);
			for (StaticGeometryInstance& instance : chunk.instances)
			{
				uint32_t overrideCount{ 0 };
				if (!in.U32(instance.mesh) || instance.mesh >= assetCount || !in.U32(overrideCount) || !in.CanHold(overrideCount, 4))
				{
					return false;
				}
				instance.materialOverrides.resize(overrideCount);
				for (uint32_t& material : instance.materialOverrides)
				{
					if (!in.U32(material) || (material != kDefaultMaterial && material >= assetCount))
					{
						return false;
					}
				}
				float q[4]{};
				if (!in.Vec3(instance.translation) || !in.F32(q[0]) || !in.F32(q[1]) || !in.F32(q[2]) || !in.F32(q[3])
					|| !in.Vec3(instance.scale) || !in.U64(instance.stableId))
				{
					return false;
				}
				instance.rotation = Quaternion{ q[0], q[1], q[2], q[3] };
			}
			return true;
		}
	}

	const char8_t* ToString(const CellState state) noexcept
	{
		switch (state)
		{
		case CellState::Unloaded: return u8"Unloaded";
		case CellState::Preparing: return u8"Preparing";
		case CellState::Prepared: return u8"Prepared";
		case CellState::Active: return u8"Active";
		case CellState::Failed: return u8"Failed";
		}
		return u8"?";
	}

	void Aabb::Merge(const Aabb& other) noexcept
	{
		min = Vector3f{ (std::min)(min.GetX(), other.min.GetX()), (std::min)(min.GetY(), other.min.GetY()), (std::min)(min.GetZ(), other.min.GetZ()) };
		max = Vector3f{ (std::max)(max.GetX(), other.max.GetX()), (std::max)(max.GetY(), other.max.GetY()), (std::max)(max.GetZ(), other.max.GetZ()) };
	}

	bool WorldPartitionManifest::ValidateGrids(String* outError) const
	{
		const auto fail = [&](const char8_t* message)
		{
			if (outError != nullptr)
			{
				*outError = StringView{ message };
			}
			return false;
		};
		if (grids.empty())
		{
			return fail(u8"格子が 1 枚も無い");
		}
		if (grids.size() > (std::numeric_limits<uint16_t>::max)())
		{
			return fail(u8"格子が多すぎる");
		}
		for (size_t i{ 0 }; i < grids.size(); ++i)
		{
			const GridDesc& grid{ grids[i] };
			if (!(grid.cellSize > 0.0f) || !(grid.loadingRange > 0.0f) || !std::isfinite(grid.cellSize) || !std::isfinite(grid.loadingRange))
			{
				return fail(u8"格子の cellSize / loadingRange は正の有限値");
			}
			if (i > 0 && !(grids[i - 1].cellSize < grid.cellSize))
			{
				return fail(u8"格子は cellSize の昇順(細かい格子が先)");
			}
		}
		return true;
	}

	CellKey CellKeyAt(const WorldPartitionManifest& manifest, const uint16_t grid, const Vector3f& position)
	{
		const float size{ manifest.grids[grid].cellSize };
		return CellKey{ grid, static_cast<int32_t>(std::floor((position.GetX() - manifest.originX) / size)),
			static_cast<int32_t>(std::floor((position.GetZ() - manifest.originZ) / size)) };
	}

	Aabb CellSquare(const WorldPartitionManifest& manifest, const CellKey& key)
	{
		const float size{ manifest.grids[key.grid].cellSize };
		const float x0{ manifest.originX + static_cast<float>(key.x) * size };
		const float z0{ manifest.originZ + static_cast<float>(key.z) * size };
		return Aabb{ Vector3f{ x0, 0.0f, z0 }, Vector3f{ x0 + size, 0.0f, z0 + size } };
	}

	std::vector<std::byte> SaveManifest(const WorldPartitionManifest& manifest)
	{
		ByteWriter out{};
		out.U32(kManifestMagic);
		out.U32(kManifestVersion);
		out.F32(manifest.originX);
		out.F32(manifest.originZ);
		out.U32(static_cast<uint32_t>(manifest.grids.size()));
		for (const GridDesc& grid : manifest.grids)
		{
			out.Str(grid.name);
			out.F32(grid.cellSize);
			out.F32(grid.loadingRange);
			out.U8(grid.blockOnSlowStreaming ? 1 : 0);
		}
		out.U32(static_cast<uint32_t>(manifest.cells.size()));
		for (const CellDesc& cell : manifest.cells)
		{
			out.U32(cell.key.grid);
			out.I32(cell.key.x);
			out.I32(cell.key.z);
			WriteAabb(out, cell.bounds);
			out.Bytes(Span<const std::byte>{ cell.entityChunk.data(), cell.entityChunk.size() });
			WriteStaticGeometry(out, cell.staticGeometry);
			out.U32(static_cast<uint32_t>(cell.dependencies.size()));
			for (const Guid& dependency : cell.dependencies)
			{
				out.U64(dependency.low);
				out.U64(dependency.high);
			}
		}
		return out.Take();
	}

	bool LoadManifest(const Span<const std::byte> bytes, WorldPartitionManifest& outManifest)
	{
		outManifest = WorldPartitionManifest{};
		WorldPartitionManifest manifest{};
		ByteReader in{ bytes };
		uint32_t magic{ 0 };
		uint32_t version{ 0 };
		uint32_t gridCount{ 0 };
		if (!in.U32(magic) || magic != kManifestMagic || !in.U32(version) || version != kManifestVersion || !in.F32(manifest.originX)
			|| !in.F32(manifest.originZ) || !in.U32(gridCount) || !in.CanHold(gridCount, 13))
		{
			return false;
		}
		manifest.grids.resize(gridCount);
		for (GridDesc& grid : manifest.grids)
		{
			uint8_t block{ 0 };
			if (!in.Str(grid.name) || !in.F32(grid.cellSize) || !in.F32(grid.loadingRange) || !in.U8(block))
			{
				return false;
			}
			grid.blockOnSlowStreaming = block != 0;
		}
		if (!manifest.ValidateGrids())
		{
			return false;
		}
		uint32_t cellCount{ 0 };
		if (!in.U32(cellCount) || !in.CanHold(cellCount, 12 + 24 + 4 + 8))
		{
			return false;
		}
		manifest.cells.resize(cellCount);
		for (CellDesc& cell : manifest.cells)
		{
			uint32_t grid{ 0 };
			if (!in.U32(grid) || grid >= gridCount || !in.I32(cell.key.x) || !in.I32(cell.key.z) || !ReadAabb(in, cell.bounds)
				|| !in.Bytes(cell.entityChunk) || !ReadStaticGeometry(in, cell.staticGeometry))
			{
				return false;
			}
			uint32_t dependencyCount{ 0 };
			if (!in.U32(dependencyCount) || !in.CanHold(dependencyCount, 16))
			{
				return false;
			}
			cell.dependencies.resize(dependencyCount);
			for (Guid& dependency : cell.dependencies)
			{
				if (!in.U64(dependency.low) || !in.U64(dependency.high))
				{
					return false;
				}
			}
			cell.key.grid = static_cast<uint16_t>(grid);
		}
		if (!in.AtEnd())
		{
			return false; // 余り = 形式の食い違い
		}
		outManifest = std::move(manifest);
		return true;
	}
}
