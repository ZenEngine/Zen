// ACES 2.0 出力変換(Post/Aces2OutputTransform)の検証。
//   1. CPU リファレンスの性質: 無彩色は無彩色のまま・mid-gray 0.18 → 表示 10.013%・単調・表示範囲に収まる。
//   2. **シェーダ(AcesTonemap.slang)と C++ の等価性**: 同じパラメータブロブを Slang CPU(host-callable)
//      ターゲットへ流し、出荷シェーダそのものを CPU 実行して C++ Apply と突き合わせる(表の索引・
//      色相ラップ・分岐の写し間違いを GPU を起こさず検出する)。
#include <cstddef>
#include <slang.h>
#include <slang-com-ptr.h>

#include "Post/Aces2OutputTransform.h"
#include <ZnCore/Math/Vector3.h>

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace
{
	using namespace zen;

	// ---- Slang CPU dispatch ABI(VisBufferRasterMathCpuTest と同じ。slang-cpp-types.h に一致)。 ----
	struct CpuUint3 { uint32_t x, y, z; };
	struct CpuComputeVaryingInput { CpuUint3 startGroupID; CpuUint3 endGroupID; };
	struct CpuRwUintBuffer { uint32_t* data; size_t count; };
	using CpuComputeFunc = void (*)(CpuComputeVaryingInput*, void* entryPointParams, void* globalParams);

	uint32_t F2U(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }
	float U2F(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }

	// IO レイアウト(uint 単位): [0..2]=rgb in, [3..5]=rgb out, [6..)= Params ブロブ(GpuParams + 表)をそのまま。
	constexpr size_t kIoBlobOffset{ 6 };

	class AcesSlangCpu
	{
	public:
		static AcesSlangCpu& Get() { static AcesSlangCpu s; return s; }
		bool Ok() const { return _func != nullptr; }
		const std::string& Error() const { return _error; }

		Vector3f Run(const aces2::Params& params, const Vector3f& rgb)
		{
			std::vector<uint32_t> io(kIoBlobOffset + sizeof(aces2::Params) / 4, 0u);
			io[0] = F2U(rgb.GetX()); io[1] = F2U(rgb.GetY()); io[2] = F2U(rgb.GetZ());
			std::memcpy(io.data() + kIoBlobOffset, &params, sizeof(aces2::Params));
			CpuComputeVaryingInput varying{ { 0, 0, 0 }, { 1, 1, 1 } };
			CpuRwUintBuffer gIo{ io.data(), io.size() };
			_func(&varying, nullptr, &gIo);
			return Vector3f{ U2F(io[3]), U2F(io[4]), U2F(io[5]) };
		}

	private:
		AcesSlangCpu()
		{
			if (SLANG_FAILED(slang::createGlobalSession(_global.writeRef())) || _global == nullptr) { _error = "createGlobalSession"; return; }
			std::filesystem::path shaderRoot{ std::filesystem::path{ __FILE__ }
				.parent_path().parent_path().parent_path().parent_path() / "Shaders" / "Private" };
			_searchPath = shaderRoot.string();
			const char* searchPaths[]{ _searchPath.c_str() };
			slang::TargetDesc targetDesc{};
			targetDesc.format = SLANG_SHADER_HOST_CALLABLE;
			slang::SessionDesc sessionDesc{};
			sessionDesc.targets = &targetDesc;
			sessionDesc.targetCount = 1;
			sessionDesc.searchPaths = searchPaths;
			sessionDesc.searchPathCount = 1;
			sessionDesc.defaultMatrixLayoutMode = SLANG_MATRIX_LAYOUT_COLUMN_MAJOR;
			if (SLANG_FAILED(_global->createSession(sessionDesc, _session.writeRef())) || _session == nullptr) { _error = "createSession"; return; }

			Slang::ComPtr<slang::IBlob> diagnostics;
			_module = _session->loadModuleFromSourceString("Aces2Test", "Aces2Test.slang", kWrapperSource, diagnostics.writeRef());
			if (_module == nullptr)
			{
				_error = diagnostics != nullptr ? static_cast<const char*>(diagnostics->getBufferPointer()) : "loadModule";
				return;
			}
			Slang::ComPtr<slang::IEntryPoint> entry;
			if (SLANG_FAILED(_module->findEntryPointByName("TestTonemapAces2", entry.writeRef())) || entry == nullptr) { _error = "findEntryPoint"; return; }
			slang::IComponentType* components[]{ _module, entry };
			Slang::ComPtr<slang::IComponentType> composed;
			if (SLANG_FAILED(_session->createCompositeComponentType(components, 2, composed.writeRef(), diagnostics.writeRef()))) { _error = "composite"; return; }
			Slang::ComPtr<slang::IComponentType> linked;
			if (SLANG_FAILED(composed->link(linked.writeRef(), diagnostics.writeRef()))) { _error = "link"; return; }
			if (SLANG_FAILED(linked->getEntryPointHostCallable(0, 0, _library.writeRef(), diagnostics.writeRef())) || _library == nullptr)
			{
				_error = diagnostics != nullptr ? static_cast<const char*>(diagnostics->getBufferPointer()) : "getEntryPointHostCallable";
				return;
			}
			_func = reinterpret_cast<CpuComputeFunc>(_library->findFuncByName("TestTonemapAces2"));
			if (_func == nullptr) { _error = "findFuncByName"; }
		}

		static const char* const kWrapperSource;

		std::string _error;
		std::string _searchPath;
		Slang::ComPtr<slang::IGlobalSession> _global;
		Slang::ComPtr<slang::ISession> _session;
		Slang::ComPtr<slang::IModule> _module;
		Slang::ComPtr<ISlangSharedLibrary> _library;
		CpuComputeFunc _func{ nullptr };
	};

	// 出荷モジュールを import し、フラット IO バッファ上のブロブ(C++ の aces2::Params と同一バイト列)から
	// Aces2Params と表(IAces2HueTable 実装)を読んで TonemapAces2 を評価する。
	const char* const AcesSlangCpu::kWrapperSource = R"SLANG(
import ZnShaders.PostProcess.AcesTonemap;

RWStructuredBuffer<uint> gIo;

static const uint kBlob = 6; // [0..2]=in [3..5]=out [6..)=GpuParams(72 uint)+HueEntry(8 uint)×363

float4 L4(uint u) { return float4(asfloat(gIo[u]), asfloat(gIo[u + 1]), asfloat(gIo[u + 2]), asfloat(gIo[u + 3])); }

struct IoHueTable : IAces2HueTable
{
    Aces2HueEntry Load(uint index)
    {
        const uint b = kBlob + kAces2ParamsBytes / 4 + index * (kAces2HueEntryBytes / 4);
        Aces2HueEntry e;
        e.hue = asfloat(gIo[b + 0]);
        e.cuspJ = asfloat(gIo[b + 1]);
        e.cuspM = asfloat(gIo[b + 2]);
        e.gammaTopInv = asfloat(gIo[b + 3]);
        e.reachM = asfloat(gIo[b + 4]);
        e.pad0 = 0.0; e.pad1 = 0.0; e.pad2 = 0.0;
        return e;
    }
};

Aces2Params LoadParams()
{
    Aces2Params p;
    uint u = kBlob;
    [unroll] for (uint r = 0; r < 3; ++r) { p.inRgbToCam16[r] = L4(u); u += 4; }
    [unroll] for (uint r = 0; r < 3; ++r) { p.inConeToAab[r] = L4(u); u += 4; }
    [unroll] for (uint r = 0; r < 3; ++r) { p.outAabToCone[r] = L4(u); u += 4; }
    [unroll] for (uint r = 0; r < 3; ++r) { p.outCam16ToRgb[r] = L4(u); u += 4; }
    p.cam = L4(u); u += 4;
    p.tone = L4(u); u += 4;
    p.shared = L4(u); u += 4;
    p.chroma = L4(u); u += 4;
    p.gamut = L4(u); u += 4;
    p.hueSearch = int4(asint(gIo[u]), asint(gIo[u + 1]), asint(gIo[u + 2]), asint(gIo[u + 3]));
    return p;
}

[shader("compute")] [numthreads(1,1,1)]
void TestTonemapAces2(uint3 tid : SV_DispatchThreadID)
{
    const float3 rgb = float3(asfloat(gIo[0]), asfloat(gIo[1]), asfloat(gIo[2]));
    IoHueTable table;
    const float3 outRgb = TonemapAces2(rgb, LoadParams(), table);
    gIo[3] = asuint(outRgb.x);
    gIo[4] = asuint(outRgb.y);
    gIo[5] = asuint(outRgb.z);
}
)SLANG";

	const aces2::Params& SharedParams()
	{
		static std::unique_ptr<aces2::Params> params{ [] {
			auto p{ std::make_unique<aces2::Params>() };
			aces2::BuildParams(*p);
			return p;
		}() };
		return *params;
	}

	float MaxAbsDiff(const Vector3f& a, const Vector3f& b)
	{
		return (std::max)({ std::abs(a.GetX() - b.GetX()), std::abs(a.GetY() - b.GetY()), std::abs(a.GetZ() - b.GetZ()) });
	}
}

