// Execute the production Slang module through the host-callable target.
#include <slang.h>
#include <slang-com-ptr.h>
#include <gtest/gtest.h>
#include "Sky/CloudNdfGeneration.h"
#include "Sky/CloudLightDirection.h"
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <vector>
namespace {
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
				"CloudMathTest", "CloudMathTest.slang", kWrapperSource, diagnostics.writeRef());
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

const char* const SlangCpuKernels::kWrapperSource = R"SLANG(
import ZnShaders.VolumetricClouds.CloudMath;
RWStructuredBuffer<uint> gIo;
[shader("compute")] [numthreads(1,1,1)]
void Grid(uint3 tid : SV_DispatchThreadID) {
 float3 p = CloudGridPositionKm(float2(asfloat(gIo[0]),asfloat(gIo[1])),asfloat(gIo[2]),asfloat(gIo[3]));
 gIo[6]=asuint(p.x);gIo[7]=asuint(p.y);gIo[8]=asuint(p.z);
 gIo[9]=asuint(CloudGridAltitudeUv(p,asfloat(gIo[2]),asfloat(gIo[4]),asfloat(gIo[5])));
}
[shader("compute")] [numthreads(1,1,1)]
void Edge(uint3 tid : SV_DispatchThreadID) {
 gIo[2]=asuint(CloudGridEdgeWeight(float2(asfloat(gIo[0]),asfloat(gIo[1]))));
}
[shader("compute")] [numthreads(1,1,1)]
void Density(uint3 tid : SV_DispatchThreadID) {
 float4 noise=float4(asfloat(gIo[0]),asfloat(gIo[1]),asfloat(gIo[2]),asfloat(gIo[3]));
 float dp=asfloat(gIo[4]);
 float composite=CloudNoiseComposite(noise,dp,asfloat(gIo[5]),asfloat(gIo[6]));
 gIo[7]=asuint(composite);gIo[8]=asuint(CloudDensityFromComposite(composite,dp));
}
[shader("compute")] [numthreads(1,1,1)]
void March(uint3 tid : SV_DispatchThreadID) {
 float path=asfloat(gIo[0]), proposed=asfloat(gIo[1]), density=asfloat(gIo[2]), extinction=asfloat(gIo[3]);
 float t=0, transmittance=1;
 for(uint i=0;i<10000 && t<path;++i) {
  float step=CloudMarchStepKm(proposed,path-t);
  transmittance *= 1-CloudStepOpacity(density,extinction,step);
  t+=step;
 }
 gIo[4]=asuint(t);gIo[5]=asuint(transmittance);
}
[shader("compute")] [numthreads(1,1,1)]
void Subpixel(uint3 tid : SV_DispatchThreadID) {
 uint2 p=CloudSubPixelOffset(gIo[0],gIo[1]);gIo[2]=p.x;gIo[3]=p.y;
}
)SLANG";

class CloudShaderCpuTest : public ::testing::Test {
protected:
 void SetUp() override { ASSERT_TRUE(SlangCpuKernels::Get().Ok()) << SlangCpuKernels::Get().Error(); }
 void Run(const char* entry, std::vector<uint32_t>& io) {
  ASSERT_TRUE(SlangCpuKernels::Get().Run(entry,io)) << SlangCpuKernels::Get().Error();
 }
};

class CloudGridRoundTripTest : public CloudShaderCpuTest, public ::testing::WithParamInterface<float> {};
TEST_P(CloudGridRoundTripTest, EverySliceKeepsItsSphericalAltitude) {
 for (int slice=0; slice<32; ++slice) {
  float expected=(slice+0.5f)/32.f, altitude=0.8f+2.4f*expected;
  std::vector<uint32_t> io(10);
  io[0]=F2U(GetParam());io[1]=F2U(GetParam()*0.5f);io[2]=F2U(6360.f);
  io[3]=F2U(altitude);io[4]=F2U(0.8f);io[5]=F2U(3.2f);
  Run("Grid",io);
  EXPECT_FLOAT_EQ(U2F(io[6]),GetParam());
  EXPECT_NEAR(U2F(io[9]),expected,0.0006f) << "slice=" << slice;
  double x=U2F(io[6]),y=U2F(io[7]),z=U2F(io[8]);
  EXPECT_NEAR(std::sqrt(x*x+y*y+z*z)-6360.0,altitude,0.001);
 }
}
INSTANTIATE_TEST_SUITE_P(WorldOffsets,CloudGridRoundTripTest,::testing::Values(0.f,12.f,-12.f,100.f,-100.f,500.f));

