#include <ZnRenderer/PlacementViabilityGpu.h>

namespace zen
{
	PlacementInstrGpu PackPlacementInstr(const PlacementInstr& instr) noexcept
	{
		PlacementInstrGpu g{};
		g.opDstAB = static_cast<uint32_t>(instr.op) | (static_cast<uint32_t>(instr.dst) << 8) | (static_cast<uint32_t>(instr.a) << 16) | (static_cast<uint32_t>(instr.b) << 24);
		g.cLayer = static_cast<uint32_t>(instr.c) | (static_cast<uint32_t>(instr.layer) << 8);
		g.p0 = instr.p0;
		g.p1 = instr.p1;
		g.p2 = instr.p2;
		g.p3 = instr.p3;
		return g;
	}

	std::vector<PlacementInstrGpu> PackPlacementProgram(const PlacementViabilityProgram& program)
	{
		std::vector<PlacementInstrGpu> out{};
		out.reserve(program.instrs.size());
		for (const PlacementInstr& instr : program.instrs)
		{
			out.push_back(PackPlacementInstr(instr));
		}
		return out;
	}
}