TEST(Aces2OutputTransform, TablesAreSaneAndHuesMonotonic)
{
	const aces2::Params& p{ SharedParams() };
	// limit_J_max はピーク白の J = 100(J スケール)。
	EXPECT_NEAR(p.gpu.shared[0], 100.0f, 0.05f);
	// 色相表は名目区間で単調増加、ラップは ±360 の複製。
	for (uint32_t i = aces2::kHueTableFirstNominal; i + 1 < aces2::kHueTableUpperWrap; ++i)
	{
		EXPECT_LT(p.table[i].hue, p.table[i + 1].hue) << "i=" << i;
	}
	EXPECT_FLOAT_EQ(p.table[0].hue, p.table[aces2::kHueTableUpperWrap - 1].hue - 360.0f);
	EXPECT_FLOAT_EQ(p.table[aces2::kHueTableUpperWrap].hue, p.table[aces2::kHueTableFirstNominal].hue + 360.0f);
	for (uint32_t i = 0; i < aces2::kHueTableSize; ++i)
	{
		EXPECT_GT(p.table[i].cuspJ, 0.0f) << i;
		EXPECT_LT(p.table[i].cuspJ, 100.0f) << i;
		EXPECT_GT(p.table[i].cuspM, 0.0f) << i;
		EXPECT_GT(p.table[i].reachM, 0.0f) << i;
		EXPECT_GT(p.table[i].gammaTopInv, 0.0f) << i;
		EXPECT_TRUE(std::isfinite(p.table[i].gammaTopInv)) << i;
	}
}

