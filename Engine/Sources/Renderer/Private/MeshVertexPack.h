#pragma once
#include <ZnMeshCook/RenderMesh.h> // StaticMeshVertex(fp32 position/normal/uv)
#include <cmath>
#include <cstdint>
#include <cstring>

// メッシュ頂点の **GPU パックフォーマット**(20B)。シェーダ側 `ZnShaders.Scene.MeshVertex` の
// LoadMeshVertex/DecodeOctNormalSnorm16 と **1 バイトずつ一致させる契約**(片側だけ変えると法線/UV が壊れる)。
//   offset 0  : position fp32[3](12B)   ← RT BLAS(R32G32B32_FLOAT)と位置-only 経路が読む。無圧縮。
//   offset 12 : normal   oct-snorm16×2(4B)
//   offset 16 : uv       half2(4B)
namespace zen
{
	inline constexpr uint32_t kPackedMeshVertexStride = 20;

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

	// StaticMeshVertex(32B fp32)→ 20B パック。out は 20 バイト以上。
	inline void PackMeshVertex(const StaticMeshVertex& v, std::byte* out)
	{
		std::memcpy(out, v.position, sizeof(float) * 3); // 位置は無圧縮(offset 0)

		int16_t normal[2];
		EncodeOctNormalSnorm16(v.normal, normal);
		std::memcpy(out + 12, normal, sizeof(normal));

		const uint16_t uv[2]{ FloatToHalf(v.uv[0]), FloatToHalf(v.uv[1]) };
		std::memcpy(out + 16, uv, sizeof(uv));
	}
}
