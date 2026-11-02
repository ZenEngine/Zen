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
#include <ZnCore/Math/MathUtility.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/MeshStreamingLayout.h> // ページ化メッシュの切り口の検査(MeshStreaming.md §5.4)

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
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

// スキャンライン版の行の区間(SetupScanlineEdges + ScanlineRowSpan。行ごとに rowStart += stepY = シェーダのループと同じ)。
// in [0..5]=v0,v1,v2 の fp(int2×3。前面の向きにそろえ済み), [6..7]=bbMin, [8]=width, [9]=rows(<= 128)。
// out [10 + 2r]=lo, [11 + 2r]=hi(行 r。bbMin.x からのずれ)。
[shader("compute")] [numthreads(1,1,1)]
void TestScanlineSpans(uint3 tid : SV_DispatchThreadID)
{
    ProjectedVertex v0;
    v0.fp = int2(asint(gIo[0]), asint(gIo[1]));
    v0.z = 0.0;
    ProjectedVertex v1;
    v1.fp = int2(asint(gIo[2]), asint(gIo[3]));
    v1.z = 0.0;
    ProjectedVertex v2;
    v2.fp = int2(asint(gIo[4]), asint(gIo[5]));
    v2.z = 0.0;
    const int2 bbMin = int2(asint(gIo[6]), asint(gIo[7]));
    const int width = asint(gIo[8]);
    const int rows = asint(gIo[9]);
    ScanlineEdges s = SetupScanlineEdges(v0, v1, v2, bbMin);
    for (int r = 0; r < rows; ++r)
    {
        const int2 run = ScanlineRowSpan(s, width);
        gIo[10 + 2 * r] = asuint(run.x);
        gIo[11 + 2 * r] = asuint(run.y);
        s.rowStart += s.stepY;
    }
}

// IsTopLeftEdge: in [0..3]=a,b(int2×2)。out [4]=0/1。
[shader("compute")] [numthreads(1,1,1)]
void TestIsTopLeftEdge(uint3 tid : SV_DispatchThreadID)
{
    int2 a = int2(asint(gIo[0]), asint(gIo[1]));
    int2 b = int2(asint(gIo[2]), asint(gIo[3]));
    gIo[4] = IsTopLeftEdge(a, b) ? 1u : 0u;
}

// ProjectClusterErrorPx: in [0..2]=cameraPos, [3]=lodScale, [4..6]=centerWorld, [7]=radiusWorld,
// [8]=errorWorld, [10..12]=cameraForward。out [9]=px。
[shader("compute")] [numthreads(1,1,1)]
void TestProjectClusterErrorPx(uint3 tid : SV_DispatchThreadID)
{
    float3 cameraPos = float3(asfloat(gIo[0]), asfloat(gIo[1]), asfloat(gIo[2]));
    float lodScale = asfloat(gIo[3]);
    float3 centerWorld = float3(asfloat(gIo[4]), asfloat(gIo[5]), asfloat(gIo[6]));
    float radiusWorld = asfloat(gIo[7]);
    float errorWorld = asfloat(gIo[8]);
    float3 cameraForward = float3(asfloat(gIo[10]), asfloat(gIo[11]), asfloat(gIo[12]));
    gIo[9] = asuint(ProjectClusterErrorPx(cameraPos, cameraForward, lodScale, centerWorld, radiusWorld, errorWorld));
}

