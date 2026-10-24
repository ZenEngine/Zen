#include "AggregateSimplify.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <utility>

namespace zen
{
	namespace
	{
		struct Vec3 final
		{
			float x{ 0 }, y{ 0 }, z{ 0 };
		};
		[[nodiscard]] Vec3 Sub(const Vec3& a, const Vec3& b) noexcept { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
		[[nodiscard]] Vec3 Add(const Vec3& a, const Vec3& b) noexcept { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
		[[nodiscard]] Vec3 Mul(const Vec3& a, float s) noexcept { return { a.x * s, a.y * s, a.z * s }; }
		[[nodiscard]] float Dot(const Vec3& a, const Vec3& b) noexcept { return a.x * b.x + a.y * b.y + a.z * b.z; }
		[[nodiscard]] Vec3 Cross(const Vec3& a, const Vec3& b) noexcept
		{
			return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
		}
		[[nodiscard]] float Length(const Vec3& a) noexcept { return std::sqrt(Dot(a, a)); }
		[[nodiscard]] Vec3 Normalized(const Vec3& a) noexcept
		{
			const float l{ Length(a) };
			return l > 1e-12f ? Mul(a, 1.0f / l) : Vec3{ 0.0f, 1.0f, 0.0f };
		}
		[[nodiscard]] Vec3 PositionOf(const RenderMeshData& mesh, uint32_t index) noexcept
		{
			const float* p{ mesh.vertices[index].position };
			return { p[0], p[1], p[2] };
		}

		// 要素の統計: 面積・面積重心・法線の 2 次モーメント(符号不変。ランダム向きの葉でも主軸が出る)・
		// 最大の代表辺(UV 矩形と面内基底の元)。
		struct ElementStats final
		{
			float area{ 0.0f };
			Vec3 centroid{};          // 面積重み
			float moment[6]{};        // xx xy xz yy yz zz(面積重みの n n^T)
			float uvMin[2]{ 1e30f, 1e30f };
			float uvMax[2]{ -1e30f, -1e30f };
			Vec3 edgeDir{};           // 最大三角形の最長辺方向(面内基底の初期値)
			float maxTriangleArea{ 0.0f };
		};

		[[nodiscard]] ElementStats ComputeStats(const RenderMeshData& mesh, const AggregateElement& element)
		{
			ElementStats s{};
			Vec3 weighted{};
			for (size_t t = 0; t + 2 < element.size(); t += 3)
			{
				const Vec3 a{ PositionOf(mesh, element[t]) };
				const Vec3 b{ PositionOf(mesh, element[t + 1]) };
				const Vec3 c{ PositionOf(mesh, element[t + 2]) };
				const Vec3 areaVector{ Cross(Sub(b, a), Sub(c, a)) };
				const float doubleArea{ Length(areaVector) };
				const float area{ 0.5f * doubleArea };
				if (area <= 0.0f)
				{
					continue;
				}
				const Vec3 n{ Mul(areaVector, 1.0f / doubleArea) };
				s.area += area;
				weighted = Add(weighted, Mul(Add(Add(a, b), c), area / 3.0f));
				s.moment[0] += n.x * n.x * area; s.moment[1] += n.x * n.y * area; s.moment[2] += n.x * n.z * area;
				s.moment[3] += n.y * n.y * area; s.moment[4] += n.y * n.z * area; s.moment[5] += n.z * n.z * area;
				for (int corner = 0; corner < 3; ++corner)
				{
					const float* uv{ mesh.vertices[element[t + corner]].uv };
					s.uvMin[0] = std::min(s.uvMin[0], uv[0]); s.uvMin[1] = std::min(s.uvMin[1], uv[1]);
					s.uvMax[0] = std::max(s.uvMax[0], uv[0]); s.uvMax[1] = std::max(s.uvMax[1], uv[1]);
				}
				if (area > s.maxTriangleArea)
				{
					s.maxTriangleArea = area;
					const Vec3 e0{ Sub(b, a) }, e1{ Sub(c, b) }, e2{ Sub(a, c) };
					const float l0{ Length(e0) }, l1{ Length(e1) }, l2{ Length(e2) };
					s.edgeDir = (l0 >= l1 && l0 >= l2) ? e0 : (l1 >= l2 ? e1 : e2);
				}
			}
			if (s.area > 0.0f)
			{
				s.centroid = Mul(weighted, 1.0f / s.area);
			}
			return s;
		}

		// 対称 3x3 の最大固有ベクトル(べき乗法。葉法線の主軸)。
		[[nodiscard]] Vec3 PrincipalAxis(const float m[6], const Vec3& seed)
		{
			Vec3 v{ Normalized(seed) };
			for (int iteration = 0; iteration < 16; ++iteration)
			{
				const Vec3 next{
					m[0] * v.x + m[1] * v.y + m[2] * v.z,
					m[1] * v.x + m[3] * v.y + m[4] * v.z,
					m[2] * v.x + m[4] * v.y + m[5] * v.z };
				const float l{ Length(next) };
				if (l <= 1e-12f)
				{
					break;
				}
				v = Mul(next, 1.0f / l);
			}
			return v;
		}

		// 統合四角形を発行: 中心 c・法線 n・面内基底 (u,v)・面積 A の正方形(辺 sqrt(A))。UV は代表矩形。
		void EmitQuad(RenderMeshData& mesh, std::vector<unsigned int>& positionRemap, std::vector<uint32_t>& outIndices,
			const Vec3& center, const Vec3& normal, const Vec3& u, const Vec3& v, const float area,
			const float uvMin[2], const float uvMax[2])
		{
			const float half{ 0.5f * std::sqrt(std::max(area, 0.0f)) };
			const uint32_t base{ static_cast<uint32_t>(mesh.vertices.size()) };
			const float cornerU[4]{ -1.0f, 1.0f, 1.0f, -1.0f };
			const float cornerV[4]{ -1.0f, -1.0f, 1.0f, 1.0f };
			for (int corner = 0; corner < 4; ++corner)
			{
				const Vec3 p{ Add(center, Add(Mul(u, cornerU[corner] * half), Mul(v, cornerV[corner] * half))) };
				StaticMeshVertex vert{};
				vert.position[0] = p.x; vert.position[1] = p.y; vert.position[2] = p.z;
				vert.normal[0] = normal.x; vert.normal[1] = normal.y; vert.normal[2] = normal.z;
				vert.uv[0] = cornerU[corner] < 0.0f ? uvMin[0] : uvMax[0];
				vert.uv[1] = cornerV[corner] < 0.0f ? uvMin[1] : uvMax[1];
				vert.tangent[0] = u.x; vert.tangent[1] = u.y; vert.tangent[2] = u.z; vert.tangent[3] = 1.0f;
				mesh.vertices.push_back(vert);
				positionRemap.push_back(base + static_cast<uint32_t>(corner)); // 新頂点は位置一致の相手なし
			}
			outIndices.insert(outIndices.end(), { base, base + 1, base + 2, base, base + 2, base + 3 });
		}
	}

	std::vector<AggregateElement> SplitConnectedComponents(
		const std::vector<uint32_t>& indices, const std::vector<unsigned int>& positionRemap)
	{
		// union-find(canonical 頂点 → ローカル id)。
		std::unordered_map<uint32_t, uint32_t> localOf;
		std::vector<uint32_t> parent;
		const auto localId{ [&](uint32_t canonical) {
			const auto [it, inserted]{ localOf.try_emplace(canonical, static_cast<uint32_t>(parent.size())) };
			if (inserted)
			{
				parent.push_back(it->second);
			}
			return it->second;
		} };
		const auto find{ [&](uint32_t a) {
			while (parent[a] != a)
			{
				parent[a] = parent[parent[a]];
				a = parent[a];
			}
			return a;
		} };
		const size_t triangleCount{ indices.size() / 3 };
		std::vector<uint32_t> triangleRoot(triangleCount);
		for (size_t t = 0; t < triangleCount; ++t)
		{
			const uint32_t a{ localId(positionRemap[indices[t * 3]]) };
			const uint32_t b{ localId(positionRemap[indices[t * 3 + 1]]) };
			const uint32_t c{ localId(positionRemap[indices[t * 3 + 2]]) };
			const uint32_t ra{ find(a) }, rb{ find(b) }, rc{ find(c) };
			parent[rb] = ra;
			parent[find(rc)] = find(ra);
			triangleRoot[t] = a;
		}
		std::unordered_map<uint32_t, uint32_t> componentOf; // root → element index
		std::vector<AggregateElement> elements;
		for (size_t t = 0; t < triangleCount; ++t)
		{
			const uint32_t root{ find(triangleRoot[t]) };
			const auto [it, inserted]{ componentOf.try_emplace(root, static_cast<uint32_t>(elements.size())) };
			if (inserted)
			{
				elements.emplace_back();
			}
			AggregateElement& element{ elements[it->second] };
			element.insert(element.end(), { indices[t * 3], indices[t * 3 + 1], indices[t * 3 + 2] });
		}
		return elements;
	}

	AggregateMergeResult MergeLeafElements(
		RenderMeshData& mesh, std::vector<unsigned int>& positionRemap,
		const std::vector<AggregateElement>& elements)
	{
		AggregateMergeResult result{};
		if (elements.size() <= 1)
		{
			for (const AggregateElement& element : elements)
			{
				result.indices.insert(result.indices.end(), element.begin(), element.end());
			}
			return result;
		}

		std::vector<ElementStats> stats(elements.size());
		for (size_t e = 0; e < elements.size(); ++e)
		{
			stats[e] = ComputeStats(mesh, elements[e]);
		}

		// ペアリング: 貪欲最近傍(全ペアを距離昇順に見て、未使用同士なら組む)。グループは高々数百要素なので
		// O(n²) で足りる。Morton 隣接だとセル境界を跨ぐ遠いペアができ、誤差が要素間隔の数倍に膨れる。
		struct Candidate final
		{
			float distanceSq;
			uint32_t a, b;
		};
		std::vector<Candidate> candidates;
		candidates.reserve(elements.size() * (elements.size() - 1) / 2);
		for (uint32_t a = 0; a < elements.size(); ++a)
		{
			for (uint32_t b = a + 1; b < elements.size(); ++b)
			{
				const Vec3 d{ Sub(stats[a].centroid, stats[b].centroid) };
				candidates.push_back(Candidate{ Dot(d, d), a, b });
			}
		}
		std::sort(candidates.begin(), candidates.end(), [](const Candidate& l, const Candidate& r) {
			return l.distanceSq != r.distanceSq ? l.distanceSq < r.distanceSq : (l.a != r.a ? l.a < r.a : l.b < r.b);
		});
		std::vector<unsigned char> used(elements.size(), 0);
		std::vector<std::pair<uint32_t, uint32_t>> pairs;
		pairs.reserve(elements.size() / 2);
		for (const Candidate& c : candidates)
		{
			if (used[c.a] || used[c.b])
			{
				continue;
			}
			used[c.a] = used[c.b] = 1;
			pairs.emplace_back(c.a, c.b);
		}
		for (uint32_t e = 0; e < elements.size(); ++e)
		{
			if (!used[e])
			{
				result.indices.insert(result.indices.end(), elements[e].begin(), elements[e].end()); // 余り = そのまま
			}
		}

		for (const auto& [ea, eb] : pairs)
		{
			const ElementStats& sa{ stats[ea] };
			const ElementStats& sb{ stats[eb] };
			const float area{ sa.area + sb.area };
			if (area <= 0.0f)
			{
				continue; // 退化要素は捨てる(面積 0 = 見えない)
			}
			const Vec3 center{ Mul(Add(Mul(sa.centroid, sa.area), Mul(sb.centroid, sb.area)), 1.0f / area) };
			float moment[6];
			for (int k = 0; k < 6; ++k)
			{
				moment[k] = sa.moment[k] + sb.moment[k];
			}
			const ElementStats& major{ sa.area >= sb.area ? sa : sb };
			// 主軸法線の符号は面積の大きい要素の法線に揃える(両面材質でなくても裏返らない)。
			Vec3 seedNormal{ Normalized(Cross(major.edgeDir, Sub(sb.centroid, sa.centroid))) };
			if (Length(seedNormal) < 0.5f) { seedNormal = { 0.0f, 1.0f, 0.0f }; }
			Vec3 normal{ PrincipalAxis(moment, seedNormal) };
			{
				// 代表要素の実法線と向きを合わせる。
				const AggregateElement& el{ elements[sa.area >= sb.area ? ea : eb] };
				const Vec3 a{ PositionOf(mesh, el[0]) }, b{ PositionOf(mesh, el[1]) }, c{ PositionOf(mesh, el[2]) };
				if (Dot(normal, Cross(Sub(b, a), Sub(c, a))) < 0.0f)
				{
					normal = Mul(normal, -1.0f);
				}
			}
			Vec3 u{ Sub(major.edgeDir, Mul(normal, Dot(major.edgeDir, normal))) };
			if (Length(u) < 1e-6f)
			{
				u = std::fabs(normal.y) < 0.9f ? Cross(normal, Vec3{ 0.0f, 1.0f, 0.0f }) : Cross(normal, Vec3{ 1.0f, 0.0f, 0.0f });
			}
			u = Normalized(u);
			const Vec3 v{ Cross(normal, u) };

			// 誤差 = 各元要素の重心が新しい中心まで動く距離の最大(面積重み中心なので、小さい要素ほど大きく動く)。
			// 「頂点→中心の最大距離」だと要素自身の大きさが常に乗り、間隔より遥かに大きい誤差になる
			// (= 遠景でしか統合されない)。集合体で見えるのは個々の葉の位置ではなく被覆の分布なので、重心移動が妥当。
			const float shift{ std::max(Length(Sub(sa.centroid, center)), Length(Sub(sb.centroid, center))) };
			result.maxError = std::max(result.maxError, shift);
			EmitQuad(mesh, positionRemap, result.indices, center, normal, u, v, area, major.uvMin, major.uvMax);
			result.progressed = true;
		}
		return result;
	}

	namespace
	{
		// IEEE 754 binary16(最近接丸め)。ZnMeshCook/MeshVertexPack.h の FloatToHalf は切り捨て(頂点 UV の GPU 形式の契約)で
		// 丸め方が違うので、植生ストリームの half はこちらを使う(書き出し済みの植生データと同じ値を保つ)。
		[[nodiscard]] uint16_t FloatToHalfCook(float value) noexcept
		{
			uint32_t bits;
			std::memcpy(&bits, &value, sizeof(bits));
			const uint32_t sign{ (bits >> 16) & 0x8000u };
			int32_t exponent{ static_cast<int32_t>((bits >> 23) & 0xFFu) - 127 + 15 };
			uint32_t mantissa{ bits & 0x7FFFFFu };
			if (exponent >= 31)
			{
				return static_cast<uint16_t>(sign | 0x7C00u); // 無限大へ飽和
			}
			if (exponent <= 0)
			{
				if (exponent < -10)
				{
					return static_cast<uint16_t>(sign); // 0
				}
				mantissa |= 0x800000u;
				const uint32_t shift{ static_cast<uint32_t>(14 - exponent) };
				uint32_t half{ mantissa >> shift };
				const uint32_t remainder{ mantissa & ((1u << shift) - 1u) };
				const uint32_t halfway{ 1u << (shift - 1u) };
				if (remainder > halfway || (remainder == halfway && (half & 1u)))
				{
					++half;
				}
				return static_cast<uint16_t>(sign | half);
			}
			uint32_t half{ (static_cast<uint32_t>(exponent) << 10) | (mantissa >> 13) };
			const uint32_t remainder{ mantissa & 0x1FFFu };
			if (remainder > 0x1000u || (remainder == 0x1000u && (half & 1u)))
			{
				++half; // 指数への繰り上がりも自然に正しい
			}
			return static_cast<uint16_t>(sign | half);
		}

		[[nodiscard]] uint32_t HashU32(uint32_t x) noexcept
		{
			x ^= x >> 16; x *= 0x7FEB352Du; x ^= x >> 15; x *= 0x846CA68Bu; x ^= x >> 16;
			return x;
		}
	}

	void BuildFoliageVertexStream(RenderMeshData& mesh, const std::vector<unsigned int>& positionRemap,
		const size_t leafMaxTriangles)
	{
		mesh.foliageVertices.assign(mesh.vertices.size(), FoliageVertexData{});
		if (mesh.meshlets.empty())
		{
			return;
		}
		// 全メッシュレット(LOD0 + DAG 粗段)の三角形を集める(統合四角形は粗段にしか現れない)。
		std::vector<uint32_t> indices;
		for (const StaticMeshMeshlet& meshlet : mesh.meshlets)
		{
			const uint32_t triangleCount{ (meshlet.counts >> 8) & 0xFFu };
			for (uint32_t t = 0; t < triangleCount; ++t)
			{
				const uint32_t packed{ mesh.meshletTriangles[meshlet.triangleOffset + t] };
				indices.push_back(mesh.meshletVertices[meshlet.vertexOffset + (packed & 0xFFu)]);
				indices.push_back(mesh.meshletVertices[meshlet.vertexOffset + ((packed >> 8) & 0xFFu)]);
				indices.push_back(mesh.meshletVertices[meshlet.vertexOffset + ((packed >> 16) & 0xFFu)]);
			}
		}
		const std::vector<AggregateElement> elements{ SplitConnectedComponents(indices, positionRemap) };
		for (size_t e = 0; e < elements.size(); ++e)
		{
			const AggregateElement& element{ elements[e] };
			const bool leaf{ element.size() / 3 <= leafMaxTriangles };
			const uint8_t phase{ static_cast<uint8_t>(HashU32(static_cast<uint32_t>(e) * 2654435761u) & 0xFFu) };
			Vec3 centroid{};
			if (leaf)
			{
				centroid = ComputeStats(mesh, element).centroid;
			}
			for (const uint32_t index : element)
			{
				FoliageVertexData& out{ mesh.foliageVertices[index] };
				out.phase = phase;
				out.kind = leaf ? 1 : 0;
				if (leaf)
				{
					const Vec3 offset{ Sub(centroid, PositionOf(mesh, index)) };
					out.pivotOffsetHalf[0] = FloatToHalfCook(offset.x);
					out.pivotOffsetHalf[1] = FloatToHalfCook(offset.y);
					out.pivotOffsetHalf[2] = FloatToHalfCook(offset.z);
				}
			}
		}
	}
}
