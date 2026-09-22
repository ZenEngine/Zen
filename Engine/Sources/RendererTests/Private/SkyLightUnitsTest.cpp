#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderer/LightUnits.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderViewState.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPipelineContext.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Tasks/TaskSystem.h>
#include <Passes/DeferredLighting.PsDeferredLighting.g.h> // gViewParamsCB(PerView 定数のミラー)
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

// HDRI 環境(cooked TextureCube)の**単位**の検証。
//
// シーンカラーは「物理値 × kLightPreExposure」の空間にいる(ライトは lux/cd をそのまま通し、手続き
// スカイは太陽 lux から作られる)。外部キューブだけはピクセル値が相対輝度で絶対単位を持たないため、
// kHdriToSceneRadiance で物理空間へ載せてからでないと IBL に流せない。2026-09 にこの換算が丸ごと
// 抜けていて、HDRI 環境へ切り替えた view だけが数 EV 明るかった(固定露出のアセットプレビューで発覚)。
// 掛け忘れは「シェーダ定数へ渡す値」の問題なので、定数の定義を照合するだけでは捕まらない。
// ここは**実際に焼いた SH 係数を CPU へ読み戻して**、放射照度がシーンカラー空間にいることを見る。
namespace zen::test
{
	namespace
	{
		// SH9 の DC 基底。一様環境では L0 だけが残る(SkyLightCapture.CsSkyIrradianceSh の格納規約)。
		constexpr float kY0{ 0.282095f };

		/** float → half(最近接丸め)。環境キューブは実描画と同じ RGBA16F で置く。 */
		[[nodiscard]] uint16_t FloatToHalf(const float value)
		{
			uint32_t bits{};
			std::memcpy(&bits, &value, sizeof(bits));
			const uint32_t sign{ (bits >> 16) & 0x8000u };
			const int32_t exponent{ static_cast<int32_t>((bits >> 23) & 0xFFu) - 127 };
			const uint32_t mantissa{ bits & 0x7FFFFFu };
			if (exponent >= 16) { return static_cast<uint16_t>(sign | 0x7BFFu); }
			if (exponent >= -14)
			{
				const uint32_t half{ (static_cast<uint32_t>(exponent + 15) << 10) | (mantissa >> 13) };
				const uint32_t round{ ((mantissa & 0x1FFFu) > 0x1000u) ? 1u : 0u };
				return static_cast<uint16_t>(sign | (half + round));
			}
			if (exponent < -25) { return static_cast<uint16_t>(sign); }
			const uint32_t full{ mantissa | 0x800000u };
			const int32_t shift{ -exponent - 1 };
			const uint32_t denorm{ (full + (1u << (shift - 1))) >> shift };
			return static_cast<uint16_t>(sign | (denorm >> 13));
		}

