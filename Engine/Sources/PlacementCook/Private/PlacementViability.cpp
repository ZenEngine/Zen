#include <ZnPlacementCook/PlacementViability.h>
#include <ZnPlacementCook/PlacementGeometry.h>
#include <ZnPlacementCook/PlacementHash.h>
#include <cstdint>

// 決定経路: 整数/固定小数のみ(float/double 禁止 = PlacementLintTest)。

namespace zen
{
	namespace
	{
		constexpr uint32_t kMaxCurvePoints{ 64 };

		[[nodiscard]] Fixed EvalCurve(Span<const Fixed> points, const uint32_t first, const uint32_t count, const Fixed x) noexcept
		{
			if (count == 0 || first + count * 2 > points.size())
			{
				return 0;
			}
			if (x <= points[first])
			{
				return points[first + 1];
			}
			const uint32_t last{ first + (count - 1) * 2 };
			if (x >= points[last])
			{
				return points[last + 1];
			}
			for (uint32_t i = 1; i < count; ++i)
			{
				const uint32_t p{ first + i * 2 };
				if (x <= points[p])
				{
					const Fixed x0{ points[p - 2] }, y0{ points[p - 1] }, x1{ points[p] }, y1{ points[p + 1] };
					return FixedLerp(y0, y1, FixedInverseLerp(x, x0, x1));
				}
			}
			return points[last + 1];
		}
	}

	bool ValidatePlacementViabilityProgram(const PlacementViabilityProgram& program) noexcept
	{
		bool hasOutput{ program.instrs.empty() };
		for (const PlacementInstr& in : program.instrs)
		{
			if (in.dst >= kPlacementRegisterCount || in.a >= kPlacementRegisterCount || in.b >= kPlacementRegisterCount || in.c >= kPlacementRegisterCount)
			{
				return false;
			}
			if (in.op == PlacementOpCode::WorldData && in.layer >= kPlacementWorldDataLayerCount)
			{
				return false;
			}
			if (in.op == PlacementOpCode::Curve)
			{
				const uint32_t first{ static_cast<uint32_t>(in.p0) }, count{ static_cast<uint32_t>(in.p1) };
				if (count == 0 || count > kMaxCurvePoints || first + count * 2 > program.curvePoints.size())
				{
					return false;
				}
			}
			if (in.op == PlacementOpCode::Output)
			{
				hasOutput = true;
			}
			if (static_cast<uint8_t>(in.op) > static_cast<uint8_t>(PlacementOpCode::Output))
			{
				return false;
			}
		}
		return hasOutput;
	}

	uint16_t EvaluatePlacementViability(const PlacementViabilityProgram& program, const PlacementViabilityContext& ctx) noexcept
	{
		if (program.instrs.empty())
		{
			return 65535;
		}
		Fixed regs[kPlacementRegisterCount]{};
		Fixed output{ 0 };
		bool produced{ false };
		for (const PlacementInstr& in : program.instrs)
		{
			if (in.dst >= kPlacementRegisterCount || in.a >= kPlacementRegisterCount || in.b >= kPlacementRegisterCount || in.c >= kPlacementRegisterCount)
			{
				return 0;
			}
			const Fixed a{ regs[in.a] }, b{ regs[in.b] }, c{ regs[in.c] };
			Fixed r{ 0 };
			switch (in.op)
			{
			case PlacementOpCode::Const: r = in.p0; break;
			case PlacementOpCode::WorldData:
			{
				if (ctx.worldData == nullptr || in.layer >= kPlacementWorldDataLayerCount
					|| !PlacementSampleWorldData(*ctx.worldData, static_cast<PlacementWorldDataLayer>(in.layer), ctx.x, ctx.z, r))
				{
					r = 0;
				}
				break;
			}
			case PlacementOpCode::Range:
			{
				// [p0, p1] で 1、外側は p2 幅で smoothstep 減衰。
				const Fixed lo{ in.p0 }, hi{ in.p1 }, w{ in.p2 };
				if (a >= lo && a <= hi)
				{
					r = kFixedOne;
				}
				else if (w <= 0)
				{
					r = 0;
				}
				else if (a < lo)
				{
					r = FixedSmoothstep(FixedInverseLerp(a, lo - w, lo));
				}
				else
				{
					r = FixedSmoothstep(FixedInverseLerp(a, hi + w, hi));
				}
				break;
			}
			case PlacementOpCode::Curve:
				r = EvalCurve(Span<const Fixed>{ program.curvePoints.data(), program.curvePoints.size() },
					static_cast<uint32_t>(in.p0), static_cast<uint32_t>(in.p1), a);
				break;
			case PlacementOpCode::Noise:
				r = PlacementValueNoise(FixedMul(ctx.x, in.p0), FixedMul(ctx.z, in.p0), ctx.noiseSeed + static_cast<uint32_t>(in.p1));
				break;
			case PlacementOpCode::ParentDistance: r = ctx.parentDistance; break;
			case PlacementOpCode::BiomeWeight: r = ctx.biomeWeight; break;
			case PlacementOpCode::Mul: r = FixedMul(a, b); break;
			case PlacementOpCode::Add: r = a + b; break;
			case PlacementOpCode::Max: r = FixedMax(a, b); break;
			case PlacementOpCode::Min: r = FixedMin(a, b); break;
			case PlacementOpCode::Lerp: r = FixedLerp(a, b, c); break;
			case PlacementOpCode::Remap: r = FixedLerp(in.p2, in.p3, FixedInverseLerp(a, in.p0, in.p1)); break;
			case PlacementOpCode::Invert: r = kFixedOne - a; break;
			case PlacementOpCode::Smoothstep: r = FixedSmoothstep(FixedInverseLerp(a, in.p0, in.p1)); break;
			case PlacementOpCode::Threshold: r = a >= in.p0 ? kFixedOne : 0; break;
			case PlacementOpCode::Output:
				output = FixedSaturate(a);
				produced = true;
				break;
			default:
				return 0;
			}
			if (in.op != PlacementOpCode::Output)
			{
				regs[in.dst] = r;
			}
		}
		return produced ? FixedToU16Norm(output) : 0;
	}

