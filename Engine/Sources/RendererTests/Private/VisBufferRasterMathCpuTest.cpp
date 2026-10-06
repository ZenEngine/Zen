// VisBuffer SW ラスタの **純粋幾何関数を CPU で単体テスト**する(A-2: Slang CPU ターゲット)。
//
// 狙い: near クリップ・固定小数点スナップ・top-left 規則・エッジ符号は、これまで GPU readback ログでしか
// 詰められなかった(near またぎ穴・行列/符号バグに半日溶かした)。同じ .slang ソースを **Slang の
// host-callable(CPU JIT・slang-llvm)ターゲット**でそのままコンパイルして CPU 実行すれば、GPU を起こさず
// gtest で確定検出できる。テスト対象と出荷コードが同一ソース = 乖離ゼロ(手書き hlsl→cpp 変換より堅牢)。
//
// 仕組み: 純関数モジュール(ZnShaders.Raster.VisBufferRasterMath)を import した薄い compute ラッパを
// ソース文字列からロードし、**フラット uint IO バッファ**(struct アラインの曖昧さを排除)経由で入出力を
// やり取りしつつ 1x1x1 dispatch する。ABI は slang-cpp-types.h の ComputeFunc/RWStructuredBuffer に一致。

#include <cstddef>
#include <slang.h>
#include <slang-com-ptr.h>

#include <ZnCore/Math/Matrix44.h>