		/**
		* 全テクセルが同一放射輝度のキューブ(= 一様な HDRI)。TextureCube ビューの SRV を返す。
		* 生成したテクスチャは owned へ積む(破棄は呼び手の責任)。
		*/
		[[nodiscard]] uint32_t CreateUniformCubeSrv(rhi::Device& device, const float radiance,
			std::vector<rhi::TextureHandle>& owned)
		{
			// 32 px × RGBA16F = 256B/行 = 行ピッチ整列。8 px にすると Debug の
			// GetTextureUploadLayout 検算(フォーマット表 vs D3D12 フットプリント)に引っかかる。
			constexpr uint32_t kFace{ 32 };
			rhi::TextureCreateDesc desc{};
			desc.width = kFace;
			desc.height = kFace;
			desc.depthOrArraySize = 6;
			desc.format = rhi::TextureFormat::R16G16B16A16_Float;
			desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
			desc.debugName = u8"SkyLightUnitsUniformCube";
			const rhi::TextureHandle cube{ device.CreateTexture(desc) };
			owned.push_back(cube);

			std::vector<uint16_t> face(static_cast<size_t>(kFace) * kFace * 4);
			for (size_t i{ 0 }; i < static_cast<size_t>(kFace) * kFace; ++i)
			{
				face[i * 4 + 0] = FloatToHalf(radiance);
				face[i * 4 + 1] = FloatToHalf(radiance);
				face[i * 4 + 2] = FloatToHalf(radiance);
				face[i * 4 + 3] = FloatToHalf(1.0f);
			}

			rhi::CommandContext* context{ device.AcquireContext(rhi::CommandQueueType::Graphics) };
			context->TextureLayoutBarrier({ .texture = cube,
				.before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
			std::vector<rhi::BufferHandle> stagings{};
			for (uint32_t slice{ 0 }; slice < 6; ++slice)
			{
				// レイアウトは**ミップ**引数(スライスではない)。1 ミップなので常に 0。
				const rhi::TextureUploadLayout layout{ device.GetTextureUploadLayout(cube, 0) };
				const rhi::BufferHandle staging{ device.CreateBuffer({ .sizeInBytes = layout.totalBytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload,
					.debugName = u8"SkyLightUnitsCubeStaging" }) };
				uint8_t* mapped{ static_cast<uint8_t*>(device.GetMappedAddress(staging)) };
				for (uint32_t y{ 0 }; y < kFace; ++y)
				{
					std::memcpy(mapped + y * layout.rowPitchInBytes,
						reinterpret_cast<const uint8_t*>(face.data()) + static_cast<size_t>(y) * kFace * 8,
						static_cast<size_t>(kFace) * 8);
				}
				context->CopyBufferToTexture(cube, 0, slice, staging, 0);
				stagings.push_back(staging);
			}
			context->TextureLayoutBarrier({ .texture = cube,
				.before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::SrvCompute });
			rhi::CommandContext* contexts[]{ context };
			device.WaitCpu(device.GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
			for (const rhi::BufferHandle staging : stagings) { device.DestroyBuffer(staging); }

			const rhi::TextureViewDesc cubeView{ .dimension = rhi::TextureViewDimension::TextureCube };
			return device.GetSrvIndex(cube, cubeView);
		}

		class SkyLightUnitsTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Full,
					.rootSignature = zen::MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				_device->ClearValidationMessages();
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
				_shaders = std::make_unique<ShaderLibrary>();
				_psoCache = std::make_unique<PsoCache>(*_device);
				_feature = std::make_unique<SkyLightFeature>(*_device, *_shaders, *_psoCache);
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				_feature.reset(); // 永続リソースを持っているのでデバイスより先に畳む
				for (const rhi::TextureHandle texture : _textures) { _device->DestroyTexture(texture); }
				for (const rhi::BufferHandle buffer : _buffers) { _device->DestroyBuffer(buffer); }
				_psoCache.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			/** 全テクセルが同一放射輝度のキューブ(= 一様な HDRI)。TextureCube ビューの SRV を返す。 */
			[[nodiscard]] uint32_t CreateUniformCubeSrv(const float radiance)
			{
				return zen::test::CreateUniformCubeSrv(*_device, radiance, _textures);
			}

			/** 環境を設定して IBL を 1 回焼く(実運用と同じ入口 = UpdateEnvironmentCapture)。 */
			void BakeEnvironment(const uint32_t cubeSrv, const float intensity)
			{
				_feature->SetCubeSource(cubeSrv);
				_feature->SetCubeSourceTransform(0.0f, intensity);
				_device->BeginFrame();
				RenderGraph graph{ *_device, *_pool };
				_feature->UpdateEnvironmentCapture(graph);
				graph.Compile();
				_device->WaitCpu(graph.Execute());
				_device->EndFrame();
			}

			/**
			* 焼けた SH9 から一様成分の放射照度を復元する。格納規約は cosine 畳み込みと 1/π を
			* 焼き込み済み(消費側は Σ sh[i]·Y_i(N) をそのまま拡散に使う)なので、一様環境では
			* sh[0]·Y_0 が「その環境に囲まれた面の拡散出力 / albedo」= 環境の放射輝度に等しい。
			*/
			[[nodiscard]] float ReadUniformRadiance()
			{
				constexpr size_t kShBytes{ 9 * 4 * sizeof(float) };
				const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = kShBytes,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
					.debugName = u8"SkyLightUnitsShReadback" }) };
				_buffers.push_back(readback);
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->CopyBuffer(readback, 0, _feature->IrradianceShBuffer(), 0, kShBytes);
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));

