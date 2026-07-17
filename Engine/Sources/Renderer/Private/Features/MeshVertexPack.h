#pragma once
#include <ZnMeshCook/RenderMesh.h> // StaticMeshVertex(fp32 position/normal/uv)
#include <cmath>
#include <cstdint>
#include <cstring>

// メッシュ頂点の **GPU パックフォーマット**(16B + バッファ先頭 32B ヘッダ)。シェーダ側
// `ZnShaders.Scene.MeshVertex` のデコードと **1 バイトずつ一致させる契約**(片側だけ変えると壊れる)。
//   ヘッダ(32B): float3 bias(= (minQ+32768)·step)/ float step / 16B 予約(ゼロ)
//   頂点(16B):
//     offset 0 : position 3×int16(6B)+ pad16(0)  ← 世界格子量子化。s = q - 32768(snorm ビットパターン)
//     offset 8 : normal   oct-snorm16×2(4B)
//     offset 12: uv       half2(4B)
// 位置は **世界共有格子**(step = 2^-11 既定・格子原点 = 世界原点)への量子化。同一 step のメッシュは
// 同じ格子に乗る = メッシュ内(LOD/クラスタ境界)は構造的に亀裂ゼロ、隣接メッシュの完全一致シームも
// 保たれる(CEDEC 2025「共有グリッド必須」)。範囲が 16bit(65535 格子)を超えるメッシュだけ per-mesh に
// step を粗くする(そのメッシュとの間だけ格子が食い違う=巨大メッシュのみの局所トレード)。
// RT BLAS は同バッファを R16G16B16A16_SNORM で直読みし、p = bias + s·step は TLAS 変換に合成する。
namespace zen
{
	inline constexpr uint32_t kPackedMeshVertexStride = 16;
	inline constexpr uint32_t kPackedMeshVertexHeaderBytes = 32;
	// 既定の格子指数(step = 2^-11 ≈ 0.49mm)。65535 格子で約 32m のメッシュまで既定 step で収まる。
	inline constexpr int32_t kMeshVertexLatticeExponent = 11;

