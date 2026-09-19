#include <ZnEngine/Assets/ResTerrain.h>
#include <ZnTerrainCook/TerrainCook.products.generated.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/ProductBlob.h>
#include <cstring>
#include <optional>
#include <utility>

namespace zen
{
	bool ResTerrain::LoadProduct(ResourceLoadContext& ctx)
	{
		// ① Open(version/整列の照合)。
		const std::optional<ProductView<TerrainProduct>> view{ ProductView<TerrainProduct>::Open(ctx.payload.Bytes()) };
		if (!view)
		{
			return false;
		}
		// ② 参照の検証(span 解決・chunk 行番号・childBase の範囲)。
		const std::optional<Span<const TerrainNodeRecord>> nodes{ view->TryResolve(view->Root().nodes) };
		const std::optional<Span<const TerrainLayerRecord>> layers{ view->TryResolve(view->Root().layers) };
		if (!nodes || !layers || nodes->empty())
		{
			return false;
		}
		const TerrainProduct& root{ view->Root() };
		if (root.samplesPerNode != kTerrainSamplesPerNode || root.sectorsX == 0 || root.sectorsZ == 0
			|| root.lodCount == 0 || root.lodCount > 16 || root.rootCount == 0 || root.rootCount > nodes->size()
			|| layers->size() > kTerrainMaxLayers)
		{
			return false;
		}
		const size_t bulkCount{ ctx.header.bulkChunks.size() };
		for (const TerrainNodeRecord& node : *nodes)
		{
			if (node.lod >= root.lodCount || node.heightChunk >= bulkCount
				|| (node.materialChunk != kTerrainInvalidChunk && node.materialChunk >= bulkCount)
				|| (node.childBase != kTerrainInvalidNode && node.childBase >= nodes->size())
				|| (node.lod == 0) != (node.childBase == kTerrainInvalidNode))
			{
				return false;
			}
			for (uint32_t l = 0; l < kTerrainWorldDataLayerCount; ++l)
			{
				const uint32_t chunk{ TerrainNodeWorldDataChunk(node, static_cast<TerrainWorldDataLayer>(l)) };
				if (chunk != kTerrainInvalidChunk && chunk >= bulkCount)
				{
					return false;
				}
			}
		}
		if (root.physicsChunk != kTerrainInvalidChunk && root.physicsChunk >= bulkCount)
		{
			return false;
		}
		// ③ blob を所有して view を公開(bulk は遅延読み)。
		AdoptProduct(std::move(ctx.payload));
		const std::optional<ProductView<TerrainProduct>> owned{ ProductView<TerrainProduct>::Open(ProductBytes()) };
		if (!owned)
		{
			return false;
		}
		_root = &owned->Root();
		_nodes = *owned->TryResolve(owned->Root().nodes);
		_layers = *owned->TryResolve(owned->Root().layers);
		_bulkChunks = ctx.header.bulkChunks;
		_path = ctx.path;
		_physicsHeights.clear();
		_physicsLoaded = false;
		return true;
	}

	uint32_t ResTerrain::ChildIndex(const uint32_t nodeIndex, const uint32_t dx, const uint32_t dz) const noexcept
	{
		if (nodeIndex >= _nodes.size())
		{
			return kTerrainInvalidNode;
		}
		const TerrainNodeRecord& node{ _nodes[nodeIndex] };
		if (node.childBase == kTerrainInvalidNode || node.lod == 0)
		{
			return kTerrainInvalidNode;
		}
		const uint32_t childLod{ node.lod - 1 };
		const uint32_t cx{ static_cast<uint32_t>(node.gridX) * 2 + dx };
		const uint32_t cz{ static_cast<uint32_t>(node.gridZ) * 2 + dz };
		if (cx >= GridWidth(childLod) || cz >= GridHeight(childLod))
		{
			return kTerrainInvalidNode;
		}
		const uint32_t index{ node.childBase + dz * GridWidth(childLod) + dx };
		return index < _nodes.size() ? index : kTerrainInvalidNode;
	}

	bool ResTerrain::ReadNodeHeights(const uint32_t nodeIndex, std::vector<uint16_t>& out) const
	{
		if (nodeIndex >= _nodes.size())
		{
			return false;
		}
		std::vector<std::byte> bytes{};
		if (!ReadAssetBulkChunk(_path.c_str(), _bulkChunks[_nodes[nodeIndex].heightChunk], bytes)
			|| bytes.size() < static_cast<size_t>(kTerrainSamplesPerNode) * kTerrainSamplesPerNode * 2)
		{
			return false;
		}
		out.resize(static_cast<size_t>(kTerrainSamplesPerNode) * kTerrainSamplesPerNode);
		std::memcpy(out.data(), bytes.data(), out.size() * sizeof(uint16_t));
		return true;
	}

	bool ResTerrain::ReadNodeMaterialIds(const uint32_t nodeIndex, std::vector<uint8_t>& out) const
	{
		if (nodeIndex >= _nodes.size() || _nodes[nodeIndex].materialChunk == kTerrainInvalidChunk)
		{
			return false;
		}
		std::vector<std::byte> bytes{};
		if (!ReadAssetBulkChunk(_path.c_str(), _bulkChunks[_nodes[nodeIndex].materialChunk], bytes)
			|| bytes.size() < static_cast<size_t>(kTerrainSamplesPerNode) * kTerrainSamplesPerNode)
		{
			return false;
		}
		out.resize(static_cast<size_t>(kTerrainSamplesPerNode) * kTerrainSamplesPerNode);
		std::memcpy(out.data(), bytes.data(), out.size());
		return true;
	}

	bool ResTerrain::HasWorldDataLayer(const TerrainWorldDataLayer layer) const noexcept
	{
		return !_nodes.empty() && TerrainNodeWorldDataChunk(_nodes[0], layer) != kTerrainInvalidChunk;
	}

	bool ResTerrain::ReadNodeWorldData(const uint32_t nodeIndex, const TerrainWorldDataLayer layer, std::vector<uint8_t>& out) const
	{
		if (nodeIndex >= _nodes.size())
		{
			return false;
		}
		const uint32_t chunk{ TerrainNodeWorldDataChunk(_nodes[nodeIndex], layer) };
		if (chunk == kTerrainInvalidChunk)
		{
			return false;
		}
		std::vector<std::byte> bytes{};
		if (!ReadAssetBulkChunk(_path.c_str(), _bulkChunks[chunk], bytes)
			|| bytes.size() < static_cast<size_t>(kTerrainSamplesPerNode) * kTerrainSamplesPerNode)
		{
			return false;
		}
		out.resize(static_cast<size_t>(kTerrainSamplesPerNode) * kTerrainSamplesPerNode);
		std::memcpy(out.data(), bytes.data(), out.size());
		return true;
	}

	Span<float> ResTerrain::MutablePhysicsHeights()
	{
		(void)PhysicsHeights();
		return Span<float>{ _physicsHeights.data(), _physicsHeights.size() };
	}

	Span<const float> ResTerrain::PhysicsHeights() const
	{
		if (!_physicsLoaded && _root != nullptr && _root->physicsChunk != kTerrainInvalidChunk)
		{
			std::vector<std::byte> bytes{};
			if (ReadAssetBulkChunk(_path.c_str(), _bulkChunks[_root->physicsChunk], bytes) && !bytes.empty())
			{
				_physicsHeights.resize(bytes.size() / sizeof(float));
				std::memcpy(_physicsHeights.data(), bytes.data(), _physicsHeights.size() * sizeof(float));
				_physicsLoaded = true;
			}
		}
		return Span<const float>{ _physicsHeights.data(), _physicsHeights.size() };
	}
}