TEST_F(CloudShaderCpuTest, GridBlendIsBoundedContinuousAndSymmetric) {
 float last=0;
 for (int i=0;i<=1000;++i) {
  float x=-.1f+i*.0007f;
  std::vector<uint32_t> io{F2U(x),F2U(.5f),0};Run("Edge",io);float w=U2F(io[2]);
  EXPECT_GE(w,0);EXPECT_LE(w,1); EXPECT_LE(std::abs(w-last),.02f);last=w;
  io={F2U(1-x),F2U(.5f),0};Run("Edge",io);EXPECT_NEAR(w,U2F(io[2]),.00001f);
  io={F2U(.5f),F2U(x),0};Run("Edge",io);EXPECT_NEAR(w,U2F(io[2]),.00001f);
  if(x<=.02f) EXPECT_FLOAT_EQ(w,0);
  if(x>=.08f && x<=.92f) EXPECT_FLOAT_EQ(w,1);
 }
}

TEST_F(CloudShaderCpuTest, EmptyCoverageCannotProduceClouds) {
 for(float type:{0.f,.5f,1.f}) for(float scale:{1.f,2.5f}) {
  std::vector<uint32_t> io{F2U(1),F2U(1),F2U(1),F2U(1),F2U(0),F2U(type),F2U(scale),0,0};
  Run("Density",io);EXPECT_FLOAT_EQ(U2F(io[8]),0);
 }
}
TEST_F(CloudShaderCpuTest, WispyUsesRedAndGreenOnly) {
 std::vector<uint32_t> io{F2U(.8f),F2U(.2f),F2U(1),F2U(1),F2U(.5f),F2U(0),F2U(2.5f),0,0};
 Run("Density",io);EXPECT_NEAR(U2F(io[7]),.5f,1e-6f);EXPECT_NEAR(U2F(io[8]),0,1e-6f);
 io[4]=F2U(1);Run("Density",io);EXPECT_NEAR(U2F(io[8]),.2f,1e-6f);
}
TEST_F(CloudShaderCpuTest, BillowyUsesBlueAlphaAndExplicitScale) {
 for(float scale:{1.f,2.5f}) {
  std::vector<uint32_t> io{F2U(1),F2U(1),F2U(.2f),F2U(.8f),F2U(1),F2U(1),F2U(scale),0,0};
  Run("Density",io);EXPECT_NEAR(U2F(io[8]),.24f*scale,1e-6f);
 }
}
TEST_F(CloudShaderCpuTest, DensityIsFiniteAndBoundedAcrossProfiles) {
 for(int d=0;d<=100;++d) for(int t=0;t<=10;++t) {
  std::vector<uint32_t> io{F2U(.2f),F2U(.9f),F2U(.7f),F2U(.1f),F2U(d/100.f),F2U(t/10.f),F2U(2.5f),0,0};
  Run("Density",io);EXPECT_TRUE(std::isfinite(U2F(io[8])));EXPECT_GE(U2F(io[8]),0);EXPECT_LE(U2F(io[8]),1);
 }
}
TEST_F(CloudShaderCpuTest, ErosionSubtractsOneMinusProfile) {
 for(int d=0;d<=100;++d) {
  float dp=d/100.f;
  std::vector<uint32_t> io{F2U(.8f),F2U(.8f),F2U(0),F2U(0),F2U(dp),F2U(0),F2U(1),0,0};
  Run("Density",io);EXPECT_NEAR(U2F(io[8]),std::max(0.f,dp-.2f),1e-6f);
 }
}

TEST_F(CloudShaderCpuTest, PartialLastStepMatchesAnalyticBeerLambert) {
 for(float length:{.001f,.07f,.251f,1.f,3.77f}) for(float step:{.003f,.063f,.3f,4.f}) {
  std::vector<uint32_t> io{F2U(length),F2U(step),F2U(.5f),F2U(2),0,0};
  Run("March",io);EXPECT_NEAR(U2F(io[4]),length,1e-6f);
  EXPECT_NEAR(U2F(io[5]),std::exp(-length),3e-5f) << length << ":" << step;
 }
}
TEST_F(CloudShaderCpuTest, EmptyAndZeroExtinctionPathsStayTransparent) {
 for(float density:{0.f,.5f}) for(float extinction:{0.f,2.f}) {
  if(density*extinction!=0) continue;
  std::vector<uint32_t> io{F2U(1.1f),F2U(.3f),F2U(density),F2U(extinction),0,0};
  Run("March",io);EXPECT_FLOAT_EQ(U2F(io[5]),1);
 }
 std::vector<uint32_t> io{F2U(0),F2U(.3f),F2U(1),F2U(2),0,0};
 Run("March",io);EXPECT_FLOAT_EQ(U2F(io[5]),1);
}