	uint64_t HashPlacementViabilityProgram(const PlacementViabilityProgram& program) noexcept
	{
		uint64_t h{ PlacementMix64(0x5041434Full) };
		for (const PlacementInstr& in : program.instrs)
		{
			h = PlacementHashCombine(h, (static_cast<uint64_t>(static_cast<uint8_t>(in.op)) << 40) | (static_cast<uint64_t>(in.dst) << 32)
				| (static_cast<uint64_t>(in.a) << 24) | (static_cast<uint64_t>(in.b) << 16) | (static_cast<uint64_t>(in.c) << 8) | in.layer);
			h = PlacementHashCombine(h, static_cast<uint32_t>(in.p0));
			h = PlacementHashCombine(h, static_cast<uint32_t>(in.p1));
			h = PlacementHashCombine(h, static_cast<uint32_t>(in.p2));
			h = PlacementHashCombine(h, static_cast<uint32_t>(in.p3));
		}
		for (const Fixed p : program.curvePoints)
		{
			h = PlacementHashCombine(h, static_cast<uint32_t>(p));
		}
		return h;
	}

	PlacementViabilityProgram BuildPresetPlacementViability(const PlacementPresetParams& params)
	{
		PlacementViabilityProgram p{};
		// r0 = slope(0..1) × 90 → 度
		PlacementInstr slope{};
		slope.op = PlacementOpCode::WorldData;
		slope.dst = 0;
		slope.layer = static_cast<uint8_t>(PlacementWorldDataLayer::Slope);
		p.instrs.push_back(slope);
		PlacementInstr toDeg{};
		toDeg.op = PlacementOpCode::Remap;
		toDeg.dst = 0;
		toDeg.a = 0;
		toDeg.p0 = 0;
		toDeg.p1 = kFixedOne;
		toDeg.p2 = 0;
		toDeg.p3 = FixedFromInt(90);
		p.instrs.push_back(toDeg);
		PlacementInstr slopeRange{};
		slopeRange.op = PlacementOpCode::Range;
		slopeRange.dst = 1;
		slopeRange.a = 0;
		slopeRange.p0 = params.slopeMinDeg;
		slopeRange.p1 = params.slopeMaxDeg;
		slopeRange.p2 = params.slopeFalloffDeg;
		p.instrs.push_back(slopeRange);
		// r2 = height(m) → range
		PlacementInstr height{};
		height.op = PlacementOpCode::WorldData;
		height.dst = 2;
		height.layer = static_cast<uint8_t>(PlacementWorldDataLayer::Height);
		p.instrs.push_back(height);
		PlacementInstr heightRange{};
		heightRange.op = PlacementOpCode::Range;
		heightRange.dst = 3;
		heightRange.a = 2;
		heightRange.p0 = params.heightMin;
		heightRange.p1 = params.heightMax;
		heightRange.p2 = params.heightFalloff;
		p.instrs.push_back(heightRange);
		PlacementInstr mul{};
		mul.op = PlacementOpCode::Mul;
		mul.dst = 4;
		mul.a = 1;
		mul.b = 3;
		p.instrs.push_back(mul);
		uint8_t result{ 4 };
		if (params.densityLayer != PlacementWorldDataLayer::Count)
		{
			PlacementInstr density{};
			density.op = PlacementOpCode::WorldData;
			density.dst = 5;
			density.layer = static_cast<uint8_t>(params.densityLayer);
			p.instrs.push_back(density);
			PlacementInstr mul2{};
			mul2.op = PlacementOpCode::Mul;
			mul2.dst = 6;
			mul2.a = 4;
			mul2.b = 5;
			p.instrs.push_back(mul2);
			result = 6;
		}
		PlacementInstr out{};
		out.op = PlacementOpCode::Output;
		out.a = result;
		p.instrs.push_back(out);
		return p;
	}

	PlacementViabilityProgram BuildPresetPlacementViability(
		const Fixed slopeMinDeg, const Fixed slopeMaxDeg, const Fixed slopeFalloffDeg,
		const Fixed heightMin, const Fixed heightMax, const Fixed heightFalloff,
		const PlacementWorldDataLayer densityLayer)
	{
		PlacementPresetParams params{};
		params.slopeMinDeg = slopeMinDeg;
		params.slopeMaxDeg = slopeMaxDeg;
		params.slopeFalloffDeg = slopeFalloffDeg;
		params.heightMin = heightMin;
		params.heightMax = heightMax;
		params.heightFalloff = heightFalloff;
		params.densityLayer = densityLayer;
		return BuildPresetPlacementViability(params);
	}
}
