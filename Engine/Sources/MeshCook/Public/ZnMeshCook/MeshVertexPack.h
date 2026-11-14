#pragma once
#include <ZnMeshCook/RenderMesh.h> // StaticMeshVertex(fp32 position/normal/uv)
#include <ZnCore/Math/MathUtility.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

// メッシュ頂点の **GPU パックフォーマット**(16B + バッファ先頭 32B ヘッダ)。シェーダ側
// `ZnShaders.Scene.MeshVertex` のデコードと **1 バイトずつ一致させる契約**(片側だけ変えると壊れる)。
//   ヘッダ(32B): float3 bias(= (minQ+32768)·step)/ float step / 16B 予約(ゼロ)
//   頂点(16B):
//     offset 0 : position 3×int16(6B)          ← 世界格子量子化。s = q - 32768(snorm ビットパターン)
//     offset 6 : tangent frame uint16(2B)      ← MikkTSpace 接線 = 量子化法線周りの回転角 15bit(1..32767)
//                                                 + handedness 1bit(bit15)。0 = 接線なし(cotangent フォールバック)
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
	// ヘッダの予約欄(+16..31)。+16 = 植生ストリームの offset(Foliage.md M3)。
	// +20 = 追加の頂点属性ストリームの offset(0 = 無し)/ +24 = そのビット(kMeshVertexAttribute*)。VertexColorUv1.md §2.2。
	inline constexpr uint32_t kPackedMeshVertexHeaderAttributeOffset = 20;
	inline constexpr uint32_t kPackedMeshVertexHeaderAttributeFlags = 24;
	// +28 = 植生の「葉の頂点から要素重心までの最大距離」(float。0 = 不明。シェーダ kFoliageLeafReachHeaderOffset)。
	inline constexpr uint32_t kPackedMeshVertexHeaderFoliageLeafReach = 28;
	// GPU の追加属性 = 色 RGBA8 UNORM(4B)+ UV1 half2(4B)。
	inline constexpr uint32_t kPackedMeshVertexAttributeStride = 8;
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

	// IEEE half → float(シェーダ f16tof32 と同じ値。頂点ストリームの half を CPU で読むとき用)。
	inline float MeshVertexHalfToFloat(const uint16_t half)
	{
		const uint32_t sign{ static_cast<uint32_t>(half & 0x8000u) << 16 };
		const int32_t exponent{ static_cast<int32_t>((half >> 10) & 0x1Fu) };
		const uint32_t mantissa{ static_cast<uint32_t>(half) & 0x3FFu };
		float magnitude{ 0.0f };
		if (exponent == 0)
		{
			magnitude = std::ldexp(static_cast<float>(mantissa), -24); // 非正規化: mantissa · 2^-24
		}
		else if (exponent == 31)
		{
			magnitude = mantissa == 0 ? std::numeric_limits<float>::infinity() : std::numeric_limits<float>::quiet_NaN();
		}
		else
		{
			magnitude = std::ldexp(static_cast<float>(mantissa | 0x400u), exponent - 25); // (1024 + m) · 2^(e-15-10)
		}
		return sign != 0 ? -magnitude : magnitude;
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

	// 八面体スナップ 2×snorm16 → 単位法線(シェーダ DecodeOctNormalSnorm16 と同値)。接線角の基準は
	// **量子化後の法線**でなければならない(CPU エンコードと GPU デコードで同じ基底を作るため)。
	inline void DecodeOctNormalSnorm16(const int16_t packed[2], float out[3])
	{
		const auto toFloat{ [](int16_t s) -> float
		{
			const float e{ static_cast<float>(s) / 32767.0f };
			return e < -1.0f ? -1.0f : (e > 1.0f ? 1.0f : e);
		} };
		const float ex{ toFloat(packed[0]) };
		const float ey{ toFloat(packed[1]) };
		float n[3]{ ex, ey, 1.0f - std::fabs(ex) - std::fabs(ey) };
		if (n[2] < 0.0f)
		{
			const float ox{ (1.0f - std::fabs(n[1])) * (n[0] >= 0.0f ? 1.0f : -1.0f) };
			const float oy{ (1.0f - std::fabs(n[0])) * (n[1] >= 0.0f ? 1.0f : -1.0f) };
			n[0] = ox;
			n[1] = oy;
		}
		const float invLen{ 1.0f / std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) };
		out[0] = n[0] * invLen;
		out[1] = n[1] * invLen;
		out[2] = n[2] * invLen;
	}

	// 法線から決定的な接平面基底を作る(シェーダ BuildNormalBasis と同値)。
	// [Duff et al. 2017] "Building an Orthonormal Basis, Revisited" の branchless ONB。
	inline void BuildNormalBasis(const float n[3], float b1[3], float b2[3])
	{
		const float sign{ n[2] >= 0.0f ? 1.0f : -1.0f };
		const float a{ -1.0f / (sign + n[2]) };
		const float b{ n[0] * n[1] * a };
		b1[0] = 1.0f + sign * n[0] * n[0] * a;
		b1[1] = sign * b;
		b1[2] = -sign * n[0];
		b2[0] = b;
		b2[1] = sign + n[1] * n[1] * a;
		b2[2] = -n[1];
	}

	/**
	* 接線(xyz + handedness w=±1)→ 「量子化済み法線周りの回転角 15bit + handedness 1bit」。
	* シェーダ DecodeTangentFrame と対称。0 = 接線なし(w==0 / 射影退化)。
	* 角度 q ∈ [1,32767] が [0,2π) に対応(量子化誤差 ≤ π/32766 ≈ 0.006°)。
	* 基準基底は **oct 量子化後の法線**から作る(GPU はデコード済み法線しか持たないため)。
	*/
	inline uint16_t EncodeTangentFrame(const int16_t packedNormal[2], const float tangent[4])
	{
		if (tangent[3] == 0.0f)
		{
			return 0; // 接線なし(UV 無し cook / スキンド)
		}
		float n[3];
		DecodeOctNormalSnorm16(packedNormal, n);
		const float nDotT{ n[0] * tangent[0] + n[1] * tangent[1] + n[2] * tangent[2] };
		const float t[3]{ tangent[0] - n[0] * nDotT, tangent[1] - n[1] * nDotT, tangent[2] - n[2] * nDotT };
		const float lenSq{ t[0] * t[0] + t[1] * t[1] + t[2] * t[2] };
		if (lenSq < 1e-12f)
		{
			return 0; // 接線が法線と平行(退化)= 接線なしへ縮退
		}
		float b1[3], b2[3];
		BuildNormalBasis(n, b1, b2);
		const float x{ t[0] * b1[0] + t[1] * b1[1] + t[2] * b1[2] };
		const float y{ t[0] * b2[0] + t[1] * b2[1] + t[2] * b2[2] };
		float angle{ std::atan2(y, x) };
		if (angle < 0.0f)
		{
			angle += Math::TwoPi;
		}
		int32_t q{ static_cast<int32_t>(std::lround(angle * (32766.0f / Math::TwoPi))) + 1 };
		if (q > 32767)
		{
			q = 1; // 2π 丸め = 0 rad と同一
		}
		uint16_t result{ static_cast<uint16_t>(q) };
		if (tangent[3] < 0.0f)
		{
			result |= 0x8000u; // handedness: bitangent = sign · cross(normal, tangent)
		}
		return result;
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
			for (int32_t axis{ 0 }; axis < 3; ++axis)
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
				for (int32_t axis{ 0 }; axis < 3; ++axis)
				{
					quant.bias[axis] = static_cast<float>(quant.minQ[axis] + 32768) * quant.step;
				}
				return quant;
			}
		}
	}

	/** 位置(fp32)→ 格納値 3×int16(s = q - 32768)。PackMeshVertex の位置部。 */
	inline void QuantizeMeshVertexPosition(const float position[3], const MeshVertexQuantization& quant, int16_t out[3])
	{
		const float scale{ std::exp2(static_cast<float>(quant.exponent)) };
		for (int32_t axis{ 0 }; axis < 3; ++axis)
		{
			const int64_t lattice{ static_cast<int64_t>(std::lround(position[axis] * scale)) };
			int64_t q{ lattice - quant.minQ[axis] };
			q = q < 0 ? 0 : (q > 65535 ? 65535 : q); // AABB マージン内なら発生しない(保険クランプ)
			out[axis] = static_cast<int16_t>(static_cast<int32_t>(q) - 32768); // snorm ビットパターン
		}
	}

	/**
	* 格納値 → 位置。**シェーダ DequantizeMeshVertexPosition(bias + float(s)·step)と同じ式・同じ演算順**
	* (s·step は 2 冪倍なので丸めが無く、積和の融合の有無で結果は変わらない)。
	* 「GPU が実際に描く位置」を CPU で得る正典(cook の境界計算・テストはこれを通す。MeshletRevision.md A1)。
	*/
	inline void DecodeMeshVertexPosition(const int16_t s[3], const MeshVertexQuantization& quant, float out[3])
	{
		for (int32_t axis{ 0 }; axis < 3; ++axis)
		{
			out[axis] = quant.bias[axis] + static_cast<float>(s[axis]) * quant.step;
		}
	}

	/** fp32 の位置 → GPU が描く位置(量子化 → 復号)。 */
	inline void SnapMeshVertexPosition(const float position[3], const MeshVertexQuantization& quant, float out[3])
	{
		int16_t s[3];
		QuantizeMeshVertexPosition(position, quant, s);
		DecodeMeshVertexPosition(s, quant, out);
	}

	/**
	* |描く位置 - fp32 の位置| の上界(AABB の内側の頂点について。3 軸合成の長さ)。インスタンスの境界球を広げる量。
	* 軸ごとに 格子への丸め(step/2)+ bias の float 化の誤差(|minQ + 32768| が 2^24 を超えると出る)+ 復号の加算の丸め(1 ulp で見積もる)。
	* AABB が 65535 格子に収まらない(格子指数の下限でも足りない巨大なメッシュ。頂点はクランプされる)ときは上界を出せないので、
	* kMeshVertexQuantizationSlackUnbounded(境界で落とさないための大きな有限値)を返す。
	*/
	inline constexpr float kMeshVertexQuantizationSlackUnbounded{ 1.0e30f };
	[[nodiscard]] inline float MeshVertexQuantizationSlack(const MeshVertexQuantization& quant,
		const float boundsMin[3], const float boundsMax[3])
	{
		const float scale{ std::exp2(static_cast<float>(quant.exponent)) };
		double sumSq{ 0.0 };
		for (int32_t axis{ 0 }; axis < 3; ++axis)
		{
			// ComputeMeshVertexQuantization と同じ式で「収まっているか」を確かめる(収まらなければクランプが起きる)。
			const double lowest{ std::floor(static_cast<double>(boundsMin[axis] * scale)) - 1.0 };
			const double highest{ std::ceil(static_cast<double>(boundsMax[axis] * scale)) + 1.0 };
			if (!(lowest >= static_cast<double>(quant.minQ[axis])) || !(highest - static_cast<double>(quant.minQ[axis]) <= 65535.0))
			{
				return kMeshVertexQuantizationSlackUnbounded;
			}
			const int64_t biasIndex{ static_cast<int64_t>(quant.minQ[axis]) + 32768 };
			const double biasError{ std::fabs(static_cast<double>(static_cast<float>(biasIndex)) - static_cast<double>(biasIndex))
				* static_cast<double>(quant.step) };
			const float magnitude{ (std::max)(std::fabs(boundsMin[axis]), std::fabs(boundsMax[axis]))
				+ 2.0f * quant.step + static_cast<float>(biasError) };
			const double ulp{ static_cast<double>(std::nextafter(magnitude, std::numeric_limits<float>::infinity()))
				- static_cast<double>(magnitude) };
			const double axisError{ 0.5 * static_cast<double>(quant.step) + biasError + ulp };
			sumSq += axisError * axisError;
		}
		return std::nextafter(static_cast<float>(std::sqrt(sumSq)), std::numeric_limits<float>::infinity());
	}

	/** 頂点バッファ先頭 32B ヘッダを書く(シェーダ LoadPositionQuantized と 1:1)。 */
	inline void WriteMeshVertexHeader(std::byte* out, const MeshVertexQuantization& quant)
	{
		std::memset(out, 0, kPackedMeshVertexHeaderBytes);
		std::memcpy(out, quant.bias, sizeof(quant.bias));       // float3 bias
		std::memcpy(out + 12, &quant.step, sizeof(quant.step)); // float step
	}

	// 追加の頂点属性(12B)→ GPU の 8B(色 RGBA8 + UV1 half2。シェーダ LoadMeshVertexAttributes と対称)。
	inline void PackMeshVertexAttributes(const StaticMeshVertexAttributes& attributes, std::byte* out)
	{
		std::memcpy(out, attributes.color0, 4);
		const uint16_t uv1[2]{ FloatToHalf(attributes.uv1[0]), FloatToHalf(attributes.uv1[1]) };
		std::memcpy(out + 4, uv1, sizeof(uv1));
	}

	/**
	* パック済み頂点バッファ(ヘッダ + 16B × N + 植生)の末尾へ追加属性ストリームを足し、ヘッダ +20 / +24 を書く。
	* attributes が空 / 数が合わない / flags == 0 なら何もしない(ヘッダは 0 のまま = 既定値で描く)。
	*/
	inline void AppendPackedMeshVertexAttributes(std::vector<std::byte>& packed, const StaticMeshVertexAttributes* attributes,
		const size_t attributeCount, const size_t vertexCount, const uint32_t flags)
	{
		if (attributes == nullptr || attributeCount == 0 || attributeCount != vertexCount || flags == 0
			|| packed.size() < kPackedMeshVertexHeaderBytes)
		{
			return;
		}
		const uint32_t offset{ static_cast<uint32_t>(packed.size()) };
		packed.resize(packed.size() + attributeCount * kPackedMeshVertexAttributeStride);
		for (size_t i{ 0 }; i < attributeCount; ++i)
		{
			PackMeshVertexAttributes(attributes[i], packed.data() + offset + i * kPackedMeshVertexAttributeStride);
		}
		std::memcpy(packed.data() + kPackedMeshVertexHeaderAttributeOffset, &offset, sizeof(offset));
		std::memcpy(packed.data() + kPackedMeshVertexHeaderAttributeFlags, &flags, sizeof(flags));
	}

	inline void PackMeshVertex(const StaticMeshVertex& v, const MeshVertexQuantization& quant, std::byte* out);

	/**
	* メッシュの頂点を GPU に置く形のバイト列にする: [頂点ヘッダ 32 B][16 B × 頂点][植生 8 B × 頂点(あれば)][追加属性 8 B × 頂点(あれば)]。
	* 実行時の GPU 化(StaticMeshRenderResource::Create)と cook(WriteMeshAssetFile の packVertexStream)が同じ関数を使う = 同じ入力から同じバイト列。
	* 量子化は bounds から決まる(ComputeMeshVertexQuantization)。植生は頂点数と合うときだけ足し、ヘッダ +16 に offset・+28 に葉の届く距離を書く。
	*/
	inline void BuildPackedMeshVertexStream(const RenderMeshView& data, std::vector<std::byte>& packedVertices,
		MeshVertexQuantization& outQuant, bool& outHasFoliage)
	{
		const float quantMin[3]{ data.boundsMin.GetX(), data.boundsMin.GetY(), data.boundsMin.GetZ() };
		const float quantMax[3]{ data.boundsMax.GetX(), data.boundsMax.GetY(), data.boundsMax.GetZ() };
		outQuant = ComputeMeshVertexQuantization(quantMin, quantMax);
		packedVertices.assign(kPackedMeshVertexHeaderBytes + data.vertices.size() * kPackedMeshVertexStride, std::byte{ 0 });
		WriteMeshVertexHeader(packedVertices.data(), outQuant);
		for (size_t i{ 0 }; i < data.vertices.size(); ++i)
		{
			PackMeshVertex(data.vertices[i], outQuant,
				packedVertices.data() + kPackedMeshVertexHeaderBytes + i * kPackedMeshVertexStride);
		}
		// 植生頂点ストリーム(Foliage.md M3): 16B パック列の**末尾**に 8B/頂点で追加し、ヘッダ +16 に offset を書く
		// (ヘッダ予約 16B の先頭 4B。0 = 無し)。頂点 index が同じなので全消費者は同じ SRV から引ける。
		outHasFoliage = !data.foliage.empty() && data.foliage.size() == data.vertices.size();
		if (outHasFoliage)
		{
			const uint32_t foliageOffset{ static_cast<uint32_t>(packedVertices.size()) };
			const size_t foliageBytes{ data.foliage.size() * sizeof(FoliageVertexData) };
			packedVertices.resize(static_cast<size_t>(foliageOffset) + foliageBytes);
			std::memcpy(packedVertices.data() + foliageOffset, data.foliage.data(), foliageBytes);
			std::memcpy(packedVertices.data() + 16, &foliageOffset, sizeof(foliageOffset));
			// ヘッダ +28 = 葉の頂点から要素重心までの最大距離(シェーダ kFoliageLeafReachHeaderOffset)。風で葉が重心まわりに回る
			// ぶんだけカリングの境界を広げるのに使う。シェーダが読むのと同じ half の復号値で測る。0 は「不明」なので正の値にする。
			float leafReach{ 0.0f };
			for (const FoliageVertexData& foliage : data.foliage)
			{
				if (foliage.kind != 1)
				{
					continue;
				}
				const float x{ MeshVertexHalfToFloat(foliage.pivotOffsetHalf[0]) };
				const float y{ MeshVertexHalfToFloat(foliage.pivotOffsetHalf[1]) };
				const float z{ MeshVertexHalfToFloat(foliage.pivotOffsetHalf[2]) };
				leafReach = (std::max)(leafReach, std::sqrt(x * x + y * y + z * z));
			}
			leafReach = std::nextafter((std::max)(leafReach, 1e-6f), std::numeric_limits<float>::infinity());
			std::memcpy(packedVertices.data() + kPackedMeshVertexHeaderFoliageLeafReach, &leafReach, sizeof(leafReach));
		}
		// 追加の頂点属性(頂点カラー / UV1。VertexColorUv1.md §2.2): 植生の後ろへ 8B/頂点、ヘッダ +20 = offset / +24 = ビット。
		AppendPackedMeshVertexAttributes(packedVertices, data.vertexAttributes.data(), data.vertexAttributes.size(),
			data.vertices.size(), data.vertexAttributeFlags);
	}

	/** 頂点ヘッダ(32 B)から量子化の定数(bias / step)を読む。minQ / exponent は入らない(ヘッダに無い)。 */
	inline void ReadMeshVertexHeaderQuantization(const std::byte* header, float outBias[3], float& outStep)
	{
		std::memcpy(outBias, header, sizeof(float) * 3);
		std::memcpy(&outStep, header + 12, sizeof(float));
	}

	/**
	* 詰めた頂点ストリームを fp32 の頂点へ復号する(道具・テスト用。実行時は復号せずに GPU へ置く)。位置 = bias + s × step、法線 = 八面体、
	* UV = half。接線は量子化済みの法線まわりの角度から戻す(0 = 接線なし → w = 0)。stream が短ければ false。
	*/
	[[nodiscard]] inline bool DecodePackedMeshVertexStream(const Span<const std::byte> stream, const uint32_t vertexCount,
		std::vector<StaticMeshVertex>& outVertices)
	{
		if (stream.size() < kPackedMeshVertexHeaderBytes + static_cast<size_t>(vertexCount) * kPackedMeshVertexStride)
		{
			return false;
		}
		float bias[3]{};
		float step{ 0.0f };
		ReadMeshVertexHeaderQuantization(stream.data(), bias, step);
		outVertices.assign(vertexCount, StaticMeshVertex{});
		for (uint32_t i{ 0 }; i < vertexCount; ++i)
		{
			const std::byte* in{ stream.data() + kPackedMeshVertexHeaderBytes + static_cast<size_t>(i) * kPackedMeshVertexStride };
			int16_t position[4]{};
			int16_t normal[2]{};
			uint16_t uv[2]{};
			std::memcpy(position, in, sizeof(position));
			std::memcpy(normal, in + 8, sizeof(normal));
			std::memcpy(uv, in + 12, sizeof(uv));
			StaticMeshVertex& v{ outVertices[i] };
			for (int32_t axis{ 0 }; axis < 3; ++axis)
			{
				v.position[axis] = bias[axis] + static_cast<float>(position[axis]) * step;
			}
			DecodeOctNormalSnorm16(normal, v.normal);
			v.uv[0] = MeshVertexHalfToFloat(uv[0]);
			v.uv[1] = MeshVertexHalfToFloat(uv[1]);
			const uint16_t frame{ static_cast<uint16_t>(position[3]) };
			const uint32_t angleBits{ frame & 0x7FFFu };
			if (angleBits != 0)
			{
				float b1[3], b2[3];
				BuildNormalBasis(v.normal, b1, b2);
				const float angle{ static_cast<float>(angleBits - 1u) * (Math::TwoPi / 32766.0f) };
				const float c{ std::cos(angle) };
				const float s{ std::sin(angle) };
				for (int32_t axis{ 0 }; axis < 3; ++axis)
				{
					v.tangent[axis] = b1[axis] * c + b2[axis] * s;
				}
				v.tangent[3] = (frame & 0x8000u) != 0 ? -1.0f : 1.0f;
			}
		}
		return true;
	}

	// StaticMeshVertex(48B fp32)→ 16B パック。out は 16 バイト以上。
	inline void PackMeshVertex(const StaticMeshVertex& v, const MeshVertexQuantization& quant, std::byte* out)
	{
		int16_t position[4]{ 0, 0, 0, 0 }; // w = tangent frame(下で充填。RT BLAS の位置直読みは w を無視する)
		QuantizeMeshVertexPosition(v.position, quant, position);

		int16_t normal[2];
		EncodeOctNormalSnorm16(v.normal, normal);

		const uint16_t tangentFrame{ EncodeTangentFrame(normal, v.tangent) };
		std::memcpy(&position[3], &tangentFrame, sizeof(tangentFrame));
		std::memcpy(out, position, sizeof(position));
		std::memcpy(out + 8, normal, sizeof(normal));

		const uint16_t uv[2]{ FloatToHalf(v.uv[0]), FloatToHalf(v.uv[1]) };
		std::memcpy(out + 12, uv, sizeof(uv));
	}
}
