#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPipelineCapabilities.h>
#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/Pipeline/RenderPipelinePlan.h>
#include <ZnRenderer/Pipeline/RenderPipelineRecipe.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRhi/Rhi.h>
#include <Pipeline/Nodes/CollectNode.h>
#include <Pipeline/Nodes/DebugViewNode.h>
#include <Pipeline/Nodes/GBufferNode.h>
#include <Pipeline/Nodes/LightingNode.h>
#include <Pipeline/Nodes/TonemapNode.h>
#include <Pipeline/Nodes/FxaaNode.h>
#include <Pipeline/Nodes/UpscaleNode.h>
#include <Pipeline/Nodes/ExposureNode.h>
#include <Pipeline/Nodes/EditorHudNode.h>
#include <Pipeline/Nodes/SceneOverlayNode.h>
#include <Pipeline/Nodes/PickingNode.h>
#include <Pipeline/Nodes/SkyNode.h>
#include <Pipeline/Nodes/SsrNode.h>
#include <Pipeline/Nodes/SubsurfaceNode.h>
#include <Pipeline/Nodes/TranslucentNode.h>
#include <Pipeline/Nodes/VolumetricFogNode.h>
#include <Pipeline/Nodes/VelocityNode.h>
#include <Pipeline/Nodes/WireframeNode.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <string>

// RenderPipeline の core = Recipe → 登録簿(静的宣言)→ compile/validate(分岐別)→ 通った構成だけ実体化 → 実行計画 / 能力 /
// 成果の固定 slot(RenderPipeline.md §2)。GPU 実行(全ノード同居・宣言違反 0・Wireframe/DebugView 分岐・複数 viewport)は
// FullPipelineStabilityTest / RenderPipelineBranchTest が担う。ここは構造と検証だけ(デバイスは PSO 生成に要る)。
namespace zen::test
{
	namespace
	{
		std::unique_ptr<rhi::Device> MakeDevice()
		{
			return rhi::CreateDevice(rhi::DeviceDesc{
				.validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() });
		}

		struct Fixture final
		{
			std::unique_ptr<rhi::Device> device{ MakeDevice() };
			[[nodiscard]] bool Available() const noexcept { return device != nullptr; }
		};

		/** 検証エラーを「直前の良い計画を維持」で観察するための設定(既定の Fail は ZEN_EXPECTS で落ちる)。 */
		[[nodiscard]] RenderPipelineDesc Lenient()
		{
			RenderPipelineDesc desc{};
			desc.validationPolicy = RenderPipelineValidationPolicy::LastKnownGood;
			return desc;
		}

		[[nodiscard]] int IndexOf(const RenderPipeline& pipeline, const IRenderPipelineNode* node)
		{
			const auto& nodes{ pipeline.Nodes() };
			const auto it{ std::find(nodes.begin(), nodes.end(), node) };
			return it == nodes.end() ? -1 : static_cast<int>(it - nodes.begin());
		}

		[[nodiscard]] bool AnyErrorContains(const std::vector<std::u8string>& errors, const char8_t* needle)
		{
			for (const std::u8string& error : errors)
			{
				if (error.find(needle) != std::u8string::npos)
				{
					return true;
				}
			}
			return false;
		}

		[[nodiscard]] const char* FirstError(const RenderPipeline& pipeline)
		{
			return pipeline.LastCompileErrors().empty() ? "" : reinterpret_cast<const char*>(pipeline.LastCompileErrors().front().c_str());
		}

		/** 拡張ノードの例: スカイの後で SceneColor を差し替える(位相は AfterSky+50)。 */
		class FogOfWarNode final : public IRenderPipelineNode
		{
		public:
			ZEN_RENDER_PIPELINE_NODE(u8"Test.FogOfWar")
			explicit FogOfWarNode(const RenderPipelineBuildContext&) {}
			static void Describe(RenderPipelineNodeDeclarationBuilder& builder)
			{
				builder.Phase(RenderPhase::AfterSky, 50).Requires<SceneColorProduct>().Modifies<SceneColorProduct>();
			}
			void BuildGraph(RenderFrame&) override { ++calls; }
			int calls{ 0 };
		};
		/** FogOfWar と同じ位相キーで SceneColor を差し替える = 順序が曖昧(compile エラー)。 */
		class RivalModifierNode final : public IRenderPipelineNode
		{
		public:
			ZEN_RENDER_PIPELINE_NODE(u8"Test.RivalModifier")
			static void Describe(RenderPipelineNodeDeclarationBuilder& builder)
			{
				builder.Phase(RenderPhase::AfterSky, 50).Requires<SceneColorProduct>().Modifies<SceneColorProduct>();
			}
			void BuildGraph(RenderFrame&) override {}
		};
		/** FogOfWar と同じ位相キーで SceneColor を**読む**だけ = 差し替え前後のどちらを読むか曖昧(compile エラー)。 */
		class SameKeyReaderNode final : public IRenderPipelineNode
		{
		public:
			ZEN_RENDER_PIPELINE_NODE(u8"Test.SameKeyReader")
			SameKeyReaderNode() = default;
			explicit SameKeyReaderNode(const RenderPipelineBuildContext&) {}
			static void Describe(RenderPipelineNodeDeclarationBuilder& builder)
			{
				builder.Phase(RenderPhase::AfterSky, 50).Requires<SceneColorProduct>();
			}
			void BuildGraph(RenderFrame&) override {}
		};
		/** FogOfWar より後の位相キーで SceneColor を読むのに Before で前へ出そうとする = 差し替え→読み手の辺と循環(compile エラー)。 */
		class ReaderBeforeModifierNode final : public IRenderPipelineNode
		{
		public:
			ZEN_RENDER_PIPELINE_NODE(u8"Test.ReaderBeforeModifier")
			ReaderBeforeModifierNode() = default;
			explicit ReaderBeforeModifierNode(const RenderPipelineBuildContext&) {}
			static void Describe(RenderPipelineNodeDeclarationBuilder& builder)
			{
				builder.Phase(RenderPhase::AfterSky, 60).Requires<SceneColorProduct>().Before(u8"Test.FogOfWar");
			}
			void BuildGraph(RenderFrame&) override {}
		};
		/** FogOfWar より後の位相キーで SceneColor を読む(辺 FogOfWar → 読み手が張られ、Recipe 順に関わらず後に並ぶ)。 */
		class ReaderAfterModifierNode final : public IRenderPipelineNode
		{
		public:
			ZEN_RENDER_PIPELINE_NODE(u8"Test.ReaderAfterModifier")
			static void Describe(RenderPipelineNodeDeclarationBuilder& builder)
			{
				builder.Phase(RenderPhase::AfterSky, 60).Requires<SceneColorProduct>();
			}
			void BuildGraph(RenderFrame&) override {}
		};
		/** 同じ位相キーでも After で順序を明示すれば通る。 */
		class OrderedModifierNode final : public IRenderPipelineNode
		{
		public:
			ZEN_RENDER_PIPELINE_NODE(u8"Test.OrderedModifier")
			static void Describe(RenderPipelineNodeDeclarationBuilder& builder)
			{
				builder.Phase(RenderPhase::AfterSky, 50).Requires<SceneColorProduct>().Modifies<SceneColorProduct>().After(u8"Test.FogOfWar");
			}
			void BuildGraph(RenderFrame&) override {}
		};

