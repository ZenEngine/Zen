#include "TestPaths.h" // FindSandboxCookedDir(exe 相対)
#include <ZnRenderer/PostProcess/PostProcessSnapshot.h> // 露出を Manual に固定(決定性)
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/GpuMaterial.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Strings/String.h>
#include <ZnCore/Tasks/TaskSystem.h>
#include <Passes/DeferredLighting.PsDeferredLighting.g.h>
#include <cstddef>
#include <cstdio>
#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <system_error>
#include <utility>
#include <vector>

// フル RenderPipeline::Render(全パス同居)をエディタと同じフレームループ(Begin/EndFrame・
// CPU 待ちなし)で回し、静的シーン+静的視点で出力画像がフレーム間で安定することを検証する。
// 単発パス群のテストでは再現しない「パス間相互作用(プールエイリアシング/バリア)」の網。
namespace zen::test
{
	namespace
	{
		using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;
	}

	TEST(FullPipelineStability, CookedSceneImageIsFrameStableWithVisBuffer)
	{
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() }; // exe 相対(CWD 非依存)
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Cooked ディレクトリなし";
		}

		// validation なし(エディタ実機と同条件): GPU-based validation はコマンドリスト実行を
		// 直列化するため、CPU/GPU の重なり由来の不安定はこのレベルでしか観測できない。
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(
			rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		rhi::Device* devicePtr{ device.get() };
		devicePtr->ClearValidationMessages();

		{
			RenderSystem system{ std::move(device) };
			RenderScene scene{ system };
			RenderGraphResourcePool pool{ system.GetDevice() };
			// エディタ実機と同条件: TaskSystem 供給 = バッチ単位の並列コマンド記録
			// (r.ParallelRecording 既定 true)+ MeshFeature 収集のチャンク並列。
			TaskSystem taskSystem{ TaskSystemDesc{ .debugName = u8"FullPipelineTest" } };
			scene.GetMeshFeature().SetTaskSystem(&taskSystem);

			// エディタ実機の再現構成: r.AA 0(ジッタ停止=フレーム毎に同一の画のはず)以外は既定のまま
			// (Shadow/SSAO/Bloom/Grid 有効)。パス集合とプール配置を実機と揃える。
			// テンポラル蓄積を持つもの(雲/フォグ/自動露出/SSR)だけは下で個別に止める — 自動露出の
			// 数値そのものは AutoExposureTest.cpp が見る(ここはフレーム間の同一性だけを見るテスト)。
			ConsoleRegistry& console{ ConsoleRegistry::Get() };
			(void)console.Execute(u8"r.VisBuffer 1");
			// グリッドは view 設定(showGrid)で OFF にする(下の RenderView 構築箇所)。CVar は無い。
			(void)console.Execute(u8"r.AA 0"); // 0=Off 1=TAA 2=FXAA(r.TAA という CVar は無い)
			// GPU オクルージョンは temporal(前フレーム Hi-Z 依存)。このテストは FrameIndex を 0 固定で
			// 同一フレームを繰り返し比較するので、テンポラル前提の履歴と噛み合わない(TAA を切るのと同理由)。
			(void)console.Execute(u8"r.VisBuffer.Occlusion 0");
			// テンポラル蓄積を持つパス(雲/自動露出)だけ止める。それ以外(Shadow/SSAO/Grid/Bloom/
			// Clustered)は既定のまま=エディタ実機相当。フレーム毎に同一の最終画像が出るはずの構成。
			(void)console.Execute(u8"r.VolumetricClouds 0");
			(void)console.Execute(u8"r.VolumetricFog 0"); // froxel フォグも時間再投影を持つ
			(void)console.Execute(u8"r.AutoExposure 0");
			// SSR もテンポラル(前フレーム最終 HDR+履歴。HistoryTexture は「フレームに 1 回」契約)。
			// FrameIndex 0 固定の本テストとは噛み合わないので止める(TAA/占有カリングと同理由)。
			(void)console.Execute(u8"r.SSR 0");

			// 既定マテリアル 1 ブロック(offset 0)を共有バッファへ(bindless index を有効化)。
			// baseColor はゼロ(=真っ黒でライティング結果が全消え)にしない。
			GpuMaterial defaultMaterial{};
			defaultMaterial.baseColor[0] = 0.8f;
			defaultMaterial.baseColor[1] = 0.8f;
			defaultMaterial.baseColor[2] = 0.8f;
			defaultMaterial.baseColor[3] = 1.0f;
			defaultMaterial.roughness = 0.8f;
			const uint32_t paramOffset{ scene.GetMaterialSystem().RegisterBlock(Span<const std::byte>{
				reinterpret_cast<const std::byte*>(&defaultMaterial), sizeof(defaultMaterial) }) };

			// 太陽(directional light)。無灯だと未照明=真っ黒で「描けているか」を画素数で判定できない。
			GpuDirectionalLight sun{};
			sun.intensity = 4.0f;
			sun.direction[0] = 0.3f;
			sun.direction[1] = -0.8f;
			sun.direction[2] = 0.5f;
			const DirectionalLightHandle sunHandle{
				scene.GetDirectionalLightFeature().AcquireLight(sun, false) };

			MaterialShaderCache materialShaders{ system.GetDevice(), system.GetShaderLibrary() };
			MeshMaterialBinding binding{};
			binding.pipeline = materialShaders.DefaultPipeline(MaterialVertexPath::Standard);
			binding.resolvePipeline = materialShaders.DefaultPipeline(MaterialVertexPath::VisBufferResolve);
			binding.paramOffset = paramOffset;
			binding.rtDefaultMaterialLayout = true;

			// エディタ実機はマテリアル毎の resolve PSO で複数バケットになる。同シェーダでも別インスタンスの
			// キャッシュから取れば PSO ハンドルが変わり、bucketOf が分かれる=マルチバケット経路を踏める。
			MaterialShaderCache materialShaders2{ system.GetDevice(), system.GetShaderLibrary() };
			MeshMaterialBinding binding2{ binding };
			binding2.resolvePipeline = materialShaders2.DefaultPipeline(MaterialVertexPath::VisBufferResolve);

			std::vector<StaticMeshRenderResource> resources{};
			for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator{ cookedDir })
			{
				if (entry.path().extension() != L".znasset")
				{
					continue;
				}
				RenderMeshData meshData{};
				if (!ReadMeshAssetFile(entry.path().u8string().c_str(), meshData) || meshData.meshletLods.empty())
				{
					continue;
				}
				resources.push_back(StaticMeshRenderResource::Create(
					system.GetDevice(), system.GetUploads(), meshData, u8"FullPipelineMesh"));
			}
			if (resources.empty())
			{
				// RegisterBlock 等で積んだコピーを送ってから抜ける(GpuUploadManager dtor は Flush 漏れを
				// Expects で落とす。cooked メッシュが 1 個も読めない環境=頂点レイアウト昇版直後も踏む)。
				system.GetUploads().Flush();
				GTEST_SKIP() << "meshlet 付き cooked メッシュなし";
			}
			// エディタ実機の再現: メッシュは非同期ロードで数フレームかけて到着する(容量が成長し、
			// GPU シーン/リストバッファがフレーム毎に再生成される)。ループ内で漸増させる。
			std::vector<MeshHandle> handles{};
			size_t acquired{ 0 };
			const auto acquireSome = [&](size_t count)
			{
				for (size_t n = 0; n < count && acquired < resources.size(); ++n, ++acquired)
				{
					handles.push_back(scene.GetMeshFeature().AcquireMesh(
						resources[acquired], { (acquired % 2 == 0) ? binding : binding2 }, Matrix44f::Identity));
				}
			};

			// 固定視点(実カメラ+実プロジェクション)。解像度はエディタ実機の観測値に合わせる。
			constexpr uint32_t kWidth{ 1141 };
			constexpr uint32_t kHeight{ 478 };
			// harness の Perspective golden と同じ実績のある姿勢(+Z 向き・原点のシーンを見る)。
			const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(3.14159265f), Vector3f{ 0.0f, 0.0f, -2.0f }) };
			const Matrix44f worldToView{ cameraToWorld.InverseFast() };
			const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(
				1.0471976f, static_cast<float>(kWidth) / static_cast<float>(kHeight), 0.1f) };

			constexpr uint32_t kFrames{ 24 };
			constexpr uint32_t kRowPitch{ (kWidth * 8 + 255) & ~255u }; // R16G16B16A16_Float
			constexpr uint32_t kFrameBytes{ kRowPitch * kHeight };
			const rhi::BufferHandle imageReadback{ system.GetDevice().CreateBuffer({
				.sizeInBytes = static_cast<uint64_t>(kFrames) * kFrameBytes,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
				.debugName = u8"FullPipelineReadback" }) };

			// 露出は Manual に固定する(決定性の検証。Auto だと適応が毎フレーム進み、全画素が ±1 LSB ずつ動く =
			// 「安定」を測れない)。露出は view のポストプロセス Snapshot が真実で、r.AutoExposure は同期点で畳み込まれる
			// (テストは同期点を通らない)ので、Snapshot を直接組んで view に差す。登録簿は最初のパイプライン生成で埋まる。
			(void)system.GetOrCreateViewportPipeline(1);
			PostProcessSnapshot postProcess{};
			postProcess.Reset();
			ASSERT_TRUE(postProcess.Edit<ExposureParams>([](ExposureParams& exposure) { exposure.mode = ExposureMode::Manual; }));

			rhi::SyncPoint lastSync{};
			for (uint32_t frame = 0; frame < kFrames; ++frame)
			{
				system.GetDevice().BeginFrame();
				system.GetUploads().RetireCompleted();
				// 非同期ロード相当の漸増。比較基準フレーム(kBaseline=8)までに**全量到着**させる
				// (以降のフレームで新ジオメトリが増えると画像が合法的に変わり「安定」を測れない。
				// 容量成長・バッファ再生成の検証は 0..7 フレームの漸増で踏む)。
				acquireSome((resources.size() + 7) / 8);
				system.GetUploads().Flush();

				RenderView view{};
				view.SetDimensions(kWidth, kHeight);
				view.SetViewTransforms(worldToView, viewToClip);
				view.SetViewId(1);
				view.SetPostProcess(&postProcess); // Manual 露出(上記)
				{
					// メッシュ由来の画素だけを数える(グリッド線を混ぜない)。
					RenderViewSettings viewSettings{};
					viewSettings.showGrid = false;
					view.SetSettings(viewSettings);
				}
				// frameIndex は 0 固定: シャドウ IGN ディザ/SSAO ノイズは frameIndex でアニメーションする
				// 設計(TAA で均す前提)なので、非決定の検証では凍結して分離する。
				view.SetFrameIndex(0);

				PerViewConstants perView{};
				perView.viewProj = view.ViewProj();
				perView.invViewProj = view.ViewProj().InverseFast();
				perView.cameraWorldPos = Vector3f{ 2.0f, 3.0f, -6.0f };
				perView.prevViewProj = perView.viewProj;
				perView.prevInvViewProj = perView.invViewProj;
				perView.invViewProjUnjittered = perView.invViewProj;
				perView.frameIndex = 0; // ノイズアニメーション凍結(上記コメント参照)
				const rhi::TransientAllocation viewConstants{
					system.GetDevice().AllocateTransient(sizeof(PerViewConstants), 256) };
				std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
				view.SetViewConstants(viewConstants.gpuAddress);

				RenderGraph graph{ system.GetDevice(), pool, nullptr, &taskSystem };
				const RGTextureHandle color{ system.GetOrCreateViewportPipeline(1).Render(graph, &scene, view, system.GetOrCreateViewState(1)) };

				// 出力画像をフレーム別スロットへ(読み手がいることで最終パスの culling も防ぐ)。
				const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"FullPipelineReadback", imageReadback,
					rhi::BufferDesc{ .sizeInBytes = static_cast<uint64_t>(kFrames) * kFrameBytes,
						.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
					rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
				struct ImageCopyPassData
				{
					RGTextureSRV color{};
				};
				graph.AddComputePass<ImageCopyPassData>(u8"FullPipelineImageCopy",
					[&](ComputePassBuilder& builder, ImageCopyPassData& data)
					{
						data.color = builder.Read(graph.CreateSRV(color), rhi::PipelineAccess::CopySrc);
						(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
					},
					[imageReadback, frame, color](
						const RenderGraphRegistry& registry, const ImageCopyPassData&, rhi::CommandContext& ctx)
					{
						ctx.CopyTextureToBuffer(imageReadback, frame * kFrameBytes, registry.GetTexture(color), 0, 0);
					});

				graph.Compile();
				lastSync = graph.Execute(); // CPU 待ちなし = 実機同様のフレーム重なり
				system.GetDevice().EndFrame();
			}
			system.GetDevice().WaitCpu(lastSync);
			system.GetDevice().WaitIdle();

			// 合否は最終画像のバイト比較(テンポラル蓄積 off = フレーム毎に同一のはず)。
			{
				const uint8_t* pixels{ static_cast<const uint8_t*>(system.GetDevice().GetMappedAddress(imageReadback)) };
				constexpr uint32_t kBaseline{ 8 };
				// 全黒同士の一致でも「安定」は通ってしまうため、実際に何か描けていることも検証する
				// (RGBA16F: half の非ゼロ検出で十分)。
				{
					uint32_t nonZeroPixels{ 0 };
					const auto* texels{ reinterpret_cast<const uint16_t*>(pixels + kBaseline * kFrameBytes) };
					for (uint32_t y = 0; y < kHeight; ++y)
					{
						const uint16_t* row{ texels + y * (kRowPitch / 2) };
						for (uint32_t x = 0; x < kWidth; ++x)
						{
							if ((row[x * 4] | row[x * 4 + 1] | row[x * 4 + 2]) != 0)
							{
								++nonZeroPixels;
							}
						}
					}
					std::printf("[fullpipeline] 非ゼロ画素=%u / %u\n", nonZeroPixels, kWidth * kHeight);
					EXPECT_GT(nonZeroPixels, kWidth * kHeight / 20) << "画面がほぼ真っ黒(描けていない)";
				}
				// 成果の宣言違反(Requires せず Read / Optional を Read / Produces せず Write)は全ノード同居で 0 であること。
				EXPECT_EQ(system.GetOrCreateViewportPipeline(1).DeclarationViolations(), 0u) << "ノードの Declare と実アクセスが食い違っている(ログ参照)";
				int unstableFrames{ 0 };
				for (uint32_t frame = kBaseline + 1; frame < kFrames && unstableFrames < 3; ++frame)
				{
					if (std::memcmp(pixels + frame * kFrameBytes, pixels + kBaseline * kFrameBytes, kFrameBytes) != 0)
					{
						++unstableFrames;
						ADD_FAILURE() << "最終画像: frame " << frame << " が基準(frame " << kBaseline << ")と不一致";
						// 差分画素の位置を出す(孤立点=深度タイ / 塊=ドロー欠落 / 走査線=タイル破れの切り分け)。
						int dumped{ 0 };
						for (uint32_t y = 0; y < kHeight && dumped < 24; ++y)
						{
							const auto* rowA{ reinterpret_cast<const uint16_t*>(
								pixels + kBaseline * kFrameBytes + y * kRowPitch) };
							const auto* rowB{ reinterpret_cast<const uint16_t*>(
								pixels + frame * kFrameBytes + y * kRowPitch) };
							for (uint32_t x = 0; x < kWidth && dumped < 24; ++x)
							{
								if (std::memcmp(rowA + x * 4, rowB + x * 4, 8) != 0)
								{
									std::printf("  diff (%u,%u): %04x %04x %04x -> %04x %04x %04x\n",
										x, y, rowA[x * 4], rowA[x * 4 + 1], rowA[x * 4 + 2],
										rowB[x * 4], rowB[x * 4 + 1], rowB[x * 4 + 2]);
									++dumped;
								}
							}
						}
					}
				}
			}

			scene.GetDirectionalLightFeature().ReleaseLight(sunHandle);
			for (const MeshHandle handle : handles)
			{
				scene.GetMeshFeature().ReleaseMesh(handle);
			}
			system.GetDevice().DestroyBuffer(imageReadback);
			for (StaticMeshRenderResource& resource : resources)
			{
				resource.Destroy(system.GetDevice());
			}
			(void)console.Execute(u8"r.VisBuffer 0");
			(void)console.Execute(u8"r.SSR 1"); // 既定へ戻す(他テストへ漏らさない)

			system.GetDevice().WaitIdle();
			for (const String& message : system.GetDevice().DrainValidationMessages())
			{
				const char* text{ AsChar(message.c_str()) };
				if (std::strstr(text, "WARNING") != nullptr) { continue; }
				ADD_FAILURE() << text;
			}
		}
	}
}