TEST(Aces2OutputTransform, NeutralsStayNeutralAndMidGrayLandsAt10Percent)
{
	const aces2::Params& p{ SharedParams() };
	// 無彩色 → 無彩色(表示白 = D65。R=G=B)。
	float previous{ -1.0f };
	for (float v : { 0.0f, 0.001f, 0.01f, 0.05f, 0.18f, 0.5f, 1.0f, 2.0f, 8.0f, 64.0f, 1024.0f })
	{
		const Vector3f out{ aces2::Apply(p, Vector3f{ v, v, v }) };
		EXPECT_NEAR(out.GetX(), out.GetY(), 2e-3f) << v;
		EXPECT_NEAR(out.GetY(), out.GetZ(), 2e-3f) << v;
		EXPECT_GE(out.GetY(), previous - 1e-5f) << v; // 単調
		previous = out.GetY();
	}
	// mid-gray 0.18 → 10.013 nits / 100 nits。
	const Vector3f gray{ aces2::Apply(p, Vector3f{ 0.18f, 0.18f, 0.18f }) };
	EXPECT_NEAR(gray.GetY(), 0.10013f, 1.5e-3f);
	// 黒は黒。
	const Vector3f black{ aces2::Apply(p, Vector3f{ 0.0f, 0.0f, 0.0f }) };
	EXPECT_NEAR(black.GetX() + black.GetY() + black.GetZ(), 0.0f, 1e-5f);
	// 極大入力は表示ピーク(1.0)へ漸近しつつ、超過は僅少。
	const Vector3f hot{ aces2::Apply(p, Vector3f{ 4096.0f, 4096.0f, 4096.0f }) };
	EXPECT_GT(hot.GetY(), 0.98f);
	EXPECT_LT(hot.GetY(), 1.02f);
}