		/** 誰も作らない成果を要求する(検証で外れる)。 */
		struct OrphanProduct final { static constexpr const char8_t* kName{ u8"Test.Orphan" }; using Type = int; };
		class NeedsOrphanNode final : public IRenderPipelineNode
		{
		public:
			ZEN_RENDER_PIPELINE_NODE(u8"Test.NeedsOrphan")
			static void Describe(RenderPipelineNodeDeclarationBuilder& builder)
			{
				builder.Phase(RenderPhase::AfterLighting, 5).Requires<OrphanProduct>();
			}
			void BuildGraph(RenderFrame&) override {}
		};

		/** 循環: A は B の後、B は A の後。 */
		class CycleA final : public IRenderPipelineNode
		{
		public:
			ZEN_RENDER_PIPELINE_NODE(u8"Test.CycleA")
			static void Describe(RenderPipelineNodeDeclarationBuilder& builder) { builder.Phase(RenderPhase::AfterOutput).After(u8"Test.CycleB"); }
			void BuildGraph(RenderFrame&) override {}
		};
		class CycleB final : public IRenderPipelineNode
		{
		public:
			ZEN_RENDER_PIPELINE_NODE(u8"Test.CycleB")
			static void Describe(RenderPipelineNodeDeclarationBuilder& builder) { builder.Phase(RenderPhase::AfterOutput).After(u8"Test.CycleA"); }
			void BuildGraph(RenderFrame&) override {}
		};

		/** Wireframe 分岐で SceneColor を要求する = その分岐には producer が無い(分岐別の検証で外れる)。 */
		class WireframeNeedsSceneColor final : public IRenderPipelineNode
		{
		public:
			ZEN_RENDER_PIPELINE_NODE(u8"Test.WireframeNeedsSceneColor")
			static void Describe(RenderPipelineNodeDeclarationBuilder& builder)
			{
				builder.Phase(RenderPhase::AfterOutput).Branches(RenderBranchMask::Wireframe).Requires<SceneColorProduct>();
			}
			void BuildGraph(RenderFrame&) override {}
		};
		/** 同じ要求でも Main 分岐だけなら producer(Lighting)がある。 */
		class MainNeedsSceneColor final : public IRenderPipelineNode
		{
		public:
			ZEN_RENDER_PIPELINE_NODE(u8"Test.MainNeedsSceneColor")
			static void Describe(RenderPipelineNodeDeclarationBuilder& builder)
			{
				builder.Phase(RenderPhase::AfterOutput).Branches(RenderBranchMask::Main).Requires<SceneColorProduct>();
			}
			void BuildGraph(RenderFrame&) override {}
		};
		/** BuildGraph で生成される SceneColor を PrepareView で読もうとする = 相の逆行(compile エラー)。 */
		class ReadsSceneColorInPrepare final : public IRenderPipelineNode
		{
		public:
			ZEN_RENDER_PIPELINE_NODE(u8"Test.ReadsSceneColorInPrepare")
			static void Describe(RenderPipelineNodeDeclarationBuilder& builder)
			{
				builder.Phase(RenderPhase::AfterOutput).Branches(RenderBranchMask::Main).Requires<SceneColorProduct>(RenderProductPhase::ViewPrepare);
			}
			void BuildGraph(RenderFrame&) override {}
		};
		/** PrepareView で生成される SunTransmittance なら PrepareView で読める。 */
		class ReadsSunInPrepare final : public IRenderPipelineNode
		{
		public:
			ZEN_RENDER_PIPELINE_NODE(u8"Test.ReadsSunInPrepare")
			static void Describe(RenderPipelineNodeDeclarationBuilder& builder)
			{
				builder.Phase(RenderPhase::AfterOutput).Branches(RenderBranchMask::Main).Requires<SunTransmittanceProduct>(RenderProductPhase::ViewPrepare);
			}
			void BuildGraph(RenderFrame&) override {}
		};

		/** SceneColor と同じ名前を別の型で宣言する(型指紋の矛盾で外れる)。 */
		struct SceneColorImpostor final { static constexpr const char8_t* kName{ u8"SceneColor" }; struct Type final { int a, b, c, d, e; }; };
		class ImpostorNode final : public IRenderPipelineNode
		{
		public:
			ZEN_RENDER_PIPELINE_NODE(u8"Test.Impostor")
			static void Describe(RenderPipelineNodeDeclarationBuilder& builder)
			{
				builder.Phase(RenderPhase::AfterOutput).Optional<SceneColorImpostor>();
			}
			void BuildGraph(RenderFrame&) override {}
		};

		/** Tonemap の差し替え例: 公開契約 Requires<OutputColor, Exposure> → Produces<FinalColor> の別実装(HDR をそのまま LDR 扱いで返す)。 */
		class FilmOutputNode final : public IRenderPipelineNode
		{
		public:
			ZEN_RENDER_PIPELINE_NODE(u8"Test.FilmOutput")
			explicit FilmOutputNode(const RenderPipelineBuildContext&) { ++instances; }
			~FilmOutputNode() override { --instances; }
			static void Describe(RenderPipelineNodeDeclarationBuilder& builder)
			{
				builder.Phase(RenderPhase::BeforeOutput, 10).Branches(RenderBranchMask::Main)
					.Requires<OutputColorProduct>().Requires<ExposureProduct>().Produces<FinalColorProduct>();
			}
			void BuildGraph(RenderFrame& ctx) override { ctx.Write<FinalColorProduct>(ctx.Read<OutputColorProduct>().color); }
			static inline int instances{ 0 };
		};
		/** Upscale の差し替え例: 公開契約 Requires<SceneColor, SceneDepth> → Produces<OutputColor>(FSR 等の自前アップスケーラの形)。 */
		class PassthroughUpscaleNode final : public IRenderPipelineNode
		{
		public:
			ZEN_RENDER_PIPELINE_NODE(u8"Test.PassthroughUpscale")
			explicit PassthroughUpscaleNode(const RenderPipelineBuildContext&) {}
			static void Describe(RenderPipelineNodeDeclarationBuilder& builder)
			{
				builder.Phase(RenderPhase::AfterPostProcess, 100).Branches(RenderBranchMask::Main)
					.Requires<SceneColorProduct>().Requires<SceneDepthProduct>().Produces<OutputColorProduct>();
			}
			void BuildGraph(RenderFrame& ctx) override
			{
				ctx.Write<OutputColorProduct>(OutputColorProduct::Type{ ctx.Read<SceneColorProduct>(), ctx.Read<SceneDepthProduct>() });
			}
		};
		/** 検証に落ちる差し替え(誰も作らない成果を要求する)。Rebuild の失敗経路を踏むために使う。 */
		class BareOutputNode final : public IRenderPipelineNode
		{
		public:
			ZEN_RENDER_PIPELINE_NODE(u8"Test.BareOutput")
			explicit BareOutputNode(const RenderPipelineBuildContext&) { ++instances; }
			~BareOutputNode() override { --instances; }
			static void Describe(RenderPipelineNodeDeclarationBuilder& builder)
			{
				builder.Phase(RenderPhase::BeforeOutput).Branches(RenderBranchMask::Main)
					.Requires<SceneColorProduct>().Requires<OrphanProduct>().Produces<FinalColorProduct>();
			}
			void BuildGraph(RenderFrame& ctx) override { ctx.Write<FinalColorProduct>(ctx.Read<SceneColorProduct>()); }
			static inline int instances{ 0 };
		};

		template<class T>
		std::unique_ptr<IRenderPipelineNode> Make(const RenderPipelineBuildContext& context)
		{
			return std::make_unique<T>(context);
		}

