#pragma once
#include <ZnCore/Math/Vector3.h>
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace zen
{
	/**
	* 地形ノードの**ジオモーフ規則**(CPU 参照実装。Passes/TerrainVertexGen.slang が同じ規則を GPU で評価する。
	* 単体テストが「同 LOD の隣ノード・1 段粗い隣ノードの共有辺で表示高さが一致する」「距離 = 併合距離で
	* 子が親の表示形状と一致する」ことをこの参照実装で固定する)。
	*
	* 考え方(Docs/Design/Terrain.md §3):
	* - ノード内の頂点 (x,z)(0..256)は LOD 段 k(k=0 が自分、k=1 が親…)の格子上にあるとき「段 k の点」。
	*   段 k の点のうち段 k+1 の格子にも乗る点(偶数)は段 k+1 へそのまま委ねる(自分では動かない)。
	*   乗らない点(奇数)は、段 k+1 の隣接 2 点(x 方向 / z 方向 / 対角 (x-s,z-s)→(x+s,z+s)。対角は共有
	*   トポロジと Jolt に一致)の**表示高さ**の平均へ、モーフ係数 m_k で寄せる。
	* - m_k は頂点(の生位置)とカメラの距離 d の関数: m_k = saturate((d - 0.6·E_k) / (0.4·E_k))、
	*   E_k = 2 × (段 k のノード辺長 × lodDistanceScale) = 段 k のノードが親へ併合される距離。
	*   段 k+1 の点の表示高さも同じ規則で再帰的に決まる(親自身もさらに祖父へモーフしている)ので、
	*   「子が m=1 で見せる形」=「親が今この瞬間に見せる形」となり、分割/併合のどちらも形が飛ばない。
	* - 辺の T 字接合: 隣が 1 段粗い辺(edgeLodDelta)の**段 0 の奇数点は m_0 = 1**(親の辺へ吸着)。
	*   それ以外は規則が「位置とカメラだけの関数」なので、隣ノードがどの LOD でも共有点で同じ値になる。
	* - 段数 K = 祖先の数(ルートは 0 = モーフ無し)。GPU 実装の都合で K ≤ 4(lodCount ≤ 5 で全段)。
	*/
	inline constexpr float kTerrainMorphStartFraction{ 0.6f };
	inline constexpr uint32_t kTerrainMorphMaxLevels{ 4 };
	inline constexpr int32_t kTerrainMorphQuadsPerNode{ 256 };

	struct TerrainMorphParams final
	{
		uint32_t levels{ 0 };             // K(祖先の数。0 = モーフ無し)
		uint32_t lod{ 0 };                // このノードの LOD
		float splitDistance{ 0.0f };      // 段 0 のノード辺長 × lodDistanceScale(併合距離 E_0 = 2 × これ)
		uint32_t edgeLodDelta{ 0 };       // bit0 = -X / bit4 = +X / bit8 = -Z / bit12 = +Z(隣が 1 段粗い)
		Vector3f cameraLocal{ 0.0f, 0.0f, 0.0f }; // 地形ローカル
		Vector3f origin{ 0.0f, 0.0f, 0.0f };      // 地形原点(ローカル)
		float spacing0{ 0.5f };           // LOD0 のサンプル間隔
		uint32_t sampleBaseLod0X{ 0 };    // ノード (0,0) サンプルの LOD0 グローバル index(= gridX × 256 × 2^lod)
		uint32_t sampleBaseLod0Z{ 0 };
	};

	/** 段 k の点 (x,z)(ノードサンプル座標)のモーフ係数。rawHeight = 生の高さ(heightOffset 適用済み)。 */
	[[nodiscard]] inline float TerrainMorphFactor(const TerrainMorphParams& p, const uint32_t level, const int32_t x, const int32_t z, const float rawHeight)
	{
		if (level == 0)
		{
			const bool onEdge{ (x == 0 && (p.edgeLodDelta & 0x1u) != 0)
				|| (x == kTerrainMorphQuadsPerNode && (p.edgeLodDelta & 0x10u) != 0)
				|| (z == 0 && (p.edgeLodDelta & 0x100u) != 0)
				|| (z == kTerrainMorphQuadsPerNode && (p.edgeLodDelta & 0x1000u) != 0) };
			if (onEdge)
			{
				return 1.0f;
			}
		}
		const float px{ p.origin.GetX() + static_cast<float>(p.sampleBaseLod0X + (static_cast<uint32_t>(x) << p.lod)) * p.spacing0 };
		const float pz{ p.origin.GetZ() + static_cast<float>(p.sampleBaseLod0Z + (static_cast<uint32_t>(z) << p.lod)) * p.spacing0 };
		const float py{ p.origin.GetY() + rawHeight };
		const float dx{ px - p.cameraLocal.GetX() };
		const float dy{ py - p.cameraLocal.GetY() };
		const float dz{ pz - p.cameraLocal.GetZ() };
		const float d{ std::sqrt(dx * dx + dy * dy + dz * dz) };
		const float end{ 2.0f * p.splitDistance * static_cast<float>(1u << level) };
		const float start{ kTerrainMorphStartFraction * end };
		return std::clamp((d - start) / (std::max)(end - start, 1e-6f), 0.0f, 1.0f);
	}

	/**
	* 表示高さ(参照実装)。fetch(x,z) は生の高さ(x,z は 0..256 の範囲に収まる。範囲外は呼ばれない)。
	* GPU 側(TerrainVertexGen.slang EvaluateDisplayedHeight)と同じ木の走査。
	*/
	template <class Fetch>
	[[nodiscard]] float EvaluateTerrainDisplayedHeight(const TerrainMorphParams& p, const int32_t x, const int32_t z, Fetch&& fetch)
	{
		struct Entry final { int32_t x, z; float w; };
		Entry current[16]{};
		Entry next[16]{};
		uint32_t count{ 1 };
		current[0] = Entry{ x, z, 1.0f };
		float result{ 0.0f };
		const uint32_t levels{ (std::min)(p.levels, kTerrainMorphMaxLevels) };
		for (uint32_t k = 0; k < levels; ++k)
		{
			const int32_t s{ 1 << k };
			uint32_t nextCount{ 0 };
			for (uint32_t i = 0; i < count; ++i)
			{
				const Entry e{ current[i] };
				const bool oddX{ ((e.x >> k) & 1) != 0 };
				const bool oddZ{ ((e.z >> k) & 1) != 0 };
				if (!oddX && !oddZ)
				{
					next[nextCount++] = e; // 段 k+1 の格子点 = 委ねる
					continue;
				}
				const float h{ fetch(e.x, e.z) };
				const float m{ TerrainMorphFactor(p, k, e.x, e.z, h) };
				result += e.w * (1.0f - m) * h;
				if (m > 0.0f)
				{
					const float w{ 0.5f * e.w * m };
					if (oddX && oddZ)
					{
						next[nextCount++] = Entry{ e.x - s, e.z - s, w };
						next[nextCount++] = Entry{ e.x + s, e.z + s, w };
					}
					else if (oddX)
					{
						next[nextCount++] = Entry{ e.x - s, e.z, w };
						next[nextCount++] = Entry{ e.x + s, e.z, w };
					}
					else
					{
						next[nextCount++] = Entry{ e.x, e.z - s, w };
						next[nextCount++] = Entry{ e.x, e.z + s, w };
					}
				}
			}
			std::copy(next, next + nextCount, current);
			count = nextCount;
		}
		for (uint32_t i = 0; i < count; ++i)
		{
			result += current[i].w * fetch(current[i].x, current[i].z);
		}
		return result;
	}
}