	// float → IEEE half(16bit)。truncation(UV 用途では誤差 ~half-ULP で無視できる)。
	inline uint16_t FloatToHalf(float value)
	{
		uint32_t bits;
		std::memcpy(&bits, &value, sizeof(bits));
		const uint32_t sign{ (bits >> 16) & 0x8000u };
		const int32_t exponent{ static_cast<int32_t>((bits >> 23) & 0xFFu) - 127 + 15 };
		const uint32_t mantissa{ bits & 0x7FFFFFu };
		if (exponent <= 0) { return static_cast<uint16_t>(sign); }            // 非正規/アンダーフロー → 0
		if (exponent >= 31) { return static_cast<uint16_t>(sign | 0x7C00u); } // オーバーフロー → inf
		return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exponent) << 10) | (mantissa >> 13));
	}

	// 単位法線 → 八面体スナップ 2×snorm16(シェーダ DecodeOctNormalSnorm16 と対称)。
	// [Cigolle 2014] の oct encode。L1 射影で八面体へ落とし、z<0 は折り返す。
	inline void EncodeOctNormalSnorm16(const float n[3], int16_t out[2])
	{
		const float absSum{ std::fabs(n[0]) + std::fabs(n[1]) + std::fabs(n[2]) };
		const float inv{ absSum > 0.0f ? 1.0f / absSum : 0.0f };
		float ex{ n[0] * inv };
		float ey{ n[1] * inv };
		if (n[2] < 0.0f)
		{
			const float ox{ (1.0f - std::fabs(ey)) * (ex >= 0.0f ? 1.0f : -1.0f) };
			const float oy{ (1.0f - std::fabs(ex)) * (ey >= 0.0f ? 1.0f : -1.0f) };
			ex = ox;
			ey = oy;
		}
		const auto toSnorm16{ [](float e) -> int16_t
		{
			const float clamped{ e < -1.0f ? -1.0f : (e > 1.0f ? 1.0f : e) };
			return static_cast<int16_t>(std::lround(clamped * 32767.0f));
		} };
		out[0] = toSnorm16(ex);
		out[1] = toSnorm16(ey);
	}

	/** 位置量子化のメッシュ定数(AABB から確定)。シェーダは bias/step だけを読む(ヘッダ経由)。 */
	struct MeshVertexQuantization final
	{
		int32_t minQ[3]{};   // 各軸の格子 index バイアス(q = 格子index - minQ ∈ [0,65535])
		int32_t exponent{ kMeshVertexLatticeExponent }; // step = 2^-exponent
		float step{ 0.0f };
		float bias[3]{};     // (minQ + 32768) · step(格納値 s = q-32768 からの復元用)
	};

	/**
	* メッシュ AABB から量子化定数を確定する。既定格子(2^-11)で 65535 格子に収まらない軸があれば
	* step を粗くする(そのメッシュだけ格子が変わる=隣接メッシュとの共有格子は失われる局所トレード)。
	* minQ は AABB を 1 格子ぶん外側へ取る(丸めで範囲を跨がない保険)。
	*/
	inline MeshVertexQuantization ComputeMeshVertexQuantization(const float boundsMin[3], const float boundsMax[3])
	{
		MeshVertexQuantization quant{};
		for (int32_t exponent{ kMeshVertexLatticeExponent };; --exponent)
		{
			const float scale{ std::exp2(static_cast<float>(exponent)) };
			bool fits{ true };
			for (int axis{ 0 }; axis < 3; ++axis)
			{
				const int64_t minQ{ static_cast<int64_t>(std::floor(boundsMin[axis] * scale)) - 1 };
				const int64_t maxQ{ static_cast<int64_t>(std::ceil(boundsMax[axis] * scale)) + 1 };
				if (maxQ - minQ > 65535)
				{
					fits = false;
					break;
				}
				quant.minQ[axis] = static_cast<int32_t>(minQ);
			}
			if (fits || exponent <= -20)
			{
				quant.exponent = exponent;
				quant.step = std::exp2(static_cast<float>(-exponent));
				for (int axis{ 0 }; axis < 3; ++axis)
				{
					quant.bias[axis] = static_cast<float>(quant.minQ[axis] + 32768) * quant.step;
				}
				return quant;
			}
		}
	}

	/** 頂点バッファ先頭 32B ヘッダを書く(シェーダ LoadPositionQuantized と 1:1)。 */
	inline void WriteMeshVertexHeader(std::byte* out, const MeshVertexQuantization& quant)
	{
		std::memset(out, 0, kPackedMeshVertexHeaderBytes);
		std::memcpy(out, quant.bias, sizeof(quant.bias));       // float3 bias
		std::memcpy(out + 12, &quant.step, sizeof(quant.step)); // float step
	}

	// StaticMeshVertex(32B fp32)→ 16B パック。out は 16 バイト以上。
	inline void PackMeshVertex(const StaticMeshVertex& v, const MeshVertexQuantization& quant, std::byte* out)
	{
		const float scale{ std::exp2(static_cast<float>(quant.exponent)) };
		int16_t position[4]{ 0, 0, 0, 0 }; // w = パディング(0)
		for (int axis{ 0 }; axis < 3; ++axis)
		{
			const int64_t lattice{ static_cast<int64_t>(std::lround(v.position[axis] * scale)) };
			int64_t q{ lattice - quant.minQ[axis] };
			q = q < 0 ? 0 : (q > 65535 ? 65535 : q); // AABB マージン内なら発生しない(保険クランプ)
			position[axis] = static_cast<int16_t>(static_cast<int32_t>(q) - 32768); // snorm ビットパターン
		}
		std::memcpy(out, position, sizeof(position));

		int16_t normal[2];
		EncodeOctNormalSnorm16(v.normal, normal);
		std::memcpy(out + 8, normal, sizeof(normal));

		const uint16_t uv[2]{ FloatToHalf(v.uv[0]), FloatToHalf(v.uv[1]) };
		std::memcpy(out + 12, uv, sizeof(uv));
	}
}