		/** テスト中の登録を確実に戻す。 */
		struct ScopedRegistration final
		{
			const char8_t* id;
			bool registered;
			ScopedRegistration(const char8_t* id_, const RenderPipelineNodeFactory factory, const RenderPipelineNodeDescribeFn describe) : id{ id_ }
			{
				registered = RenderPipelineNodeRegistry::Get().Register(id, factory, describe);
			}
			~ScopedRegistration()
			{
				if (registered)
				{
					RenderPipelineNodeRegistry::Get().Unregister(id);
				}
			}
		};
	}

	TEST(RenderPipelineNodes, DefaultRecipeCompilesWithoutErrorsInDependencyOrder)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(fixture.device) };
		RenderPipeline pipeline{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache() };

		EXPECT_FALSE(pipeline.HasValidationErrors()) << "標準構成に検証エラー: " << FirstError(pipeline);
		EXPECT_EQ(pipeline.Nodes().size(), 35u); // 標準 30 + Effect(EffectSystem.md)+ LocalExposure + Hair + HairShadow(StrandHair.md)+ Reflections(反射の層)
		// 依存順: Collect < GBuffer < Lighting < Sky < VolumetricFog < Exposure < Upscale < Tonemap < Fxaa < SceneOverlay < EditorHud。
		const int collect{ IndexOf(pipeline, pipeline.FindNode<CollectNode>()) };
		const int gbuffer{ IndexOf(pipeline, pipeline.FindNode<GBufferNode>()) };
		const int lighting{ IndexOf(pipeline, pipeline.FindNode<LightingNode>()) };
		const int sky{ IndexOf(pipeline, pipeline.FindNode<SkyNode>()) };
		const int fog{ IndexOf(pipeline, pipeline.FindNode<VolumetricFogNode>()) };
		const int exposure{ IndexOf(pipeline, pipeline.FindNode<ExposureNode>()) };
		const int upscale{ IndexOf(pipeline, pipeline.FindNode<UpscaleNode>()) };
		const int tonemap{ IndexOf(pipeline, pipeline.FindNode<TonemapNode>()) };
		const int fxaa{ IndexOf(pipeline, pipeline.FindNode<FxaaNode>()) };
		const int sceneOverlay{ IndexOf(pipeline, pipeline.FindNode<SceneOverlayNode>()) };
		const int hud{ IndexOf(pipeline, pipeline.FindNode<EditorHudNode>()) };
		ASSERT_GE(collect, 0);
		EXPECT_LT(collect, gbuffer);
		EXPECT_LT(gbuffer, lighting);
		EXPECT_LT(lighting, sky);
		EXPECT_LT(sky, fog);
		EXPECT_LT(fog, exposure);
		EXPECT_LT(exposure, upscale);
		EXPECT_LT(upscale, tonemap);
		EXPECT_LT(tonemap, fxaa);
		EXPECT_LT(fxaa, sceneOverlay);
		EXPECT_LT(sceneOverlay, hud);
		// 分岐: Wireframe 分岐は Collect + Wireframe + EditorHud(全分岐の HUD)。DebugView 分岐は Tonemap / SceneOverlay(深度を読む)
		// を含まず、Exposure(露出成果)と EditorHud を含む。
		const RenderPipelinePlan& plan{ pipeline.Plan() };
		const auto& wire{ plan.Branch(RenderBranch::Wireframe) };
		EXPECT_EQ(wire.size(), 3u);
		EXPECT_EQ(wire.front(), pipeline.FindNode<CollectNode>());
		EXPECT_EQ(wire[1], pipeline.FindNode<WireframeNode>());
		EXPECT_EQ(wire.back(), pipeline.FindNode<EditorHudNode>());
		const auto& debug{ plan.Branch(RenderBranch::DebugView) };
		EXPECT_EQ(std::find(debug.begin(), debug.end(), pipeline.FindNode<TonemapNode>()), debug.end());
		EXPECT_EQ(std::find(debug.begin(), debug.end(), pipeline.FindNode<SceneOverlayNode>()), debug.end());
		EXPECT_NE(std::find(debug.begin(), debug.end(), pipeline.FindNode<LightingNode>()), debug.end());
		EXPECT_NE(std::find(debug.begin(), debug.end(), pipeline.FindNode<ExposureNode>()), debug.end());
		EXPECT_EQ(debug.back(), pipeline.FindNode<EditorHudNode>());
		{
			// DebugView 分岐でも Exposure は DebugView(露出成果の読み手)より前。
			const auto exposureIt{ std::find(debug.begin(), debug.end(), pipeline.FindNode<ExposureNode>()) };
			const auto debugViewIt{ std::find(debug.begin(), debug.end(), pipeline.FindNode<DebugViewNode>()) };
			EXPECT_LT(exposureIt - debug.begin(), debugViewIt - debug.begin());
		}
		// 能力: Picking が IPickingServices を提供する(旧 OutputServices は成果 Exposure / AfterOutput ノードへ分解済み)。
		EXPECT_EQ(pipeline.Capability<IPickingServices>(), static_cast<IPickingServices*>(pipeline.FindNode<PickingNode>()));
		// 診断(renderpipeline.dump): 実行順の理由が「最後の書き手→成果」で読める(Tonemap は Upscale の OutputColor と Exposure に依る)。
		{
			const std::u8string text{ pipeline.DescribePlan() };
			const std::string_view view{ reinterpret_cast<const char*>(text.data()), text.size() };
			// "→"(U+2192)は UTF-8 の 3 バイト。直後の英字が 16 進として食われないよう文字列を分ける。
			EXPECT_NE(view.find("Upscale\xE2\x86\x92" "OutputColor"), std::string_view::npos) << "Tonemap の前提に Upscale→OutputColor";
			EXPECT_NE(view.find("Exposure\xE2\x86\x92" "Exposure"), std::string_view::npos);
			EXPECT_NE(view.find("Wireframe"), std::string_view::npos) << "分岐ごとに列挙される";
			EXPECT_NE(view.find("OutputColor  "), std::string_view::npos) << "成果の配置が出る";
		}
		// 成果の配置: 全成果が固定 slot を持ち、整列を満たす。PrepareView 生成の成果は相が記録される。
		EXPECT_GT(plan.layout.Slots().size(), 10u);
		for (const RenderPipelineProductLayout::Slot& slot : plan.layout.Slots())
		{
			EXPECT_EQ(slot.offset % slot.align, 0u);
		}
		ASSERT_NE(plan.layout.Find(StringId{ u8"SceneColor" }), nullptr);
		EXPECT_EQ(plan.layout.PhaseOf(StringId{ u8"SceneColor" }), RenderProductPhase::GraphBuild);
		ASSERT_NE(plan.layout.Find(StringId{ u8"SunTransmittance" }), nullptr);
		EXPECT_EQ(plan.layout.PhaseOf(StringId{ u8"SunTransmittance" }), RenderProductPhase::ViewPrepare);
		EXPECT_EQ(RenderPipeline::SelectBranch(ViewMode::Wireframe), RenderBranch::Wireframe);
		EXPECT_EQ(RenderPipeline::SelectBranch(ViewMode::Lit), RenderBranch::Main);
		// sealed: 具象型で内部結合している標準ノードは差し替えできない。
		EXPECT_TRUE(RenderPipelineNodeRegistry::Get().IsSealed(StringId{ u8"GBuffer" }));
		EXPECT_FALSE(RenderPipelineNodeRegistry::Get().IsSealed(StringId{ u8"Tonemap" }));
	}

	TEST(RenderPipelineNodes, SettingsBecomeRecipeOmissionsAndSssIsIndependentOfSsr)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(fixture.device) };
		RenderPipeline pipeline{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache(),
			RenderPipelineDesc{ .editorOverlays = false, .showGizmo = false, .enableSsr = false } };
		EXPECT_FALSE(pipeline.HasValidationErrors());
		EXPECT_EQ(pipeline.FindNode<PickingNode>(), nullptr);
		EXPECT_EQ(pipeline.Capability<IPickingServices>(), nullptr);
		EXPECT_EQ(pipeline.FindNode<EditorHudNode>(), nullptr);   // ゲーム view: エディタ HUD は Recipe から外れる
		EXPECT_NE(pipeline.FindNode<SceneOverlayNode>(), nullptr); // デバッグ描画/履歴検証はゲーム view でも持つ
		EXPECT_EQ(pipeline.FindNode<SsrNode>(), nullptr);
		EXPECT_NE(pipeline.FindNode<SubsurfaceNode>(), nullptr); // 旧構成の抱き合わせは廃止
		uint32_t pickingId{ 0 };
		pipeline.RequestPick(1, 1); // no-op
		EXPECT_FALSE(pipeline.TryConsumePick(0, pickingId));
	}

	TEST(RenderPipelineNodes, ExtensionNodesArePlacedByDependenciesAndRecipe)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(fixture.device) };

		// AddNode: AfterSky+50 = VolumetricFog(AfterSky+0) の後・Translucent(BeforeTransparents) の前。Recipe にも追記される。
		// (Velocity は AfterGBuffer へ移った = 位相の前後関係の相手には使わない。)
		RenderPipeline pipeline{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache() };
		LightingNode* const lightingBefore{ pipeline.FindNode<LightingNode>() };
		const RenderPipelineBuildContext context{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache(), pipeline.Settings() };
		IRenderPipelineNode* const added{ pipeline.AddNode(std::make_unique<FogOfWarNode>(context)) };
		ASSERT_NE(added, nullptr) << FirstError(pipeline);
		EXPECT_FALSE(pipeline.HasValidationErrors());
		EXPECT_EQ(pipeline.FindNode<FogOfWarNode>(), added);
		EXPECT_TRUE(pipeline.Recipe().Contains(StringId{ FogOfWarNode::kNodeId }));
		const int idx{ IndexOf(pipeline, added) };
		EXPECT_GT(idx, IndexOf(pipeline, pipeline.FindNode<VolumetricFogNode>()));
		EXPECT_LT(idx, IndexOf(pipeline, pipeline.FindNode<TranslucentNode>()));
		EXPECT_GT(IndexOf(pipeline, pipeline.FindNode<VelocityNode>()), IndexOf(pipeline, pipeline.FindNode<GBufferNode>()))
			<< "Velocity は G-Buffer の直後(AfterGBuffer)";
		EXPECT_LT(IndexOf(pipeline, pipeline.FindNode<VelocityNode>()), IndexOf(pipeline, pipeline.FindNode<SsrNode>()))
			<< "SSR は Velocity を読める位置(履歴の再投影)";
		EXPECT_EQ(pipeline.FindNode<LightingNode>(), lightingBefore) << "AddNode は既存実体を流用する(作り直さない)";

		// 登録簿 + Recipe: 登録しただけでは積まれず、Recipe が採用して初めて積まれる。
		{
			ScopedRegistration registration{ FogOfWarNode::kNodeId, &Make<FogOfWarNode>, &FogOfWarNode::Describe };
			RenderPipeline notAdopted{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache() };
			EXPECT_EQ(notAdopted.FindNode<FogOfWarNode>(), nullptr);

			RenderPipelineRecipe recipe{ DefaultRenderPipelineRecipe() };
			recipe.InsertAfter(u8"Sky", FogOfWarNode::kNodeId).Disable(u8"Ssr");
			RenderPipeline adopted{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache(), recipe, RenderPipelineDesc{} };
			EXPECT_FALSE(adopted.HasValidationErrors());
			EXPECT_NE(adopted.FindNode<FogOfWarNode>(), nullptr);
			EXPECT_EQ(adopted.FindNode<SsrNode>(), nullptr);
			EXPECT_NE(adopted.FindNode(StringId{ u8"Test.FogOfWar" }), nullptr);

			// 同じ型を instanceId を分けて 2 つ積む(NodeRequest)。FindNode<T> は実行順で最初、FindNode(id) は個別。
			// 同じ位相キーで SceneColor を差し替える 2 つ = 曖昧 → 後着(Fog.B)が外れる。
			RenderPipelineRecipe twice{ DefaultRenderPipelineRecipe() };
			twice.Add(FogOfWarNode::kNodeId, u8"Fog.A").Add(FogOfWarNode::kNodeId, u8"Fog.B").SetParam(u8"Fog.B", u8"Density", 0.5f);
			RenderPipeline two{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache(), twice, Lenient() };
			EXPECT_TRUE(two.HasValidationErrors());
			EXPECT_TRUE(AnyErrorContains(two.LastCompileErrors(), u8"曖昧"));
			EXPECT_NE(two.FindNode(StringId{ u8"Fog.A" }), nullptr);
			EXPECT_EQ(two.FindNode(StringId{ u8"Fog.B" }), nullptr);
			EXPECT_EQ(two.FindNode<FogOfWarNode>(), two.FindNode(StringId{ u8"Fog.A" }));
			EXPECT_FLOAT_EQ(twice.Find(StringId{ u8"Fog.B" })->ParamOr(StringId{ u8"Density" }, 0.0f), 0.5f);
		}
		{
			RenderPipelineRecipe recipe{ DefaultRenderPipelineRecipe() };
			recipe.Add(FogOfWarNode::kNodeId); // 登録簿に無い id = 検証エラー(Fail policy なら落ちるので Lenient)
			RenderPipeline missing{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache(), recipe, Lenient() };
			EXPECT_EQ(missing.FindNode<FogOfWarNode>(), nullptr);
			EXPECT_EQ(missing.Nodes().size(), 35u); // 既定の 35(登録簿に無い FogOfWar は入らない)
			EXPECT_TRUE(missing.HasValidationErrors());
			EXPECT_TRUE(AnyErrorContains(missing.LastCompileErrors(), u8"登録簿"));
		}
	}

	TEST(RenderPipelineNodes, ModifierOrderMustBeExplicitWhenPhaseKeysTie)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(fixture.device) };
		RenderPipeline pipeline{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache(), Lenient() };
		const RenderPipelineBuildContext context{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache(), pipeline.Settings() };
		ASSERT_NE(pipeline.AddNode(std::make_unique<FogOfWarNode>(context)), nullptr);
		// 同じ位相キー・順序辺なし → 曖昧としてエラー(transactional: 追加は捨てられる)。
		EXPECT_EQ(pipeline.AddNode(std::make_unique<RivalModifierNode>()), nullptr);
		EXPECT_TRUE(AnyErrorContains(pipeline.LastCompileErrors(), u8"曖昧"));
		EXPECT_EQ(pipeline.FindNode<RivalModifierNode>(), nullptr);
		// After で順序を明示すれば通る。
		IRenderPipelineNode* const ordered{ pipeline.AddNode(std::make_unique<OrderedModifierNode>()) };
		ASSERT_NE(ordered, nullptr) << FirstError(pipeline);
		EXPECT_FALSE(pipeline.HasValidationErrors());
		EXPECT_GT(IndexOf(pipeline, ordered), IndexOf(pipeline, pipeline.FindNode<FogOfWarNode>()));
	}

	TEST(RenderPipelineNodes, ReaderOrderAgainstModifierIsAnEdgeNotJustPriority)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(fixture.device) };
		RenderPipeline pipeline{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache(), Lenient() };
		const RenderPipelineBuildContext context{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache(), pipeline.Settings() };
		IRenderPipelineNode* const fog{ pipeline.AddNode(std::make_unique<FogOfWarNode>(context)) };
		ASSERT_NE(fog, nullptr) << FirstError(pipeline);
		// 差し替えノードと同じ位相キーで読むだけのノード = 差し替え前後のどちらを読むか曖昧 → エラー(追加は捨てられる)。
		EXPECT_EQ(pipeline.AddNode(std::make_unique<SameKeyReaderNode>()), nullptr);
		EXPECT_TRUE(AnyErrorContains(pipeline.LastCompileErrors(), u8"曖昧"));
		EXPECT_EQ(pipeline.FindNode<SameKeyReaderNode>(), nullptr);
		// 位相キーが後の読み手を Before で差し替えより前へ出す = 差し替え→読み手の辺と矛盾(循環)→ エラー。
		EXPECT_EQ(pipeline.AddNode(std::make_unique<ReaderBeforeModifierNode>()), nullptr);
		EXPECT_TRUE(AnyErrorContains(pipeline.LastCompileErrors(), u8"循環"));
		// 位相キーが後の読み手は辺で差し替えの後に固定される。
		IRenderPipelineNode* const reader{ pipeline.AddNode(std::make_unique<ReaderAfterModifierNode>()) };
		ASSERT_NE(reader, nullptr) << FirstError(pipeline);
		EXPECT_FALSE(pipeline.HasValidationErrors());
		EXPECT_GT(IndexOf(pipeline, reader), IndexOf(pipeline, fog));
	}

	TEST(RenderPipelineNodes, AmbiguousModifierIsDroppedWithoutCascadingCycleErrors)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(fixture.device) };
		ScopedRegistration fog{ FogOfWarNode::kNodeId, &Make<FogOfWarNode>, &FogOfWarNode::Describe };
		ScopedRegistration reader{ SameKeyReaderNode::kNodeId, &Make<SameKeyReaderNode>, &SameKeyReaderNode::Describe };
		ScopedRegistration before{ ReaderBeforeModifierNode::kNodeId, &Make<ReaderBeforeModifierNode>, &ReaderBeforeModifierNode::Describe };
		// Recipe 順: 読み手(50)→ 差し替え(50)→ 差し替えより後の読み手(60, Before(差し替え))。
		// 読み手と差し替えが同じ位相キーで曖昧 → 後着の差し替え(FogOfWar)が外れる。差し替えが消えれば 3 つ目の Before は
		// 相手不在で辺にならず循環しない = 残る(外したノードの辺を残してソートすると巻き添えで外れていた)。
		RenderPipelineRecipe recipe{ DefaultRenderPipelineRecipe() };
		recipe.Add(SameKeyReaderNode::kNodeId).Add(FogOfWarNode::kNodeId).Add(ReaderBeforeModifierNode::kNodeId);
		RenderPipeline pipeline{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache(), recipe, Lenient() };
		EXPECT_TRUE(pipeline.HasValidationErrors());
		EXPECT_TRUE(AnyErrorContains(pipeline.LastCompileErrors(), u8"曖昧"));
		EXPECT_FALSE(AnyErrorContains(pipeline.LastCompileErrors(), u8"循環")) << FirstError(pipeline);
		EXPECT_EQ(pipeline.FindNode<FogOfWarNode>(), nullptr) << "後着の差し替えが外れる";
		EXPECT_NE(pipeline.FindNode<SameKeyReaderNode>(), nullptr) << "先着の読み手は残る";
		EXPECT_NE(pipeline.FindNode<ReaderBeforeModifierNode>(), nullptr) << "外れたノードへの Before は循環にならない";
	}

	TEST(RenderPipelineNodes, ValidationKeepsLastKnownGoodPlanAndIsTransactional)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(fixture.device) };
		RenderPipeline pipeline{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache(), Lenient() };
		const size_t baseline{ pipeline.Nodes().size() };
		LightingNode* const lighting{ pipeline.FindNode<LightingNode>() };

		// producer 不在の必須成果 → compile は失敗し、直前の良い計画と実体がそのまま(追加は捨てられ null)。
		EXPECT_EQ(pipeline.AddNode(std::make_unique<NeedsOrphanNode>()), nullptr);
		EXPECT_TRUE(pipeline.HasValidationErrors());
		EXPECT_EQ(pipeline.FindNode<NeedsOrphanNode>(), nullptr);
		EXPECT_EQ(pipeline.FindNode<LightingNode>(), lighting) << "既存実体は作り直されない";
		EXPECT_EQ(pipeline.LastCompileErrors().size(), 1u);
		EXPECT_TRUE(pipeline.Plan().errors.empty()) << "採用中の計画は検証を通ったもの";
		EXPECT_EQ(pipeline.Nodes().size(), baseline);
		EXPECT_FALSE(pipeline.Recipe().Contains(StringId{ NeedsOrphanNode::kNodeId })) << "Recipe も元に戻る";

		// 循環 → A 単独は通る(B が無ければ After は無視)、B を足すと循環で B は捨てられる。
		ASSERT_NE(pipeline.AddNode(std::make_unique<CycleA>()), nullptr);
		EXPECT_EQ(pipeline.AddNode(std::make_unique<CycleB>()), nullptr);
		EXPECT_NE(pipeline.FindNode<CycleA>(), nullptr);
		EXPECT_EQ(pipeline.FindNode<CycleB>(), nullptr);
		EXPECT_TRUE(AnyErrorContains(pipeline.LastCompileErrors(), u8"循環"));
	}

	TEST(RenderPipelineNodes, DuplicateInstanceIdKeepsFirst)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(fixture.device) };
		RenderPipeline pipeline{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache(), Lenient() };
		const RenderPipelineBuildContext context{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache(), pipeline.Settings() };
		IRenderPipelineNode* const first{ pipeline.AddNode(std::make_unique<FogOfWarNode>(context)) };
		ASSERT_NE(first, nullptr);
		EXPECT_FALSE(pipeline.HasValidationErrors());
		EXPECT_EQ(pipeline.AddNode(std::make_unique<FogOfWarNode>(context)), nullptr); // 同じ instanceId(kNodeId)= 重複
		EXPECT_TRUE(pipeline.HasValidationErrors());
		EXPECT_TRUE(AnyErrorContains(pipeline.LastCompileErrors(), u8"instanceId"));
		EXPECT_EQ(pipeline.FindNode<FogOfWarNode>(), first);
	}

	TEST(RenderPipelineNodes, ValidationIsBranchAwareAndPhaseAware)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(fixture.device) };
		RenderPipeline pipeline{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache(), Lenient() };
		// Wireframe 分岐に SceneColor の producer は無い → その分岐名を挙げて外れる。
		EXPECT_EQ(pipeline.AddNode(std::make_unique<WireframeNeedsSceneColor>()), nullptr);
		EXPECT_TRUE(AnyErrorContains(pipeline.LastCompileErrors(), u8"Wireframe"));
		// Main 分岐だけなら producer(Lighting)がある → 通る。
		IRenderPipelineNode* const node{ pipeline.AddNode(std::make_unique<MainNeedsSceneColor>()) };
		ASSERT_NE(node, nullptr) << FirstError(pipeline);
		const auto& main{ pipeline.Plan().Branch(RenderBranch::Main) };
		EXPECT_NE(std::find(main.begin(), main.end(), node), main.end());
		EXPECT_GT(IndexOf(pipeline, node), IndexOf(pipeline, pipeline.FindNode<LightingNode>()));
		const auto& wire{ pipeline.Plan().Branch(RenderBranch::Wireframe) };
		EXPECT_EQ(std::find(wire.begin(), wire.end(), node), wire.end());
		// 同名の別型(型指紋の矛盾)→ 外れる。
		EXPECT_EQ(pipeline.AddNode(std::make_unique<ImpostorNode>()), nullptr);
		EXPECT_TRUE(AnyErrorContains(pipeline.LastCompileErrors(), u8"型指紋"));
		// 相: BuildGraph 生成の SceneColor を PrepareView で読む宣言は外れる。PrepareView 生成の SunTransmittance なら通る。
		EXPECT_EQ(pipeline.AddNode(std::make_unique<ReadsSceneColorInPrepare>()), nullptr);
		EXPECT_TRUE(AnyErrorContains(pipeline.LastCompileErrors(), u8"相"));
		EXPECT_NE(pipeline.AddNode(std::make_unique<ReadsSunInPrepare>()), nullptr) << FirstError(pipeline);
	}

	TEST(RenderPipelineNodes, TonemapCanBeReplacedAndSealedNodesCannot)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(fixture.device) };
		{
			// Recipe で Tonemap を差し替える。FinalColor を Produces すれば Wireframe/DebugView/オーバーレイはそのまま動く
			// (旧 IOutputServices の契約は無い = 差し替え先に能力の実装を求めない)。
			ScopedRegistration film{ FilmOutputNode::kNodeId, &Make<FilmOutputNode>, &FilmOutputNode::Describe };
			RenderPipelineRecipe recipe{ DefaultRenderPipelineRecipe() };
			recipe.Replace(u8"Tonemap", FilmOutputNode::kNodeId);
			RenderPipeline pipeline{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache(), recipe, RenderPipelineDesc{} };
			EXPECT_FALSE(pipeline.HasValidationErrors()) << FirstError(pipeline);
			EXPECT_EQ(pipeline.FindNode<TonemapNode>(), nullptr);
			EXPECT_NE(pipeline.FindNode<FilmOutputNode>(), nullptr);
			EXPECT_NE(pipeline.FindNode<WireframeNode>(), nullptr);
			EXPECT_NE(pipeline.FindNode<DebugViewNode>(), nullptr);
			EXPECT_NE(pipeline.FindNode<EditorHudNode>(), nullptr);
			EXPECT_NE(pipeline.FindNode<SceneOverlayNode>(), nullptr);
			// FinalColor の Main producer が差し替え先になっても、AfterOutput のオーバーレイはその後ろに並ぶ。
			EXPECT_GT(IndexOf(pipeline, pipeline.FindNode<SceneOverlayNode>()), IndexOf(pipeline, pipeline.FindNode<FilmOutputNode>()));
		}
		{
			// 公開の差し替え点 Upscale: OutputColor を Produces する別実装なら Tonemap / SceneOverlay はそのまま動く。
			ScopedRegistration passthrough{ PassthroughUpscaleNode::kNodeId, &Make<PassthroughUpscaleNode>, &PassthroughUpscaleNode::Describe };
			RenderPipelineRecipe recipe{ DefaultRenderPipelineRecipe() };
			recipe.Replace(u8"Upscale", PassthroughUpscaleNode::kNodeId);
			RenderPipeline pipeline{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache(), recipe, RenderPipelineDesc{} };
			EXPECT_FALSE(pipeline.HasValidationErrors()) << FirstError(pipeline);
			EXPECT_EQ(pipeline.FindNode<UpscaleNode>(), nullptr);
			EXPECT_NE(pipeline.FindNode<PassthroughUpscaleNode>(), nullptr);
			EXPECT_NE(pipeline.FindNode<TonemapNode>(), nullptr);
			EXPECT_NE(pipeline.FindNode<SceneOverlayNode>(), nullptr);
			EXPECT_LT(IndexOf(pipeline, pipeline.FindNode<PassthroughUpscaleNode>()), IndexOf(pipeline, pipeline.FindNode<TonemapNode>()));
		}
		{
			// 検証に落ちる差し替え(producer 不在の成果を要求)→ その実装は実体化されない。
			ScopedRegistration bare{ BareOutputNode::kNodeId, &Make<BareOutputNode>, &BareOutputNode::Describe };
			RenderPipelineRecipe recipe{ DefaultRenderPipelineRecipe() };
			recipe.Replace(u8"Tonemap", BareOutputNode::kNodeId);
			RenderPipeline pipeline{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache(), recipe, Lenient() };
			EXPECT_TRUE(pipeline.HasValidationErrors());
			EXPECT_EQ(pipeline.FindNode<BareOutputNode>(), nullptr);
			EXPECT_EQ(pipeline.FindNode<TonemapNode>(), nullptr);
			EXPECT_NE(pipeline.FindNode<WireframeNode>(), nullptr) << "Wireframe 分岐は Main の FinalColor producer に依存しない";
		}
		{
			// 登録簿で同じ id "Tonemap" をプラグイン実装に差し替える(sealed ではない)。標準登録は上書きしない。
			ScopedRegistration overrideOutput{ u8"Tonemap", &Make<FilmOutputNode>, &FilmOutputNode::Describe };
			EXPECT_TRUE(overrideOutput.registered);
			RenderPipeline pipeline{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache() };
			EXPECT_FALSE(pipeline.HasValidationErrors());
			EXPECT_EQ(pipeline.FindNode<TonemapNode>(), nullptr);
			EXPECT_NE(pipeline.FindNode<FilmOutputNode>(), nullptr);
			EXPECT_NE(pipeline.FindNode(StringId{ u8"Tonemap" }), nullptr) << "instanceId は Recipe の 'Tonemap' のまま";
		}
		{
			// sealed な標準ノード(GBuffer)は差し替えを拒否する。
			ScopedRegistration sealedAttempt{ u8"GBuffer", &Make<FilmOutputNode>, &FilmOutputNode::Describe };
			EXPECT_FALSE(sealedAttempt.registered);
			RenderPipeline pipeline{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache() };
			EXPECT_NE(pipeline.FindNode<GBufferNode>(), nullptr);
		}
		// Unregister 後は標準実装に戻る(次の生成で RegisterIfAbsent が補う)。
		RenderPipeline restored{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache() };
		EXPECT_NE(restored.FindNode<TonemapNode>(), nullptr);
		EXPECT_EQ(FilmOutputNode::instances, 0);
		EXPECT_EQ(BareOutputNode::instances, 0);
	}

	TEST(RenderPipelineNodes, RegistryChangesMarkPipelinesStaleAndRebuildIsTransactional)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(fixture.device) };
		RenderPipeline& pipeline{ system.GetOrCreateViewportPipeline(7, Lenient()) };
		EXPECT_EQ(system.RebuildStalePipelines().rebuilt, 0u);
		{
			ScopedRegistration film{ FilmOutputNode::kNodeId, &Make<FilmOutputNode>, &FilmOutputNode::Describe };
			EXPECT_NE(pipeline.RegistryGeneration(), RenderPipelineNodeRegistry::Get().Generation());
			const RenderSystem::RebuildReport report{ system.RebuildStalePipelines() };
			EXPECT_EQ(report.rebuilt, 1u);
			EXPECT_EQ(report.fellBack, 0u);
			EXPECT_TRUE(report.SafeToUnload());
			EXPECT_EQ(pipeline.RegistryGeneration(), RenderPipelineNodeRegistry::Get().Generation());
			EXPECT_FALSE(pipeline.HasValidationErrors());
			EXPECT_EQ(pipeline.Nodes().size(), 35u); // 標準 30 + Effect(EffectSystem.md)+ LocalExposure + Hair + HairShadow(StrandHair.md)+ Reflections(反射の層)
		}
		{
			// "Tonemap" を検証に落ちる実装に差し替えて Rebuild → 検証に落ちる → 既存のノード/計画がそのまま残る(復旧不要)。
			TonemapNode* const before{ pipeline.FindNode<TonemapNode>() };
			ASSERT_NE(before, nullptr);
			ScopedRegistration bare{ u8"Tonemap", &Make<BareOutputNode>, &BareOutputNode::Describe };
			EXPECT_FALSE(pipeline.Rebuild());
			EXPECT_TRUE(pipeline.HasValidationErrors());
			EXPECT_EQ(pipeline.FindNode<TonemapNode>(), before) << "失敗した Rebuild は既存実体を壊さない";
			EXPECT_NE(pipeline.FindNode<WireframeNode>(), nullptr);
			EXPECT_TRUE(pipeline.Plan().errors.empty());
			EXPECT_EQ(BareOutputNode::instances, 0) << "採用されなかった実体は破棄される";

			// RenderSystem 経由: Rebuild 失敗 → 標準 Recipe へフォールバックしても "Tonemap" が bare のままなので失敗 = failed に数え unload 不可。
			const RenderSystem::RebuildReport report{ system.RebuildStalePipelines() };
			EXPECT_EQ(report.rebuilt, 0u);
			EXPECT_EQ(report.fellBack, 0u);
			EXPECT_EQ(report.failed, 1u);
			EXPECT_FALSE(report.SafeToUnload());
			EXPECT_EQ(pipeline.FindNode<TonemapNode>(), before);
		}
		{
			// プラグインのノードを採用した Recipe → プラグイン unload(登録解除)→ Rebuild は失敗 → 標準 Recipe へフォールバック(unload 可)。
			ScopedRegistration film{ FilmOutputNode::kNodeId, &Make<FilmOutputNode>, &FilmOutputNode::Describe };
			RenderPipelineRecipe custom{ DefaultRenderPipelineRecipe() };
			custom.Replace(u8"Tonemap", FilmOutputNode::kNodeId);
			ASSERT_TRUE(pipeline.RebuildWithRecipe(custom)) << FirstError(pipeline);
			EXPECT_NE(pipeline.FindNode<FilmOutputNode>(), nullptr);
		}
		{
			const RenderSystem::RebuildReport report{ system.RebuildStalePipelines() };
			EXPECT_EQ(report.rebuilt, 0u);
			EXPECT_EQ(report.fellBack, 1u);
			EXPECT_EQ(report.failed, 0u);
			EXPECT_TRUE(report.SafeToUnload());
			EXPECT_EQ(pipeline.FindNode<FilmOutputNode>(), nullptr) << "古いプラグインの実体は残らない";
			EXPECT_NE(pipeline.FindNode<TonemapNode>(), nullptr);
			EXPECT_EQ(FilmOutputNode::instances, 0);
		}
		// 登録を戻して Rebuild → 標準に戻る。
		EXPECT_TRUE(pipeline.Rebuild());
		EXPECT_FALSE(pipeline.HasValidationErrors());
		EXPECT_NE(pipeline.FindNode<TonemapNode>(), nullptr);
		system.DestroyViewportPipeline(7);
	}

	/**
	* 公開面の凍結(RenderPipeline.md §2-1-b): 標準ノードを 1 つずつ Disable したとき「通るべきものは通り、壊れるべきものは compile
	* エラーになる」表。差し替え点(Tonemap / Taa / Upscale / Ssr / Picking / EditorHud)以外の id は内部扱いだが、外したときに
	* 何が起きるかは契約として固定する(暗黙の依存を成果宣言で表しているかの検査でもある)。
	*/
	TEST(RenderPipelineNodes, DisablingEachStandardNodeMatchesTheContractTable)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(fixture.device) };
		struct Row final
		{
			const char8_t* id;
			bool compiles;        // 外しても検証を通るか
			const char8_t* error; // 通らない場合、エラー文に含まれるべき語(producer 不在の成果名 等)
		};
		// 通る = その成果を Requires するノードが無い / Optional 扱い。通らない = 必須成果の producer が消える。
		const Row rows[]{
			{ u8"Wireframe", false, u8"FinalColor" },      // Wireframe 分岐の FinalColor producer が消える(EditorHud が要求)
			{ u8"Decal", true, nullptr },
			{ u8"Effect", true, nullptr },                 // 副作用のみ(半透明パスは Translucent リスト経由で描く)
			{ u8"Hair", true, nullptr },                   // 副作用のみ(SceneColor / SceneDepth へ重ねる。成果は出さない)
			{ u8"HairShadow", true, nullptr },             // 成果は Optional 消費のみ
			{ u8"CloudShadow", true, nullptr },
			{ u8"Ssao", true, nullptr },
			{ u8"Ssr", true, nullptr },                    // 公開の差し替え点。Optional 消費のみ
			{ u8"Picking", true, nullptr },                // 公開の差し替え点。能力は任意
			{ u8"Subsurface", true, nullptr },
			{ u8"PathTracer", true, nullptr },
			{ u8"DebugSpheres", true, nullptr },
			{ u8"Taa", true, nullptr },                    // 公開の差し替え点(XeSS が入れ替える)
			{ u8"PostProcess", true, nullptr },
			{ u8"Exposure", false, u8"Exposure" },         // Tonemap / DebugView が Requires
			{ u8"LocalExposure", true, nullptr },          // Tonemap は Optional 消費(無ければ全体露出だけ)
			{ u8"Upscale", false, u8"OutputColor" },       // 公開の差し替え点。Tonemap / SceneOverlay が Requires = 解像度の契約
			{ u8"DebugView", false, u8"FinalColor" },      // DebugView 分岐の FinalColor producer が消える(EditorHud が要求)
			{ u8"Tonemap", false, u8"FinalColor" },        // 公開の差し替え点。Main の FinalColor producer が消える
			{ u8"Fxaa", true, nullptr },                   // Modifies のみ = 外せる
			{ u8"SceneOverlay", true, nullptr },
			{ u8"EditorHud", true, nullptr },              // 公開の差し替え点(ゲーム view の Recipe が外す)
		};
		for (const Row& row : rows)
		{
			RenderPipelineRecipe recipe{ DefaultRenderPipelineRecipe() };
			recipe.Disable(row.id);
			RenderPipeline pipeline{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache(), recipe, Lenient() };
			const char* const id{ reinterpret_cast<const char*>(row.id) };
			if (row.compiles)
			{
				EXPECT_FALSE(pipeline.HasValidationErrors()) << id << " を外すと: " << FirstError(pipeline);
			}
			else
			{
				EXPECT_TRUE(pipeline.HasValidationErrors()) << id << " を外しても検証が通ってしまう(契約が宣言に無い)";
				EXPECT_TRUE(AnyErrorContains(pipeline.LastCompileErrors(), row.error)) << id << ": " << FirstError(pipeline);
			}
		}
	}

	TEST(RenderPipelineNodes, RecipeAnchorMissingIsValidationError)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(fixture.device) };
		ScopedRegistration film{ FilmOutputNode::kNodeId, &Make<FilmOutputNode>, &FilmOutputNode::Describe };
		{
			// anchor 不在の InsertBefore/After は黙って先頭/末尾へ落とさず、Recipe に記録 → compile の検証エラー。
			RenderPipelineRecipe recipe{ DefaultRenderPipelineRecipe() };
			recipe.InsertBefore(u8"Output", FilmOutputNode::kNodeId); // 旧 id(分割で消えた)
			EXPECT_FALSE(recipe.Contains(StringId{ FilmOutputNode::kNodeId })) << "挿入されない";
			EXPECT_EQ(recipe.Errors().size(), 1u);
			RenderPipeline pipeline{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache(), recipe, Lenient() };
			EXPECT_TRUE(pipeline.HasValidationErrors());
			EXPECT_TRUE(AnyErrorContains(pipeline.LastCompileErrors(), u8"anchor"));
			EXPECT_TRUE(AnyErrorContains(pipeline.LastCompileErrors(), u8"Output"));
		}
		{
			RenderPipelineRecipe recipe{ DefaultRenderPipelineRecipe() };
			recipe.Replace(u8"Output", FilmOutputNode::kNodeId); // 旧 id を Replace = 末尾追加ではなくエラー
			EXPECT_FALSE(recipe.Contains(StringId{ FilmOutputNode::kNodeId }));
			EXPECT_EQ(recipe.Errors().size(), 1u);
		}
		{
			// 正しい anchor なら従来どおり。
			RenderPipelineRecipe recipe{ DefaultRenderPipelineRecipe() };
			recipe.InsertAfter(u8"Tonemap", FilmOutputNode::kNodeId).Disable(u8"Tonemap");
			EXPECT_TRUE(recipe.Errors().empty());
			RenderPipeline pipeline{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache(), recipe, RenderPipelineDesc{} };
			EXPECT_FALSE(pipeline.HasValidationErrors()) << FirstError(pipeline);
			EXPECT_NE(pipeline.FindNode<FilmOutputNode>(), nullptr);
		}
	}

	/**
	* 状態の寿命(RenderFrameContextCleanup.md §5-3): ビュー単位の履歴(ViewportHistory)はパイプラインと別キー管理で、
	* Recipe の再構築(Rebuild / 登録簿の世代進行)を跨いで**同じ実体が残る**。捨てるのは DestroyViewState だけ。
	*/
	TEST(RenderPipelineNodes, ViewStateSurvivesPipelineRebuild)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(fixture.device) };
		RenderPipeline& pipeline{ system.GetOrCreateViewportPipeline(9, Lenient()) };
		ViewportHistory& state{ system.GetOrCreateViewState(9) };
		state.autoExposure.epoch = 5;
		state.autoExposure.resetAdaptation = false;

		// Recipe の再構築(同じ Recipe)でも、登録簿の世代が進んで作り直されても、履歴の実体は不変。
		EXPECT_TRUE(pipeline.Rebuild());
		EXPECT_EQ(&system.GetOrCreateViewState(9), &state);
		{
			ScopedRegistration film{ FilmOutputNode::kNodeId, &Make<FilmOutputNode>, &FilmOutputNode::Describe };
			EXPECT_EQ(system.RebuildStalePipelines().rebuilt, 1u);
		}
		EXPECT_EQ(&system.GetOrCreateViewState(9), &state);
		EXPECT_EQ(state.autoExposure.epoch, 5u);
		EXPECT_FALSE(state.autoExposure.resetAdaptation);

		// 明示破棄だけが捨てる。
		system.DestroyViewState(9);
		EXPECT_EQ(system.FindViewState(9), nullptr);
		system.DestroyViewportPipeline(9);
	}

	TEST(RenderPipelineProducts, StoreEnforcesDeclarationsTypeFingerprintsAndPhases)
	{
		// デバイス不要: 配置 + ストア + 宣言だけ。
		RenderPipelineProductLayout layout{};
		EXPECT_TRUE(layout.Add(RenderPipelineBlackboard::TypeInfo<SceneColorProduct>()));
		EXPECT_TRUE(layout.Add(RenderPipelineBlackboard::TypeInfo<LightInputsProduct>()));
		EXPECT_TRUE(layout.Add(RenderPipelineBlackboard::TypeInfo<SunTransmittanceProduct>()));
		EXPECT_TRUE(layout.SetPhase(StringId{ SunTransmittanceProduct::kName }, RenderProductPhase::ViewPrepare));
		EXPECT_TRUE(layout.Add(RenderPipelineBlackboard::TypeInfo<SceneColorProduct>())) << "同じ指紋の再登録は no-op";
		EXPECT_FALSE(layout.Add(RenderPipelineBlackboard::TypeInfo<SceneColorImpostor>())) << "同名の別型は拒否";
		EXPECT_EQ(layout.Slots().size(), 3u);

		RenderPipelineBlackboard store{};
		store.Bind(layout);
		RenderPipelineNodeDeclaration producer{};
		producer.id = StringId{ u8"P" };
		RenderPipelineNodeDeclarationBuilder{ producer }.Produces<SceneColorProduct>().Produces<SunTransmittanceProduct>(RenderProductPhase::ViewPrepare);
		RenderPipelineNodeDeclaration consumer{};
		consumer.id = StringId{ u8"C" };
		RenderPipelineNodeDeclarationBuilder{ consumer }.Requires<SceneColorProduct>().Optional<LightInputsProduct>().Requires<SunTransmittanceProduct>();

		store.BeginNode(&producer, RenderProductPhase::ViewPrepare);
		store.Write<SunTransmittanceProduct>(SunTransmittanceProduct::Type{});
		store.BeginNode(&producer, RenderProductPhase::GraphBuild);
		EXPECT_FALSE(store.Has<SceneColorProduct>());
		store.Write<SceneColorProduct>(RGTextureHandle{});
		EXPECT_TRUE(store.Has<SceneColorProduct>());
		EXPECT_EQ(store.Violations(), 0u);
		store.Write<LightInputsProduct>(LightInputsProduct::Type{}); // Produces していない → 違反(値は配置にあるので書ける)
		EXPECT_EQ(store.Violations(), 1u);

		store.BeginNode(&consumer, RenderProductPhase::ViewPrepare);
		(void)store.Read<SunTransmittanceProduct>(); // ViewPrepare 生成 → PrepareView で読める
		EXPECT_EQ(store.Violations(), 1u);
		(void)store.TryRead<SceneColorProduct>();   // GraphBuild 生成を PrepareView で読む → 相の逆行
		EXPECT_EQ(store.Violations(), 2u);

		store.BeginNode(&consumer, RenderProductPhase::GraphBuild);
		(void)store.Read<SceneColorProduct>();
		(void)store.TryRead<LightInputsProduct>();
		EXPECT_EQ(store.Violations(), 2u) << "宣言どおりのアクセスは違反にならない";
		(void)store.Read<LightInputsProduct>(); // Optional を Read → 違反
		EXPECT_EQ(store.Violations(), 3u);
		(void)store.TryRead<OrphanProduct>();  // 未宣言・配置にも無い → 違反 + 不在(null)
		EXPECT_EQ(store.Violations(), 4u);
		(void)store.Write<OrphanProduct>(1);   // 未宣言・配置に無い → 違反、捨てられる
		EXPECT_FALSE(store.Has<OrphanProduct>());

		store.Clear();
		EXPECT_FALSE(store.Has<SceneColorProduct>());
		store.BeginNode(nullptr); // 宣言なし = 検査しない
		store.Write<SceneColorProduct>(RGTextureHandle{});
		EXPECT_TRUE(store.Has<SceneColorProduct>());
	}
}