				float coefficients[9 * 4]{};
				std::memcpy(coefficients, _device->GetMappedAddress(readback), kShBytes);
				return coefficients[0] * kY0;
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
			std::unique_ptr<SkyLightFeature> _feature{};
			std::vector<rhi::TextureHandle> _textures{};
			std::vector<rhi::BufferHandle> _buffers{};
		};
	}

	// ---- 基準: HDRI の生値ではなく「物理輝度 × プリ露出」が IBL へ届く。 ----
	// 換算が抜けると 1/kHdriToSceneRadiance 倍(既定で約 6.7 倍)ずれるので、緩い許容でも必ず落ちる。
	TEST_F(SkyLightUnitsTest, ExternalCubeIrradianceLandsInSceneRadianceSpace)
	{
		constexpr float kCubeValue{ 0.4f }; // 相対輝度(同梱の既定環境の平均がこの辺り)
		BakeEnvironment(CreateUniformCubeSrv(kCubeValue), 1.0f);

		const float expected{ kCubeValue * kHdriToSceneRadiance };
		EXPECT_NEAR(ReadUniformRadiance(), expected, expected * 0.02f)
			<< "HDRI の単位換算(kHdriToSceneRadiance)が IBL キャプチャに届いていない。"
			<< " 生値のままだと " << (1.0f / kHdriToSceneRadiance) << " 倍明るくなる";
	}

	// ---- 桁の整合: 物理光量から作ったライトと同じ空間にいる。 ----
	// 「HDRI 1.0 = kHdriUnitLuminance cd/m²」の規約が、ライトの lux/cd → 内部レンジ換算
	// (kLightPreExposure)と同じ係数を通っていること。片方だけ動かすと約 16 EV ずれる。
	TEST_F(SkyLightUnitsTest, HdriUnitMatchesPhysicalLightPreExposure)
	{
		constexpr float kCubeValue{ 1.0f };
		BakeEnvironment(CreateUniformCubeSrv(kCubeValue), 1.0f);

		// 同じ輝度を物理値(cd/m²)で書いて、ライトと同じ経路で内部レンジへ落とした値。
		const float physical{ kCubeValue * kHdriUnitLuminance * kLightPreExposure };
		EXPECT_NEAR(ReadUniformRadiance(), physical, physical * 0.02f);
	}

	// ---- 環境強度はユーザーの倍率。単位換算の上に線形に乗る(片方を他方で代用しない)。 ----
	TEST_F(SkyLightUnitsTest, EnvironmentIntensityScalesOnTopOfTheUnitConversion)
	{
		constexpr float kCubeValue{ 0.4f };
		constexpr float kIntensity{ 3.0f };
		const uint32_t cubeSrv{ CreateUniformCubeSrv(kCubeValue) };

		BakeEnvironment(cubeSrv, 1.0f);
		const float atUnitIntensity{ ReadUniformRadiance() };
		BakeEnvironment(cubeSrv, kIntensity);
		const float atTripleIntensity{ ReadUniformRadiance() };

		const float expected{ atUnitIntensity * kIntensity };
		EXPECT_NEAR(atTripleIntensity, expected, expected * 0.02f);
	}

	// ---- 背景と IBL の一致: 両方が掛ける係数は 1 つ(CubeSourceRadianceScale)。 ----
	// 背景パス(EnvironmentBackgroundPass)が生の環境強度を掛けると、映り込みと背景がずれる。
	TEST_F(SkyLightUnitsTest, RadianceScaleIsTheOnlyFactorForBothIblAndBackground)
	{
		_feature->SetCubeSourceTransform(0.0f, 2.0f);
		EXPECT_FLOAT_EQ(_feature->CubeSourceIntensity(), 2.0f) << "環境強度はユーザーが書いた値のまま返す";
		EXPECT_FLOAT_EQ(_feature->CubeSourceRadianceScale(), 2.0f * kHdriToSceneRadiance);
		EXPECT_NE(_feature->CubeSourceRadianceScale(), _feature->CubeSourceIntensity())
			<< "単位換算が素通しになっている";
	}

	// ================================================================================================
	// 背景パスの**画素**。IBL 側(上のテスト群)と違い、ここは SkyNode が背景へ渡す係数の取り違え
	// — 生の環境強度を渡すと背景だけが単位換算のぶんズレ、映り込みと背景が食い違う — を捕まえる。
	// 実パイプラインを 1 フレーム回し、ジオメトリの無い画素(= 背景)の HDR シーンカラーを読み戻す。
	// ================================================================================================
	namespace
	{
		/** half → float(RGBA16F のシーンカラーを読み戻すため)。 */
		[[nodiscard]] float HalfToFloat(const uint16_t value)
		{
			const uint32_t sign{ static_cast<uint32_t>(value & 0x8000u) << 16 };
			const uint32_t exponent{ static_cast<uint32_t>(value >> 10) & 0x1Fu };
			const uint32_t mantissa{ static_cast<uint32_t>(value) & 0x3FFu };
			uint32_t bits{};
			if (exponent == 0)
			{
				if (mantissa == 0) { bits = sign; }
				else
				{
					// 非正規化数: 先頭ビットが立つまで左シフトして指数を下げる。
					uint32_t shifted{ mantissa };
					int32_t exp{ -1 };
					while ((shifted & 0x400u) == 0) { shifted <<= 1; --exp; }
					shifted &= 0x3FFu;
					bits = sign | (static_cast<uint32_t>(exp + 127 - 14) << 23) | (shifted << 13);
				}
			}
			else if (exponent == 0x1Fu) { bits = sign | 0x7F800000u | (mantissa << 13); }
			else { bits = sign | ((exponent + 127 - 15) << 23) | (mantissa << 13); }
			float result{};
			std::memcpy(&result, &bits, sizeof(result));
			return result;
		}

		/** HDR シーンカラーをリードバックバッファへ落とすだけのノード(テスト専用の観測点)。 */
		class CaptureSceneColorNode final : public IRenderPipelineNode
		{
		public:
			ZEN_RENDER_PIPELINE_NODE(u8"Test.CaptureSceneColor")
			static void Describe(RenderPipelineNodeDeclarationBuilder& builder)
			{
				// AfterOutput = HDR シーンカラーへの書き手がもう居ない位置。
				builder.Phase(RenderPhase::AfterOutput).Branches(RenderBranchMask::Main).Requires<SceneColorProduct>();
			}
			void BuildGraph(RenderPipelineContext& ctx) override
			{
				// 読み戻しはグラフ内で完結させる(PostProcessPassTest と同じ作法: SRV として読み宣言し、
				// 実行では CopyTextureToBuffer でリードバックバッファへ落とす)。
				const RGTextureHandle sceneColor{ ctx.Read<SceneColorProduct>() };
				const RGBufferHandle target{ ctx.graph.ImportBuffer(u8"SkyLightUnitsReadback", readbackBuffer,
					rhi::BufferDesc{ .sizeInBytes = readbackBytes, .usage = rhi::BufferUsage::CopyDst,
						.memory = rhi::MemoryAccess::Readback },
					rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
				struct ReadbackData final { RGTextureSRV source{}; };
				ctx.graph.AddComputePass<ReadbackData>(u8"SkyLightUnitsReadbackCopy",
					[&](ComputePassBuilder& builder, ReadbackData& data)
					{
						data.source = builder.Read(ctx.graph.CreateSRV(sceneColor), rhi::PipelineAccess::CopySrc);
						(void)builder.Write(target, rhi::PipelineAccess::CopyDst);
						builder.SideEffect(); // グラフ外へ出す読み戻し = カリングさせない
					},
					[buffer = readbackBuffer, sceneColor](const RenderGraphRegistry& registry, const ReadbackData&,
						rhi::CommandContext& commandContext)
					{
						commandContext.CopyTextureToBuffer(buffer, 0, registry.GetTexture(sceneColor), 0, 0);
					});
				++captures;
			}

			rhi::BufferHandle readbackBuffer{};
			uint64_t readbackBytes{ 0 };
			uint32_t captures{ 0 };
		};
	}

	TEST(SkyLightUnitsPipeline, EnvironmentBackgroundPixelCarriesTheSameUnitConversionAsTheIbl)
	{
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(rhi::DeviceDesc{
			.validationLevel = rhi::ValidationLevel::Full, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		device->ClearValidationMessages();
		{
			constexpr float kCubeValue{ 0.4f };
			constexpr float kIntensity{ 1.5f }; // 単位換算と環境強度の両方が乗ることを 1 枚で見る
			constexpr uint32_t kWidth{ 64 };
			constexpr uint32_t kHeight{ 64 };

			RenderSystem system{ std::move(device) };
			RenderScene scene{ system };
			RenderGraphResourcePool pool{ system.GetDevice() };
			TaskSystem taskSystem{ TaskSystemDesc{ .debugName = u8"SkyLightUnitsPipelineTest" } };

			ConsoleRegistry& console{ ConsoleRegistry::Get() };
			(void)console.Execute(u8"r.AA 0");
			(void)console.Execute(u8"r.SSR 0");
			(void)console.Execute(u8"r.AutoExposure 0");
			(void)console.Execute(u8"r.VolumetricClouds 0");
			(void)console.Execute(u8"r.VolumetricFog 0");
			(void)console.Execute(u8"r.Bloom 0");
			(void)console.Execute(u8"r.DOF 0");
			(void)console.Execute(u8"r.MotionBlur 0");
			// SSS の中間 RT は Debug の「NOT_ZEROED な RT は Clear/Discard/Copy が先」検査に引っかかる
			// (このテストの対象ではないので積まない)。
			(void)console.Execute(u8"r.SSS 0");

			// 寄与しないライトを 1 本ずつ置く(ライト 0 本のシーンはライトバッファが未確保で別問題になる)。
			// 背景はジオメトリの無い画素にだけ書かれるので、直接光の有無は測る値に影響しない。
			GpuDirectionalLight idleSun{};
			idleSun.intensity = 0.0f;
			(void)scene.GetDirectionalLightFeature().AcquireLight(idleSun, false);
			GpuPointLight idleBulb{};
			idleBulb.intensity = 0.0f;
			(void)scene.GetPointLightFeature().AcquireLight(idleBulb, false);

			// アップロードは device フレームの中で行う(RenderSystem 配下ではフレーム外にコマンド
			// アロケータが無い)。
			std::vector<rhi::TextureHandle> owned{};
			system.GetDevice().BeginFrame();
			const uint32_t cubeSrv{ CreateUniformCubeSrv(system.GetDevice(), kCubeValue, owned) };
			system.GetDevice().EndFrame();
			scene.GetSkyLightFeature().SetCubeSource(cubeSrv);
			scene.GetSkyLightFeature().SetCubeSourceTransform(0.0f, kIntensity);

			// 読み戻し先。RGBA16F の 1 行 = 64 px × 8B = 512B で 256B 整列済み(コピーの行ピッチ要件)。
			constexpr uint64_t kRowPitch{ kWidth * 8 };
			static_assert(kRowPitch % 256 == 0, "コピーの行ピッチは 256B 整列であること");
			const rhi::BufferHandle readback{ system.GetDevice().CreateBuffer({
				.sizeInBytes = kRowPitch * kHeight, .usage = rhi::BufferUsage::CopyDst,
				.memory = rhi::MemoryAccess::Readback, .debugName = u8"SkyLightUnitsPixelReadback" }) };
			ASSERT_TRUE(readback.IsValid());

			RenderPipeline& pipeline{ system.GetOrCreateViewportPipeline(1) };
			auto captureNode{ std::make_unique<CaptureSceneColorNode>() };
			captureNode->readbackBuffer = readback;
			captureNode->readbackBytes = kRowPitch * kHeight;
			CaptureSceneColorNode* const captureNodePtr{ captureNode.get() };
			ASSERT_NE(pipeline.AddNode(std::move(captureNode)), nullptr) << "観測ノードを積めない";

			// ジオメトリを置かない = 全画素が背景(reverse-Z の深度 0)。
			const Matrix44f worldToView{ Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f },
				Quaternion::FromRotationY(0.0f), Vector3f{ 0.0f, 1.0f, 0.0f }).InverseFast() };
			const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, 0.1f) };

			RenderView view{};
			view.SetDimensions(kWidth, kHeight);
			view.SetOutputDimensions(kWidth, kHeight);
			view.SetViewTransforms(worldToView, viewToClip);
			view.SetViewId(1);
			view.SetNearPlane(0.1f);
			RenderViewSettings viewSettings{};
			viewSettings.showGrid = false;
			view.SetSettings(viewSettings);
			// 固定露出は view の基底(Override 付き)へ。解決は本来 ViewportRenderer がするが、ここは直接 Render するので手で組む。
			RenderViewState& viewState{ system.GetOrCreateViewState(1) };
			viewState.postProcessBase.Reset();
			viewState.postProcessBase.Edit<ExposureParams>([](ExposureParams& e) { e.override_mode = true; e.mode = ExposureMode::Manual; });
			viewState.postProcess.Reset();
			viewState.postProcess.BlendAll(viewState.postProcessBase, 1.0f);
			view.SetPostProcess(&viewState.postProcess);
			view.SetFrameIndex(0);

			using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;
			system.GetDevice().BeginFrame();
			system.GetUploads().RetireCompleted();
			system.GetUploads().Flush();
			{
				PerViewConstants perView{};
				perView.viewProj = view.ViewProj();
				perView.invViewProj = view.ViewProj().InverseFast();
				perView.cameraWorldPos = Vector3f{ 0.0f, 1.0f, 0.0f };
				perView.prevViewProj = perView.viewProj;
				perView.prevInvViewProj = perView.invViewProj;
				perView.invViewProjUnjittered = perView.invViewProj;
				const rhi::TransientAllocation viewConstants{
					system.GetDevice().AllocateTransient(sizeof(PerViewConstants), 256) };
				std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
				view.SetViewConstants(viewConstants.gpuAddress);
				view.SetViewConstantsUnjittered(viewConstants.gpuAddress);
			}

			{
				RenderGraph graph{ system.GetDevice(), pool, nullptr, &taskSystem };
				const RGTextureHandle output{ pipeline.Render(graph, &scene, view, system.GetOrCreateViewState(1)) };
				ASSERT_TRUE(output.IsValid());
				EXPECT_EQ(pipeline.DeclarationViolations(), 0u);
				graph.Compile();
				system.GetDevice().WaitCpu(graph.Execute());
			} // グラフを畳んでからフレームを閉じる(import したリソースを壊すのはこの後)
			system.GetDevice().EndFrame();
			system.GetDevice().WaitIdle();
			ASSERT_EQ(captureNodePtr->captures, 1u) << "観測ノードが積まれていない(分岐/位相の取り違え)";

			// ---- 画素の読み取り(中央 1 画素。一様環境なので方向に依らず同じ値)。 ----
			const uint8_t* pixels{ static_cast<const uint8_t*>(system.GetDevice().GetMappedAddress(readback)) };
			const uint16_t* row{ reinterpret_cast<const uint16_t*>(pixels + (kHeight / 2) * kRowPitch) };
			const float green{ HalfToFloat(row[(kWidth / 2) * 4 + 1]) };

			const float expected{ kCubeValue * kIntensity * kHdriToSceneRadiance };
			EXPECT_NEAR(green, expected, expected * 0.02f)
				<< "背景の画素が IBL と同じ単位換算を通っていない(SkyNode が背景へ渡す係数の取り違え)";

			system.GetDevice().WaitIdle();
			system.GetDevice().DestroyBuffer(readback);
			for (const rhi::TextureHandle texture : owned) { system.GetDevice().DestroyTexture(texture); }
			for (const String& message : system.GetDevice().DrainValidationMessages())
			{
				const char* text{ AsChar(message.c_str()) };
				if (std::strstr(text, "WARNING") != nullptr) { continue; }
				ADD_FAILURE() << text;
			}
		}
	}
}