TEST(Aces2OutputTransform, SaturatedInputsStayWithinDisplayRange)
{
	const aces2::Params& p{ SharedParams() };
	// 表示ガマット外の強い色も圧縮後はほぼ表示範囲へ収まる。負側は僅少。正側は仕様上の超過あり
	// (境界近似は真の凸包の外側に取られ、到達境界が表示境界に近い色相では Reinhard 再写像の漸近値が
	// 境界を超える。リファレンスも最後に表示レンジへクランプする = Tonemap.slang の saturate)。
	const Vector3f inputs[]{
		{ 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f },
		{ 1.0f, 1.0f, 0.0f }, { 0.0f, 1.0f, 1.0f }, { 1.0f, 0.0f, 1.0f },
		{ 8.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 16.0f }, { 0.4f, 0.02f, 0.9f }, { 50.0f, 2.0f, 0.5f },
	};
	for (const Vector3f& in : inputs)
	{
		const Vector3f out{ aces2::Apply(p, in) };
		EXPECT_TRUE(std::isfinite(out.GetX()) && std::isfinite(out.GetY()) && std::isfinite(out.GetZ()));
		EXPECT_GT(out.GetX(), -0.02f) << in.GetX() << "," << in.GetY() << "," << in.GetZ();
		EXPECT_GT(out.GetY(), -0.02f) << in.GetX() << "," << in.GetY() << "," << in.GetZ();
		EXPECT_GT(out.GetZ(), -0.02f) << in.GetX() << "," << in.GetY() << "," << in.GetZ();
		EXPECT_LT(out.GetX(), 1.25f) << in.GetX() << "," << in.GetY() << "," << in.GetZ();
		EXPECT_LT(out.GetY(), 1.25f) << in.GetX() << "," << in.GetY() << "," << in.GetZ();
		EXPECT_LT(out.GetZ(), 1.25f) << in.GetX() << "," << in.GetY() << "," << in.GetZ();
	}
	// 純赤は赤のまま(色相保持)。
	const Vector3f red{ aces2::Apply(p, Vector3f{ 1.0f, 0.0f, 0.0f }) };
	EXPECT_GT(red.GetX(), red.GetY() + 0.2f);
	EXPECT_GT(red.GetX(), red.GetZ() + 0.2f);
}

TEST(Aces2OutputTransform, ShaderMatchesCpuReference)
{
	AcesSlangCpu& slang{ AcesSlangCpu::Get() };
	ASSERT_TRUE(slang.Ok()) << slang.Error();
	const aces2::Params& p{ SharedParams() };

	// 無彩色・原色・混色・高輝度・微小・色相全周(彩度中)を網羅する格子。
	std::vector<Vector3f> samples;
	for (float v : { 0.0f, 0.01f, 0.18f, 1.0f, 16.0f, 512.0f }) { samples.push_back(Vector3f{ v, v, v }); }
	for (float s : { 0.05f, 0.5f, 2.0f, 30.0f })
	{
		for (int h = 0; h < 360; h += 15)
		{
			// HSV 風の色相回し(彩度 0.9)。
			const float hh{ static_cast<float>(h) / 60.0f };
			const float c{ s * 0.9f };
			const float x{ c * (1.0f - std::abs(std::fmod(hh, 2.0f) - 1.0f)) };
			float r{ 0 }, g{ 0 }, b{ 0 };
			if (hh < 1) { r = c; g = x; } else if (hh < 2) { r = x; g = c; } else if (hh < 3) { g = c; b = x; }
			else if (hh < 4) { g = x; b = c; } else if (hh < 5) { r = x; b = c; } else { r = c; b = x; }
			const float m{ s - c };
			samples.push_back(Vector3f{ r + m, g + m, b + m });
		}
	}
	samples.push_back(Vector3f{ 1.0f, 0.0f, 0.0f });
	samples.push_back(Vector3f{ 0.0f, 1.0f, 0.0f });
	samples.push_back(Vector3f{ 0.0f, 0.0f, 1.0f });
	samples.push_back(Vector3f{ 0.4f, 0.02f, 0.9f });

	float worst{ 0.0f };
	for (const Vector3f& in : samples)
	{
		const Vector3f cpu{ aces2::Apply(p, in) };
		const Vector3f gpu{ slang.Run(p, in) };
		const float d{ MaxAbsDiff(cpu, gpu) };
		worst = (std::max)(worst, d);
		EXPECT_LT(d, 2e-3f) << "in=(" << in.GetX() << "," << in.GetY() << "," << in.GetZ() << ") cpu=(" << cpu.GetX() << "," << cpu.GetY() << "," << cpu.GetZ()
			<< ") slang=(" << gpu.GetX() << "," << gpu.GetY() << "," << gpu.GetZ() << ")";
	}
	std::printf("[Aces2] shader vs cpu: %zu samples, worst |diff| = %g\n", samples.size(), worst);
}