#include <ZnMeshCook/MeshVertexPack.h> // C++ 側の頂点パック(PackMeshVertex/EncodeOctNormalSnorm16/FloatToHalf)
#include <ZnCore/Math/Vector4.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/MeshStreamingLayout.h> // ページ化メッシュの切り口の検査(MeshStreaming.md §5.4)

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace
{
	using namespace zen;

	// ---- CPU dispatch ABI(slang-cpp-types.h と一致させる)。 ----
	struct CpuUint3 { uint32_t x, y, z; };
	struct CpuComputeVaryingInput { CpuUint3 startGroupID; CpuUint3 endGroupID; };
	// 単一グローバル `RWStructuredBuffer<uint> gIo` の CPU 表現 = { uint* data; size_t count; }。
	struct CpuRwUintBuffer { uint32_t* data; size_t count; };
	using CpuComputeFunc = void (*)(CpuComputeVaryingInput*, void* entryPointParams, void* globalParams);

	// ---- ビットキャストヘルパ(shader の asfloat/asuint/asint と対称)。 ----
	uint32_t F2U(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }
	float U2F(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }
	uint32_t I2U(int32_t i) { uint32_t u; std::memcpy(&u, &i, 4); return u; }
	int32_t U2I(uint32_t u) { int32_t i; std::memcpy(&i, &u, 4); return i; }

	// 純関数モジュールを CPU host-callable でコンパイルし、compute ラッパ経由で実行するシングルトン。
	// Slang セッションと JIT は 1 度だけ構築してエントリごとに関数ポインタをキャッシュする。
	class SlangCpuKernels
	{
	public:
		static SlangCpuKernels& Get() { static SlangCpuKernels s; return s; }

		bool Ok() const { return _ok; }
		const std::string& Error() const { return _error; }

		// entry を 1x1x1 dispatch。io に入力を詰めて渡すと出力が書き戻る。
		bool Run(const char* entryName, std::vector<uint32_t>& io)
		{
			CpuComputeFunc func{ FindFunc(entryName) };
			if (func == nullptr) { return false; }
			CpuComputeVaryingInput varying{ { 0, 0, 0 }, { 1, 1, 1 } };
			CpuRwUintBuffer gIo{ io.data(), io.size() };
			func(&varying, nullptr, &gIo); // globalParams = &gIo(唯一のグローバル RWStructuredBuffer<uint>)
			return true;
		}

	private:
		SlangCpuKernels() { Init(); }

		void Init()
		{
			if (SLANG_FAILED(slang::createGlobalSession(_global.writeRef())) || _global == nullptr)
			{
				_error = "slang::createGlobalSession に失敗";
				return;
			}

			// 純関数モジュールのソースルート(= Engine/Shaders/Private)を __FILE__ から解決する
			// (CWD/exe 位置に依存しない)。this = Engine/Sources/RendererTests/Private/<file>.cpp。
			std::filesystem::path shaderRoot{ std::filesystem::path{ __FILE__ }
				.parent_path().parent_path().parent_path().parent_path() / "Shaders" / "Private" };
			_searchPath = shaderRoot.string();
			const char* searchPaths[]{ _searchPath.c_str() };

			slang::TargetDesc targetDesc{};
			targetDesc.format = SLANG_SHADER_HOST_CALLABLE; // CPU JIT(slang-llvm)

			slang::SessionDesc sessionDesc{};
			sessionDesc.targets = &targetDesc;
			sessionDesc.targetCount = 1;
			sessionDesc.searchPaths = searchPaths;
			sessionDesc.searchPathCount = 1;
			sessionDesc.defaultMatrixLayoutMode = SLANG_MATRIX_LAYOUT_COLUMN_MAJOR; // エンジン規約(純関数は無関係だが一貫)

			if (SLANG_FAILED(_global->createSession(sessionDesc, _session.writeRef())) || _session == nullptr)
			{
				_error = "createSession に失敗(host-callable ターゲット)";
				return;
			}

			Slang::ComPtr<slang::IBlob> diagnostics;
			_module = _session->loadModuleFromSourceString(
				"VbRasterMathTest", "VbRasterMathTest.slang", kWrapperSource, diagnostics.writeRef());
			if (_module == nullptr)
			{
				_error = diagnostics != nullptr
					? static_cast<const char*>(diagnostics->getBufferPointer())
					: "ラッパモジュールのロードに失敗";
				return;
			}
			_ok = true;
		}

		CpuComputeFunc FindFunc(const char* entryName)
		{
			if (!_ok) { return nullptr; }
			const auto cached{ _funcs.find(entryName) };
			if (cached != _funcs.end()) { return cached->second; }

			Slang::ComPtr<slang::IEntryPoint> entry;
			if (SLANG_FAILED(_module->findEntryPointByName(entryName, entry.writeRef())) || entry == nullptr)
			{
				_error = std::string{ "findEntryPointByName 失敗: " } + entryName;
				return nullptr;
			}
			slang::IComponentType* components[]{ _module, entry };
			Slang::ComPtr<slang::IComponentType> composed;
			Slang::ComPtr<slang::IBlob> diagnostics;
			if (SLANG_FAILED(_session->createCompositeComponentType(
					components, 2, composed.writeRef(), diagnostics.writeRef())))
			{
				_error = "createCompositeComponentType 失敗";
				return nullptr;
			}
			Slang::ComPtr<slang::IComponentType> linked;
			if (SLANG_FAILED(composed->link(linked.writeRef(), diagnostics.writeRef())))
			{
				_error = "link 失敗";
				return nullptr;
			}
			Slang::ComPtr<ISlangSharedLibrary> library;
			if (SLANG_FAILED(linked->getEntryPointHostCallable(0, 0, library.writeRef(), diagnostics.writeRef()))
				|| library == nullptr)
			{
				_error = diagnostics != nullptr
					? static_cast<const char*>(diagnostics->getBufferPointer())
					: "getEntryPointHostCallable 失敗";
				return nullptr;
			}
			_libraries.push_back(library); // 関数ポインタはライブラリ生存中のみ有効 → 保持
			CpuComputeFunc func{ reinterpret_cast<CpuComputeFunc>(library->findFuncByName(entryName)) };
			if (func == nullptr) { _error = std::string{ "findFuncByName 失敗: " } + entryName; return nullptr; }
			_funcs[entryName] = func;
			return func;
		}

		static const char* const kWrapperSource;

		bool _ok{ false };
		std::string _error;
		std::string _searchPath;
		Slang::ComPtr<slang::IGlobalSession> _global;
		Slang::ComPtr<slang::ISession> _session;
		Slang::ComPtr<slang::IModule> _module;
		std::vector<Slang::ComPtr<ISlangSharedLibrary>> _libraries;
		std::map<std::string, CpuComputeFunc> _funcs;
	};

	// 純関数を import し、フラット uint IO バッファ経由で入出力する compute ラッパ群。
	// 実ソース(VisBufferRasterMath.slang)を import しているので、テストしているのは出荷コードそのもの。
	const char* const SlangCpuKernels::kWrapperSource = R"SLANG(
import ZnShaders.Raster.VisBufferRasterMath;
import ZnShaders.Cull.MeshletCullMath;
import ZnShaders.Shading.VisBufferBarycentric;
import ZnShaders.Scene.MeshVertex;
import ZnShaders.Scene.FoliageWindMath;

RWStructuredBuffer<uint> gIo;

// ClipTriangleNear: in [0..11]=v0,v1,v2(float4×3)。out [12]=nv, [13..28]=poly[0..3](float4×4)。
[shader("compute")] [numthreads(1,1,1)]
void TestClipTriangleNear(uint3 tid : SV_DispatchThreadID)
{
    float4 v0 = float4(asfloat(gIo[0]), asfloat(gIo[1]), asfloat(gIo[2]), asfloat(gIo[3]));
    float4 v1 = float4(asfloat(gIo[4]), asfloat(gIo[5]), asfloat(gIo[6]), asfloat(gIo[7]));
    float4 v2 = float4(asfloat(gIo[8]), asfloat(gIo[9]), asfloat(gIo[10]), asfloat(gIo[11]));
    float4 poly[4];
    int nv = ClipTriangleNear(v0, v1, v2, poly);
    gIo[12] = asuint(nv);
    [unroll] for (uint i = 0; i < 4; ++i)
    {
        gIo[13 + i * 4 + 0] = asuint(poly[i].x);
        gIo[13 + i * 4 + 1] = asuint(poly[i].y);
        gIo[13 + i * 4 + 2] = asuint(poly[i].z);
        gIo[13 + i * 4 + 3] = asuint(poly[i].w);
    }
}

// ProjectClip: in [0..3]=clip(float4), [4..5]=screenSize(float2)。out [6]=fp.x, [7]=fp.y(int), [8]=z(float)。
[shader("compute")] [numthreads(1,1,1)]
void TestProjectClip(uint3 tid : SV_DispatchThreadID)
{
    float4 clip = float4(asfloat(gIo[0]), asfloat(gIo[1]), asfloat(gIo[2]), asfloat(gIo[3]));
    float2 screenSize = float2(asfloat(gIo[4]), asfloat(gIo[5]));
    ProjectedVertex pv = ProjectClip(clip, screenSize);
    gIo[6] = asuint(pv.fp.x);
    gIo[7] = asuint(pv.fp.y);
    gIo[8] = asuint(pv.z);
}

// EdgeFixed: in [0..5]=a,b,p(int2×3)。out [6]=low32, [7]=high32(int64)。
[shader("compute")] [numthreads(1,1,1)]
void TestEdgeFixed(uint3 tid : SV_DispatchThreadID)
{
    int2 a = int2(asint(gIo[0]), asint(gIo[1]));
    int2 b = int2(asint(gIo[2]), asint(gIo[3]));
    int2 p = int2(asint(gIo[4]), asint(gIo[5]));
    int64_t e = EdgeFixed(a, b, p);
    uint64_t u = (uint64_t)e;
    gIo[6] = (uint)(u & 0xFFFFFFFFull);
    gIo[7] = (uint)(u >> 32);
}

// IsTopLeftEdge: in [0..3]=a,b(int2×2)。out [4]=0/1。
[shader("compute")] [numthreads(1,1,1)]
void TestIsTopLeftEdge(uint3 tid : SV_DispatchThreadID)
{
    int2 a = int2(asint(gIo[0]), asint(gIo[1]));
    int2 b = int2(asint(gIo[2]), asint(gIo[3]));
    gIo[4] = IsTopLeftEdge(a, b) ? 1u : 0u;
}

// ProjectClusterErrorPx: in [0..2]=cameraPos, [3]=lodScale, [4..6]=centerWorld, [7]=radiusWorld, [8]=errorWorld。out [9]=px。
[shader("compute")] [numthreads(1,1,1)]
void TestProjectClusterErrorPx(uint3 tid : SV_DispatchThreadID)
{
    float3 cameraPos = float3(asfloat(gIo[0]), asfloat(gIo[1]), asfloat(gIo[2]));
    float lodScale = asfloat(gIo[3]);
    float3 centerWorld = float3(asfloat(gIo[4]), asfloat(gIo[5]), asfloat(gIo[6]));
    float radiusWorld = asfloat(gIo[7]);
    float errorWorld = asfloat(gIo[8]);
    gIo[9] = asuint(ProjectClusterErrorPx(cameraPos, lodScale, centerWorld, radiusWorld, errorWorld));
}

// SphereInFrustumPlanes: in [0..23]=planes[6](float4×6), [24..26]=center, [27]=radius。out [28]=0/1。
[shader("compute")] [numthreads(1,1,1)]
void TestSphereInFrustumPlanes(uint3 tid : SV_DispatchThreadID)
{
    float4 planes[6];
    [unroll] for (uint i = 0; i < 6; ++i)
    {
        planes[i] = float4(asfloat(gIo[i*4+0]), asfloat(gIo[i*4+1]), asfloat(gIo[i*4+2]), asfloat(gIo[i*4+3]));
    }
    float3 center = float3(asfloat(gIo[24]), asfloat(gIo[25]), asfloat(gIo[26]));
    float radius = asfloat(gIo[27]);
    gIo[28] = SphereInFrustumPlanes(planes, center, radius) ? 1u : 0u;
}

// ComputeHzbProbe: in [0..15]=prevViewProj(**行優先の論理成分** = mul(M,v) が M·v),[16..18]=center,[19]=radius,
// [20]=occlusionEnabled,[21]=hzbWidth,[22]=hzbHeight,[23]=hzbMipCount,[24]=occlusionMinHzbTexels(uint)。
// out [25]=proceed,[26]=reason,[27]=nearestDepth,[28]=mip,[29..32]=uvMin/uvMax,[33..36]=texelMin/Max,[37..38]=mipSize。
[shader("compute")] [numthreads(1,1,1)]
void TestComputeHzbProbe(uint3 tid : SV_DispatchThreadID)
{
    float4x4 m = float4x4(
        asfloat(gIo[0]),  asfloat(gIo[1]),  asfloat(gIo[2]),  asfloat(gIo[3]),
        asfloat(gIo[4]),  asfloat(gIo[5]),  asfloat(gIo[6]),  asfloat(gIo[7]),
        asfloat(gIo[8]),  asfloat(gIo[9]),  asfloat(gIo[10]), asfloat(gIo[11]),
        asfloat(gIo[12]), asfloat(gIo[13]), asfloat(gIo[14]), asfloat(gIo[15]));
    float3 center = float3(asfloat(gIo[16]), asfloat(gIo[17]), asfloat(gIo[18]));
    float radius = asfloat(gIo[19]);
    HzbProbeSetup s = ComputeHzbProbe(m, center, radius, gIo[20], gIo[21], gIo[22], gIo[23], gIo[24]);
    gIo[25] = s.proceed ? 1u : 0u;
    gIo[26] = s.reason;
    gIo[27] = asuint(s.nearestDepth);
    gIo[28] = s.mip;
    gIo[29] = asuint(s.uvMin.x); gIo[30] = asuint(s.uvMin.y);
    gIo[31] = asuint(s.uvMax.x); gIo[32] = asuint(s.uvMax.y);
    gIo[33] = asuint(s.texelMin.x); gIo[34] = asuint(s.texelMin.y);
    gIo[35] = asuint(s.texelMax.x); gIo[36] = asuint(s.texelMax.y);
    gIo[37] = s.mipSize.x; gIo[38] = s.mipSize.y;
}

// ComputeHzbProbeOrtho: 入出力レイアウトは TestComputeHzbProbe と同一(行列だけ ortho 標準 Z)。
[shader("compute")] [numthreads(1,1,1)]
void TestComputeHzbProbeOrtho(uint3 tid : SV_DispatchThreadID)
{
    float4x4 m = float4x4(
        asfloat(gIo[0]),  asfloat(gIo[1]),  asfloat(gIo[2]),  asfloat(gIo[3]),
        asfloat(gIo[4]),  asfloat(gIo[5]),  asfloat(gIo[6]),  asfloat(gIo[7]),
        asfloat(gIo[8]),  asfloat(gIo[9]),  asfloat(gIo[10]), asfloat(gIo[11]),
        asfloat(gIo[12]), asfloat(gIo[13]), asfloat(gIo[14]), asfloat(gIo[15]));
    float3 center = float3(asfloat(gIo[16]), asfloat(gIo[17]), asfloat(gIo[18]));
    float radius = asfloat(gIo[19]);
    HzbProbeSetup s = ComputeHzbProbeOrtho(m, center, radius, gIo[20], gIo[21], gIo[22], gIo[23], gIo[24]);
    gIo[25] = s.proceed ? 1u : 0u;
    gIo[26] = s.reason;
    gIo[27] = asuint(s.nearestDepth);
    gIo[28] = s.mip;
    gIo[29] = asuint(s.uvMin.x); gIo[30] = asuint(s.uvMin.y);
    gIo[31] = asuint(s.uvMax.x); gIo[32] = asuint(s.uvMax.y);
    gIo[33] = asuint(s.texelMin.x); gIo[34] = asuint(s.texelMin.y);
    gIo[35] = asuint(s.texelMax.x); gIo[36] = asuint(s.texelMax.y);
    gIo[37] = s.mipSize.x; gIo[38] = s.mipSize.y;
}

// ComputeHzbProbeOrthoReverseZ(正射影メインビュー): 入出力レイアウトは上 2 つと同一。
[shader("compute")] [numthreads(1,1,1)]
void TestComputeHzbProbeOrthoReverseZ(uint3 tid : SV_DispatchThreadID)
{
    float4x4 m = float4x4(
        asfloat(gIo[0]),  asfloat(gIo[1]),  asfloat(gIo[2]),  asfloat(gIo[3]),
        asfloat(gIo[4]),  asfloat(gIo[5]),  asfloat(gIo[6]),  asfloat(gIo[7]),
        asfloat(gIo[8]),  asfloat(gIo[9]),  asfloat(gIo[10]), asfloat(gIo[11]),
        asfloat(gIo[12]), asfloat(gIo[13]), asfloat(gIo[14]), asfloat(gIo[15]));
    float3 center = float3(asfloat(gIo[16]), asfloat(gIo[17]), asfloat(gIo[18]));
    float radius = asfloat(gIo[19]);
    HzbProbeSetup s = ComputeHzbProbeOrthoReverseZ(m, center, radius, gIo[20], gIo[21], gIo[22], gIo[23], gIo[24]);
    gIo[25] = s.proceed ? 1u : 0u;
    gIo[26] = s.reason;
    gIo[27] = asuint(s.nearestDepth);
    gIo[28] = s.mip;
    gIo[29] = asuint(s.uvMin.x); gIo[30] = asuint(s.uvMin.y);
    gIo[31] = asuint(s.uvMax.x); gIo[32] = asuint(s.uvMax.y);
    gIo[33] = asuint(s.texelMin.x); gIo[34] = asuint(s.texelMin.y);
    gIo[35] = asuint(s.texelMax.x); gIo[36] = asuint(s.texelMax.y);
    gIo[37] = s.mipSize.x; gIo[38] = s.mipSize.y;
}

// PerspectiveBarycentrics: in [0..11]=clip0,clip1,clip2(float4×3),[12..13]=ndc。out [14..16]=bary。
[shader("compute")] [numthreads(1,1,1)]
void TestPerspectiveBarycentrics(uint3 tid : SV_DispatchThreadID)
{
    float4 c0 = float4(asfloat(gIo[0]), asfloat(gIo[1]), asfloat(gIo[2]), asfloat(gIo[3]));
    float4 c1 = float4(asfloat(gIo[4]), asfloat(gIo[5]), asfloat(gIo[6]), asfloat(gIo[7]));
    float4 c2 = float4(asfloat(gIo[8]), asfloat(gIo[9]), asfloat(gIo[10]), asfloat(gIo[11]));
    float2 ndc = float2(asfloat(gIo[12]), asfloat(gIo[13]));
    float3 b = PerspectiveBarycentrics(c0, c1, c2, ndc);
    gIo[14] = asuint(b.x); gIo[15] = asuint(b.y); gIo[16] = asuint(b.z);
}

// DecodeOctNormalSnorm16: in [0]=packed(2×snorm16)。out [1..3]=法線。
[shader("compute")] [numthreads(1,1,1)]
void TestDecodeOctNormal(uint3 tid : SV_DispatchThreadID)
{
    float3 n = DecodeOctNormalSnorm16(gIo[0]);
    gIo[1] = asuint(n.x); gIo[2] = asuint(n.y); gIo[3] = asuint(n.z);
}

// 植生の風: in [0..2]=position [3..5]=pivotOffset [6]=phase [7]=kind [8..10]=windLocal [11..14]=boundsCenterRadius
// [15]=instancePhase [16]=time [17]=speed [18]=gust [19]=strength(倍率込み)[20]=leafReach。
// out [21..23]=動いた後の位置 [24]=FoliageWindMaxDisplacement(変位の上界)。
[shader("compute")] [numthreads(1,1,1)]
void TestFoliageWindDisplace(uint3 tid : SV_DispatchThreadID)
{
    const float3 position = float3(asfloat(gIo[0]), asfloat(gIo[1]), asfloat(gIo[2]));
    const float3 pivotOffset = float3(asfloat(gIo[3]), asfloat(gIo[4]), asfloat(gIo[5]));
    const float3 windLocal = float3(asfloat(gIo[8]), asfloat(gIo[9]), asfloat(gIo[10]));
    const float4 bounds = float4(asfloat(gIo[11]), asfloat(gIo[12]), asfloat(gIo[13]), asfloat(gIo[14]));
    const float gust = asfloat(gIo[18]);
    const float strength = asfloat(gIo[19]);
    const float3 moved = FoliageWindDisplace(position, pivotOffset, asfloat(gIo[6]), gIo[7], windLocal, bounds,
        asfloat(gIo[15]), asfloat(gIo[16]), asfloat(gIo[17]), gust, strength);
    gIo[21] = asuint(moved.x); gIo[22] = asuint(moved.y); gIo[23] = asuint(moved.z);
    gIo[24] = asuint(FoliageWindMaxDisplacement(bounds.w, FoliageWindAmplitudeBound(strength, gust), asfloat(gIo[20])));
}

// DequantizeMeshVertexPosition: in [0..2]=s(int3), [3..5]=bias, [6]=step。out [7..9]=position。
[shader("compute")] [numthreads(1,1,1)]
void TestDequantizePosition(uint3 tid : SV_DispatchThreadID)
{
    int3 s = int3(asint(gIo[0]), asint(gIo[1]), asint(gIo[2]));
    float3 bias = float3(asfloat(gIo[3]), asfloat(gIo[4]), asfloat(gIo[5]));
    float step = asfloat(gIo[6]);
    float3 p = DequantizeMeshVertexPosition(s, bias, step);
    gIo[7] = asuint(p.x); gIo[8] = asuint(p.y); gIo[9] = asuint(p.z);
}

// round() / floor(x+0.5) の丸め挙動プローブ: in [0]=v(float)。out [1]=round(v), [2]=floor(v+0.5)。
// Slang CPU JIT(slang-llvm)の round が GPU DXIL(nearest-even)と同一かを測る。入力はバッファ経由
// (即値だと定数畳み込みでホスト側の丸めを測ってしまう)。
[shader("compute")] [numthreads(1,1,1)]
void TestRoundModes(uint3 tid : SV_DispatchThreadID)
{
    float v = asfloat(gIo[0]);
    gIo[1] = asuint(round(v));
    gIo[2] = asuint(floor(v + 0.5));
}

// half2 デコード(頂点 UV と同じ f16tof32): in [0]=packed(2×half)。out [1..2]=uv。
[shader("compute")] [numthreads(1,1,1)]
void TestDecodeHalf2(uint3 tid : SV_DispatchThreadID)
{
    float2 uv = float2(f16tof32(gIo[0] & 0xFFFF), f16tof32(gIo[0] >> 16));
    gIo[1] = asuint(uv.x); gIo[2] = asuint(uv.y);
}

// EvaluateClusterCut: in [0]=selfErrorPx [1]=parentErrorPx [2]=isRoot [3]=threshold [4]=selfResident [5]=childResident。out [6]=結果ビット。
[shader("compute")] [numthreads(1,1,1)]
void TestEvaluateClusterCut(uint3 tid : SV_DispatchThreadID)
{
    gIo[6] = EvaluateClusterCut(asfloat(gIo[0]), asfloat(gIo[1]), gIo[2] != 0u, asfloat(gIo[3]), gIo[4] != 0u, gIo[5] != 0u);
}

// DecodeTangentFrame: in [0]=packed(16bit 接線フレーム), [1..3]=デコード済み法線。out [4..7]=tangent xyzw。
[shader("compute")] [numthreads(1,1,1)]
void TestDecodeTangentFrame(uint3 tid : SV_DispatchThreadID)
{
    float3 n = float3(asfloat(gIo[1]), asfloat(gIo[2]), asfloat(gIo[3]));
    float4 t = DecodeTangentFrame(gIo[0], n);
    gIo[4] = asuint(t.x); gIo[5] = asuint(t.y); gIo[6] = asuint(t.z); gIo[7] = asuint(t.w);
}
)SLANG";

	// テスト基底: Slang CPU が使えない環境(slang-llvm.dll 欠落等)は SKIP して可視化する。
	class SlangCpuTest : public ::testing::Test
	{
	protected:
		void SetUp() override
		{
			if (!SlangCpuKernels::Get().Ok())
			{
				GTEST_SKIP() << "Slang CPU(host-callable)を初期化できません: " << SlangCpuKernels::Get().Error();
			}
		}
	};

	class VisBufferRasterMathCpuTest : public SlangCpuTest {};
	class MeshletCullMathCpuTest : public SlangCpuTest {};
	class VisBufferResolveMathCpuTest : public SlangCpuTest {};
	class MeshVertexPackCpuTest : public SlangCpuTest {};

	// near 平面をまたぐ三角形を **切って残す**(丸ごと落とさない)= 「近い面が穴になる」バグの回帰網。
	// 可視側 d = w - z >= 0(reverse-Z の near)。
	TEST_F(VisBufferRasterMathCpuTest, ClipTriangleNearKeepsCrossingTriangles)
	{
		const auto pack3{ [](float v0[4], float v1[4], float v2[4])
		{
			std::vector<uint32_t> io(29, 0);
			for (int i = 0; i < 4; ++i) { io[i] = F2U(v0[i]); io[4 + i] = F2U(v1[i]); io[8 + i] = F2U(v2[i]); }
			return io;
		} };

		// (1) 全頂点が可視(d>0)→ 切れずに 3 頂点、poly は入力そのまま。
		{
			float v0[4]{ 0.0f, 0.0f, 0.5f, 1.0f }; // d = 1-0.5 = 0.5
			float v1[4]{ 1.0f, 0.0f, 0.5f, 1.0f };
			float v2[4]{ 0.0f, 1.0f, 0.5f, 1.0f };
			std::vector<uint32_t> io{ pack3(v0, v1, v2) };
			ASSERT_TRUE(SlangCpuKernels::Get().Run("TestClipTriangleNear", io)) << SlangCpuKernels::Get().Error();
			EXPECT_EQ(U2I(io[12]), 3) << "全可視なのに頂点数が 3 でない";
			EXPECT_FLOAT_EQ(U2F(io[13]), 0.0f); // poly[0] == v0
			EXPECT_FLOAT_EQ(U2F(io[14]), 0.0f);
			EXPECT_FLOAT_EQ(U2F(io[15]), 0.5f);
		}

		// (2) 1 頂点が near 手前(d<0)→ 四角形(2三角形)= 4 頂点。またぎ三角形を落とさない証拠。
		{
			float v0[4]{ 0.0f, 0.0f, 2.0f, 1.0f }; // d = 1-2 = -1 < 0(near より手前 = クリップ対象)
			float v1[4]{ 1.0f, 0.0f, 0.5f, 1.0f }; // d = 0.5 > 0
			float v2[4]{ 0.0f, 1.0f, 0.5f, 1.0f }; // d = 0.5 > 0
			std::vector<uint32_t> io{ pack3(v0, v1, v2) };
			ASSERT_TRUE(SlangCpuKernels::Get().Run("TestClipTriangleNear", io)) << SlangCpuKernels::Get().Error();
			EXPECT_EQ(U2I(io[12]), 4) << "near またぎが四角形(4頂点)にクリップされていない = 穴になる";
			// 新規頂点は near 平面上(d = w - z ≈ 0)にあること。全 4 頂点で d>=0 を満たす。
			for (int k = 0; k < 4; ++k)
			{
				const float z{ U2F(io[13 + k * 4 + 2]) };
				const float w{ U2F(io[13 + k * 4 + 3]) };
				EXPECT_GE(w - z, -1e-4f) << "クリップ後の頂点 " << k << " が可視側(d>=0)にない";
			}
		}

		// (3) 全頂点が near 手前(d<0)→ 完全に落ちる(0 頂点)。
		{
			float v0[4]{ 0.0f, 0.0f, 2.0f, 1.0f };
			float v1[4]{ 1.0f, 0.0f, 3.0f, 1.0f };
			float v2[4]{ 0.0f, 1.0f, 2.5f, 1.0f };
			std::vector<uint32_t> io{ pack3(v0, v1, v2) };
			ASSERT_TRUE(SlangCpuKernels::Get().Run("TestClipTriangleNear", io)) << SlangCpuKernels::Get().Error();
			EXPECT_EQ(U2I(io[12]), 0) << "全手前なのに落ちていない";
		}
	}

	// 透視除算 → 24.8 固定小数点スナップ。中心・既知オフセットでビット厳密一致。
	TEST_F(VisBufferRasterMathCpuTest, ProjectClipSnapsToFixedPoint)
	{
		const auto project{ [](float clip[4], float w, float h, int32_t& fpx, int32_t& fpy, float& z)
		{
			std::vector<uint32_t> io(9, 0);
			for (int i = 0; i < 4; ++i) { io[i] = F2U(clip[i]); }
			io[4] = F2U(w); io[5] = F2U(h);
			if (!SlangCpuKernels::Get().Run("TestProjectClip", io)) { return false; }
			fpx = U2I(io[6]); fpy = U2I(io[7]); z = U2F(io[8]);
			return true;
		} };

		// 画面中心: ndc=(0,0) → screen=(32,32) → fp = snap(32*256) = 8192(整数ちょうど=丸め非依存)。
		{
			float clip[4]{ 0.0f, 0.0f, 0.5f, 1.0f };
			int32_t fpx{ 0 }, fpy{ 0 }; float z{ 0.0f };
			ASSERT_TRUE(project(clip, 64.0f, 64.0f, fpx, fpy, z)) << SlangCpuKernels::Get().Error();
			EXPECT_EQ(fpx, 8192);
			EXPECT_EQ(fpy, 8192);
			EXPECT_FLOAT_EQ(z, 0.5f); // z_ndc は透視除算後そのまま
		}
		// 右下寄り: ndc.x=+0.5 → screen.x=(0.75)*64=48 → fp.x=snap(48*256)=12288。
		//           ndc.y=+0.5 → screen.y=(-0.5*0.5+0.5)*64=(0.25)*64=16 → fp.y=4096(Y 反転)。
		{
			float clip[4]{ 0.5f, 0.5f, 0.25f, 1.0f };
			int32_t fpx{ 0 }, fpy{ 0 }; float z{ 0.0f };
			ASSERT_TRUE(project(clip, 64.0f, 64.0f, fpx, fpy, z)) << SlangCpuKernels::Get().Error();
			EXPECT_EQ(fpx, 12288);
			EXPECT_EQ(fpy, 4096);
		}
	}

	// 固定小数点エッジ関数(int64)。決定的な値と符号規約(前面 = 負)を厳密検証。
	TEST_F(VisBufferRasterMathCpuTest, EdgeFixedIsExactAndSigned)
	{
		const auto edge{ [](int ax, int ay, int bx, int by, int px, int py) -> int64_t
		{
			std::vector<uint32_t> io(8, 0);
			io[0] = I2U(ax); io[1] = I2U(ay); io[2] = I2U(bx); io[3] = I2U(by); io[4] = I2U(px); io[5] = I2U(py);
			EXPECT_TRUE(SlangCpuKernels::Get().Run("TestEdgeFixed", io)) << SlangCpuKernels::Get().Error();
			return static_cast<int64_t>((static_cast<uint64_t>(io[7]) << 32) | io[6]);
		} };

		// EdgeFixed(a,b,p) = (b.x-a.x)(p.y-a.y) - (b.y-a.y)(p.x-a.x)。
		// a=(0,0) b=(256,0) p=(0,256): 256*256 - 0 = 65536(反時計 = 正 = 背面側)。
		EXPECT_EQ(edge(0, 0, 256, 0, 0, 256), 65536);
		// 巻きを逆にすると符号反転(前面 = 負の規約)。
		EXPECT_EQ(edge(0, 0, 0, 256, 256, 0), -65536);
		// 共線(退化)= 0。
		EXPECT_EQ(edge(0, 0, 256, 0, 512, 0), 0);
	}

	// top-left 規則(D3D)。top/left エッジ = true、right/bottom = false。
	TEST_F(VisBufferRasterMathCpuTest, IsTopLeftEdgeMatchesD3dRule)
	{
		const auto topLeft{ [](int ax, int ay, int bx, int by) -> bool
		{
			std::vector<uint32_t> io(5, 0);
			io[0] = I2U(ax); io[1] = I2U(ay); io[2] = I2U(bx); io[3] = I2U(by);
			EXPECT_TRUE(SlangCpuKernels::Get().Run("TestIsTopLeftEdge", io)) << SlangCpuKernels::Get().Error();
			return io[4] != 0;
		} };

		EXPECT_TRUE(topLeft(256, 0, 0, 0)) << "上辺(水平・左向き)は top";
		EXPECT_TRUE(topLeft(0, 0, 0, 256)) << "左辺(下向き)は left";
		EXPECT_FALSE(topLeft(0, 0, 256, 0)) << "下辺(水平・右向き)は bottom = 除外";
		EXPECT_FALSE(topLeft(0, 256, 0, 0)) << "右辺(上向き)は right = 除外";
	}

	// **既知の乖離の文書化(カナリア)**: Slang CPU JIT(slang-llvm)の round() は half-away-from-zero
	// (llvm.round 系)であり、GPU DXIL の round-to-nearest-even(D3D 仕様・RhiTests の
	// ComputeRoundIsNearestEven で実測確定)と **.5 ちょうどのケースで食い違う**(例: round(32.5) =
	// CPU 33 / GPU 32)。ProjectClip は出荷経路が GPU のみなので round() を採用(= HW ラスタと同じ
	// nearest-even)。その代償として **CPU 単体テストは .5 ちょうどのタイ入力をビット厳密で主張できない**
	// (このテストがその境界の文書)。落ちたら slang-llvm の丸めが変わった合図 = 制約を見直せる。
	TEST_F(VisBufferRasterMathCpuTest, RoundIsAwayFromZeroOnCpuJitKnownDivergence)
	{
		const auto probe{ [](float v, float& outRound, float& outFloorHalf)
		{
			std::vector<uint32_t> io(3, 0);
			io[0] = F2U(v);
			if (!SlangCpuKernels::Get().Run("TestRoundModes", io)) { return false; }
			outRound = U2F(io[1]); outFloorHalf = U2F(io[2]);
			return true;
		} };

		constexpr float kInputs[]{ 0.5f, 1.5f, 2.5f, 3.5f, 4.5f, 5.5f, -0.5f, -1.5f, -2.5f, 32.5f, 43.5f, 232.5f, 1299.5f, 1300.0f, 0.49999997f, 2.5000005f };
		// CPU JIT の実測 = half-away-from-zero(GPU の nearest-even なら 0.5→0, 2.5→2, 32.5→32, 232.5→232)。
		constexpr float kRoundAway[]{ 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, -1.0f, -2.0f, -3.0f, 33.0f, 44.0f, 233.0f, 1300.0f, 1300.0f, 0.0f, 3.0f };
		// 注: 0.49999997f(=0.5 の 1ulp 下)は v+0.5 の float 加算自体が 1.0 へ丸まるため floor 結果は 1
		// = 0.5 未満の値まで切り上がる(floor+0.5 の不公平さの実測例。round() は正しく 0 を返す)。
		constexpr float kFloorHalf[]{ 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 0.0f, -1.0f, -2.0f, 33.0f, 44.0f, 233.0f, 1300.0f, 1300.0f, 1.0f, 3.0f };

		for (size_t i = 0; i < std::size(kInputs); ++i)
		{
			float r{ 0.0f }, fh{ 0.0f };
			ASSERT_TRUE(probe(kInputs[i], r, fh)) << SlangCpuKernels::Get().Error();
			EXPECT_EQ(r, kRoundAway[i]) << "CPU JIT round(" << kInputs[i] << ") の丸めが変化(GPU との乖離状況を再確認せよ)";
			EXPECT_EQ(fh, kFloorHalf[i]) << "CPU JIT floor(" << kInputs[i] << "+0.5) が期待と不一致";
		}
	}

	// LOD/DAG cut の投影誤差(px)。距離は球面まで・下限クランプ・距離に単調(過剰カリングで溶かした式)。
	TEST_F(MeshletCullMathCpuTest, ProjectClusterErrorPxIsExactAndMonotonic)
	{
		const auto project{ [](float camX, float camY, float camZ, float lodScale,
			float cx, float cy, float cz, float radiusWorld, float errorWorld) -> float
		{
			std::vector<uint32_t> io(10, 0);
			io[0] = F2U(camX); io[1] = F2U(camY); io[2] = F2U(camZ); io[3] = F2U(lodScale);
			io[4] = F2U(cx); io[5] = F2U(cy); io[6] = F2U(cz); io[7] = F2U(radiusWorld); io[8] = F2U(errorWorld);
			EXPECT_TRUE(SlangCpuKernels::Get().Run("TestProjectClusterErrorPx", io)) << SlangCpuKernels::Get().Error();
			return U2F(io[9]);
		} };

		// distance = length((0,0,10)) - radius1 = 9。px = errorWorld(2) * lodScale(100) / 9 = 22.222…。
		EXPECT_NEAR(project(0, 0, 0, 100.0f, 0, 0, 10.0f, 1.0f, 2.0f), 2.0f * 100.0f / 9.0f, 1e-2f);
		// 至近(球面距離が負)→ 下限 1e-3 でクランプ。px = 1 * 1 / 1e-3 = 1000。
		EXPECT_NEAR(project(0, 0, 0, 1.0f, 0, 0, 0.5f, 1.0f, 1.0f), 1000.0f, 0.5f);
		// 距離に単調減少(遠いほど誤差が小さい = 粗い LOD が選ばれる)。
		const float near10{ project(0, 0, 0, 1.0f, 0, 0, 10.0f, 0.0f, 1.0f) }; // 1/10
		const float far20{ project(0, 0, 0, 1.0f, 0, 0, 20.0f, 0.0f, 1.0f) };  // 1/20
		EXPECT_NEAR(near10, 0.1f, 1e-4f);
		EXPECT_NEAR(far20, 0.05f, 1e-4f);
		EXPECT_LT(far20, near10) << "遠方の投影誤差が近傍より大きい(単調性が壊れている)";
	}

	// フラスタム球判定(内向き法線 + 半径マージン)。またぎは保守的に可視。
	TEST_F(MeshletCullMathCpuTest, SphereInFrustumPlanesRespectsRadiusMargin)
	{
		// [-10,10]^3 の箱フラスタム(内向き法線)。
		const float planes[6][4]{
			{ -1, 0, 0, 10 }, { 1, 0, 0, 10 },   // ±X
			{ 0, -1, 0, 10 }, { 0, 1, 0, 10 },   // ±Y
			{ 0, 0, -1, 10 }, { 0, 0, 1, 10 } }; // ±Z
		const auto inFrustum{ [&](float cx, float cy, float cz, float radius) -> bool
		{
			std::vector<uint32_t> io(29, 0);
			for (int i = 0; i < 6; ++i)
			{
				for (int c = 0; c < 4; ++c) { io[i * 4 + c] = F2U(planes[i][c]); }
			}
			io[24] = F2U(cx); io[25] = F2U(cy); io[26] = F2U(cz); io[27] = F2U(radius);
			EXPECT_TRUE(SlangCpuKernels::Get().Run("TestSphereInFrustumPlanes", io)) << SlangCpuKernels::Get().Error();
			return io[28] != 0;
		} };

		EXPECT_TRUE(inFrustum(0, 0, 0, 1.0f)) << "原点の球は内側";
		EXPECT_FALSE(inFrustum(100.0f, 0, 0, 1.0f)) << "遥か外側は不可視";
		// 面から 0.5 はみ出し + 半径 1 → またぎ(< -radius にならない)= 保守的に可視。
		EXPECT_TRUE(inFrustum(10.5f, 0, 0, 1.0f)) << "半径マージン内のまたぎは可視でなければならない";
		// 面から 1.5 はみ出し + 半径 1 → 完全外側 = 不可視。
		EXPECT_FALSE(inFrustum(11.5f, 0, 0, 1.0f)) << "半径を超えて外側なら不可視";
	}

	// Hi-Z オクルージョンの純粋部分(射影・reverse-Z near深度・mip選択・画面外/粗mip判定)。
	// **過剰カリングで最も溶かしたロジック**を GPU なしで固定する。テクスチャサンプリング(farthest 取得)は
	// シェーダに残るのでここでは対象外(= proceed までを検証)。GPU 側 occlusion テストが挙動不変を担保。
	TEST_F(MeshletCullMathCpuTest, ComputeHzbProbeProjectsAndSelectsMipCorrectly)
	{
		// カメラ = 原点・-Z を見る(worldToView = 恒等)。reverse-Z 無限遠射影(engine と同じ)。
		const Matrix44f viewProj{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };

		// 中心深度 clip.z/clip.w(新設の Matrix44f * Vector4f = M·v を使う)。
		const auto centerDepthAt{ [&](float x, float y, float z) -> float
		{
			const Vector4f clip{ viewProj * Vector4f{ x, y, z, 1.0f } };
			return clip.GetZ() / clip.GetW();
		} };

		struct Probe { bool proceed; uint32_t reason; float nearestDepth; uint32_t mip; uint32_t mipW, mipH; };
		const auto probe{ [&](float cx, float cy, float cz, float radius,
			uint32_t hzbW, uint32_t hzbH, uint32_t mipCount, uint32_t minTexels) -> Probe
		{
			std::vector<uint32_t> io(39, 0);
			// prevViewProj を **行優先の論理成分**で詰める(Matrix44f はメモリ列優先 → 転置)。
			// これで wrapper の float4x4(行優先) + mul(M,v) が Matrix44f * v(= M·v)と一致する。
			float m[16];
			std::memcpy(m, &viewProj, sizeof(m));
			for (int r = 0; r < 4; ++r)
			{
				for (int c = 0; c < 4; ++c) { io[r * 4 + c] = F2U(m[c * 4 + r]); }
			}
			io[16] = F2U(cx); io[17] = F2U(cy); io[18] = F2U(cz); io[19] = F2U(radius);
			io[20] = 1u; io[21] = hzbW; io[22] = hzbH; io[23] = mipCount; io[24] = minTexels;
			EXPECT_TRUE(SlangCpuKernels::Get().Run("TestComputeHzbProbe", io)) << SlangCpuKernels::Get().Error();
			return Probe{ io[25] != 0, io[26], U2F(io[27]), io[28], io[37], io[38] };
		} };

		// 前方の球(-Z 10)を大きい HZB で: 判定続行・reason 0・near深度は正。
		{
			const Probe p{ probe(0, 0, -10.0f, 1.0f, 512, 512, 10, 1) };
			EXPECT_TRUE(p.proceed);
			EXPECT_EQ(p.reason, 0u);
			EXPECT_GT(p.nearestDepth, 0.0f);
		}
		// **行列パス検証**: radius→0 なら nearestDepth = clip.z/clip.w = 中心深度(独立計算と一致)。
		{
			const float centerDepth{ centerDepthAt(0.0f, 0.0f, -10.0f) };
			const Probe p{ probe(0, 0, -10.0f, 0.0f, 512, 512, 10, 1) };
			ASSERT_TRUE(p.proceed);
			EXPECT_NEAR(p.nearestDepth, centerDepth, 1e-4f) << "行列投影 or reverse-Z 深度式が食い違う";
		}
		// reverse-Z 単調: 半径ぶん近づけた最近点は中心より手前(= 深度値が大きい)。
		{
			const float centerDepth{ centerDepthAt(0.0f, 0.0f, -10.0f) };
			const Probe p{ probe(0, 0, -10.0f, 1.0f, 512, 512, 10, 1) };
			EXPECT_GT(p.nearestDepth, centerDepth) << "最近点が中心より手前(大きい深度値)でない";
		}
		// カメラ背後(+Z)= near またぎ → reason 2・保守的に可視。
		{
			const Probe p{ probe(0, 0, 5.0f, 1.0f, 512, 512, 10, 1) };
			EXPECT_FALSE(p.proceed);
			EXPECT_EQ(p.reason, 2u);
		}
		// 画面外(大きく横)= reason 4・保守的に可視。
		{
			const Probe p{ probe(20.0f, 0, -10.0f, 0.5f, 512, 512, 10, 1) };
			EXPECT_FALSE(p.proceed);
			EXPECT_EQ(p.reason, 4u);
		}
		// 粗すぎ mip(小 HZB + 高 minTexels)= reason 5・保守的に可視。
		{
			const Probe p{ probe(0, 0, -10.0f, 1.0f, 8, 8, 4, 32) };
			EXPECT_FALSE(p.proceed);
			EXPECT_EQ(p.reason, 5u);
		}
	}

	// シャドウ(ortho 標準 Z)版 HZB プローブ。透視 reverse-Z 版との差分 = 深度式(隅の最小 z・負は 0 へ
	// クランプ=パンケーキング整合)と near またぎクラスの不在。uv/mip/refinement/粗mip の尾部は共通関数。
	TEST_F(MeshletCullMathCpuTest, ComputeHzbProbeOrthoUsesMinCornerDepthStandardZ)
	{
		// ortho 標準 Z(radius 2・far 10・eye=(0,0,-5) が +Z を見る)を**行優先の論理成分**で直接構築:
		// ndc.x = x/2, ndc.y = y/2, z01 = (z+5)/10。
		const float rows[16]{
			0.5f, 0.0f, 0.0f, 0.0f,
			0.0f, 0.5f, 0.0f, 0.0f,
			0.0f, 0.0f, 0.1f, 0.5f,
			0.0f, 0.0f, 0.0f, 1.0f };

		struct Probe { bool proceed; uint32_t reason; float nearestDepth; uint32_t mip; };
		const auto probe{ [&](float cx, float cy, float cz, float radius,
			uint32_t hzbDim, uint32_t mipCount, uint32_t minTexels) -> Probe
		{
			std::vector<uint32_t> io(39, 0);
			for (int i = 0; i < 16; ++i) { io[i] = F2U(rows[i]); }
			io[16] = F2U(cx); io[17] = F2U(cy); io[18] = F2U(cz); io[19] = F2U(radius);
			io[20] = 1u; io[21] = hzbDim; io[22] = hzbDim; io[23] = mipCount; io[24] = minTexels;
			EXPECT_TRUE(SlangCpuKernels::Get().Run("TestComputeHzbProbeOrtho", io)) << SlangCpuKernels::Get().Error();
			return Probe{ io[25] != 0, io[26], U2F(io[27]), io[28] };
		} };

		// 深度式: nearest = 隅の最小 z01 = (cz - radius + 5)/10(ortho は距離不変・線形)。
		{
			const Probe p{ probe(0.0f, 0.0f, 0.5f, 0.25f, 32, 5, 1) };
			ASSERT_TRUE(p.proceed);
			EXPECT_EQ(p.reason, 0u);
			EXPECT_NEAR(p.nearestDepth, (0.5f - 0.25f + 5.0f) / 10.0f, 1e-5f) << "ortho 標準 Z の最近点深度が不一致";
			// footprint = ±0.125ndc = 4px(mip0 換算)→ mip2 → 4x4 refinement で mip1 へ。
			EXPECT_EQ(p.mip, 1u);
		}
		// 標準 Z 単調: ライトへ近い(z 小)ほど深度値が小さい。
		{
			const Probe near{ probe(0.0f, 0.0f, -2.0f, 0.25f, 32, 5, 1) };
			const Probe far{ probe(0.0f, 0.0f, 3.0f, 0.25f, 32, 5, 1) };
			ASSERT_TRUE(near.proceed && far.proceed);
			EXPECT_LT(near.nearestDepth, far.nearestDepth) << "標準 Z の向きが逆(reverse-Z と取り違え)";
		}
		// ライト near より手前(z01 < 0)= パンケーキング領域 → 0 へクランプ(nearest>farthest が偽 = 保守的に可視)。
		{
			const Probe p{ probe(0.0f, 0.0f, -5.75f, 0.25f, 32, 5, 1) };
			ASSERT_TRUE(p.proceed);
			EXPECT_EQ(p.nearestDepth, 0.0f) << "near 手前の深度が 0 にクランプされていない";
		}
		// 画面外 = reason 4・粗すぎ mip = reason 5(共通尾部が ortho 側でも効いている)。
		{
			const Probe p{ probe(10.0f, 0.0f, 0.5f, 0.25f, 32, 5, 1) };
			EXPECT_FALSE(p.proceed);
			EXPECT_EQ(p.reason, 4u);
		}
		{
			const Probe p{ probe(0.0f, 0.0f, 0.5f, 1.9f, 8, 4, 32) };
			EXPECT_FALSE(p.proceed);
			EXPECT_EQ(p.reason, 5u);
		}
	}

	// 正射影メインビュー(reverse-Z)版 HZB プローブ。透視版に正射影行列を渡すと w=1 で near 深度式が
	// 破綻する(radius>=1 は reason 2、未満でも z/(1-r) が過大)ので専用関数。深度 = 隅の最大 z(近い=大)、
	// 1 超は 1 へクランプ、near またぎクラス無し、尾部(uv/mip/粗mip)は共通。
	TEST_F(MeshletCullMathCpuTest, ComputeHzbProbeOrthoReverseZUsesMaxCornerDepth)
	{
		// ortho reverse-Z(radius 2・near 0・far 10・eye=(0,0,-5) が +Z を見る)を行優先の論理成分で構築:
		// ndc.x = x/2, ndc.y = y/2, z' = (far - 視深度)/far = (5 - z)/10。
		const float rows[16]{
			0.5f, 0.0f, 0.0f, 0.0f,
			0.0f, 0.5f, 0.0f, 0.0f,
			0.0f, 0.0f, -0.1f, 0.5f,
			0.0f, 0.0f, 0.0f, 1.0f };

		struct Probe { bool proceed; uint32_t reason; float nearestDepth; uint32_t mip; };
		const auto probe{ [&](float cx, float cy, float cz, float radius,
			uint32_t hzbDim, uint32_t mipCount, uint32_t minTexels) -> Probe
		{
			std::vector<uint32_t> io(39, 0);
			for (int i = 0; i < 16; ++i) { io[i] = F2U(rows[i]); }
			io[16] = F2U(cx); io[17] = F2U(cy); io[18] = F2U(cz); io[19] = F2U(radius);
			io[20] = 1u; io[21] = hzbDim; io[22] = hzbDim; io[23] = mipCount; io[24] = minTexels;
			EXPECT_TRUE(SlangCpuKernels::Get().Run("TestComputeHzbProbeOrthoReverseZ", io)) << SlangCpuKernels::Get().Error();
			return Probe{ io[25] != 0, io[26], U2F(io[27]), io[28] };
		} };

		// 深度式: nearest = 隅の最大 z' = (5 - (cz - radius))/10。
		{
			const Probe p{ probe(0.0f, 0.0f, 0.5f, 0.25f, 32, 5, 1) };
			ASSERT_TRUE(p.proceed);
			EXPECT_EQ(p.reason, 0u);
			EXPECT_NEAR(p.nearestDepth, (5.0f - (0.5f - 0.25f)) / 10.0f, 1e-5f) << "ortho reverse-Z の最近点深度が不一致";
			EXPECT_EQ(p.mip, 1u); // ±0.125ndc = 4px → mip2 → refinement で mip1(透視/標準Z 版と同じ尾部)
		}
		// 半径 >= 1 でも near またぎ扱い(reason 2)にならない(透視版に流した場合の破綻の再発防止)。
		{
			const Probe p{ probe(0.0f, 0.0f, 0.5f, 1.5f, 32, 5, 1) };
			ASSERT_TRUE(p.proceed);
			EXPECT_EQ(p.reason, 0u);
			EXPECT_NEAR(p.nearestDepth, (5.0f - (0.5f - 1.5f)) / 10.0f, 1e-5f);
		}
		// reverse-Z 単調: カメラに近い(z 小)ほど深度値が大きい。
		{
			const Probe near{ probe(0.0f, 0.0f, -2.0f, 0.25f, 32, 5, 1) };
			const Probe far{ probe(0.0f, 0.0f, 3.0f, 0.25f, 32, 5, 1) };
			ASSERT_TRUE(near.proceed && far.proceed);
			EXPECT_GT(near.nearestDepth, far.nearestDepth) << "reverse-Z の向きが逆(標準 Z と取り違え)";
		}
		// near より手前(z' > 1)は 1 へクランプ(何より近い = nearest < farthest が偽 = 保守的に可視)。
		{
			const Probe p{ probe(0.0f, 0.0f, -5.5f, 0.25f, 32, 5, 1) };
			ASSERT_TRUE(p.proceed);
			EXPECT_EQ(p.nearestDepth, 1.0f) << "near 手前の深度が 1 にクランプされていない";
		}
		// 画面外 = reason 4・粗すぎ mip = reason 5(共通尾部)。
		{
			const Probe p{ probe(10.0f, 0.0f, 0.5f, 0.25f, 32, 5, 1) };
			EXPECT_FALSE(p.proceed);
			EXPECT_EQ(p.reason, 4u);
		}
		{
			const Probe p{ probe(0.0f, 0.0f, 0.5f, 1.9f, 8, 4, 32) };
			EXPECT_FALSE(p.proceed);
			EXPECT_EQ(p.reason, 5u);
		}
	}

	// 頂点パックの往復: **C++ の PackMeshVertex(encode)とシェーダの MeshVertex デコードが一致する**ことを
	// 検証(20B フォーマットの凍結契約 = 片側だけ変えると全経路で法線/UV が壊れる)。位置は fp32 無圧縮なので
	// 対象外。法線 = oct-snorm16(ほぼ無損失)、UV = half。
	TEST_F(MeshVertexPackCpuTest, PackedNormalAndUvRoundTripThroughShaderDecode)
	{
		// 法線: C++ encode(oct-snorm16)→ シェーダ decode → 元の単位法線と一致(oct16 は角度誤差ごく小)。
		const auto roundTripNormal{ [&](float x, float y, float z)
		{
			float n[3]{ x, y, z };
			const float len{ std::sqrt(x * x + y * y + z * z) };
			n[0] /= len; n[1] /= len; n[2] /= len;
			int16_t enc[2];
			EncodeOctNormalSnorm16(n, enc);
			const uint32_t packed{ static_cast<uint16_t>(enc[0]) | (static_cast<uint32_t>(static_cast<uint16_t>(enc[1])) << 16) };
			std::vector<uint32_t> io(4, 0);
			io[0] = packed;
			EXPECT_TRUE(SlangCpuKernels::Get().Run("TestDecodeOctNormal", io)) << SlangCpuKernels::Get().Error();
			const float dx{ U2F(io[1]) }, dy{ U2F(io[2]) }, dz{ U2F(io[3]) };
			// デコード後も単位長 & 元の向きとほぼ一致(dot > 0.9995 = 角度 < ~1.8°)。
			EXPECT_NEAR(dx * dx + dy * dy + dz * dz, 1.0f, 1e-3f) << "デコード法線が単位長でない";
			EXPECT_GT(dx * n[0] + dy * n[1] + dz * n[2], 0.9995f)
				<< "oct-snorm16 の往復で法線が大きくずれた(C++ encode と shader decode の不一致)";
		} };
		roundTripNormal(0.0f, 0.0f, 1.0f);
		roundTripNormal(0.0f, 0.0f, -1.0f);   // z<0 折り返し経路
		roundTripNormal(1.0f, 0.0f, 0.0f);
		roundTripNormal(-0.3f, 0.7f, -0.6f);  // 一般ケース(z<0)
		roundTripNormal(0.5f, -0.5f, 0.707f);

		// UV: C++ FloatToHalf → シェーダ f16tof32 → 元の値(half 精度内)。
		const auto roundTripUv{ [&](float u, float v)
		{
			const uint32_t packed{ FloatToHalf(u) | (static_cast<uint32_t>(FloatToHalf(v)) << 16) };
			std::vector<uint32_t> io(3, 0);
			io[0] = packed;
			EXPECT_TRUE(SlangCpuKernels::Get().Run("TestDecodeHalf2", io)) << SlangCpuKernels::Get().Error();
			// half の相対誤差 ~2^-11。値域 [0,4] で絶対誤差 ~2e-3 以内。
			EXPECT_NEAR(U2F(io[1]), u, 2e-3f + std::fabs(u) * 1e-3f) << "UV.u の half 往復ずれ";
			EXPECT_NEAR(U2F(io[2]), v, 2e-3f + std::fabs(v) * 1e-3f) << "UV.v の half 往復ずれ";
		} };
		roundTripUv(0.0f, 1.0f);
		roundTripUv(0.25f, 0.75f);
		roundTripUv(3.5f, -1.5f); // タイリング UV(1 超)
	}

	// 接線フレームの往復: **C++ の EncodeTangentFrame(encode)とシェーダの DecodeTangentFrame(decode)が
	// 一致する**ことを検証(16B フォーマット v4 の凍結契約 = offset 6 の 2B)。基準基底は両側とも
	// **oct 量子化後の法線**から作る(BuildNormalBasis)ため、期待値は「量子化法線の接平面へ射影・正規化
	// した元接線」。角度 15bit の量子化誤差 ≈ 0.006° = dot でほぼ 1。
	TEST_F(MeshVertexPackCpuTest, TangentFrameRoundTripThroughShaderDecode)
	{
		const auto roundTrip{ [&](const float rawNormal[3], const float rawTangent[3], float handedness)
		{
			float n[3]{ rawNormal[0], rawNormal[1], rawNormal[2] };
			const float nLen{ std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) };
			n[0] /= nLen; n[1] /= nLen; n[2] /= nLen;
			const float tangent[4]{ rawTangent[0], rawTangent[1], rawTangent[2], handedness };

			int16_t encNormal[2];
			EncodeOctNormalSnorm16(n, encNormal);
			const uint16_t packed{ EncodeTangentFrame(encNormal, tangent) };
			ASSERT_NE(packed & 0x7FFF, 0) << "有効な接線が『接線なし』に潰れた";

			// GPU が持つのはデコード済み(量子化後)の法線。期待接線もそこへ射影する。
			float nq[3];
			DecodeOctNormalSnorm16(encNormal, nq);
			const float dotNT{ nq[0] * tangent[0] + nq[1] * tangent[1] + nq[2] * tangent[2] };
			float expected[3]{ tangent[0] - nq[0] * dotNT, tangent[1] - nq[1] * dotNT, tangent[2] - nq[2] * dotNT };
			const float expLen{ std::sqrt(expected[0] * expected[0] + expected[1] * expected[1] + expected[2] * expected[2]) };
			expected[0] /= expLen; expected[1] /= expLen; expected[2] /= expLen;

			std::vector<uint32_t> io(8, 0);
			io[0] = packed;
			io[1] = F2U(nq[0]); io[2] = F2U(nq[1]); io[3] = F2U(nq[2]);
			ASSERT_TRUE(SlangCpuKernels::Get().Run("TestDecodeTangentFrame", io)) << SlangCpuKernels::Get().Error();
			const float dx{ U2F(io[4]) }, dy{ U2F(io[5]) }, dz{ U2F(io[6]) }, dw{ U2F(io[7]) };

			EXPECT_NEAR(dx * dx + dy * dy + dz * dz, 1.0f, 1e-3f) << "デコード接線が単位長でない";
			EXPECT_GT(dx * expected[0] + dy * expected[1] + dz * expected[2], 0.9999f)
				<< "接線フレームの往復ずれ(C++ encode と shader decode の不一致)";
			EXPECT_EQ(dw, handedness) << "handedness(w)が往復で変わった";
		} };

		const float zUp[3]{ 0.0f, 0.0f, 1.0f };
		const float xAxis[3]{ 1.0f, 0.0f, 0.0f };
		roundTrip(zUp, xAxis, 1.0f);
		roundTrip(zUp, xAxis, -1.0f); // handedness ビット(ミラー UV)
		const float zDown[3]{ 0.0f, 0.0f, -1.0f }; // Duff ONB の sign 分岐(z<0)
		roundTrip(zDown, xAxis, 1.0f);
		const float slanted[3]{ -0.3f, 0.7f, -0.6f };
		const float slantedTangent[3]{ 0.8f, 0.1f, -0.2f }; // 非直交入力(射影で直交化される)
		roundTrip(slanted, slantedTangent, 1.0f);
		const float yUp[3]{ 0.0f, 1.0f, 0.0f };
		const float diag[3]{ 0.707f, 0.0f, 0.707f };
		roundTrip(yUp, diag, -1.0f);

		// 「接線なし」契約: w == 0 / 法線と平行な接線は encode が 0 を返し、decode は w 0 を返す。
		{
			int16_t encNormal[2];
			EncodeOctNormalSnorm16(zUp, encNormal);
			const float noTangent[4]{ 1.0f, 0.0f, 0.0f, 0.0f };
			EXPECT_EQ(EncodeTangentFrame(encNormal, noTangent), 0) << "w==0 が『接線なし』にならない";
			const float parallel[4]{ 0.0f, 0.0f, 1.0f, 1.0f };
			EXPECT_EQ(EncodeTangentFrame(encNormal, parallel), 0) << "法線平行の退化が『接線なし』にならない";

			std::vector<uint32_t> io(8, 0);
			io[0] = 0;
			io[1] = F2U(0.0f); io[2] = F2U(0.0f); io[3] = F2U(1.0f);
			ASSERT_TRUE(SlangCpuKernels::Get().Run("TestDecodeTangentFrame", io)) << SlangCpuKernels::Get().Error();
			EXPECT_EQ(U2F(io[7]), 0.0f) << "packed=0 のデコードが w 0(接線なし)を返さない";
		}
	}

	// 植生の風: カリングが境界を広げる量(FoliageWindMaxDisplacement)は、変位の本体(FoliageWindDisplace)が頂点を動かす距離を
	// 必ず上回る(Docs/Design/MeshletRevision.md A2)。強さ・ガスト・インスタンス倍率(最大 3.98)・半径(下限 1e-3 の前後)・
	// 時刻・位相・高さ・葉の大きさを振る。本体と上界は同じ係数の定数を使うので、片方だけ変えるとここで落ちる。
	TEST_F(MeshVertexPackCpuTest, FoliageWindDisplacementStaysWithinCullSlack)
	{
		uint32_t state{ 0xC0FFEEu };
		const auto unit{ [&]()
		{
			state = state * 1664525u + 1013904223u;
			return static_cast<float>(state >> 8) / 16777215.0f; // [0, 1]
		} };
		const auto range{ [&](const float lo, const float hi) { return lo + (hi - lo) * unit(); } };
		const float strengths[]{ 0.0f, -1.0f, 0.3f, 1.0f, 1.5f, 3.0f, 8.0f, 8.0f * 3.98f };
		const float gusts[]{ 0.0f, 0.5f, 1.0f, 2.0f, -1.5f };
		const float radii[]{ 1e-4f, 1e-3f, 0.02f, 0.6f, 5.0f, 40.0f };
		double worstRatio{ 0.0 };
		uint32_t samples{ 0 };
		for (const float strength : strengths)
		{
			for (const float gust : gusts)
			{
				for (const float radius : radii)
				{
					for (uint32_t i = 0; i < 40; ++i)
					{
						const uint32_t kind{ i % 2u };
						const float center[3]{ range(-3.0f, 3.0f), range(-3.0f, 3.0f), range(-3.0f, 3.0f) };
						// 頂点は球の中とは限らない(高さ比 h の飽和の両側を踏む)。
						const float position[3]{ center[0] + range(-1.5f, 1.5f) * radius,
							center[1] + range(-1.5f, 1.5f) * radius, center[2] + range(-1.5f, 1.5f) * radius };
						const float leafSize{ kind == 1 ? range(0.0f, 0.6f) * (std::max)(radius, 0.05f) : 0.0f };
						float pivotOffset[3]{ range(-1.0f, 1.0f), range(-1.0f, 1.0f), range(-1.0f, 1.0f) };
						const float pivotLength{ std::sqrt(pivotOffset[0] * pivotOffset[0] + pivotOffset[1] * pivotOffset[1] + pivotOffset[2] * pivotOffset[2]) };
						for (float& component : pivotOffset)
						{
							component = pivotLength > 0.0f ? component / pivotLength * leafSize : 0.0f;
						}
						const float leafReach{ std::sqrt(pivotOffset[0] * pivotOffset[0] + pivotOffset[1] * pivotOffset[1] + pivotOffset[2] * pivotOffset[2]) };
						float wind[3]{ range(-1.0f, 1.0f), range(-0.3f, 0.3f), range(-1.0f, 1.0f) };
						const float windLength{ std::sqrt(wind[0] * wind[0] + wind[1] * wind[1] + wind[2] * wind[2]) };
						if (windLength < 1e-3f)
						{
							continue;
						}
						for (float& component : wind)
						{
							component /= windLength;
						}
						std::vector<uint32_t> io(25, 0);
						for (uint32_t axis = 0; axis < 3; ++axis)
						{
							io[axis] = F2U(position[axis]);
							io[3 + axis] = F2U(pivotOffset[axis]);
							io[8 + axis] = F2U(wind[axis]);
							io[11 + axis] = F2U(center[axis]);
						}
						io[6] = F2U(unit());
						io[7] = kind;
						io[14] = F2U(radius);
						io[15] = F2U(range(0.0f, Math::TwoPi));
						io[16] = F2U(range(0.0f, 5000.0f));
						io[17] = F2U(range(0.0f, 4.0f));
						io[18] = F2U(gust);
						io[19] = F2U(strength);
						io[20] = F2U(leafReach);
						ASSERT_TRUE(SlangCpuKernels::Get().Run("TestFoliageWindDisplace", io)) << SlangCpuKernels::Get().Error();
						if (strength <= 0.0f)
						{
							// 無風(本体は呼び出し側が弾くので評価しない)= 上界は 0。
							ASSERT_EQ(U2F(io[24]), 0.0f);
							continue;
						}
						const double dx{ static_cast<double>(U2F(io[21])) - position[0] };
						const double dy{ static_cast<double>(U2F(io[22])) - position[1] };
						const double dz{ static_cast<double>(U2F(io[23])) - position[2] };
						const double moved{ std::sqrt(dx * dx + dy * dy + dz * dz) };
						const double bound{ U2F(io[24]) };
						// 上界は実数演算での変位の上界。動いた距離は「位置 + 変位」を float で足してから引いて測るので、
						// 座標の大きさに比例する丸め(1 ulp 級)ぶんの余白を見る(この丸めは上界に含めない。MeshletRevision.md A2)。
						const double rounding{ 4e-7 * (std::fabs(position[0]) + std::fabs(position[1]) + std::fabs(position[2]) + radius + leafReach) };
						ASSERT_LE(moved, bound + rounding) << "strength=" << strength << " gust=" << gust << " radius=" << radius
							<< " kind=" << kind << " leafReach=" << leafReach;
						if (bound > 0.0)
						{
							worstRatio = (std::max)(worstRatio, moved / bound);
						}
						++samples;
					}
				}
			}
		}
		std::printf("[foliagewind] samples=%u 変位 / 上界 の最大 = %.3f\n", samples, worstRatio);
		// 上界が緩すぎない(最悪で上界の 3 割以上まで実際に動く)。
		EXPECT_GT(worstRatio, 0.3);
	}

	// 位置量子化の往復: **C++ の ComputeMeshVertexQuantization/PackMeshVertex(encode)とシェーダの
	// DequantizeMeshVertexPosition(decode)が一致する**ことを検証(16B フォーマットの凍結契約)。
	// 誤差上限 = 格子 step の半分(丸め)。格子に正確に乗る座標(テスト用クアッドの ±0.5 等)は**厳密一致**
	// (= 既存の画素 golden テストが量子化で揺れない前提の裏取り)。
	TEST_F(MeshVertexPackCpuTest, QuantizedPositionRoundTripThroughShaderDecode)
	{
		const auto roundTrip{ [&](const float boundsMin[3], const float boundsMax[3],
			float x, float y, float z, bool expectExact, const float toleranceFloor = 0.0f)
		{
			const MeshVertexQuantization quant{ ComputeMeshVertexQuantization(boundsMin, boundsMax) };
			StaticMeshVertex v{};
			v.position[0] = x;
			v.position[1] = y;
			v.position[2] = z;
			std::byte packed[kPackedMeshVertexStride];
			PackMeshVertex(v, quant, packed);
			int16_t s[3];
			std::memcpy(s, packed, sizeof(s));

			std::vector<uint32_t> io(10, 0);
			io[0] = I2U(s[0]); io[1] = I2U(s[1]); io[2] = I2U(s[2]);
			io[3] = F2U(quant.bias[0]); io[4] = F2U(quant.bias[1]); io[5] = F2U(quant.bias[2]);
			io[6] = F2U(quant.step);
			EXPECT_TRUE(SlangCpuKernels::Get().Run("TestDequantizePosition", io)) << SlangCpuKernels::Get().Error();
			const float decoded[3]{ U2F(io[7]), U2F(io[8]), U2F(io[9]) };
			// C++ の正典の復号(cook が境界を作るときに使う「描く位置」)はシェーダの復号とビット一致する。
			float cpuDecoded[3];
			DecodeMeshVertexPosition(s, quant, cpuDecoded);
			EXPECT_EQ(std::memcmp(decoded, cpuDecoded, sizeof(decoded)), 0)
				<< "shader " << decoded[0] << "," << decoded[1] << "," << decoded[2]
				<< " / cpu " << cpuDecoded[0] << "," << cpuDecoded[1] << "," << cpuDecoded[2];
			const float tolerance{ expectExact ? 1e-6f : (std::max)(quant.step * 0.5f + 1e-5f, toleranceFloor) };
			EXPECT_NEAR(decoded[0], x, tolerance) << "step=" << quant.step;
			EXPECT_NEAR(decoded[1], y, tolerance) << "step=" << quant.step;
			EXPECT_NEAR(decoded[2], z, tolerance) << "step=" << quant.step;
			return quant;
		} };

		// テスト用クアッドと同じ形状: ±0.5 は 2^-11 格子に正確に乗る(0.5·2048 = 1024)= 厳密一致。
		const float quadMin[3]{ -0.5f, -0.5f, 0.5f };
		const float quadMax[3]{ 0.5f, 0.5f, 0.5f };
		roundTrip(quadMin, quadMax, -0.5f, 0.5f, 0.5f, /*expectExact=*/true);
		roundTrip(quadMin, quadMax, 0.5f, -0.5f, 0.5f, /*expectExact=*/true);

		// 一般座標: 誤差は step/2 以内(既定 step = 2^-11 ≈ 0.49mm)。
		const float sceneMin[3]{ -12.3f, -0.7f, -8.9f };
		const float sceneMax[3]{ 14.1f, 9.2f, 7.7f };
		const MeshVertexQuantization sceneQuant{
			roundTrip(sceneMin, sceneMax, 3.14159f, 2.71828f, -1.41421f, /*expectExact=*/false) };
		EXPECT_EQ(sceneQuant.exponent, kMeshVertexLatticeExponent) << "32m 以内なのに既定格子から落ちた";

		// 巨大メッシュ(>32m)は per-mesh に step が粗くなる(フォールバック)。誤差は粗い step/2 以内。
		const float hugeMin[3]{ -200.0f, -50.0f, -180.0f };
		const float hugeMax[3]{ 220.0f, 90.0f, 160.0f };
		const MeshVertexQuantization hugeQuant{
			roundTrip(hugeMin, hugeMax, 123.456f, -7.89f, 42.0f, /*expectExact=*/false) };
		EXPECT_LT(hugeQuant.exponent, kMeshVertexLatticeExponent) << "範囲超過でフォールバックしていない";

		// 原点から遠い小さなメッシュ: 格子 index が 2^24 を超え、bias の float 化が丸まる。往復の誤差は step/2 を超えうるが
		// (上界は MeshVertexQuantizationSlack)、C++ とシェーダの復号はここでもビット一致する。
		const float farMin[3]{ 20000.0f, -9001.0f, 15000.0f };
		const float farMax[3]{ 20009.0f, -8995.0f, 15007.0f };
		const MeshVertexQuantization farQuant{ ComputeMeshVertexQuantization(farMin, farMax) };
		roundTrip(farMin, farMax, 20003.141f, -8997.77f, 15004.2f, /*expectExact=*/false,
			MeshVertexQuantizationSlack(farQuant, farMin, farMax));
	}

	// VisBuffer リゾルブの透視補正バリセントリック。**near またぎ三角形(w<=0 頂点)でも破綻しない**ことを
	// 検証(SW ラスタ near クリップのリゾルブ側の対。旧式は 1/w 個別除算で発散していた)。
	TEST_F(VisBufferResolveMathCpuTest, PerspectiveBarycentricsRobustToNearCrossing)
	{
		// カメラ = 原点・-Z を見る。reverse-Z 無限遠射影(engine と同じ)。M·v は新設 operator を使う。
		const Matrix44f viewProj{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };
		const auto clipOf{ [&](float x, float y, float z) -> Vector4f { return viewProj * Vector4f{ x, y, z, 1.0f }; } };

		// clip0..2 と ndc からバリセントリックを解く。
		const auto bary{ [&](const Vector4f& c0, const Vector4f& c1, const Vector4f& c2, float ndcx, float ndcy)
		{
			std::vector<uint32_t> io(17, 0);
			float t[4];
			c0.Store(t); for (int i = 0; i < 4; ++i) { io[i] = F2U(t[i]); }
			c1.Store(t); for (int i = 0; i < 4; ++i) { io[4 + i] = F2U(t[i]); }
			c2.Store(t); for (int i = 0; i < 4; ++i) { io[8 + i] = F2U(t[i]); }
			io[12] = F2U(ndcx); io[13] = F2U(ndcy);
			EXPECT_TRUE(SlangCpuKernels::Get().Run("TestPerspectiveBarycentrics", io)) << SlangCpuKernels::Get().Error();
			return std::array<float, 3>{ U2F(io[14]), U2F(io[15]), U2F(io[16]) };
		} };

		// 既知バリセントリックの点 Q = Σ w_i P_i を投影 → その ndc から重心を復元し w_i と一致するか。
		const auto roundTrip{ [&](float p0[3], float p1[3], float p2[3], float w0, float w1, float w2)
		{
			const float qx{ w0 * p0[0] + w1 * p1[0] + w2 * p2[0] };
			const float qy{ w0 * p0[1] + w1 * p1[1] + w2 * p2[1] };
			const float qz{ w0 * p0[2] + w1 * p1[2] + w2 * p2[2] };
			const Vector4f clipQ{ clipOf(qx, qy, qz) };
			const std::array<float, 3> b{ bary(clipOf(p0[0], p0[1], p0[2]), clipOf(p1[0], p1[1], p1[2]),
				clipOf(p2[0], p2[1], p2[2]), clipQ.GetX() / clipQ.GetW(), clipQ.GetY() / clipQ.GetW()) };
			return b;
		} };

		// (1) 通常三角形(全頂点 前方 w>0)。既知の重心を厳密復元。
		{
			float p0[3]{ -1.0f, -1.0f, -5.0f }, p1[3]{ 1.0f, -1.0f, -5.0f }, p2[3]{ 0.0f, 1.0f, -5.0f };
			const std::array<float, 3> b{ roundTrip(p0, p1, p2, 0.2f, 0.3f, 0.5f) };
			EXPECT_NEAR(b[0], 0.2f, 1e-3f);
			EXPECT_NEAR(b[1], 0.3f, 1e-3f);
			EXPECT_NEAR(b[2], 0.5f, 1e-3f);
		}
		// (2) **near またぎ**: P0 はカメラ背後(z=+0.5 → clip.w<0)。可視画素(Q は前方)で重心が
		//     有限かつ正確に復元されること。**旧式(1/w 個別除算)はここで発散・破綻していた**。
		{
			float p0[3]{ 0.0f, 2.0f, 0.5f }; // 背後(clip.w = -0.5)
			float p1[3]{ -1.0f, -1.0f, -5.0f }, p2[3]{ 1.0f, -1.0f, -5.0f };
			ASSERT_LT(clipOf(p0[0], p0[1], p0[2]).GetW(), 0.0f) << "P0 が near より手前になっていない(テスト前提)";
			const std::array<float, 3> b{ roundTrip(p0, p1, p2, 0.05f, 0.5f, 0.45f) };
			EXPECT_TRUE(std::isfinite(b[0]) && std::isfinite(b[1]) && std::isfinite(b[2])) << "near またぎで NaN/Inf";
			EXPECT_NEAR(b[0], 0.05f, 2e-3f);
			EXPECT_NEAR(b[1], 0.50f, 2e-3f);
			EXPECT_NEAR(b[2], 0.45f, 2e-3f);
			EXPECT_NEAR(b[0] + b[1] + b[2], 1.0f, 1e-4f) << "重心の和が 1 でない";
		}
	}

	namespace
	{
		// シェーダ側 kClusterCutDraw / kClusterCutRequest と同じビット。
		constexpr uint32_t kClusterCutDrawBit{ 1u };
		constexpr uint32_t kClusterCutRequestBit{ 2u };

		uint32_t EvaluateClusterCutCpu(float selfPx, float parentPx, bool isRoot, float threshold, bool selfResident, bool childResident)
		{
			std::vector<uint32_t> io(7, 0);
			io[0] = F2U(selfPx); io[1] = F2U(parentPx); io[2] = isRoot ? 1u : 0u; io[3] = F2U(threshold);
			io[4] = selfResident ? 1u : 0u; io[5] = childResident ? 1u : 0u;
			EXPECT_TRUE(SlangCpuKernels::Get().Run("TestEvaluateClusterCut", io)) << SlangCpuKernels::Get().Error();
			return io[6];
		}

		// 起伏のある平面グリッド(1 サブメッシュ)。DAG が数段になる密度で使う。
		RenderMeshData MakeStreamingGrid(const uint32_t cells)
		{
			RenderMeshData mesh{};
			for (uint32_t z = 0; z <= cells; ++z)
			{
				for (uint32_t x = 0; x <= cells; ++x)
				{
					StaticMeshVertex v{};
					v.position[0] = static_cast<float>(x);
					v.position[1] = 2.0f * std::sin(static_cast<float>(x) * 0.5f) * std::cos(static_cast<float>(z) * 0.5f);
					v.position[2] = static_cast<float>(z);
					v.normal[1] = 1.0f;
					mesh.vertices.push_back(v);
				}
			}
			for (uint32_t z = 0; z < cells; ++z)
			{
				for (uint32_t x = 0; x < cells; ++x)
				{
					const uint32_t i00{ z * (cells + 1) + x }, i10{ i00 + 1 }, i01{ i00 + cells + 1 }, i11{ i01 + 1 };
					mesh.indices.insert(mesh.indices.end(), { i00, i01, i10, i10, i01, i11 });
				}
			}
			mesh.subMeshes.push_back(StaticMeshSubMesh{ .firstIndex = 0, .indexCount = static_cast<uint32_t>(mesh.indices.size()), .materialSlot = 0 });
			mesh.boundsMin = Vector3f{ 0.0f, -2.0f, 0.0f };
			mesh.boundsMax = Vector3f{ static_cast<float>(cells), 2.0f, static_cast<float>(cells) };
			return mesh;
		}
	}

	// 真理値表: 全部常駐なら従来の DAG cut と同じ。子が未常駐なら自分で止める。目標の切り口のクラスタが未常駐なら要求する。
	TEST_F(MeshletCullMathCpuTest, EvaluateClusterCutFallsBackToResidentCoarserCluster)
	{
		const float t{ 1.0f };
		// 全部常駐: self <= T && parent > T だけ描く。
		EXPECT_EQ(EvaluateClusterCutCpu(0.5f, 2.0f, false, t, true, true), kClusterCutDrawBit);
		EXPECT_EQ(EvaluateClusterCutCpu(2.0f, 4.0f, false, t, true, true), 0u);  // 粗すぎる = 子が描く
		EXPECT_EQ(EvaluateClusterCutCpu(0.2f, 0.5f, false, t, true, true), 0u);  // 親で足りる
		EXPECT_EQ(EvaluateClusterCutCpu(3.0f, 0.0f, true, t, true, true), 0u);   // 根でも粗すぎれば子が描く
		// 子が未常駐: 粗すぎても自分で描く(要求は目標の切り口のクラスタが自分で出す)。
		EXPECT_EQ(EvaluateClusterCutCpu(2.0f, 4.0f, false, t, true, false), kClusterCutDrawBit);
		EXPECT_EQ(EvaluateClusterCutCpu(3.0f, 0.0f, true, t, true, false), kClusterCutDrawBit);
		// 十分細かいなら子の常駐に関係なく描き、要求しない。
		EXPECT_EQ(EvaluateClusterCutCpu(0.5f, 2.0f, false, t, true, false), kClusterCutDrawBit);
		// 目標の切り口にあるが未常駐: 描かずに要求する(親が代わりに描く)。
		EXPECT_EQ(EvaluateClusterCutCpu(0.5f, 2.0f, false, t, false, true), kClusterCutRequestBit);
		EXPECT_EQ(EvaluateClusterCutCpu(0.5f, 0.0f, true, t, false, false), kClusterCutRequestBit);
		// 目標より細かい・粗いクラスタは未常駐でも要求しない。
		EXPECT_EQ(EvaluateClusterCutCpu(0.2f, 0.5f, false, t, false, true), 0u);
		EXPECT_EQ(EvaluateClusterCutCpu(2.0f, 4.0f, false, t, false, false), 0u);
	}

	// 実際の cook の DAG とページ化で、上向きに閉じた任意の常駐状態・しきい値・視点について、描くクラスタの集合が
	// DAG の正しい切り口(LOD0 から根へのどの鎖ともちょうど 1 回交わる)になる = 穴も二重描画も無い。
	TEST_F(MeshletCullMathCpuTest, StreamingCutCoversEveryChainExactlyOnce)
	{
		RenderMeshData mesh{ MakeStreamingGrid(96) };
		BuildMeshlets(mesh);
		MeshStreamingLayout layout{};
		MeshStreamingBuildOptions options{};
		options.rootBudgetBytes = 8u * 1024u;
		std::string error;
		ASSERT_TRUE(BuildMeshStreamingLayout(mesh, options, layout, &error)) << error;
		ASSERT_TRUE(layout.paged);
		const uint32_t clusterCount{ static_cast<uint32_t>(mesh.meshlets.size()) };
		const uint32_t pageCount{ static_cast<uint32_t>(layout.pages.size()) };
		ASSERT_GT(pageCount, 3u);

		// 元の番号でのページ(自分のグループ / 子グループ)。
		const auto* cull{ reinterpret_cast<const MeshletCullInfo*>(layout.rootBlock.data() + layout.root.cullInfoOffset) };
		std::vector<uint32_t> selfPage(clusterCount), childPage(clusterCount);
		for (uint32_t n = 0; n < clusterCount; ++n)
		{
			const uint32_t old{ layout.sourceClusterOf[n] };
			selfPage[old] = F2U(cull[n]._pad0);
			childPage[old] = F2U(cull[n]._pad1);
		}

		std::mt19937 rng{ 12345u };
		const std::array<std::array<float, 3>, 3> cameras{ { { 48.0f, 20.0f, -30.0f }, { 10.0f, 5.0f, 10.0f }, { 200.0f, 80.0f, 48.0f } } };
		const std::array<float, 3> thresholds{ 0.25f, 1.0f, 8.0f };
		const float lodScale{ 800.0f };
		for (uint32_t config = 0; config < 6; ++config)
		{
			// 上向きに閉じた常駐: ランダムに選び、後ろのページから依存(前のページ)へ伝播させる。0 = 根だけ / 5 = 全部。
			std::vector<uint8_t> resident(pageCount, 0);
			for (uint32_t p = 0; p < pageCount; ++p)
			{
				resident[p] = config == 0 ? 0 : (config == 5 ? 1 : static_cast<uint8_t>((rng() % 3) == 0));
			}
			for (uint32_t p = pageCount; p-- > 0;)
			{
				if (resident[p] == 0)
				{
					continue;
				}
				const MeshStreamingPage& page{ layout.pages[p] };
				for (uint32_t d = 0; d < page.dependencyCount; ++d)
				{
					resident[layout.dependencies[page.firstDependency + d]] = 1;
				}
			}
			const auto isResident{ [&](const uint32_t page) { return page == kMeshStreamingNoPage || resident[page] != 0; } };

			for (const std::array<float, 3>& camera : cameras)
			{
				for (const float threshold : thresholds)
				{
					const auto project{ [&](const float center[3], const float radius, const float errorLocal)
					{
						const float dx{ center[0] - camera[0] }, dy{ center[1] - camera[1] }, dz{ center[2] - camera[2] };
						const float distance{ std::max(std::sqrt(dx * dx + dy * dy + dz * dz) - radius, 1e-3f) };
						return errorLocal * lodScale / distance;
					} };
					std::vector<uint8_t> drawn(clusterCount, 0);
					std::vector<uint8_t> ideal(clusterCount, 0);
					std::vector<uint8_t> requested(pageCount, 0);
					for (uint32_t x = 0; x < clusterCount; ++x)
					{
						const MeshletCullInfo& info{ mesh.meshletCullInfo[x] };
						const bool isRoot{ info.parentError > 1e30f };
						const float selfPx{ project(info.lodCenter, info.lodRadius, info.lodError) };
						const float parentPx{ isRoot ? 0.0f : project(info.parentCenter, info.parentRadius, info.parentError) };
						const uint32_t result{ EvaluateClusterCutCpu(selfPx, parentPx, isRoot, threshold,
							isResident(selfPage[x]), isResident(childPage[x])) };
						drawn[x] = (result & kClusterCutDrawBit) != 0 ? 1 : 0;
						ideal[x] = (selfPx <= threshold && (isRoot || parentPx > threshold)) ? 1 : 0;
						if ((result & kClusterCutRequestBit) != 0)
						{
							requested[selfPage[x]] = 1;
							EXPECT_FALSE(isResident(selfPage[x])) << "常駐しているページを要求した";
							EXPECT_TRUE(selfPx <= threshold && (isRoot || parentPx > threshold)) << "目標の切り口でないクラスタが要求した";
						}
					}
					// 鎖の交差数の集合(粗い側から DP。generated は members より後に発行されるので逆順で足りる)。
					std::vector<std::set<uint32_t>> hits(clusterCount);
					for (uint32_t x = clusterCount; x-- > 0;)
					{
						const uint32_t group{ mesh.meshletGroup[x] };
						if (group == kNoMeshletDagGroup)
						{
							hits[x].insert(drawn[x]);
							continue;
						}
						for (const uint32_t parent : mesh.dagGroups[group].generated)
						{
							for (const uint32_t h : hits[parent])
							{
								hits[x].insert(h + drawn[x]);
							}
						}
					}
					for (uint32_t x = 0; x < clusterCount; ++x)
					{
						if (mesh.meshletChildGroup[x] == kNoMeshletDagGroup)
						{
							ASSERT_EQ(hits[x], (std::set<uint32_t>{ 1u }))
								<< "config " << config << " threshold " << threshold << " LOD0 cluster " << x;
						}
					}

					// 1 回の要求で目標に届く: 要求されたページ(+ その依存)を常駐にすると、描く集合が目標の切り口と一致する。
					std::vector<uint8_t> after{ resident };
					for (uint32_t p = pageCount; p-- > 0;)
					{
						if (requested[p] == 0 && after[p] == 0)
						{
							continue;
						}
						after[p] = 1;
						const MeshStreamingPage& page{ layout.pages[p] };
						for (uint32_t d = 0; d < page.dependencyCount; ++d)
						{
							after[layout.dependencies[page.firstDependency + d]] = 1;
						}
					}
					const auto isResidentAfter{ [&](const uint32_t page) { return page == kMeshStreamingNoPage || after[page] != 0; } };
					for (uint32_t x = 0; x < clusterCount; ++x)
					{
						const MeshletCullInfo& info{ mesh.meshletCullInfo[x] };
						const bool isRoot{ info.parentError > 1e30f };
						const float selfPx{ project(info.lodCenter, info.lodRadius, info.lodError) };
						const float parentPx{ isRoot ? 0.0f : project(info.parentCenter, info.parentRadius, info.parentError) };
						const uint32_t result{ EvaluateClusterCutCpu(selfPx, parentPx, isRoot, threshold,
							isResidentAfter(selfPage[x]), isResidentAfter(childPage[x])) };
						ASSERT_EQ((result & kClusterCutDrawBit) != 0 ? 1 : 0, ideal[x]) << "config " << config << " cluster " << x;
						ASSERT_EQ(result & kClusterCutRequestBit, 0u);
					}
				}
			}
		}
	}
}