TEST_F(CloudShaderCpuTest, TemporalCycleVisitsEachPixelExactlyOnce) {
 for(uint32_t divisor:{1u,2u,4u}) for(uint32_t cycle=0;cycle<4;++cycle) {
  std::array<uint32_t,16> visits{};
  for(uint32_t i=0;i<divisor*divisor;++i) {
   std::vector<uint32_t> io{cycle*divisor*divisor+i,divisor,0,0};Run("Subpixel",io);
   ASSERT_LT(io[2],divisor);ASSERT_LT(io[3],divisor);++visits[io[3]*divisor+io[2]];
  }
  for(uint32_t i=0;i<divisor*divisor;++i) EXPECT_EQ(visits[i],1u);
 }
}

TEST(CloudNdfGenerationTest, FirstBakeTargetsReadableGeneration) {
 auto p=zen::PlanCloudNdfUpdate(true,false,true,0,2,32,0,0,0);
 EXPECT_TRUE(p.generate);EXPECT_EQ(p.target,0u);EXPECT_EQ(p.read,0u);
}

TEST(CloudLightDirectionTest, LengthDoesNotChangeCacheAngleOrLightDirection) {
 const zen::Vector3f reference=zen::NormalizeCloudSunDirection({.3f,.8f,.5f});
 for(float scale:{.01f,.5f,1.f,2.f,100.f}) {
  const zen::Vector3f d=zen::NormalizeCloudSunDirection({.3f*scale,.8f*scale,.5f*scale});
  EXPECT_NEAR(d.LengthSquared(),1.f,1e-6f);
  EXPECT_GT(zen::Vector3f::Dot(reference,d),.9994f);
 }
}
TEST(CloudLightDirectionTest, DegenerateDirectionHasFiniteUnitFallback) {
 const zen::Vector3f d=zen::NormalizeCloudSunDirection({0.f,0.f,0.f});
 EXPECT_FLOAT_EQ(d.LengthSquared(),1.f);
 EXPECT_FLOAT_EQ(d.GetY(),1.f);
}
TEST(CloudNdfGenerationTest, ChangedInputsBakeIntoOtherGeneration) {
 for(uint32_t read:{0u,1u}) {
  auto p=zen::PlanCloudNdfUpdate(true,true,true,0,2,32,read,read,read);
  EXPECT_TRUE(p.generate);EXPECT_EQ(p.target,1-read);EXPECT_EQ(p.read,read);
 }
}
TEST(CloudNdfGenerationTest, UnchangedInputsStillPublishCompletedCycle) {
 for(uint32_t read:{0u,1u}) {
  auto p=zen::PlanCloudNdfUpdate(false,true,true,30,2,32,read,1-read,1-read);
  EXPECT_FALSE(p.generate);EXPECT_EQ(p.read,1-read);
 }
}
TEST(CloudNdfGenerationTest, MidCycleNeverOverwritesNdf) {
 for(uint32_t cursor=1;cursor<32;++cursor) for(bool changed:{false,true}) {
  auto p=zen::PlanCloudNdfUpdate(changed,true,true,cursor,1,32,0,1,1);
  EXPECT_FALSE(p.generate);EXPECT_EQ(p.read,cursor==31?1u:0u);
 }
}
TEST(CloudNdfGenerationTest, SingleFrameCyclePublishesFreshGeneration) {
 auto p=zen::PlanCloudNdfUpdate(true,true,true,0,32,32,0,0,0);
 EXPECT_TRUE(p.generate);EXPECT_EQ(p.target,1u);EXPECT_EQ(p.read,1u);
}
TEST(CloudNdfGenerationTest, DisabledGridUsesLatestWithoutRegenerating) {
 auto p=zen::PlanCloudNdfUpdate(false,true,false,10,2,32,0,1,0);
 EXPECT_FALSE(p.generate);EXPECT_EQ(p.read,1u);
}
TEST(CloudNdfGenerationTest, DisabledGridRegeneratesReadBuffer) {
 auto p=zen::PlanCloudNdfUpdate(true,true,false,0,2,32,1,1,0);
 EXPECT_TRUE(p.generate);EXPECT_EQ(p.target,1u);EXPECT_EQ(p.read,1u);
}
TEST(CloudNdfGenerationTest, AllSliceBudgetsPublishOnlyAtCompletion) {
 for(uint32_t budget=1;budget<=32;++budget) {
  for(uint32_t cursor=0;cursor<32;cursor+=budget) {
   auto p=zen::PlanCloudNdfUpdate(false,true,true,cursor,budget,32,0,1,1);
   EXPECT_EQ(p.read,cursor+budget>=32?1u:0u) << budget << ":" << cursor;
  }
 }
}
} // namespace
