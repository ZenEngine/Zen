#include "GizmoPass.h"
#include "ZnCore/Math/Vector3.h"
#include "ZnRenderCore/RenderGraph/RenderGraphHandle.h"
#include "ZnRenderCore/RenderGraph/RenderGraphRegistry.h"
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/TransformGizmo.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/MathUtility.h>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/GizmoHandles.PsGizmoHandles.g.h>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	namespace
	{
		constexpr uint32_t kRadialSegments{ 14 };

		// GPU 頂点(32B)。GizmoHandles.slang の Load3/Load(+12)/Load4(+16) と一致させること。
		struct GizmoGpuVertex final
		{
			float position[3];
			float shade; // 0 = 無陰影フラット / 1 = 面法線シェーディング
			float color[4];
		};
		static_assert(sizeof(GizmoGpuVertex) == 32, "GizmoGpuVertex は GizmoHandles.slang の 32B レイアウトと一致");

		struct Rgba final
		{
			float r, g, b, a;
		};

		// 軸配色(DCC 慣習の X=赤 / Y=緑 / Z=青。ビビッド寄りの独自パレット。表示値=sRGB 直書き)。
		constexpr Rgba kAxisColors[3]{
			{ 0.95f, 0.23f, 0.29f, 1.0f }, // X
			{ 0.55f, 0.84f, 0.11f, 1.0f }, // Y
			{ 0.19f, 0.55f, 0.94f, 1.0f }, // Z
		};
		constexpr Rgba kHighlightColor{ 1.0f, 1.0f, 1.0f, 1.0f }; // hover/active = 純白置換(DCC 共通の慣習)
		constexpr Rgba kCenterColor{ 1.0f, 1.0f, 1.0f, 0.80f };   // 中心リング(白)

		/**
		* ハンドル状態から表示色を決める。
		* hover/active = 純白置換。他ハンドルのドラッグ中は **消さずに減光して残す**
		* (掴んでいる軸は白ハイライトで区別が付くので、ギズモ全体の向きが分かる方が操作しやすい)。
		*/
		Rgba ResolveColor(const Rgba& base, bool hovered, bool active, bool anotherActive, float fade)
		{
			Rgba color{ base };
			if (active || hovered)
			{
				color = kHighlightColor;
				color.a = base.a + (1.0f - base.a) * 0.6f; // 半透明ハンドルはホバーで少し不透明へ
			}
			else if (anotherActive)
			{
				color.a *= 0.6f; // ドラッグ中も他ハンドルを表示(減光のみ。以前は α0 で完全に消えていた)
			}
			color.a *= fade;
			return color;
		}

		class GizmoTessellator final
		{
		public:
			explicit GizmoTessellator(std::vector<GizmoGpuVertex>& vertices) : _vertices{ vertices } {}

			void Triangle(const Vector3f& a, const Vector3f& b, const Vector3f& c, const Rgba& color, float shade)
			{
				Push(a, color, shade);
				Push(b, color, shade);
				Push(c, color, shade);
			}

			void Quad(const Vector3f& a, const Vector3f& b, const Vector3f& c, const Vector3f& d,
				const Rgba& color, float shade)
			{
				Triangle(a, b, c, color, shade);
				Triangle(a, c, d, color, shade);
			}

			/** axis 周りの円筒(from→to、キャップ無し)。 */
			void Cylinder(const Vector3f& from, const Vector3f& to, float radius,
				const Vector3f& basisU, const Vector3f& basisV, const Rgba& color)
			{
				for (uint32_t i{ 0 }; i < kRadialSegments; ++i)
				{
					const float t0{ 2.0f * Math::Pi * static_cast<float>(i) / kRadialSegments };
					const float t1{ 2.0f * Math::Pi * static_cast<float>(i + 1) / kRadialSegments };
					const Vector3f r0{ (basisU * std::cos(t0) + basisV * std::sin(t0)) * radius };
					const Vector3f r1{ (basisU * std::cos(t1) + basisV * std::sin(t1)) * radius };
					Quad(from + r0, to + r0, to + r1, from + r1, color, 0.0f); // 無陰影フラット
				}
			}

			/** axis 方向の円錐(base 円 → apex。底面キャップ付き)。 */
			void Cone(const Vector3f& base, const Vector3f& apex, float radius,
				const Vector3f& basisU, const Vector3f& basisV, const Rgba& color)
			{
				for (uint32_t i{ 0 }; i < kRadialSegments; ++i)
				{
					const float t0{ 2.0f * Math::Pi * static_cast<float>(i) / kRadialSegments };
					const float t1{ 2.0f * Math::Pi * static_cast<float>(i + 1) / kRadialSegments };
					const Vector3f p0{ base + (basisU * std::cos(t0) + basisV * std::sin(t0)) * radius };
					const Vector3f p1{ base + (basisU * std::cos(t1) + basisV * std::sin(t1)) * radius };
					Triangle(p0, p1, apex, color, 0.0f); // 無陰影フラット
					Triangle(p1, p0, base, color, 0.0f);
				}
			}

			/** normal に正対する円盤(三角ファン)。 */
			void Disc(const Vector3f& center, const Vector3f& basisU, const Vector3f& basisV, float radius,
				const Rgba& color, uint32_t segments)
			{
				for (uint32_t i{ 0 }; i < segments; ++i)
				{
					const float t0{ 2.0f * Math::Pi * static_cast<float>(i) / segments };
					const float t1{ 2.0f * Math::Pi * static_cast<float>(i + 1) / segments };
					Triangle(center,
						center + (basisU * std::cos(t0) + basisV * std::sin(t0)) * radius,
						center + (basisU * std::cos(t1) + basisV * std::sin(t1)) * radius,
						color, 0.0f);
				}
			}

			/** normal に正対するリング(輪郭円。中心のビュー平面移動ハンドル / 回転リング)。 */
			void Ring(const Vector3f& center, const Vector3f& basisU, const Vector3f& basisV,
				float innerRadius, float outerRadius, const Rgba& color, uint32_t segments)
			{
				for (uint32_t i{ 0 }; i < segments; ++i)
				{
					const float t0{ 2.0f * Math::Pi * static_cast<float>(i) / segments };
					const float t1{ 2.0f * Math::Pi * static_cast<float>(i + 1) / segments };
					const Vector3f d0{ basisU * std::cos(t0) + basisV * std::sin(t0) };
					const Vector3f d1{ basisU * std::cos(t1) + basisV * std::sin(t1) };
					Quad(center + d0 * innerRadius, center + d0 * outerRadius,
						center + d1 * outerRadius, center + d1 * innerRadius, color, 0.0f);
				}
			}

			/** 軸整列の立方体(スケールの軸ヘッド)。u/v/w は正規直交基底、half は半辺。 */
			void Cube(const Vector3f& center, const Vector3f& u, const Vector3f& v, const Vector3f& w,
				float half, const Rgba& color)
			{
				const Vector3f du{ u * half };
				const Vector3f dv{ v * half };
				const Vector3f dw{ w * half };
				const Vector3f c000{ center - du - dv - dw };
				const Vector3f c100{ center + du - dv - dw };
				const Vector3f c010{ center - du + dv - dw };
				const Vector3f c110{ center + du + dv - dw };
				const Vector3f c001{ center - du - dv + dw };
				const Vector3f c101{ center + du - dv + dw };
				const Vector3f c011{ center - du + dv + dw };
				const Vector3f c111{ center + du + dv + dw };
				Quad(c000, c100, c110, c010, color, 0.0f); // -w
				Quad(c001, c011, c111, c101, color, 0.0f); // +w
				Quad(c000, c001, c101, c100, color, 0.0f); // -v
				Quad(c010, c110, c111, c011, color, 0.0f); // +v
				Quad(c000, c010, c011, c001, color, 0.0f); // -u
				Quad(c100, c101, c111, c110, color, 0.0f); // +u
			}

		private:
			void Push(const Vector3f& p, const Rgba& color, float shade)
			{
				GizmoGpuVertex v{};
				v.position[0] = p.GetX();
				v.position[1] = p.GetY();
				v.position[2] = p.GetZ();
				v.shade = shade;
				v.color[0] = color.r;
				v.color[1] = color.g;
				v.color[2] = color.b;
				v.color[3] = color.a;
				_vertices.push_back(v);
			}

			std::vector<GizmoGpuVertex>& _vertices;
		};

		/** dir に直交する正規直交基底を作る(dir が Y 近傍なら X を種にする)。 */
		void MakeBasis(const Vector3f& dir, Vector3f& outU, Vector3f& outV)
		{
			const Vector3f seed{ (std::abs(dir.GetY()) > 0.99f) ? Vector3f{ 1.0f, 0.0f, 0.0f } : Vector3f{ 0.0f, 1.0f, 0.0f } };
			outU = Vector3f::Cross(dir, seed).NormalizedUnsafe();
			outV = Vector3f::Cross(outU, dir);
		}
	}

	GizmoPass::GizmoPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		// TriangleList の PSO。深度ターゲット無し・深度無視(常に手前)、tonemap 後の LDR(B8G8R8A8)へ
		// ストレートアルファで合成する(平面クアッド/中心ディスクは半透明)。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("Passes.GizmoHandles", "VsGizmoHandles");
		desc.pixelShader = shaders.GetBytecode("Passes.GizmoHandles", "PsGizmoHandles");
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.depthStencil.depthTestEnable = false;
		desc.depthStencil.depthWriteEnable = false;
		desc.numColorTargets = 1;
		desc.colorFormats[0] = rhi::TextureFormat::B8G8R8A8_Unorm;
		desc.depthFormat = rhi::TextureFormat::Undefined;
		desc.blend[0].blendEnable = true;
		desc.blend[0].srcColor = rhi::BlendFactor::SrcAlpha;
		desc.blend[0].dstColor = rhi::BlendFactor::InvSrcAlpha;
		desc.blend[0].colorOp = rhi::BlendOp::Add;
		desc.blend[0].srcAlpha = rhi::BlendFactor::One;
		desc.blend[0].dstAlpha = rhi::BlendFactor::InvSrcAlpha;
		desc.blend[0].alphaOp = rhi::BlendOp::Add;
		desc.debugName = u8"GizmoHandlesPipeline";
		_pipeline = psoCache.GetOrCreate(desc);
	}

	GizmoPass::~GizmoPass()
	{
	}

	RGTextureHandle GizmoPass::AddPass(RenderGraph& graph, RGTextureHandle ldrColor, RenderView& view)
	{
		TransformGizmo& gizmo{ TransformGizmo::Get() };
		// Select モードはハンドルを描かない(インタラクションも BeginPress/Update 側でモードゲート済み)。
		if (!gizmo.IsVisible() || gizmo.Mode() == GizmoMode::Select)
		{
			return ldrColor;
		}
		// ギズモはグローバル単一状態 — 複数ペイン(4 分割)ではフォーカス中の view だけが
		// Update/描画する(全ペインが Update すると視点が毎フレーム入れ替わり壊れる)。0 = 制限なし。
		if (gizmo.ActiveViewId() != 0 && view.ViewId() != gizmo.ActiveViewId())
		{
			return ldrColor;
		}

		// ---- view 情報を組み立てて gizmo を更新(ホバー/ドラッグ解決はここで起きる)。 ----
		GizmoFrameView frameView{};
		// 描画(ViewConstantsUnjittered)と同じ unjittered 行列でピック/ドラッグを解く(TAA 後のオーバーレイ)。
		frameView.viewProj = view.UnjitteredViewProj();
		frameView.invViewProj = view.UnjitteredViewProj().InverseFast();
		frameView.viewportWidth = static_cast<float>(view.OutputWidth());  // ギズモのヒット判定/描画は出力解像度(マウス座標系)
		frameView.viewportHeight = static_cast<float>(view.OutputHeight());
		{
			float m[16];
			const Matrix44f viewToWorld{ view.WorldToView().InverseFast() };
			std::memcpy(m, &viewToWorld, sizeof(m));
			frameView.cameraPos = Vector3f{ m[12], m[13], m[14] };
			// 視線 = viewToWorld の列 2(ビュー +Z のワールド表現)の反転(右手系)。
			frameView.cameraForward = Vector3f{ -m[8], -m[9], -m[10] }.NormalizedUnsafe();
			std::memcpy(m, &view.ViewToClip(), sizeof(m));
			frameView.projScaleY = m[5]; // 列優先の m[1][1] = cot(fovY/2)(正射影は 1/halfHeight)
			frameView.orthographic = m[11] == 0.0f; // w 行が -z と結合しない = 正射影(GridPass と同じ判定)
		}
		gizmo.Update(frameView);

		const float S{ gizmo.WorldSize() };
		if (S <= 0.0f)
		{
			return ldrColor;
		}

		// ---- テッセレート(半透明 → 不透明 → ガイドの順に emit = そのままブレンド順)。 ----
		const Vector3f origin{ gizmo.Position() };
		const GizmoHandle hover{ gizmo.HoverHandle() };
		const GizmoHandle active{ gizmo.ActiveHandle() };
		const GizmoMode mode{ gizmo.Mode() };
		const bool anyActive{ active != GizmoHandle::None };
		const float worldPerPixel{ S / TransformGizmo::kScreenSizePx };

		const Vector3f toGizmo{ origin - frameView.cameraPos };
		const float gizmoDistance{ toGizmo.Length() };
		// 正対ハンドル(中心リング/ガイド線の幅方向)の基準視線。正射影は位置に依らず一定。
		const Vector3f viewDir{ frameView.orthographic ? frameView.cameraForward
			: (gizmoDistance > 1.0e-6f) ? toGizmo * (1.0f / gizmoDistance) : frameView.cameraForward };

		std::vector<GizmoGpuVertex> vertices{};
		vertices.reserve(1024);
		GizmoTessellator tess{ vertices };

		// 中心ハンドル(カメラ正対)。移動=ビュー平面移動のリング / スケール=一様スケールのリング。回転は無し。
		if (mode != GizmoMode::Rotate)
		{
			Vector3f faceU{}, faceV{};
			MakeBasis(viewDir, faceU, faceV);
			const bool hovered{ hover == GizmoHandle::Screen };
			const bool isActive{ active == GizmoHandle::Screen };
			const float radius{ TransformGizmo::kCenterRadius * S };
			const Rgba ring{ ResolveColor(kCenterColor, hovered, isActive, anyActive && !isActive, 1.0f) };
			if (ring.a > 0.01f)
			{
				if (hovered || isActive)
				{
					Rgba fill{ kHighlightColor };
					fill.a = 0.28f;
					tess.Disc(origin, faceU, faceV, radius, fill, 24);
				}
				tess.Ring(origin, faceU, faceV, radius - worldPerPixel * 1.5f, radius, ring, 24);
			}
		}

		// 回転リング ×3(リング面の法線 = 回転軸)。edge-on はフェード(PlaneFade と同条件)。
		if (mode == GizmoMode::Rotate)
		{
			for (uint32_t i{ 0 }; i < 3; ++i)
			{
				const float fade{ gizmo.PlaneFade(i) };
				if (fade <= 0.02f)
				{
					continue;
				}
				const GizmoHandle handle{ static_cast<GizmoHandle>(static_cast<uint8_t>(GizmoHandle::AxisX) + i) };
				const bool isActive{ active == handle };
				Rgba base{ kAxisColors[i] };
				base.a = 0.95f;
				const Rgba color{ ResolveColor(base, hover == handle, isActive, anyActive && !isActive, fade) };
				if (color.a <= 0.01f)
				{
					continue;
				}
				const float radius{ TransformGizmo::kRingRadius * S };
				tess.Ring(origin, gizmo.Axis((i + 1) % 3), gizmo.Axis((i + 2) % 3),
					radius - worldPerPixel * 2.5f, radius, color, 48);
			}
		}

		// 平面クアッド ×3(法線 = 軸 i、対応 2 軸の正象限)。半透明フィル + 濃いボーダー枠。移動のみ。
		for (uint32_t i{ 0 }; mode == GizmoMode::Translate && i < 3; ++i)
		{
			const float fade{ gizmo.PlaneFade(i) };
			if (fade <= 0.02f)
			{
				continue;
			}
			const GizmoHandle handle{ static_cast<GizmoHandle>(static_cast<uint8_t>(GizmoHandle::PlaneYZ) + i) };
			const Vector3f& axisU{ gizmo.Axis((i + 1) % 3) };
			const Vector3f& axisV{ gizmo.Axis((i + 2) % 3) };
			const bool hovered{ hover == handle };
			const bool isActive{ active == handle };
			const bool hidden{ anyActive && !isActive };
			Rgba fillBase{ kAxisColors[i] };
			fillBase.a = 0.30f;
			Rgba borderBase{ kAxisColors[i] };
			borderBase.a = 0.95f;
			const Rgba fill{ ResolveColor(fillBase, hovered, isActive, hidden, fade) };
			const Rgba border{ ResolveColor(borderBase, hovered, isActive, hidden, fade) };
			if (fill.a <= 0.01f && border.a <= 0.01f)
			{
				continue;
			}
			const float qMin{ TransformGizmo::kPlaneMin * S };
			const float qMax{ TransformGizmo::kPlaneMax * S };
			const Vector3f c0{ origin + axisU * qMin + axisV * qMin };
			const Vector3f c1{ origin + axisU * qMax + axisV * qMin };
			const Vector3f c2{ origin + axisU * qMax + axisV * qMax };
			const Vector3f c3{ origin + axisU * qMin + axisV * qMax };
			tess.Quad(c0, c1, c2, c3, fill, 0.0f);
			// ボーダー枠(内側へ inset した 4 辺のクアッド)。
			const float inset{ worldPerPixel * 1.4f };
			const Vector3f du{ axisU * inset };
			const Vector3f dv{ axisV * inset };
			tess.Quad(c0, c1, c1 - du + dv, c0 + du + dv, border, 0.0f);            // 下辺
			tess.Quad(c1, c2, c2 - du - dv, c1 - du + dv, border, 0.0f);            // 右辺
			tess.Quad(c2, c3, c3 + du - dv, c2 - du - dv, border, 0.0f);            // 上辺
			tess.Quad(c3, c0, c0 + du + dv, c3 + du - dv, border, 0.0f);            // 左辺
		}

		// 軸ハンドル ×3(シャフト円筒 + 移動=円錐ヘッド / スケール=立方体ヘッド)。回転は無し。
		for (uint32_t i{ 0 }; mode != GizmoMode::Rotate && i < 3; ++i)
		{
			const float fade{ gizmo.AxisFade(i) };
			if (fade <= 0.02f)
			{
				continue;
			}
			const GizmoHandle handle{ static_cast<GizmoHandle>(static_cast<uint8_t>(GizmoHandle::AxisX) + i) };
			const Vector3f& axis{ gizmo.Axis(i) };
			Vector3f basisU{}, basisV{};
			MakeBasis(axis, basisU, basisV);
			const bool isActive{ active == handle };
			const Rgba color{ ResolveColor(kAxisColors[i], hover == handle, isActive, anyActive && !isActive, fade) };
			if (color.a <= 0.01f)
			{
				continue;
			}
			tess.Cylinder(origin + axis * (TransformGizmo::kShaftStart * S), origin + axis * (TransformGizmo::kShaftEnd * S),
				TransformGizmo::kShaftRadius * S, basisU, basisV, color);
			if (mode == GizmoMode::Scale)
			{
				const float half{ TransformGizmo::kScaleHeadHalf * S };
				const Vector3f headCenter{ origin + axis * ((TransformGizmo::kShaftEnd + TransformGizmo::kHeadEnd) * 0.5f * S) };
				tess.Cube(headCenter, basisU, basisV, axis, half, color);
			}
			else
			{
				tess.Cone(origin + axis * (TransformGizmo::kShaftEnd * S), origin + axis * (TransformGizmo::kHeadEnd * S),
					TransformGizmo::kHeadRadius * S, basisU, basisV, color);
			}
		}

		// 軸ドラッグ中のガイド線(拘束軸に沿う細い billboard クアッド)。回転のガイドはリング自体なので無し。
		if (mode != GizmoMode::Rotate
			&& (active == GizmoHandle::AxisX || active == GizmoHandle::AxisY || active == GizmoHandle::AxisZ))
		{
			const uint32_t i{ static_cast<uint32_t>(active) - static_cast<uint32_t>(GizmoHandle::AxisX) };
			const Vector3f& axis{ gizmo.Axis(i) };
			const Vector3f side{ Vector3f::Cross(axis, viewDir) };
			const float sideLength{ side.Length() };
			if (sideLength > 1.0e-4f)
			{
				const Vector3f width{ side * (1.0f / sideLength) * (worldPerPixel * 0.75f) };
				// 画面を十分に横切る長さ(透視 = 距離比例 / 正射影 = 画面半高 ×8 = 画面 4 枚ぶん)。
				const float halfLength{ frameView.orthographic ? 8.0f / frameView.projScaleY : gizmoDistance * 4.0f };
				Rgba color{ kAxisColors[i] };
				color.a = 0.80f; // ドラッグ中は他ハンドルを消すのでこの線が主役
				tess.Quad(
					origin - axis * halfLength - width, origin + axis * halfLength - width,
					origin + axis * halfLength + width, origin - axis * halfLength + width,
					color, 0.0f);
			}
		}

		if (vertices.empty())
		{
			return ldrColor;
		}

		// ---- transient へ upload して 1 draw。 ----
		const uint32_t vertexCount{ static_cast<uint32_t>(vertices.size()) };
		const rhi::TransientAllocation alloc{
			_device.AllocateTransient(static_cast<uint64_t>(vertexCount) * sizeof(GizmoGpuVertex), 16) };
		std::memcpy(alloc.cpuAddress, vertices.data(), static_cast<size_t>(vertexCount) * sizeof(GizmoGpuVertex));

		const uint32_t vertexSrv{ alloc.srvIndex };
		const uint32_t vertexOffset{ alloc.offsetInBytes };

		struct GizmoPassData
		{
			RGTextureHandle output{};
		};
		const GizmoPassData& pass{ graph.AddRasterPass<GizmoPassData>(
			u8"GizmoHandles",
			[&](RasterPassBuilder& builder, GizmoPassData& passData)
			{
				passData.output = builder.UseColorTarget(graph.CreateRTV(ldrColor), rhi::RenderTargetAction::Load_Store);
			},
			[device = &_device, pipeline = _pipeline, viewConstantsVa = view.ViewConstantsUnjittered(),
				vertexSrv, vertexOffset, vertexCount](
				const RenderGraphRegistry&, const GizmoPassData&, rhi::CommandContext& commandContext)
			{
				shadergen::gGizmoHandlesCB constants{};
				constants.vertexBufferSrv = vertexSrv;
				constants.vertexBufferOffset = vertexOffset;
				commandContext.SetPipeline(pipeline);
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa); // b1: PerView(viewProj/cameraWorldPos)
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(vertexCount, 1, 0, 0);
			}) };
		return pass.output;
	}
}