// ProjectClusterErrorOrthoPx: in [0]=lodScale, [1]=errorWorld。out [2]=px。
[shader("compute")] [numthreads(1,1,1)]
void TestProjectClusterErrorOrthoPx(uint3 tid : SV_DispatchThreadID)
{
    gIo[2] = asuint(ProjectClusterErrorOrthoPx(asfloat(gIo[0]), asfloat(gIo[1])));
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

// ComputeHzbProbeFromPointBounds(点の集合の矩形。r.VisBuffer.Occlusion.VertexRefine): in [0..15]=viewProj(行優先の論理成分),
// [16]=点の数 n(<= 16),[17 + 3i ..]=点 i の xyz,[65]=flags(occlusionMinHzbTexels),[66]=hzbWidth,[67]=hzbHeight,[68]=hzbMipCount。
// out [70]=proceed,[71]=reason,[72]=nearestDepth,[73]=mip,[74..77]=uvMin/uvMax,[78..81]=texelMin/Max,[82..83]=mipSize。
[shader("compute")] [numthreads(1,1,1)]
void TestComputeHzbProbeFromPoints(uint3 tid : SV_DispatchThreadID)
{
    float4x4 m = float4x4(
        asfloat(gIo[0]),  asfloat(gIo[1]),  asfloat(gIo[2]),  asfloat(gIo[3]),
        asfloat(gIo[4]),  asfloat(gIo[5]),  asfloat(gIo[6]),  asfloat(gIo[7]),
        asfloat(gIo[8]),  asfloat(gIo[9]),  asfloat(gIo[10]), asfloat(gIo[11]),
        asfloat(gIo[12]), asfloat(gIo[13]), asfloat(gIo[14]), asfloat(gIo[15]));
    ProjectedPointBounds b = MakeProjectedPointBounds();
    const uint n = min(gIo[16], 16u);
    for (uint i = 0; i < n; ++i)
    {
        const float3 p = float3(asfloat(gIo[17 + i * 3]), asfloat(gIo[18 + i * 3]), asfloat(gIo[19 + i * 3]));
        AccumulateProjectedPoint(b, mul(m, float4(p, 1.0)));
    }
    HzbProbeSetup s = ComputeHzbProbeFromPointBounds(b, 1u, gIo[66], gIo[67], gIo[68], gIo[65]);
    gIo[70] = s.proceed ? 1u : 0u;
    gIo[71] = s.reason;
    gIo[72] = asuint(s.nearestDepth);
    gIo[73] = s.mip;
    gIo[74] = asuint(s.uvMin.x); gIo[75] = asuint(s.uvMin.y);
    gIo[76] = asuint(s.uvMax.x); gIo[77] = asuint(s.uvMax.y);
    gIo[78] = asuint(s.texelMin.x); gIo[79] = asuint(s.texelMin.y);
    gIo[80] = asuint(s.texelMax.x); gIo[81] = asuint(s.texelMax.y);
    gIo[82] = s.mipSize.x; gIo[83] = s.mipSize.y;
}

// クラスタの遮蔽の箱(r.VisBuffer.Occlusion.ClusterBox): in [0..15]=viewProj(行優先の論理成分),[16..19]=描画の球(ローカル),
// [20..21]=箱(MeshletOcclusionBox の 2 語),[22]=slackLocal,[23..34]=変換の列 c0..c3(xyz × 4),[35]=flags,[36]=hzbWidth,[37]=hzbHeight,[38]=hzbMipCount。
// out [40]=proceed,[41]=reason,[42]=nearestDepth,[43..46]=uvMin/uvMax,[47]=箱 valid,[48..53]=復号した lo / hi,
// [54..57]=8 隅の ndcMin / ndcMax(余裕の前),[58]=8 隅の最も近い深度,[59]=8 隅 valid。
[shader("compute")] [numthreads(1,1,1)]
void TestComputeHzbProbeFromClusterBox(uint3 tid : SV_DispatchThreadID)
{
    float4x4 m = float4x4(
        asfloat(gIo[0]),  asfloat(gIo[1]),  asfloat(gIo[2]),  asfloat(gIo[3]),
        asfloat(gIo[4]),  asfloat(gIo[5]),  asfloat(gIo[6]),  asfloat(gIo[7]),
        asfloat(gIo[8]),  asfloat(gIo[9]),  asfloat(gIo[10]), asfloat(gIo[11]),
        asfloat(gIo[12]), asfloat(gIo[13]), asfloat(gIo[14]), asfloat(gIo[15]));
    const float4 sphere = float4(asfloat(gIo[16]), asfloat(gIo[17]), asfloat(gIo[18]), asfloat(gIo[19]));
    const ClusterBox box = DecodeClusterBox(sphere, uint2(gIo[20], gIo[21]), asfloat(gIo[22]));
    const float3 c0 = float3(asfloat(gIo[23]), asfloat(gIo[24]), asfloat(gIo[25]));
    const float3 c1 = float3(asfloat(gIo[26]), asfloat(gIo[27]), asfloat(gIo[28]));
    const float3 c2 = float3(asfloat(gIo[29]), asfloat(gIo[30]), asfloat(gIo[31]));
    const float3 c3 = float3(asfloat(gIo[32]), asfloat(gIo[33]), asfloat(gIo[34]));
    HzbProbeSetup s = ComputeHzbProbeFromClusterBox(box, c0, c1, c2, c3, m, 1u, gIo[36], gIo[37], gIo[38], gIo[35]);
    gIo[40] = s.proceed ? 1u : 0u;
    gIo[41] = s.reason;
    gIo[42] = asuint(s.nearestDepth);
    gIo[43] = asuint(s.uvMin.x); gIo[44] = asuint(s.uvMin.y);
    gIo[45] = asuint(s.uvMax.x); gIo[46] = asuint(s.uvMax.y);
    gIo[47] = box.valid ? 1u : 0u;
    gIo[48] = asuint(box.lo.x); gIo[49] = asuint(box.lo.y); gIo[50] = asuint(box.lo.z);
    gIo[51] = asuint(box.hi.x); gIo[52] = asuint(box.hi.y); gIo[53] = asuint(box.hi.z);
    const ProjectedPointBounds b = ProjectClusterBoxCorners(box, c0, c1, c2, c3, m);
    gIo[54] = asuint(b.ndcMin.x); gIo[55] = asuint(b.ndcMin.y);
    gIo[56] = asuint(b.ndcMax.x); gIo[57] = asuint(b.ndcMax.y);
    gIo[58] = asuint(b.nearestDepth);
    gIo[59] = b.valid ? 1u : 0u;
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
	class MeshletCullMathCpuTest : public SlangCpuTest
	{
	protected:
		static float ProjectError(const Vector3f& center, float radius, float error = 1.0f, float lodScale = 1.0f,
			const Vector3f& camera = Vector3f{ 0.0f, 0.0f, 0.0f }, const Vector3f& forward = Vector3f{ 0.0f, 0.0f, 1.0f })
		{
			std::vector<uint32_t> io(13, 0);
			io[0] = F2U(camera.GetX()); io[1] = F2U(camera.GetY()); io[2] = F2U(camera.GetZ()); io[3] = F2U(lodScale);
			io[4] = F2U(center.GetX()); io[5] = F2U(center.GetY()); io[6] = F2U(center.GetZ());
			io[7] = F2U(radius); io[8] = F2U(error);
			io[10] = F2U(forward.GetX()); io[11] = F2U(forward.GetY()); io[12] = F2U(forward.GetZ());
			EXPECT_TRUE(SlangCpuKernels::Get().Run("TestProjectClusterErrorPx", io)) << SlangCpuKernels::Get().Error();
			return U2F(io[9]);
		}
	};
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

	// 点の投影 Jacobian は lodScale*|p|/z^2。球の閉形式を写さず、点の微分から検査する。
	TEST_F(MeshletCullMathCpuTest, ProjectClusterErrorPxMatchesPointJacobianIncludingOffAxis)
	{
		const Vector3f points[]{ { 0.0f, 0.0f, 10.0f }, { 10.0f, 0.0f, 10.0f },
			{ 10.0f, 10.0f, 10.0f }, { 100.0f, 2.0f, 0.25f }, { 0.0f, 0.0f, 0.0001f } };
		for (const Vector3f& p : points)
		{
			const double x{ p.GetX() }, y{ p.GetY() }, z{ p.GetZ() };
			const double expected{ 200.0 * std::sqrt(x * x + y * y + z * z) / (z * z) };
			const float actual{ ProjectError(p, 0.0f, 2.0f, 100.0f) };
			// 数値的な球の膨張は、点でも深度が横距離より小さいほど投影上増幅される。その余裕を含む相対許容。
			const double relativeTolerance{ 1.6e-5 * (1.0 + std::sqrt(x * x + y * y) / z) };
			EXPECT_NEAR(actual, expected, expected * relativeTolerance);
			EXPECT_GE(static_cast<double>(actual), expected * (1.0 - 1.0e-6));
		}
		const float onAxis{ ProjectError({ 0.0f, 0.0f, 10.0f }, 0.0f) };
		const float offAxis{ ProjectError({ 10.0f, 0.0f, 10.0f }, 0.0f) };
		EXPECT_GT(offAxis, onAxis); // 旧 1/|p| は画面端ほど誤差が小さくなり、この検査で落ちる。
		EXPECT_LT(ProjectError({ 0.0f, 0.0f, 20.0f }, 0.0f), onAxis);

		// 平行移動・カメラ回転・非単位長の視線でも同じ投影。+X を前にした点は横4、深度10。
		const float rotated{ ProjectError({ 13.0f, 9.0f, 7.0f }, 0.0f, 1.0f, 1.0f,
			{ 3.0f, 5.0f, 7.0f }, { 4.0f, 0.0f, 0.0f }) };
		EXPECT_NEAR(rotated, std::sqrt(116.0) / 100.0, 2.0e-6);
		EXPECT_NEAR(ProjectError({ 0.0f, 0.0f, -10.0f }, 0.0f, 1.0f, 1.0f,
			{ 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, -1.0f }), onAxis, 1.0e-6f);
	}

	TEST_F(MeshletCullMathCpuTest, ProjectClusterErrorPxBoundsJacobianAcrossWholeSphere)
	{
		std::mt19937 rng{ 0x794B3201u };
		std::uniform_real_distribution<double> unit{ 0.0, 1.0 };
		// 球面上/球内の点を独立に作り、各点の Jacobian と比較する。中心角だけの補正では不足する。
		for (uint32_t sphere = 0; sphere < 192u; ++sphere)
		{
			const Vector3f center{ static_cast<float>((unit(rng) - 0.5) * 80.0),
				static_cast<float>((unit(rng) - 0.5) * 80.0), static_cast<float>(0.1 + unit(rng) * 40.0) };
			const float radius{ center.GetZ() * static_cast<float>(0.001 + unit(rng) * 0.998) };
			const float bound{ ProjectError(center, radius, 0.25f, 640.0f) };
			ASSERT_TRUE(std::isfinite(bound));
			for (uint32_t sample = 0; sample < 128u; ++sample)
			{
				const double cosAngle{ 2.0 * unit(rng) - 1.0 };
				const double sinAngle{ std::sqrt(1.0 - cosAngle * cosAngle) };
				const double azimuth{ static_cast<double>(Math::TwoPi) * unit(rng) };
				const double sampleRadius{ static_cast<double>(radius) * (sample % 2u == 0u ? 1.0 : unit(rng)) };
				const double x{ center.GetX() + sampleRadius * sinAngle * std::cos(azimuth) };
				const double y{ center.GetY() + sampleRadius * sinAngle * std::sin(azimuth) };
				const double z{ center.GetZ() + sampleRadius * cosAngle };
				const double pointError{ 160.0 * std::sqrt(x * x + y * y + z * z) / (z * z) };
				EXPECT_GE(static_cast<double>(bound) * (1.0 + 2.0e-5), pointError)
					<< "sphere=" << sphere << " sample=" << sample;
			}
		}
		// 光軸上の小球で過剰な角度拡大を入れていないことも固定する。
		const double axisBound{ 200.0 * 10.0 / (9.0 * std::sqrt(99.0)) };
		EXPECT_NEAR(ProjectError({ 0.0f, 0.0f, 10.0f }, 1.0f, 2.0f, 100.0f), axisBound, axisBound * 2.0e-5);
		// 正規化した深度と半径の差を取る旧初稿では、球の最下点の Jacobian を約 11% 下回った。
		// near の差分誤差が支配的な範囲は、数値余裕を加えた球がカメラ面に触れて無限大になる。
		const float nearRadius{ 0.999999f };
		const double nearestZ{ 1.0 - static_cast<double>(nearRadius) };
		const double nearestJacobian{ std::sqrt(1.5 * 1.5 + nearestZ * nearestZ) / (nearestZ * nearestZ) };
		EXPECT_GE(ProjectError({ 1.5f, 0.0f, 1.0f }, nearRadius), nearestJacobian);
		EXPECT_EQ(ProjectError({ 1.5f, 0.0f, 1.0f }, nearRadius), std::numeric_limits<float>::infinity());
		// 斜め視線では深度の内積自体にも相殺がある。球の深度差だけを修正しても不十分な回帰例。
		EXPECT_EQ(ProjectError({ 1000.0f, 0.0f, -999.0f }, 0.707106f, 1.0f, 1.0f,
			{ 0.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 1.0f }), std::numeric_limits<float>::infinity());
		EXPECT_EQ(ProjectError({ 1000.0f, 0.0f, -999.99994f }, 0.0f, 1.0f, 1.0f,
			{ 0.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 1.0f }), std::numeric_limits<float>::infinity());
	}

	TEST_F(MeshletCullMathCpuTest, ProjectClusterErrorPxIsMonotonicForContainingParentSphere)
	{
		std::mt19937 rng{ 0x932E118Du };
		std::uniform_real_distribution<float> unit{ 0.0f, 1.0f };
		for (uint32_t sample = 0; sample < 1024u; ++sample)
		{
			const Vector3f parentCenter{ (unit(rng) - 0.5f) * 80.0f, (unit(rng) - 0.5f) * 80.0f, 0.1f + unit(rng) * 40.0f };
			const float parentRadius{ parentCenter.GetZ() * (0.01f + unit(rng) * 0.98f) };
			const float childRadius{ parentRadius * unit(rng) };
			const float cosAngle{ 2.0f * unit(rng) - 1.0f };
			const float sinAngle{ std::sqrt((std::max)(0.0f, 1.0f - cosAngle * cosAngle)) };
			const float azimuth{ Math::TwoPi * unit(rng) };
			// 1/2 は内接、1/2 は内部。内接時の境界丸めのみ比較で 2e-5 の相対差を許す。
			const float offset{ (parentRadius - childRadius) * (sample % 2u == 0u ? 1.0f : unit(rng)) };
			const Vector3f childCenter{ parentCenter.GetX() + offset * sinAngle * std::cos(azimuth),
				parentCenter.GetY() + offset * sinAngle * std::sin(azimuth), parentCenter.GetZ() + offset * cosAngle };
			const float childError{ 0.01f + unit(rng) };
			const float parentError{ childError + (sample % 3u == 0u ? 0.0f : unit(rng)) };
			const float parentPx{ ProjectError(parentCenter, parentRadius, parentError, 640.0f) };
			const float childPx{ ProjectError(childCenter, childRadius, childError, 640.0f) };
			ASSERT_TRUE(std::isfinite(parentPx) && std::isfinite(childPx));
			EXPECT_GE(parentPx * (1.0f + 2.0e-5f), childPx) << "sample=" << sample;
		}
	}

	TEST_F(MeshletCullMathCpuTest, ProjectClusterErrorPxKeepsZeroErrorAndRejectsUnboundedProjection)
	{
		const float infinity{ std::numeric_limits<float>::infinity() };
		const float nan{ std::numeric_limits<float>::quiet_NaN() };
		for (const Vector3f& center : { Vector3f{ 0.0f, 0.0f, 0.0f }, Vector3f{ 5.0f, 0.0f, -10.0f },
			Vector3f{ 0.0f, 0.0f, 1.0f }, Vector3f{ 0.0f, 0.0f, 0.5f } })
		{
			EXPECT_EQ(ProjectError(center, 1.0f), infinity);
			EXPECT_EQ(ProjectError(center, 1.0f, 0.0f), 0.0f);
			EXPECT_EQ(ProjectError(center, 1.0f, 1.0f, 0.0f), 0.0f);
		}
		EXPECT_EQ(ProjectError({ 0.0f, 0.0f, 0.0f }, 0.0f), infinity);
		EXPECT_EQ(ProjectError({ 0.0f, 0.0f, 10.0f }, -1.0f), infinity);
		EXPECT_EQ(ProjectError({ nan, 0.0f, 10.0f }, 1.0f), infinity);
		EXPECT_EQ(ProjectError({ 0.0f, 0.0f, 10.0f }, infinity), infinity);
		EXPECT_EQ(ProjectError({ 0.0f, 0.0f, 10.0f }, 0.0f, nan), infinity);
		EXPECT_EQ(ProjectError({ 0.0f, 0.0f, 10.0f }, 0.0f, 1.0f, 1.0f,
			{ 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f }), infinity);
		const float rootError{ ProjectError({ 10.0f, 0.0f, 10.0f }, 1.0f, (std::numeric_limits<float>::max)(), 640.0f) };
		EXPECT_EQ(rootError, infinity); // FLT_MAX 親の積が overflow しても NaN にしない。
		// 大きな有限座標を二乗して overflow させない。
		const float distant{ ProjectError({ 1.0e30f, 0.0f, 1.0e30f }, 0.0f, 1.0e30f) };
		EXPECT_NEAR(distant, std::sqrt(2.0), 2.5e-5);
	}

	TEST_F(MeshletCullMathCpuTest, ProjectClusterErrorOrthoPxRemainsDistanceIndependent)
	{
		std::vector<uint32_t> io{ F2U(32.0f), F2U(0.125f), 0u };
		ASSERT_TRUE(SlangCpuKernels::Get().Run("TestProjectClusterErrorOrthoPx", io)) << SlangCpuKernels::Get().Error();
		EXPECT_EQ(U2F(io[2]), 4.0f);
		io[1] = F2U(0.0f);
		ASSERT_TRUE(SlangCpuKernels::Get().Run("TestProjectClusterErrorOrthoPx", io)) << SlangCpuKernels::Get().Error();
		EXPECT_EQ(U2F(io[2]), 0.0f);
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

	// 遮蔽の判定の矩形の 2 つの bit(主ビューの既定 On。MeshletCookQuality.md §28。occlusionMinHzbTexels の上位 2 bit で運ぶ):
	// - kHzbProbeExactSphere: 球の画面の矩形を接線から厳密に求める = 8 隅の矩形の内側で、球の表面の点の投影を全部含む。
	// - kHzbProbeClampToScreen: 画面に一部かかる球を、画面の中の部分で判定する(全部が外なら従来どおり reason 4)。
	// どちらの bit も粗さの閾値(下位 bit)を変えない。
	TEST_F(MeshletCullMathCpuTest, ComputeHzbProbeExactSphereAndClampToScreen)
	{
		const Matrix44f viewProj{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 16.0f / 9.0f, 0.1f) };
		constexpr uint32_t kClamp{ 0x80000000u };
		constexpr uint32_t kExact{ 0x40000000u };
		struct Probe { bool proceed; uint32_t reason; float uvMin[2]; float uvMax[2]; };
		const auto probe{ [&](float cx, float cy, float cz, float radius, uint32_t minTexels, uint32_t hzbDim = 1024, uint32_t mips = 11) -> Probe
		{
			std::vector<uint32_t> io(39, 0);
			float m[16];
			std::memcpy(m, &viewProj, sizeof(m));
			for (int32_t r = 0; r < 4; ++r)
			{
				for (int32_t c = 0; c < 4; ++c) { io[r * 4 + c] = F2U(m[c * 4 + r]); }
			}
			io[16] = F2U(cx); io[17] = F2U(cy); io[18] = F2U(cz); io[19] = F2U(radius);
			io[20] = 1u; io[21] = hzbDim; io[22] = hzbDim; io[23] = mips; io[24] = minTexels;
			EXPECT_TRUE(SlangCpuKernels::Get().Run("TestComputeHzbProbe", io)) << SlangCpuKernels::Get().Error();
			return Probe{ io[25] != 0, io[26], { U2F(io[29]), U2F(io[30]) }, { U2F(io[31]), U2F(io[32]) } };
		} };
		const auto uvOf{ [&](float x, float y, float z, float& u, float& v)
		{
			const Vector4f clip{ viewProj * Vector4f{ x, y, z, 1.0f } };
			u = clip.GetX() / clip.GetW() * 0.5f + 0.5f;
			v = -clip.GetY() / clip.GetW() * 0.5f + 0.5f;
		} };
		struct Sphere { float x, y, z, r; };
		// 後ろの 2 つ = 遠くの小さな球(半径 ÷ 距離が 1e-4 程度。素朴な判別式 B² − AC は桁落ちで根が潰れ、球を包まなくなる)。
		const Sphere spheres[]{ { 0.0f, 0.0f, -10.0f, 1.0f }, { 2.0f, 1.0f, -12.0f, 1.2f }, { -5.0f, 1.0f, -12.0f, 1.5f }, { 1.0f, -1.5f, -6.0f, 0.8f },
			{ 300.0f, 20.0f, -600.0f, 0.05f }, { -50.0f, -30.0f, -900.0f, 0.08f } };
		for (const Sphere& sp : spheres)
		{
			const Probe corners{ probe(sp.x, sp.y, sp.z, sp.r, 1u) };
			const Probe exact{ probe(sp.x, sp.y, sp.z, sp.r, 1u | kExact) };
			ASSERT_TRUE(corners.proceed) << corners.reason;
			ASSERT_TRUE(exact.proceed) << exact.reason;
			float area[2]{ 1.0f, 1.0f };
			for (int32_t k = 0; k < 2; ++k)
			{
				EXPECT_GE(exact.uvMin[k], corners.uvMin[k] - 1e-5f) << "厳密な矩形は 8 隅の矩形の内側";
				EXPECT_LE(exact.uvMax[k], corners.uvMax[k] + 1e-5f);
				area[0] *= corners.uvMax[k] - corners.uvMin[k];
				area[1] *= exact.uvMax[k] - exact.uvMin[k];
			}
			if (sp.r > -sp.z * 1e-3f) // 遠くの小さな球は丸めの余裕の方が大きいので、狭さは比べない(包むことだけ確かめる)
			{
				EXPECT_LT(area[1], area[0] * 0.9f) << "厳密な矩形は 8 隅の矩形より狭い(立方体の手前の面の投影は球より大きい)";
			}
			// 球の表面の点(緯度経度の格子)の投影は全部、厳密な矩形の中。
			for (int32_t i = 0; i <= 24; ++i)
			{
				for (int32_t j = 0; j < 48; ++j)
				{
					const float th{ Math::Pi * static_cast<float>(i) / 24.0f };
					const float ph{ Math::TwoPi * static_cast<float>(j) / 48.0f };
					float u, v;
					uvOf(sp.x + sp.r * std::sin(th) * std::cos(ph), sp.y + sp.r * std::sin(th) * std::sin(ph), sp.z + sp.r * std::cos(th), u, v);
					EXPECT_GE(u, exact.uvMin[0] - 1e-5f);
					EXPECT_LE(u, exact.uvMax[0] + 1e-5f);
					EXPECT_GE(v, exact.uvMin[1] - 1e-5f);
					EXPECT_LE(v, exact.uvMax[1] + 1e-5f);
				}
			}
		}
		// 画面の左の縁にかかる球: 従来は reason 4(判定しない)、ClampToScreen は画面の中の部分で判定する。
		{
			const Probe plain{ probe(-10.5f, 0.0f, -10.0f, 1.0f, 1u) };
			EXPECT_FALSE(plain.proceed);
			EXPECT_EQ(plain.reason, 4u);
			const Probe clamped{ probe(-10.5f, 0.0f, -10.0f, 1.0f, 1u | kClamp) };
			ASSERT_TRUE(clamped.proceed);
			EXPECT_EQ(clamped.reason, 0u);
			EXPECT_EQ(clamped.uvMin[0], 0.0f);
			EXPECT_GT(clamped.uvMax[0], 0.0f);
			EXPECT_LE(clamped.uvMax[0], 1.0f);
		}
		// 全部が画面の外: ClampToScreen でも判定しない(保守的に可視)。
		{
			const Probe out{ probe(-40.0f, 0.0f, -10.0f, 1.0f, 1u | kClamp | kExact) };
			EXPECT_FALSE(out.proceed);
			EXPECT_EQ(out.reason, 4u);
		}
		// 上位 bit は粗さの閾値を変えない(32 = 8×8 の HZB では粗すぎ = reason 5)。
		{
			const Probe coarse{ probe(0.0f, 0.0f, -10.0f, 1.0f, 32u | kClamp | kExact, 8u, 4u) };
			EXPECT_FALSE(coarse.proceed);
			EXPECT_EQ(coarse.reason, 5u);
			const Probe fine{ probe(0.0f, 0.0f, -10.0f, 1.0f, 1u | kClamp | kExact, 8u, 4u) };
			EXPECT_TRUE(fine.proceed);
		}
	}

	// 判定で読むテクセルの 1 辺の上限(occlusionMinHzbTexels の bit 24..29 = r.VisBuffer.Occlusion.ProbeTexels。MeshletCookQuality.md §31):
	// - 0 = 従来(テクセルの範囲は 1 辺 4 以内)。N >= 2 = 範囲は 1 辺 N 以内で、1 段細かい mip では N を超える(mip 0 を除く)= 最も細かい mip。
	// - 範囲は矩形を覆う(texelMin/Max = 矩形の端の floor)。矩形(uv)と粗さの閾値は bit で変わらない。
	TEST_F(MeshletCullMathCpuTest, ComputeHzbProbeTexelSpanBits)
	{
		const Matrix44f viewProj{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 16.0f / 9.0f, 0.1f) };
		constexpr uint32_t kExact{ 0x40000000u };
		struct Probe { bool proceed; uint32_t reason; uint32_t mip; float uvMin[2]; float uvMax[2]; int32_t tMin[2]; int32_t tMax[2]; uint32_t mipSize[2]; };
		const auto probe{ [&](float cx, float cy, float cz, float radius, uint32_t flags, uint32_t hzbW, uint32_t hzbH, uint32_t mips) -> Probe
		{
			std::vector<uint32_t> io(39, 0);
			float m[16];
			std::memcpy(m, &viewProj, sizeof(m));
			for (int32_t r = 0; r < 4; ++r)
			{
				for (int32_t c = 0; c < 4; ++c) { io[r * 4 + c] = F2U(m[c * 4 + r]); }
			}
			io[16] = F2U(cx); io[17] = F2U(cy); io[18] = F2U(cz); io[19] = F2U(radius);
			io[20] = 1u; io[21] = hzbW; io[22] = hzbH; io[23] = mips; io[24] = flags;
			EXPECT_TRUE(SlangCpuKernels::Get().Run("TestComputeHzbProbe", io)) << SlangCpuKernels::Get().Error();
			return Probe{ io[25] != 0, io[26], io[28], { U2F(io[29]), U2F(io[30]) }, { U2F(io[31]), U2F(io[32]) },
				{ static_cast<int32_t>(io[33]), static_cast<int32_t>(io[34]) }, { static_cast<int32_t>(io[35]), static_cast<int32_t>(io[36]) },
				{ io[37], io[38] } };
		} };
		std::mt19937 rng{ 31u };
		std::uniform_real_distribution<float> unit{ 0.0f, 1.0f };
		uint32_t checked{ 0 };
		for (int32_t i = 0; i < 300; ++i)
		{
			const float z{ -(2.0f + 200.0f * unit(rng) * unit(rng)) };
			const float x{ (unit(rng) * 1.6f - 0.8f) * -z };
			const float y{ (unit(rng) * 0.9f - 0.45f) * -z };
			const float r{ -z * (0.001f + 0.08f * unit(rng) * unit(rng)) };
			const Probe legacy{ probe(x, y, z, r, 1u | kExact, 1024, 1024, 11) };
			if (!legacy.proceed)
			{
				continue;
			}
			++checked;
			for (int32_t k = 0; k < 2; ++k)
			{
				EXPECT_LE(legacy.tMax[k] - legacy.tMin[k] + 1, 4) << "従来の範囲は 1 辺 4 以内";
			}
			for (const uint32_t span : { 2u, 4u, 8u, 16u, 32u })
			{
				const Probe p{ probe(x, y, z, r, 1u | kExact | (span << 24), 1024, 1024, 11) };
				ASSERT_TRUE(p.proceed);
				EXPECT_EQ(p.reason, 0u);
				if (span >= 4u)
				{
					EXPECT_LE(p.mip, legacy.mip) << "上限が 4 以上なら従来より粗くならない";
				}
				for (int32_t k = 0; k < 2; ++k)
				{
					EXPECT_EQ(p.uvMin[k], legacy.uvMin[k]) << "矩形は bit で変わらない";
					EXPECT_EQ(p.uvMax[k], legacy.uvMax[k]);
					EXPECT_LE(p.tMax[k] - p.tMin[k] + 1, static_cast<int32_t>(span)) << "範囲は 1 辺 span 以内";
					// 範囲は矩形を覆う(端の floor。画面の中に収まる矩形なのでクランプは右と下の端だけ)。
					EXPECT_EQ(p.tMin[k], static_cast<int32_t>(std::floor(p.uvMin[k] * static_cast<float>(p.mipSize[k]))));
					EXPECT_EQ(p.tMax[k], (std::min)(static_cast<int32_t>(std::floor(p.uvMax[k] * static_cast<float>(p.mipSize[k]))),
						static_cast<int32_t>(p.mipSize[k]) - 1));
				}
				if (p.mip > 0)
				{
					// 最も細かい: 1 段細かい mip では、どちらかの辺が span を超える。
					const float finer{ static_cast<float>(1024u >> (p.mip - 1)) };
					const int32_t fx{ static_cast<int32_t>(p.uvMax[0] * finer) - static_cast<int32_t>(p.uvMin[0] * finer) };
					const int32_t fy{ static_cast<int32_t>(p.uvMax[1] * finer) - static_cast<int32_t>(p.uvMin[1] * finer) };
					EXPECT_TRUE(fx >= static_cast<int32_t>(span) || fy >= static_cast<int32_t>(span)) << "1 段細かい mip でも span 以内なのに下げていない";
				}
			}
		}
		EXPECT_GT(checked, 200u);
		// 粗さの閾値(下位 bit)は span の bit で変わらない(32 = 8×8 の HZB では粗すぎ = reason 5)。
		{
			const Probe coarse{ probe(0.0f, 0.0f, -10.0f, 1.0f, 32u | kExact | (16u << 24), 8u, 8u, 4u) };
			EXPECT_FALSE(coarse.proceed);
			EXPECT_EQ(coarse.reason, 5u);
		}
	}

	// 点の集合(クラスタの頂点)の矩形の判定(r.VisBuffer.Occlusion.VertexRefine。MeshletCookQuality.md §31):
	// - 矩形は全部の点の投影を Hi-Z の 1 テクセル(TAA のジッタの分)だけ外へ広げて含み、点を包む球の厳密な矩形をその分より大きくは超えない。
	// - 最も近い深度は点の深度の最大より 2^-10 の相対だけ手前(自分の書いた深度より奥と判定しない余裕)で、球の最近点より奥。
	// - カメラの後ろの点があれば判定しない(reason 3)。ClampToScreen の bit は球と同じに効く。
	TEST_F(MeshletCullMathCpuTest, ComputeHzbProbeFromPointBoundsContainsPointsAndNearestDepth)
	{
		const Matrix44f viewProj{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 16.0f / 9.0f, 0.1f) };
		constexpr uint32_t kClamp{ 0x80000000u };
		constexpr uint32_t kExact{ 0x40000000u };
		struct Pt { float x, y, z; };
		struct Probe { bool proceed; uint32_t reason; float nearestDepth; float uvMin[2]; float uvMax[2]; };
		float m[16];
		std::memcpy(m, &viewProj, sizeof(m));
		const auto packMatrix{ [&](std::vector<uint32_t>& io)
		{
			for (int32_t r = 0; r < 4; ++r)
			{
				for (int32_t c = 0; c < 4; ++c) { io[r * 4 + c] = F2U(m[c * 4 + r]); }
			}
		} };
		const auto pointsProbe{ [&](const std::vector<Pt>& pts, uint32_t flags) -> Probe
		{
			std::vector<uint32_t> io(84, 0);
			packMatrix(io);
			io[16] = static_cast<uint32_t>(pts.size());
			for (size_t i = 0; i < pts.size(); ++i)
			{
				io[17 + i * 3] = F2U(pts[i].x); io[18 + i * 3] = F2U(pts[i].y); io[19 + i * 3] = F2U(pts[i].z);
			}
			io[65] = flags; io[66] = 1024; io[67] = 1024; io[68] = 11;
			EXPECT_TRUE(SlangCpuKernels::Get().Run("TestComputeHzbProbeFromPoints", io)) << SlangCpuKernels::Get().Error();
			return Probe{ io[70] != 0, io[71], U2F(io[72]), { U2F(io[74]), U2F(io[75]) }, { U2F(io[76]), U2F(io[77]) } };
		} };
		const auto sphereProbe{ [&](float cx, float cy, float cz, float radius, uint32_t flags) -> Probe
		{
			std::vector<uint32_t> io(39, 0);
			packMatrix(io);
			io[16] = F2U(cx); io[17] = F2U(cy); io[18] = F2U(cz); io[19] = F2U(radius);
			io[20] = 1u; io[21] = 1024; io[22] = 1024; io[23] = 11; io[24] = flags;
			EXPECT_TRUE(SlangCpuKernels::Get().Run("TestComputeHzbProbe", io)) << SlangCpuKernels::Get().Error();
			return Probe{ io[25] != 0, io[26], U2F(io[27]), { U2F(io[29]), U2F(io[30]) }, { U2F(io[31]), U2F(io[32]) } };
		} };
		std::mt19937 rng{ 7u };
		std::uniform_real_distribution<float> unit{ 0.0f, 1.0f };
		for (int32_t c = 0; c < 200; ++c)
		{
			const float z{ -(1.0f + 100.0f * unit(rng) * unit(rng)) };
			const float cx{ (unit(rng) * 1.4f - 0.7f) * -z };
			const float cy{ (unit(rng) * 0.8f - 0.4f) * -z };
			const float size{ -z * (0.002f + 0.1f * unit(rng)) };
			std::vector<Pt> pts;
			for (int32_t i = 0; i < 12; ++i)
			{
				// 板状の点群(クラスタは平らなことが多い = 球より矩形・深度とも狭い)。
				pts.push_back({ cx + size * (unit(rng) - 0.5f), cy + size * (unit(rng) - 0.5f), z + 0.1f * size * (unit(rng) - 0.5f) });
			}
			const Probe p{ pointsProbe(pts, 1u | kExact) };
			ASSERT_TRUE(p.proceed) << p.reason;
			float maxDepth{ 0.0f };
			float radius{ 0.0f };
			constexpr float kTexel{ 1.0f / 1024.0f }; // Hi-Z の mip 0 の 1 テクセル(uv)
			for (const Pt& q : pts)
			{
				const Vector4f clip{ viewProj * Vector4f{ q.x, q.y, q.z, 1.0f } };
				const float u{ clip.GetX() / clip.GetW() * 0.5f + 0.5f };
				const float v{ -clip.GetY() / clip.GetW() * 0.5f + 0.5f };
				EXPECT_GE(u - kTexel * 0.99f, p.uvMin[0]) << "矩形にジッタの余裕(1 テクセル)が無い";
				EXPECT_LE(u + kTexel * 0.99f, p.uvMax[0]);
				EXPECT_GE(v - kTexel * 0.99f, p.uvMin[1]);
				EXPECT_LE(v + kTexel * 0.99f, p.uvMax[1]);
				maxDepth = (std::max)(maxDepth, clip.GetZ() / clip.GetW());
				radius = (std::max)(radius, std::sqrt((q.x - cx) * (q.x - cx) + (q.y - cy) * (q.y - cy) + (q.z - z) * (q.z - z)));
			}
			EXPECT_GE(p.nearestDepth, maxDepth * (1.0f + 0.5f / 1024.0f)) << "最も近い深度に手前への余裕が無い";
			EXPECT_LE(p.nearestDepth, maxDepth * (1.0f + 2.0f / 1024.0f));
			const Probe sphere{ sphereProbe(cx, cy, z, radius, 1u | kExact) };
			ASSERT_TRUE(sphere.proceed);
			EXPECT_LE(p.nearestDepth, sphere.nearestDepth) << "点の最近点は球の最近点より奥(または同じ)";
			for (int32_t k = 0; k < 2; ++k)
			{
				EXPECT_GE(p.uvMin[k], sphere.uvMin[k] - kTexel * 1.01f - 1e-5f) << "点の矩形は球の矩形をジッタの余裕より大きく超えない";
				EXPECT_LE(p.uvMax[k], sphere.uvMax[k] + kTexel * 1.01f + 1e-5f);
			}
		}
		// カメラの後ろの点が 1 つでもあれば判定しない。
		{
			const Probe behind{ pointsProbe({ { 0.0f, 0.0f, -5.0f }, { 0.0f, 0.5f, 1.0f } }, 1u | kExact) };
			EXPECT_FALSE(behind.proceed);
			EXPECT_EQ(behind.reason, 3u);
		}
		// 画面の左の縁にかかる点群: bit なしは reason 4、ClampToScreen は画面の中の部分で判定する。
		{
			const std::vector<Pt> edge{ { -10.5f, 0.0f, -10.0f }, { -9.0f, 0.5f, -10.0f }, { -9.5f, -0.5f, -10.5f } };
			const Probe plain{ pointsProbe(edge, 1u | kExact) };
			EXPECT_FALSE(plain.proceed);
			EXPECT_EQ(plain.reason, 4u);
			const Probe clamped{ pointsProbe(edge, 1u | kExact | kClamp) };
			ASSERT_TRUE(clamped.proceed);
			EXPECT_EQ(clamped.uvMin[0], 0.0f);
			EXPECT_GT(clamped.uvMax[0], 0.0f);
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

	// 正射影メインビューでの遮蔽の矩形の 2 つの bit(MeshletCookQuality.md §28。主ビューは投影によらず両方の bit を立てる):
	// - kHzbProbeExactSphere は透視の式なので正射影の版では使わない(8 隅の矩形のまま = bit の有無で矩形・深度が同じ。
	//   軸に沿った正射影では 8 隅の矩形が球の厳密な矩形と一致する)。
	// - kHzbProbeClampToScreen は共通の尾部で効く(画面の縁の球は画面の中の部分で判定・全部が外なら reason 4)。
	// - どちらの bit も粗さの閾値を変えない。
	TEST_F(MeshletCullMathCpuTest, ComputeHzbProbeOrthoReverseZWithScreenClampAndExactSphereBits)
	{
		// ComputeHzbProbeOrthoReverseZUsesMaxCornerDepth と同じ行列: ndc.x = x/2, ndc.y = y/2, z' = (5 - z)/10。
		const float rows[16]{
			0.5f, 0.0f, 0.0f, 0.0f,
			0.0f, 0.5f, 0.0f, 0.0f,
			0.0f, 0.0f, -0.1f, 0.5f,
			0.0f, 0.0f, 0.0f, 1.0f };
		constexpr uint32_t kClamp{ 0x80000000u };
		constexpr uint32_t kExact{ 0x40000000u };
		struct Probe { bool proceed; uint32_t reason; float nearestDepth; uint32_t mip; float uvMin[2]; float uvMax[2]; };
		const auto probe{ [&](float cx, float cy, float cz, float radius, uint32_t hzbDim, uint32_t mipCount, uint32_t minTexels) -> Probe
		{
			std::vector<uint32_t> io(39, 0);
			for (int32_t i = 0; i < 16; ++i) { io[i] = F2U(rows[i]); }
			io[16] = F2U(cx); io[17] = F2U(cy); io[18] = F2U(cz); io[19] = F2U(radius);
			io[20] = 1u; io[21] = hzbDim; io[22] = hzbDim; io[23] = mipCount; io[24] = minTexels;
			EXPECT_TRUE(SlangCpuKernels::Get().Run("TestComputeHzbProbeOrthoReverseZ", io)) << SlangCpuKernels::Get().Error();
			return Probe{ io[25] != 0, io[26], U2F(io[27]), io[28], { U2F(io[29]), U2F(io[30]) }, { U2F(io[31]), U2F(io[32]) } };
		} };

		// 画面の中の球: ExactSphere の bit の有無で矩形・深度・mip が同じで、矩形は球(中心 ± 半径)とちょうど一致する。
		{
			const Probe plain{ probe(0.6f, -0.4f, 0.5f, 0.25f, 64, 6, 1u) };
			const Probe bits{ probe(0.6f, -0.4f, 0.5f, 0.25f, 64, 6, 1u | kExact | kClamp) };
			ASSERT_TRUE(plain.proceed);
			ASSERT_TRUE(bits.proceed);
			EXPECT_EQ(bits.nearestDepth, plain.nearestDepth);
			EXPECT_EQ(bits.mip, plain.mip);
			for (int32_t k = 0; k < 2; ++k)
			{
				EXPECT_EQ(bits.uvMin[k], plain.uvMin[k]);
				EXPECT_EQ(bits.uvMax[k], plain.uvMax[k]);
			}
			// u = x/4 + 0.5、v = -y/4 + 0.5。
			EXPECT_NEAR(plain.uvMin[0], (0.6f - 0.25f) / 4.0f + 0.5f, 1e-6f);
			EXPECT_NEAR(plain.uvMax[0], (0.6f + 0.25f) / 4.0f + 0.5f, 1e-6f);
			EXPECT_NEAR(plain.uvMin[1], -(-0.4f + 0.25f) / 4.0f + 0.5f, 1e-6f);
			EXPECT_NEAR(plain.uvMax[1], -(-0.4f - 0.25f) / 4.0f + 0.5f, 1e-6f);
		}
		// 画面の左の縁(x = -2)にかかる球: bit なしは reason 4、ClampToScreen は画面の中の部分で判定する。
		{
			const Probe plain{ probe(-2.0f, 0.0f, 0.5f, 0.25f, 64, 6, 1u | kExact) };
			EXPECT_FALSE(plain.proceed);
			EXPECT_EQ(plain.reason, 4u);
			const Probe clamped{ probe(-2.0f, 0.0f, 0.5f, 0.25f, 64, 6, 1u | kClamp | kExact) };
			ASSERT_TRUE(clamped.proceed);
			EXPECT_EQ(clamped.reason, 0u);
			EXPECT_EQ(clamped.uvMin[0], 0.0f);
			EXPECT_NEAR(clamped.uvMax[0], 0.25f / 4.0f, 1e-6f);
			EXPECT_NEAR(clamped.nearestDepth, (5.0f - (0.5f - 0.25f)) / 10.0f, 1e-5f) << "深度は clamp で変わらない";
		}
		// 全部が画面の外: ClampToScreen でも判定しない(保守的に可視)。
		{
			const Probe out{ probe(-3.0f, 0.0f, 0.5f, 0.25f, 64, 6, 1u | kClamp | kExact) };
			EXPECT_FALSE(out.proceed);
			EXPECT_EQ(out.reason, 4u);
		}
		// 上位 bit は粗さの閾値を変えない(32 = 8×8 の HZB では粗すぎ = reason 5)。
		{
			const Probe coarse{ probe(0.0f, 0.0f, 0.5f, 1.9f, 8, 4, 32u | kClamp | kExact) };
			EXPECT_FALSE(coarse.proceed);
			EXPECT_EQ(coarse.reason, 5u);
			const Probe fine{ probe(0.0f, 0.0f, 0.5f, 1.9f, 8, 4, 1u | kClamp | kExact) };
			EXPECT_TRUE(fine.proceed);
		}
	}

	// 正射影メインビューでの読むテクセルの 1 辺の上限(bit 24..29 = r.VisBuffer.Occlusion.ProbeTexels。既定 4。MeshletCookQuality.md §31):
	// mip の選び方は透視と共通の尾部(FinishHzbProbeRect = UV の矩形の大きさだけで選ぶ)なので、正射影でも
	// - 矩形(uv)・最近点の深度は bit で変わらない(正射影の 8 隅の矩形のまま)。
	// - 範囲は 1 辺 span 以内で矩形を覆い、上限 4 以上なら従来より粗くならず、1 段細かい mip では span を超える(= 最も細かい mip)。
	// - 粗さの閾値(下位 bit)は span の bit で変わらない。
	TEST_F(MeshletCullMathCpuTest, ComputeHzbProbeOrthoReverseZTexelSpanBits)
	{
		// ComputeHzbProbeOrthoReverseZUsesMaxCornerDepth と同じ行列: ndc.x = x/2, ndc.y = y/2, z' = (5 - z)/10。
		const float rows[16]{
			0.5f, 0.0f, 0.0f, 0.0f,
			0.0f, 0.5f, 0.0f, 0.0f,
			0.0f, 0.0f, -0.1f, 0.5f,
			0.0f, 0.0f, 0.0f, 1.0f };
		constexpr uint32_t kClamp{ 0x80000000u };
		constexpr uint32_t kExact{ 0x40000000u };
		struct Probe { bool proceed; uint32_t reason; float nearestDepth; uint32_t mip; float uvMin[2]; float uvMax[2]; int32_t tMin[2]; int32_t tMax[2]; uint32_t mipSize[2]; };
		const auto probe{ [&](float cx, float cy, float cz, float radius, uint32_t flags, uint32_t hzbDim, uint32_t mips) -> Probe
		{
			std::vector<uint32_t> io(39, 0);
			for (int32_t i = 0; i < 16; ++i) { io[i] = F2U(rows[i]); }
			io[16] = F2U(cx); io[17] = F2U(cy); io[18] = F2U(cz); io[19] = F2U(radius);
			io[20] = 1u; io[21] = hzbDim; io[22] = hzbDim; io[23] = mips; io[24] = flags;
			EXPECT_TRUE(SlangCpuKernels::Get().Run("TestComputeHzbProbeOrthoReverseZ", io)) << SlangCpuKernels::Get().Error();
			return Probe{ io[25] != 0, io[26], U2F(io[27]), io[28], { U2F(io[29]), U2F(io[30]) }, { U2F(io[31]), U2F(io[32]) },
				{ static_cast<int32_t>(io[33]), static_cast<int32_t>(io[34]) }, { static_cast<int32_t>(io[35]), static_cast<int32_t>(io[36]) },
				{ io[37], io[38] } };
		} };
		std::mt19937 rng{ 47u };
		std::uniform_real_distribution<float> unit{ 0.0f, 1.0f };
		uint32_t checked{ 0 };
		uint32_t finer{ 0 };
		for (int32_t i = 0; i < 300; ++i)
		{
			const float x{ unit(rng) * 3.4f - 1.7f };
			const float y{ unit(rng) * 3.4f - 1.7f };
			const float z{ unit(rng) * 8.0f - 4.0f };
			const float r{ 0.001f + 0.3f * unit(rng) * unit(rng) };
			const uint32_t baseFlags{ 1u | kClamp | kExact };
			const Probe legacy{ probe(x, y, z, r, baseFlags, 1024, 11) };
			if (!legacy.proceed)
			{
				continue;
			}
			++checked;
			for (const uint32_t span : { 2u, 4u, 8u, 16u })
			{
				const Probe p{ probe(x, y, z, r, baseFlags | (span << 24), 1024, 11) };
				ASSERT_TRUE(p.proceed);
				EXPECT_EQ(p.reason, 0u);
				EXPECT_EQ(p.nearestDepth, legacy.nearestDepth) << "最近点の深度は bit で変わらない";
				if (span >= 4u)
				{
					EXPECT_LE(p.mip, legacy.mip) << "上限が 4 以上なら従来より粗くならない";
				}
				if (span == 4u && p.mip < legacy.mip)
				{
					++finer;
				}
				for (int32_t k = 0; k < 2; ++k)
				{
					EXPECT_EQ(p.uvMin[k], legacy.uvMin[k]) << "矩形は bit で変わらない";
					EXPECT_EQ(p.uvMax[k], legacy.uvMax[k]);
					EXPECT_LE(p.tMax[k] - p.tMin[k] + 1, static_cast<int32_t>(span)) << "範囲は 1 辺 span 以内";
					EXPECT_EQ(p.tMin[k], (std::min)(static_cast<int32_t>(std::floor(p.uvMin[k] * static_cast<float>(p.mipSize[k]))),
						static_cast<int32_t>(p.mipSize[k]) - 1));
					EXPECT_EQ(p.tMax[k], (std::min)(static_cast<int32_t>(std::floor(p.uvMax[k] * static_cast<float>(p.mipSize[k]))),
						static_cast<int32_t>(p.mipSize[k]) - 1));
				}
				if (p.mip > 0)
				{
					const float finerSize{ static_cast<float>(1024u >> (p.mip - 1)) };
					const int32_t fx{ static_cast<int32_t>(p.uvMax[0] * finerSize) - static_cast<int32_t>(p.uvMin[0] * finerSize) };
					const int32_t fy{ static_cast<int32_t>(p.uvMax[1] * finerSize) - static_cast<int32_t>(p.uvMin[1] * finerSize) };
					EXPECT_TRUE(fx >= static_cast<int32_t>(span) || fy >= static_cast<int32_t>(span)) << "1 段細かい mip でも span 以内なのに下げていない";
				}
			}
		}
		EXPECT_GT(checked, 200u);
		EXPECT_GT(finer, 0u) << "上限 4 で従来より細かい mip を選ぶ球が無い(この主張の空振り)";
		// 粗さの閾値は span の bit で変わらない(32 = 8×8 の HZB では粗すぎ = reason 5)。
		{
			const Probe coarse{ probe(0.0f, 0.0f, 0.5f, 1.9f, 32u | kClamp | (4u << 24), 8, 4) };
			EXPECT_FALSE(coarse.proceed);
			EXPECT_EQ(coarse.reason, 5u);
		}
	}

	// クラスタの遮蔽の箱(r.VisBuffer.Occlusion.ClusterBox。RenderPipeline.md §2-1-h)。cook の箱(BuildMeshletOcclusionBox)を
	// シェーダの DecodeClusterBox → ProjectClusterBoxCorners → ComputeHzbProbeFromClusterBox に通し、クラスタの頂点(箱の中の点)の投影を
	// double で独立に計算して比べる: 8 隅の矩形(余裕の前)と判定の UV の矩形が全頂点を含み、最も近い深度(reverse-Z の最大)が全頂点の深度以上。
	// 変換は回転 × 軸ごとの非一様スケール(符号で鏡映)× せん断 + 平行移動。透視(reverse-Z 無限遠)と正射影(reverse-Z)。原点から遠い細い箱も含む。
	namespace
	{
		struct ClusterBoxCase final
		{
			std::vector<uint32_t> io;
			bool ok{ false };
		};

		// 行列 P(Matrix44f。メモリは列優先)の (r, c)。
		[[nodiscard]] double MatAt(const Matrix44f& p, const int32_t r, const int32_t c)
		{
			float m[16];
			std::memcpy(m, &p, sizeof(m));
			return static_cast<double>(m[c * 4 + r]);
		}

		[[nodiscard]] ClusterBoxCase RunClusterBox(const Matrix44f& viewProj, const float sphere[4], const MeshletOcclusionBox& box, const float slack,
			const float columns[12], const uint32_t flags, const uint32_t hzbW, const uint32_t hzbH, const uint32_t mipCount)
		{
			ClusterBoxCase result{};
			result.io.assign(60, 0u);
			for (int32_t r = 0; r < 4; ++r)
			{
				for (int32_t c = 0; c < 4; ++c) { result.io[r * 4 + c] = F2U(static_cast<float>(MatAt(viewProj, r, c))); }
			}
			for (int32_t i = 0; i < 4; ++i) { result.io[16 + i] = F2U(sphere[i]); }
			result.io[20] = box.minXyzMaxX;
			result.io[21] = box.maxYz;
			result.io[22] = F2U(slack);
			for (int32_t i = 0; i < 12; ++i) { result.io[23 + i] = F2U(columns[i]); }
			result.io[35] = flags;
			result.io[36] = hzbW;
			result.io[37] = hzbH;
			result.io[38] = mipCount;
			result.ok = SlangCpuKernels::Get().Run("TestComputeHzbProbeFromClusterBox", result.io);
			return result;
		}
	}

	TEST_F(MeshletCullMathCpuTest, ClusterBoxCornersContainVerticesAndNearestDepth)
	{
		const Matrix44f perspective{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 16.0f / 9.0f, 0.1f) };
		const Matrix44f orthographic{ Matrix44f::OrthographicReverseRh(40.0f, 22.5f, 0.1f, 600.0f) };
		std::mt19937 rng{ 20261015u };
		std::uniform_real_distribution<double> unit{ -1.0, 1.0 };
		for (const bool ortho : { false, true })
		{
			const Matrix44f& viewProj{ ortho ? orthographic : perspective };
			uint32_t judged{ 0 };
			uint32_t mirrored{ 0 };
			uint32_t nonUniform{ 0 };
			uint32_t farThin{ 0 };
			for (uint32_t trial = 0; trial < 400; ++trial)
			{
				// クラスタの頂点(ローカル)。4 回に 1 回は原点から遠い細い箱(1 軸の広がり 1e-3)。
				const bool far{ (trial % 4) == 3 };
				const double base[3]{ far ? 1.0e5 + unit(rng) * 10.0 : unit(rng) * 5.0, far ? -2.0e4 : unit(rng) * 5.0, far ? 3.0e4 : unit(rng) * 5.0 };
				double extent[3]{ 0.05 + std::fabs(unit(rng)) * 2.0, 0.05 + std::fabs(unit(rng)) * 2.0, 0.05 + std::fabs(unit(rng)) * 2.0 };
				if (far)
				{
					extent[trial % 3] = 1e-3;
					++farThin;
				}
				const uint32_t count{ 3u + trial % 60u };
				std::vector<float> points{};
				for (uint32_t i = 0; i < count; ++i)
				{
					for (uint32_t axis = 0; axis < 3; ++axis) { points.push_back(static_cast<float>(base[axis] + unit(rng) * extent[axis])); }
				}
				float sphere[4]{};
				{
					float lo[3]{ 1e30f, 1e30f, 1e30f };
					float hi[3]{ -1e30f, -1e30f, -1e30f };
					for (size_t i = 0; i < points.size(); ++i) { lo[i % 3] = (std::min)(lo[i % 3], points[i]); hi[i % 3] = (std::max)(hi[i % 3], points[i]); }
					for (uint32_t axis = 0; axis < 3; ++axis) { sphere[axis] = 0.5f * (lo[axis] + hi[axis]); }
					double radiusSq{ 0.0 };
					for (size_t i = 0; i < points.size(); i += 3)
					{
						double d{ 0.0 };
						for (uint32_t axis = 0; axis < 3; ++axis) { const double t{ static_cast<double>(points[i + axis]) - sphere[axis] }; d += t * t; }
						radiusSq = (std::max)(radiusSq, d);
					}
					sphere[3] = std::nextafter(static_cast<float>(std::sqrt(radiusSq)), 1e30f);
				}
				const MeshletOcclusionBox box{ BuildMeshletOcclusionBox(sphere, sphere[3], Span<const float>{ points.data(), points.size() }) };
				// 変換: 回転(正規化した 4 元数)× 軸ごとのスケール(0.3〜3、符号で鏡映)+ せん断 → 平行移動でクラスタの中心をカメラの前へ。
				double q[4]{ unit(rng), unit(rng), unit(rng), unit(rng) };
				const double qn{ std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]) + 1e-12 };
				for (double& v : q) { v /= qn; }
				const double rot[3][3]{
					{ 1 - 2 * (q[1] * q[1] + q[2] * q[2]), 2 * (q[0] * q[1] - q[2] * q[3]), 2 * (q[0] * q[2] + q[1] * q[3]) },
					{ 2 * (q[0] * q[1] + q[2] * q[3]), 1 - 2 * (q[0] * q[0] + q[2] * q[2]), 2 * (q[1] * q[2] - q[0] * q[3]) },
					{ 2 * (q[0] * q[2] - q[1] * q[3]), 2 * (q[1] * q[2] + q[0] * q[3]), 1 - 2 * (q[0] * q[0] + q[1] * q[1]) } };
				double scale[3]{};
				for (double& s : scale) { s = (0.3 + std::fabs(unit(rng)) * 2.7) * (unit(rng) < -0.5 ? -1.0 : 1.0); }
				mirrored += (scale[0] * scale[1] * scale[2] < 0.0) ? 1u : 0u;
				nonUniform += (std::fabs(std::fabs(scale[0]) - std::fabs(scale[1])) > 0.1) ? 1u : 0u;
				const double shear{ unit(rng) * 0.5 };
				// linear = rot · diag(scale) · (I + shear e_x e_yᵀ)
				double linear[3][3]{};
				for (int32_t r = 0; r < 3; ++r)
				{
					for (int32_t c = 0; c < 3; ++c)
					{
						const double sheared{ c == 1 ? rot[r][0] * scale[0] * shear + rot[r][1] * scale[1] : rot[r][c] * scale[c] };
						linear[r][c] = sheared;
					}
				}
				const double centerView[3]{ unit(rng) * (ortho ? 15.0 : 4.0), unit(rng) * (ortho ? 8.0 : 2.0), -(ortho ? 50.0 + std::fabs(unit(rng)) * 300.0 : 12.0 + std::fabs(unit(rng)) * 40.0) };
				double translation[3]{};
				for (int32_t r = 0; r < 3; ++r)
				{
					translation[r] = centerView[r];
					for (int32_t c = 0; c < 3; ++c) { translation[r] -= linear[r][c] * sphere[c]; }
				}
				float columns[12]{};
				for (int32_t c = 0; c < 3; ++c)
				{
					for (int32_t r = 0; r < 3; ++r) { columns[c * 3 + r] = static_cast<float>(linear[r][c]); }
				}
				for (int32_t r = 0; r < 3; ++r) { columns[9 + r] = static_cast<float>(translation[r]); }

				// 頂点の投影。世界座標はラスタ(TransformPoint = c0·x + c1·y + c2·z + c3)と同じ float の演算で作り(原点から遠いローカル座標では
				// 大きな項の打ち消しで丸めが出る。描かれる頂点もその丸めを受ける)、clip は double で求める。
				bool inFront{ true };
				std::vector<std::array<double, 3>> projected{};
				for (size_t i = 0; i < points.size(); i += 3)
				{
					double world[3]{};
					for (int32_t r = 0; r < 3; ++r)
					{
						volatile float acc{ columns[0 * 3 + r] * points[i + 0] };
						acc = acc + columns[1 * 3 + r] * points[i + 1];
						acc = acc + columns[2 * 3 + r] * points[i + 2];
						acc = acc + columns[9 + r];
						world[r] = static_cast<double>(acc);
					}
					double clip[4]{};
					for (int32_t r = 0; r < 4; ++r)
					{
						clip[r] = MatAt(viewProj, r, 3);
						for (int32_t c = 0; c < 3; ++c) { clip[r] += MatAt(viewProj, r, c) * world[c]; }
					}
					if (clip[3] <= 1e-3)
					{
						inFront = false;
						break;
					}
					projected.push_back({ clip[0] / clip[3], clip[1] / clip[3], clip[2] / clip[3] });
				}
				if (!inFront)
				{
					continue;
				}
				const ClusterBoxCase result{ RunClusterBox(viewProj, sphere, box, 0.0f, columns, 1u, 1024u, 1024u, 11u) };
				ASSERT_TRUE(result.ok) << SlangCpuKernels::Get().Error();
				const std::vector<uint32_t>& io{ result.io };
				ASSERT_EQ(io[47], 1u) << "箱がある(trial " << trial << ")";
				// 復号した箱(余裕込み)がローカルの全頂点を含む(原点から遠い細い箱でも縮まない)。
				for (size_t i = 0; i < points.size(); ++i)
				{
					EXPECT_LE(U2F(io[48 + i % 3]), points[i]) << "trial " << trial;
					EXPECT_GE(U2F(io[51 + i % 3]), points[i]) << "trial " << trial;
				}
				ASSERT_EQ(io[59], 1u) << "8 隅がカメラの前(trial " << trial << ")";
				const double ndcMin[2]{ U2F(io[54]), U2F(io[55]) };
				const double ndcMax[2]{ U2F(io[56]), U2F(io[57]) };
				const double cornerNearest{ U2F(io[58]) };
				for (const std::array<double, 3>& p : projected)
				{
					EXPECT_LE(ndcMin[0], p[0]) << "trial " << trial;
					EXPECT_GE(ndcMax[0], p[0]) << "trial " << trial;
					EXPECT_LE(ndcMin[1], p[1]) << "trial " << trial;
					EXPECT_GE(ndcMax[1], p[1]) << "trial " << trial;
					EXPECT_GE(cornerNearest, p[2]) << "最も近い深度が頂点より奥(trial " << trial << ")";
				}
				if (io[40] == 0)
				{
					EXPECT_EQ(io[41], 4u) << "判定しないのは画面からはみ出すときだけ(trial " << trial << ")";
					continue;
				}
				++judged;
				const double nearest{ U2F(io[42]) };
				const double uvMin[2]{ U2F(io[43]), U2F(io[44]) };
				const double uvMax[2]{ U2F(io[45]), U2F(io[46]) };
				for (const std::array<double, 3>& p : projected)
				{
					const double u{ p[0] * 0.5 + 0.5 };
					const double v{ -p[1] * 0.5 + 0.5 };
					EXPECT_LE(uvMin[0], u) << "trial " << trial;
					EXPECT_GE(uvMax[0], u) << "trial " << trial;
					EXPECT_LE(uvMin[1], v) << "trial " << trial;
					EXPECT_GE(uvMax[1], v) << "trial " << trial;
					EXPECT_GT(nearest, p[2]) << "判定の深度(余裕込み)が頂点より奥(trial " << trial << ")";
				}
			}
			EXPECT_GE(judged, 100u) << (ortho ? "正射影" : "透視") << ": 判定まで来た例が少ない(テストが空振り)";
			EXPECT_GE(mirrored, 50u);
			EXPECT_GE(nonUniform, 100u);
			EXPECT_GE(farThin, 50u);
		}
	}

	// 箱の判定の境界: 箱なし = 判定しない(reason 1)、隅がカメラの後ろ = 判定しない(reason 3)、風の上界は箱を広げる、
	// 箱は球の矩形より狭くなりうる(細長いクラスタを斜めから見る = 箱で落とせる理由)。
	TEST_F(MeshletCullMathCpuTest, ClusterBoxEdgeCases)
	{
		const Matrix44f viewProj{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 16.0f / 9.0f, 0.1f) };
		const float identity[12]{ 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0 };
		// 細い板(x 方向 4、y・z 方向 0.02)。
		const float points[12]{ -2.0f, 0.0f, -10.0f, 2.0f, 0.01f, -10.0f, -2.0f, -0.01f, -10.01f, 2.0f, 0.0f, -9.99f };
		const float sphere[4]{ 0.0f, 0.0f, -10.0f, 2.0001f };
		const MeshletOcclusionBox box{ BuildMeshletOcclusionBox(sphere, sphere[3], Span<const float>{ points, 12 }) };
		const ClusterBoxCase plain{ RunClusterBox(viewProj, sphere, box, 0.0f, identity, 1u, 1024u, 1024u, 11u) };
		ASSERT_TRUE(plain.ok) << SlangCpuKernels::Get().Error();
		ASSERT_EQ(plain.io[40], 1u);
		// 球の矩形(y 方向は半径 2)より、箱の矩形(y 方向は 0.01)がずっと狭い。
		EXPECT_LT(U2F(plain.io[46]) - U2F(plain.io[44]), 0.05f) << "板の箱の縦の幅";

		const ClusterBoxCase none{ RunClusterBox(viewProj, sphere, kMeshletNoOcclusionBox, 0.0f, identity, 1u, 1024u, 1024u, 11u) };
		ASSERT_TRUE(none.ok);
		EXPECT_EQ(none.io[47], 0u);
		EXPECT_EQ(none.io[40], 0u);
		EXPECT_EQ(none.io[41], 1u) << "箱なしは判定しない";

		// 風の上界: 箱の各辺がその分だけ外へ。
		const ClusterBoxCase wind{ RunClusterBox(viewProj, sphere, box, 0.5f, identity, 1u, 1024u, 1024u, 11u) };
		ASSERT_TRUE(wind.ok);
		for (int32_t axis = 0; axis < 3; ++axis)
		{
			EXPECT_LE(U2F(wind.io[48 + axis]), U2F(plain.io[48 + axis]) - 0.5f + 1e-4f);
			EXPECT_GE(U2F(wind.io[51 + axis]), U2F(plain.io[51 + axis]) + 0.5f - 1e-4f);
		}

		// 隅がカメラの後ろ(板を z = 0 まで伸ばす変換)= reason 3。
		const float straddle[12]{ 1, 0, 0, 0, 1, 0, 0, 0, 1000.0f, 0, 0, 9990.0f };
		const ClusterBoxCase behind{ RunClusterBox(viewProj, sphere, box, 0.0f, straddle, 1u, 1024u, 1024u, 11u) };
		ASSERT_TRUE(behind.ok);
		EXPECT_EQ(behind.io[59], 0u);
		EXPECT_EQ(behind.io[40], 0u);
		EXPECT_EQ(behind.io[41], 3u) << "隅がカメラの後ろなら判定しない";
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
			const auto isResident{ [&](const uint32_t page) { return page == kMeshStreamingNoPage || page == kMeshStreamingNoChild || resident[page] != 0; } };

			for (const std::array<float, 3>& camera : cameras)
			{
				const Vector3f cameraPos{ camera[0], camera[1], camera[2] };
				const Vector3f cameraForward{ (Vector3f{ 48.0f, 0.0f, 48.0f } - cameraPos).NormalizedUnsafe() };
				for (const float threshold : thresholds)
				{
					const auto project{ [&](const float center[3], const float radius, const float errorLocal)
					{
						return ProjectError({ center[0], center[1], center[2] }, radius, errorLocal, lodScale, cameraPos, cameraForward);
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
					const auto isResidentAfter{ [&](const uint32_t page) { return page == kMeshStreamingNoPage || page == kMeshStreamingNoChild || after[page] != 0; } };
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
	// ---- SW ラスタのスキャンライン版(VisBufferRasterMath の SetupScanlineEdges / ScanlineRowSpan。Docs/Design/RenderPipeline.md §2-1-l) ----
	// 行の区間の画素は、矩形版の判定(EdgeFixed + top-left のバイアス)とちょうど同じ集合でなければならない。ここでは判定を C++ の int64 で
	// 独立に書いた神託と比べ、閉じたメッシュ(格子・扇・画素中心を通る辺・細長い三角形の帯)では各画素がちょうど 1 枚の三角形に塗られることも見る。
	namespace scanline
	{
		struct Fp
		{
			int32_t x{ 0 };
			int32_t y{ 0 };
		};

		int64_t Edge(const Fp a, const Fp b, const Fp p)
		{
			return int64_t{ b.x - a.x } * int64_t{ p.y - a.y } - int64_t{ b.y - a.y } * int64_t{ p.x - a.x };
		}

		bool TopLeft(const Fp a, const Fp b)
		{
			return (a.y == b.y && b.x < a.x) || (b.y > a.y);
		}

		// 算術シフトと同じ floor(a / 256)。
		int32_t FloorDiv256(const int32_t a)
		{
			return a >= 0 ? a / 256 : -((-a + 255) / 256);
		}

		// 前面にそろえた三角形(シェーダと同じ: 面積 > 0 は 1↔2 を入れ替える = 両面と同じ扱い。0 は描かない)。
		struct Prepared
		{
			Fp v[3]{};
			int32_t bbMinX{ 0 };
			int32_t bbMinY{ 0 };
			int32_t bbMaxX{ -1 };
			int32_t bbMaxY{ -1 };
			bool drawn{ false };     // 面積 0 でなく、矩形に画素がある
			bool scanline{ false };  // 辺関数が int32 に収まる(シェーダがスキャンライン版で描く)
		};

		Prepared Prepare(Fp a, Fp b, Fp c, const int32_t screenW, const int32_t screenH)
		{
			Prepared t{};
			const int64_t area{ Edge(a, b, c) };
			if (area == 0)
			{
				return t;
			}
			if (area > 0)
			{
				std::swap(b, c);
			}
			t.v[0] = a;
			t.v[1] = b;
			t.v[2] = c;
			const int32_t minX{ (std::min)({ a.x, b.x, c.x }) };
			const int32_t minY{ (std::min)({ a.y, b.y, c.y }) };
			const int32_t maxX{ (std::max)({ a.x, b.x, c.x }) };
			const int32_t maxY{ (std::max)({ a.y, b.y, c.y }) };
			t.bbMinX = (std::max)(FloorDiv256(minX - 128 + 255), 0);
			t.bbMinY = (std::max)(FloorDiv256(minY - 128 + 255), 0);
			t.bbMaxX = (std::min)(FloorDiv256(maxX - 128), screenW - 1);
			t.bbMaxY = (std::min)(FloorDiv256(maxY - 128), screenH - 1);
			t.drawn = t.bbMinX <= t.bbMaxX && t.bbMinY <= t.bbMaxY;
			t.scanline = (maxX - minX) < 16384 && (maxY - minY) < 16384;
			return t;
		}

		// 矩形版の判定(神託)。
		bool RectCovers(const Prepared& t, const int32_t x, const int32_t y)
		{
			const Fp p{ x * 256 + 128, y * 256 + 128 };
			const Fp* v{ t.v };
			return Edge(v[1], v[2], p) + (TopLeft(v[1], v[2]) ? 0 : 1) <= 0
				&& Edge(v[2], v[0], p) + (TopLeft(v[2], v[0]) ? 0 : 1) <= 0
				&& Edge(v[0], v[1], p) + (TopLeft(v[0], v[1]) ? 0 : 1) <= 0;
		}

		// 出荷の関数で行の区間を求める(Slang CPU)。spans[r] = {lo, hi}(bbMinX からのずれ)。
		bool Spans(const Prepared& t, std::vector<std::array<int32_t, 2>>& spans)
		{
			const int32_t rows{ t.bbMaxY - t.bbMinY + 1 };
			EXPECT_LE(rows, 128);
			std::vector<uint32_t> io(10 + 2 * 128, 0);
			for (uint32_t i = 0; i < 3; ++i)
			{
				io[i * 2 + 0] = I2U(t.v[i].x);
				io[i * 2 + 1] = I2U(t.v[i].y);
			}
			io[6] = I2U(t.bbMinX);
			io[7] = I2U(t.bbMinY);
			io[8] = I2U(t.bbMaxX - t.bbMinX + 1);
			io[9] = I2U(rows);
			if (!SlangCpuKernels::Get().Run("TestScanlineSpans", io))
			{
				return false;
			}
			spans.resize(static_cast<size_t>(rows));
			for (int32_t r = 0; r < rows; ++r)
			{
				spans[static_cast<size_t>(r)] = { U2I(io[10 + 2 * r]), U2I(io[11 + 2 * r]) };
			}
			return true;
		}

		/** 三角形の集合(閉じたメッシュ = 内側の判定の矩形か円を持つ)。 */
		struct Mesh
		{
			const char* name{ "" };
			std::vector<Fp> vertices{};
			std::vector<std::array<uint32_t, 3>> triangles{};
			// 内側: 画素中心がここに入れば被覆はちょうど 1(辺上を避けて 1 画素内へ縮めた範囲)。kind 0 = なし, 1 = 矩形, 2 = 円。
			int32_t interiorKind{ 0 };
			double ix0{ 0 }, iy0{ 0 }, ix1{ 0 }, iy1{ 0 }; // 矩形(画素単位)/ 円は (ix0, iy0) 中心・ix1 半径
		};

		Fp PixelPoint(const double x, const double y)
		{
			return Fp{ static_cast<int32_t>(std::lround(x * 256.0)), static_cast<int32_t>(std::lround(y * 256.0)) };
		}

		// 格子(cells × cells、左上 (x0, y0)・セル cellX × cellY 画素)。内側の頂点を jitter 画素まで揺らし、対角の向きを乱数で選ぶ。
		// pixelCenters = true なら頂点を画素中心(n + 0.5)へ丸める(辺が画素中心を通る)。
		Mesh MakeGrid(const char* name, std::mt19937& rng, const double x0, const double y0, const uint32_t cells, const double cellX,
			const double cellY, const double jitter, const bool pixelCenters)
		{
			Mesh m{};
			m.name = name;
			std::uniform_real_distribution<double> u{ -1.0, 1.0 };
			for (uint32_t j = 0; j <= cells; ++j)
			{
				for (uint32_t i = 0; i <= cells; ++i)
				{
					double x{ x0 + cellX * i };
					double y{ y0 + cellY * j };
					if (i > 0 && i < cells && j > 0 && j < cells)
					{
						x += jitter * u(rng);
						y += jitter * u(rng);
					}
					if (pixelCenters)
					{
						x = std::floor(x) + 0.5;
						y = std::floor(y) + 0.5;
					}
					m.vertices.push_back(PixelPoint(x, y));
				}
			}
			const auto at{ [cells](const uint32_t i, const uint32_t j) { return j * (cells + 1) + i; } };
			for (uint32_t j = 0; j < cells; ++j)
			{
				for (uint32_t i = 0; i < cells; ++i)
				{
					const uint32_t a{ at(i, j) }, b{ at(i + 1, j) }, c{ at(i, j + 1) }, d{ at(i + 1, j + 1) };
					if ((rng() & 1u) != 0)
					{
						m.triangles.push_back({ a, b, d });
						m.triangles.push_back({ a, d, c });
					}
					else
					{
						m.triangles.push_back({ a, b, c });
						m.triangles.push_back({ b, d, c });
					}
				}
			}
			const double xs{ pixelCenters ? std::floor(x0) + 0.5 : x0 };
			const double ys{ pixelCenters ? std::floor(y0) + 0.5 : y0 };
			const double xe{ pixelCenters ? std::floor(x0 + cellX * cells) + 0.5 : x0 + cellX * cells };
			const double ye{ pixelCenters ? std::floor(y0 + cellY * cells) + 0.5 : y0 + cellY * cells };
			m.interiorKind = 1;
			m.ix0 = xs + 0.01;
			m.iy0 = ys + 0.01;
			m.ix1 = xe - 0.01;
			m.iy1 = ye - 0.01;
			return m;
		}

		// 扇(中心 + 円周 n 点。細い三角形)。pixelCenters = true なら円周の点と中心を画素中心へ丸める。
		Mesh MakeFan(const char* name, const double cx, const double cy, const double radius, const uint32_t n, const double phase,
			const bool pixelCenters)
		{
			Mesh m{};
			m.name = name;
			const auto snap{ [pixelCenters](const double v) { return pixelCenters ? std::floor(v) + 0.5 : v; } };
			m.vertices.push_back(PixelPoint(snap(cx), snap(cy)));
			for (uint32_t i = 0; i < n; ++i)
			{
				const double a{ phase + 2.0 * Math::Pi * static_cast<double>(i) / static_cast<double>(n) };
				m.vertices.push_back(PixelPoint(snap(cx + radius * std::cos(a)), snap(cy + radius * std::sin(a))));
			}
			for (uint32_t i = 0; i < n; ++i)
			{
				m.triangles.push_back({ 0u, 1u + i, 1u + (i + 1) % n });
			}
			m.interiorKind = 2;
			m.ix0 = snap(cx);
			m.iy0 = snap(cy);
			// 円周の弦は円より内側へ最大 r(1 − cos(π/n))、丸めでさらに 1 画素動く。
			m.ix1 = radius * std::cos(Math::Pi / static_cast<double>(n)) - 1.5;
			return m;
		}

		// 細長い三角形の帯: rows 本の水平な線(間隔 rowHeight 画素)の上に、x の位置を乱数で選んだ点を並べ(両端は全線で共通)、
		// 隣り合う 2 本の線の間をジグザグに三角形でつなぐ。
		Mesh MakeSliverBands(const char* name, std::mt19937& rng, const double x0, const double y0, const double width,
			const uint32_t rows, const double rowHeight, const uint32_t pointsPerRow)
		{
			Mesh m{};
			m.name = name;
			std::uniform_real_distribution<double> u{ 0.0, 1.0 };
			std::vector<std::vector<uint32_t>> lines(rows + 1);
			for (uint32_t r = 0; r <= rows; ++r)
			{
				std::vector<double> xs{ x0, x0 + width };
				for (uint32_t k = 0; k < pointsPerRow; ++k)
				{
					xs.push_back(x0 + width * (0.02 + 0.96 * u(rng)));
				}
				std::sort(xs.begin(), xs.end());
				for (const double x : xs)
				{
					lines[r].push_back(static_cast<uint32_t>(m.vertices.size()));
					m.vertices.push_back(PixelPoint(x, y0 + rowHeight * r));
				}
			}
			for (uint32_t r = 0; r < rows; ++r)
			{
				const std::vector<uint32_t>& top{ lines[r] };
				const std::vector<uint32_t>& bottom{ lines[r + 1] };
				size_t i{ 0 };
				size_t j{ 0 };
				while (i + 1 < top.size() || j + 1 < bottom.size())
				{
					const bool advanceTop{ j + 1 >= bottom.size()
						|| (i + 1 < top.size() && m.vertices[top[i + 1]].x <= m.vertices[bottom[j + 1]].x) };
					if (advanceTop)
					{
						m.triangles.push_back({ top[i], top[i + 1], bottom[j] });
						++i;
					}
					else
					{
						m.triangles.push_back({ top[i], bottom[j + 1], bottom[j] });
						++j;
					}
				}
			}
			m.interiorKind = 1;
			m.ix0 = x0 + 0.01;
			m.iy0 = y0 + 0.01;
			m.ix1 = x0 + width - 0.01;
			m.iy1 = y0 + rowHeight * rows - 0.01;
			return m;
		}

		struct MeshResult
		{
			uint32_t triangles{ 0 };
			uint32_t scanlineTriangles{ 0 };   // スキャンライン版で描く三角形
			uint32_t wideTriangles{ 0 };       // そのうち x 幅 5 画素以上(シェーダが wave ごとスキャンライン版を選ぶ三角形)
			uint32_t horizontalEdges{ 0 };     // stepX = 0 の辺(区間の判定の枝)
			uint32_t pixelsOnEdge{ 0 };        // 辺関数 0 の画素中心(top-left 規則が効く画素)
			uint32_t mismatch{ 0 };            // 区間の画素と矩形版の判定の不一致
			uint32_t doubleCovered{ 0 };       // 2 回以上塗られた画素
			uint32_t interiorPixels{ 0 };
			uint32_t interiorHoles{ 0 };       // 内側で 1 回も塗られない画素
		};

		// メッシュを画面(screenW × screenH)で描き、区間の画素と矩形版を比べて被覆を数える。
		MeshResult Rasterize(const Mesh& mesh, const int32_t screenW, const int32_t screenH)
		{
			MeshResult result{};
			std::vector<uint8_t> scanCount(static_cast<size_t>(screenW) * screenH, 0);
			std::vector<std::array<int32_t, 2>> spans{};
			for (const std::array<uint32_t, 3>& tri : mesh.triangles)
			{
				const Prepared t{ Prepare(mesh.vertices[tri[0]], mesh.vertices[tri[1]], mesh.vertices[tri[2]], screenW, screenH) };
				++result.triangles;
				if (!t.drawn)
				{
					continue;
				}
				EXPECT_TRUE(t.scanline) << mesh.name << ": 前提: 三角形の矩形が 64 画素未満";
				++result.scanlineTriangles;
				result.wideTriangles += (t.bbMaxX - t.bbMinX + 1 >= 5) ? 1u : 0u;
				for (uint32_t e = 0; e < 3; ++e)
				{
					result.horizontalEdges += t.v[(e + 1) % 3].y == t.v[(e + 2) % 3].y ? 1u : 0u;
				}
				if (!Spans(t, spans))
				{
					ADD_FAILURE() << SlangCpuKernels::Get().Error();
					return result;
				}
				for (int32_t y = t.bbMinY; y <= t.bbMaxY; ++y)
				{
					const std::array<int32_t, 2> span{ spans[static_cast<size_t>(y - t.bbMinY)] };
					for (int32_t x = t.bbMinX; x <= t.bbMaxX; ++x)
					{
						const int32_t k{ x - t.bbMinX };
						const bool inSpan{ k >= span[0] && k <= span[1] };
						const bool rect{ RectCovers(t, x, y) };
						if (inSpan != rect)
						{
							if (result.mismatch < 5)
							{
								ADD_FAILURE() << mesh.name << ": 区間と矩形版の不一致 (" << x << ", " << y << ") 区間 [" << span[0] << ", " << span[1]
									<< "] 矩形版 " << rect << " 三角形 (" << t.v[0].x << "," << t.v[0].y << ") (" << t.v[1].x << "," << t.v[1].y << ") ("
									<< t.v[2].x << "," << t.v[2].y << ")";
							}
							++result.mismatch;
						}
						if (inSpan)
						{
							uint8_t& count{ scanCount[static_cast<size_t>(y) * screenW + x] };
							count = static_cast<uint8_t>((std::min)(count + 1, 255));
							const Fp p{ x * 256 + 128, y * 256 + 128 };
							result.pixelsOnEdge += (Edge(t.v[1], t.v[2], p) == 0 || Edge(t.v[2], t.v[0], p) == 0 || Edge(t.v[0], t.v[1], p) == 0) ? 1u : 0u;
						}
					}
				}
			}
			for (int32_t y = 0; y < screenH; ++y)
			{
				for (int32_t x = 0; x < screenW; ++x)
				{
					const uint8_t count{ scanCount[static_cast<size_t>(y) * screenW + x] };
					result.doubleCovered += count > 1 ? 1u : 0u;
					const double px{ x + 0.5 };
					const double py{ y + 0.5 };
					bool interior{ false };
					if (mesh.interiorKind == 1)
					{
						interior = px > mesh.ix0 && px < mesh.ix1 && py > mesh.iy0 && py < mesh.iy1;
					}
					else if (mesh.interiorKind == 2)
					{
						interior = std::hypot(px - mesh.ix0, py - mesh.iy0) < mesh.ix1;
					}
					if (interior)
					{
						++result.interiorPixels;
						result.interiorHoles += count == 0 ? 1u : 0u;
					}
				}
			}
			return result;
		}
	}

	/**
	* スキャンライン版の行の区間(Slang の出荷の関数)は矩形版の判定とちょうど同じ画素を選び、閉じたメッシュでは各画素がちょうど 1 回塗られる
	* (隙間も二重塗りも無い)。格子(揺らした頂点・乱数の対角)・画素中心を通る辺の格子・扇(細い三角形)・画素中心の扇・細長い三角形の帯。
	* 画素中心ちょうどの辺(top-left 規則の画素)・水平な辺(stepX = 0 の枝)・x 幅 5 画素以上の三角形が十分あることを前提として確かめる。
	*/
	TEST_F(VisBufferRasterMathCpuTest, ScanlineSpansMatchRectRuleAndCoverClosedMeshesOnce)
	{
		constexpr int32_t kScreen{ 256 };
		std::mt19937 rng{ 20261015u };
		std::vector<scanline::Mesh> meshes{};
		// 揺らしは三角形が裏返らない大きさに抑える(裏返って重なると矩形版の判定でも二重に塗る = 場面の誤り。乱数の種は固定)。
		meshes.push_back(scanline::MakeGrid("grid-jitter-13", rng, 8.3, 9.7, 16, 13.1, 12.7, 4.0, false));
		meshes.push_back(scanline::MakeGrid("grid-jitter-5", rng, 4.13, 3.91, 40, 5.3, 5.9, 1.9, false));
		meshes.push_back(scanline::MakeGrid("grid-jitter-30", rng, 10.0, 7.0, 5, 30.0, 29.0, 10.0, false));
		meshes.push_back(scanline::MakeGrid("grid-pixel-centers-7", rng, 3.0, 5.0, 30, 7.0, 7.0, 2.0, true));
		meshes.push_back(scanline::MakeGrid("grid-pixel-centers-3", rng, 2.0, 2.0, 80, 3.0, 3.0, 0.6, true));
		meshes.push_back(scanline::MakeGrid("grid-subpixel", rng, 20.0, 20.0, 120, 1.7, 1.3, 0.3, false));
		meshes.push_back(scanline::MakeFan("fan-200", 128.3, 127.6, 60.0, 200, 0.013, false));
		meshes.push_back(scanline::MakeFan("fan-37", 100.0, 140.0, 61.0, 37, 0.4, false));
		meshes.push_back(scanline::MakeFan("fan-pixel-centers-64", 128.0, 128.0, 58.0, 64, 0.0, true));
		meshes.push_back(scanline::MakeFan("fan-pixel-centers-9", 60.0, 70.0, 40.0, 9, 0.2, true));
		meshes.push_back(scanline::MakeSliverBands("slivers-1.3", rng, 10.37, 12.11, 60.0, 30, 1.3, 2));
		meshes.push_back(scanline::MakeSliverBands("slivers-0.4", rng, 100.5, 100.5, 61.0, 60, 0.41, 3));
		meshes.push_back(scanline::MakeSliverBands("slivers-2.0-dense", rng, 30.0, 150.0, 55.0, 40, 2.0, 12));

		scanline::MeshResult total{};
		for (const scanline::Mesh& mesh : meshes)
		{
			SCOPED_TRACE(mesh.name);
			const scanline::MeshResult r{ scanline::Rasterize(mesh, kScreen, kScreen) };
			std::printf("[scanline-cpu] %-22s 三角形 %5u(スキャンライン %5u・幅 5 以上 %5u・水平な辺 %4u)辺上の画素 %5u 内側 %6u 穴 %u 二重 %u 不一致 %u\n",
				mesh.name, r.triangles, r.scanlineTriangles, r.wideTriangles, r.horizontalEdges, r.pixelsOnEdge, r.interiorPixels,
				r.interiorHoles, r.doubleCovered, r.mismatch);
			EXPECT_EQ(r.mismatch, 0u) << "区間の画素が矩形版の判定と違う";
			EXPECT_EQ(r.doubleCovered, 0u) << "同じ画素を 2 枚の三角形が塗った";
			EXPECT_EQ(r.interiorHoles, 0u) << "閉じたメッシュの内側に穴";
			EXPECT_GT(r.interiorPixels, 500u) << "前提: 内側の画素がある";
			total.triangles += r.triangles;
			total.wideTriangles += r.wideTriangles;
			total.horizontalEdges += r.horizontalEdges;
			total.pixelsOnEdge += r.pixelsOnEdge;
		}
		EXPECT_GT(total.wideTriangles, 2000u) << "前提: x 幅 5 画素以上の三角形";
		EXPECT_GT(total.horizontalEdges, 1000u) << "前提: 水平な辺(stepX = 0)";
		EXPECT_GT(total.pixelsOnEdge, 3000u) << "前提: 画素中心ちょうどを通る辺";
	}

	/**
	* スキャンライン版の行の区間を、ばらばらの三角形で矩形版の判定と比べる: 画面の外へはみ出す(矩形のクランプ)・負の座標・
	* 矩形の辺が 64 画素の上限の直前・ほぼ退化した細い三角形・水平 / 垂直の辺・画素中心の頂点。
	*/
	TEST_F(VisBufferRasterMathCpuTest, ScanlineSpansMatchRectRuleOnRandomTriangles)
	{
		constexpr int32_t kScreenW{ 96 };
		constexpr int32_t kScreenH{ 80 };
		std::mt19937 rng{ 7u };
		std::uniform_int_distribution<int32_t> origin{ -30 * 256, 110 * 256 };
		std::uniform_int_distribution<int32_t> kindPick{ 0, 5 };
		uint32_t checked{ 0 };
		uint32_t mismatch{ 0 };
		uint32_t clamped{ 0 };
		uint32_t nearLimit{ 0 };
		std::vector<std::array<int32_t, 2>> spans{};
		for (uint32_t n = 0; n < 6000; ++n)
		{
			const int32_t kind{ kindPick(rng) };
			const int32_t extent{ kind == 0 ? 16383 : (kind == 1 ? 6 * 256 : 40 * 256) };
			std::uniform_int_distribution<int32_t> offset{ -extent / 2, extent / 2 };
			scanline::Fp a{ origin(rng), origin(rng) };
			scanline::Fp b{ a.x + offset(rng), a.y + offset(rng) };
			scanline::Fp c{ a.x + offset(rng), a.y + offset(rng) };
			if (kind == 2) { b.y = a.y; }                 // 水平な辺
			if (kind == 3) { c.x = a.x; }                 // 垂直な辺
			if (kind == 4) { c = scanline::Fp{ (a.x + b.x) / 2 + 37, (a.y + b.y) / 2 - 11 }; } // ほぼ退化
			if (kind == 5)
			{
				// 画素中心の頂点
				for (scanline::Fp* p : { &a, &b, &c })
				{
					p->x = scanline::FloorDiv256(p->x) * 256 + 128;
					p->y = scanline::FloorDiv256(p->y) * 256 + 128;
				}
			}
			if (kind == 0)
			{
				// 矩形の辺を上限の直前(16383)へ広げる
				b.x = a.x + 16383;
			}
			const scanline::Prepared t{ scanline::Prepare(a, b, c, kScreenW, kScreenH) };
			if (!t.drawn || !t.scanline || t.bbMaxY - t.bbMinY + 1 > 128)
			{
				continue;
			}
			const int32_t minX{ (std::min)({ a.x, b.x, c.x }) };
			const int32_t minY{ (std::min)({ a.y, b.y, c.y }) };
			nearLimit += kind == 0 ? 1u : 0u;
			clamped += (minX < 0 || minY < 0) ? 1u : 0u;
			ASSERT_TRUE(scanline::Spans(t, spans)) << SlangCpuKernels::Get().Error();
			++checked;
			for (int32_t y = t.bbMinY; y <= t.bbMaxY; ++y)
			{
				const std::array<int32_t, 2> span{ spans[static_cast<size_t>(y - t.bbMinY)] };
				for (int32_t x = t.bbMinX; x <= t.bbMaxX; ++x)
				{
					const int32_t k{ x - t.bbMinX };
					if ((k >= span[0] && k <= span[1]) != scanline::RectCovers(t, x, y))
					{
						if (mismatch < 5)
						{
							ADD_FAILURE() << "不一致 (" << x << ", " << y << ") kind " << kind;
						}
						++mismatch;
					}
				}
			}
		}
		std::printf("[scanline-cpu] ばらばらの三角形 %u(画面の外へはみ出す %u・上限の直前 %u)不一致 %u\n", checked, clamped, nearLimit, mismatch);
		EXPECT_GT(checked, 2000u);
		EXPECT_GT(clamped, 200u) << "前提: 画面の外へはみ出す三角形";
		EXPECT_GT(nearLimit, 100u) << "前提: 矩形の辺が 64 画素の上限の直前の三角形";
		EXPECT_EQ(mismatch, 0u);
	}
}
