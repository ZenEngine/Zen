#include <ZnRenderCore/ShaderConstantSlot.h>
#include "VisBuffer/MeshletCullPass.h"
#include "VisBuffer/MeshletInstanceVisibilityPass.h"
#include "VisBuffer/MeshletScene.h"
#include "VisBuffer/VisBufferPass.h"
#include "VisBuffer/VisBufferSwRasterPass.h"
#include "Common/HzbPass.h"
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Strings/String.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderer/ViewState.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

// 主ビューの hybrid(r.VisBuffer.SwRaster 2 = 小さいクラスタを SW、残りを HW)の二相の遮蔽(Docs/Design/RenderPipeline.md §2-1-l
// 「hybrid の二相」)。GBufferNode と同じ順序をパスで組む: 相1 のカリング(前フレームの Hi-Z・退避あり・[HW][SW] の 2 区画)→ HW ラスタ →
// SW ラスタ + 合成 → 合成後の深度から今フレームの Hi-Z(hzb1)→ 相2(退避を hzb1 で判定し直し、復活は全部 HW で追記)。次フレームへは hzb1。
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kWidth{ 320 };  // 2 冪でない(Hi-Z は 256×128 へ切り上げ半分)。行 1280 B = 256 B の倍数
		constexpr uint32_t kHeight{ 192 };
		constexpr float kSwThresholdPx{ 8.0f }; // r.VisBuffer.SwPixelThreshold の既定
		// 主ビューの既定の矩形の bit(GBufferNode と同じ): ExactSphere + ProbeTexels 4、二相だけ ClampToScreen。粗さの閾値 1。
		constexpr uint32_t kProbeBitsSinglePhase{ 0x40000000u | (4u << 24) | 1u };
		constexpr uint32_t kProbeBitsTwoPhase{ kProbeBitsSinglePhase | 0x80000000u };

		// 原点中心の 1×1 の XY 平面(z = 0)の格子(cells×cells)。法線 -Z(カメラ側)。cells = 1 ならクアッド(1 クラスタ)。
		RenderMeshData MakeFlatGrid(const uint32_t cells)
		{
			RenderMeshData mesh{};
			for (uint32_t y = 0; y <= cells; ++y)
			{
				for (uint32_t x = 0; x <= cells; ++x)
				{
					StaticMeshVertex v{};
					v.position[0] = static_cast<float>(x) / static_cast<float>(cells) - 0.5f;
					v.position[1] = static_cast<float>(y) / static_cast<float>(cells) - 0.5f;
					v.position[2] = 0.0f;
					v.normal[2] = -1.0f;
					mesh.vertices.push_back(v);
				}
			}
			const auto at{ [&](const uint32_t x, const uint32_t y) { return y * (cells + 1) + x; } };
			for (uint32_t y = 0; y < cells; ++y)
			{
				for (uint32_t x = 0; x < cells; ++x)
				{
					const uint32_t i00{ at(x, y) }, i10{ at(x + 1, y) }, i01{ at(x, y + 1) }, i11{ at(x + 1, y + 1) };
					mesh.indices.insert(mesh.indices.end(), { i00, i01, i10, i10, i01, i11 }); // 幾何法線 -Z のワインディング
				}
			}
			mesh.subMeshes.push_back(StaticMeshSubMesh{
				.firstIndex = 0, .indexCount = static_cast<uint32_t>(mesh.indices.size()), .materialSlot = 0 });
			mesh.boundsMin = Vector3f{ -0.5f, -0.5f, 0.0f };
			mesh.boundsMax = Vector3f{ 0.5f, 0.5f, 0.0f };
			return mesh;
		}

		// 場面の物の役割。
		enum class Role : uint32_t
		{
			SwWall,           // SW 担当の小さいクラスタだけでできた壁(遮蔽物)
			HwBehindSwWall,   // SW の壁の後ろに隠れた HW 担当の大きい板(相1 の SW が Hi-Z に入らないと描かれる)
			HwWall,           // HW 担当の壁
			SwBehindHwWall,   // HW の壁の後ろに隠れた SW 担当の小さい板
			SwVisible,        // 見える SW 担当の小さい板
			HwVisible,        // 見える HW 担当の大きい板(画面の下へはみ出す)
			SwOverHw,         // 見える HW の板の手前の SW 担当の小さい板(合成の深度テストで前後が決まる)
		};

		struct ReadbackItem final
		{
			RGTextureHandle texture{};
			RGBufferHandle buffer{};
			uint64_t bytes{ 0 };
			uint64_t offset{ 0 };
		};

		/** 1 つのグラフの読み戻しをまとめる(Execute のキャプチャは破棄が自明な型だけ = 固定長配列)。オフセットは 512 B 境界。 */
		class ReadbackSet final
		{
		public:
			static constexpr uint32_t kMax{ 48 };

			uint64_t AddTexture(const RGTextureHandle texture)
			{
				return Add(ReadbackItem{ .texture = texture, .bytes = uint64_t{ kWidth } * kHeight * 4 });
			}
			uint64_t AddBuffer(const RGBufferHandle buffer, const uint64_t bytes)
			{
				return Add(ReadbackItem{ .buffer = buffer, .bytes = bytes });
			}

			/** 読み戻しのバッファを作り、コピーのパスを積む。 */
			void Commit(rhi::Device& device, RenderGraph& graph)
			{
				_readback = device.CreateBuffer({ .sizeInBytes = (std::max)(_size, uint64_t{ 512 }),
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"HybridTwoPhaseReadback" });
				const RGBufferHandle handle{ graph.ImportBuffer(u8"HybridTwoPhaseReadback", _readback,
					rhi::BufferDesc{ .sizeInBytes = (std::max)(_size, uint64_t{ 512 }), .usage = rhi::BufferUsage::CopyDst,
						.memory = rhi::MemoryAccess::Readback },
					rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
				struct CopyData { std::array<RGBufferReadAccess, kMax> buffers{}; };
				graph.AddComputePass<CopyData>(u8"HybridTwoPhaseCopy",
					[&](ComputePassBuilder& builder, CopyData& data)
					{
						for (uint32_t i = 0; i < _count; ++i)
						{
							if (_items[i].texture.IsValid())
							{
								(void)builder.Read(graph.CreateSRV(_items[i].texture), rhi::PipelineAccess::CopySrc);
							}
							else
							{
								data.buffers[i] = builder.Read(_items[i].buffer, rhi::PipelineAccess::CopySrc);
							}
						}
						(void)builder.Write(handle, rhi::PipelineAccess::CopyDst);
					},
					[readback = _readback, items = _items, count = _count](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
					{
						for (uint32_t i = 0; i < count; ++i)
						{
							if (items[i].texture.IsValid())
							{
								ctx.CopyTextureToBuffer(readback, items[i].offset, registry.GetTexture(items[i].texture), 0, 0);
							}
							else
							{
								ctx.CopyBuffer(readback, items[i].offset, registry.GetBuffer(data.buffers[i]), 0, items[i].bytes);
							}
						}
					});
			}

			[[nodiscard]] const uint8_t* Data(rhi::Device& device) const { return static_cast<const uint8_t*>(device.GetMappedAddress(_readback)); }
			void Destroy(rhi::Device& device) { if (_readback.IsValid()) { device.DestroyBuffer(_readback); } }

		private:
			uint64_t Add(ReadbackItem item)
			{
				EXPECT_LT(_count, kMax);
				item.offset = _size;
				_size += (item.bytes + 511) / 512 * 512;
				_items[_count++] = item;
				return item.offset;
			}

			std::array<ReadbackItem, kMax> _items{};
			uint32_t _count{ 0 };
			uint64_t _size{ 0 };
			rhi::BufferHandle _readback{};
		};

		/** 1 フレームの読み戻しの位置(バイト)。 */
		struct FrameReadback final
		{
			uint64_t depth{ 0 };
			uint64_t visBuffer{ 0 };
			uint64_t list{ 0 };
			uint64_t slotClass{ 0 };  // hybrid の密な slotClass(無効なら読まない)
			uint64_t counters{ 0 };
			bool hasSlotClass{ false };
		};

		/** 画素の識別 {インスタンス, クラスタ, 三角形}(payload 0 = 未被覆 = {~0, ~0, ~0})。 */
		struct PixelIdentity final
		{
			uint32_t instance{ ~0u };
			uint32_t meshlet{ ~0u };
			uint32_t triangle{ ~0u };
			uint32_t slot{ ~0u };
			[[nodiscard]] bool Covered() const noexcept { return instance != ~0u; }
			[[nodiscard]] bool SameAs(const PixelIdentity& o) const noexcept
			{
				return instance == o.instance && meshlet == o.meshlet && triangle == o.triangle;
			}
		};

		class MeshletHybridTwoPhaseTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::DebugLayer,
					.rootSignature = zen::MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				if (!_device->SupportsInt64Atomics())
				{
					GTEST_SKIP() << "この GPU は 64bit アトミック非対応(SW ラスタが無い)。";
				}
				_device->ClearValidationMessages();
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
				_shaders = std::make_unique<ShaderLibrary>();
				_uploads = std::make_unique<GpuUploadManager>(*_device);
				_psoCache = std::make_unique<PsoCache>(*_device);
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				// 途中で抜けたときも、メッシュ・シーン・パスを資源とデバイスより先に片づける。
				if (_meshes != nullptr)
				{
					ReleaseScene();
				}
				_scene.reset();
				_meshes.reset();
				_hzbPasses.clear();
				_swRaster.reset();
				_hwRaster.reset();
				_cull.reset();
				_materialShaders.reset();
				_psoCache.reset();
				for (StaticMeshRenderResource& resource : _resources)
				{
					resource.Destroy(*_device);
				}
				_uploads.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			[[nodiscard]] MeshMaterialBinding MakeDefaultBinding()
			{
				if (_materialShaders == nullptr)
				{
					_materialShaders = std::make_unique<MaterialShaderCache>(*_device, *_shaders);
				}
				MeshMaterialBinding binding{};
				binding.pipeline = _materialShaders->DefaultPipeline(MaterialVertexPath::Standard);
				binding.resolvePipeline = _materialShaders->DefaultPipeline(MaterialVertexPath::VisBufferResolve);
				binding.paramOffset = 0;
				binding.rtDefaultMaterialLayout = true;
				return binding;
			}

			// 場面: カメラ(cx, 0, -2)は +Z を向く。角度の位置 = (x − cx) / 奥行き(z + 2)。
			//  - SW の壁: 96×96 の格子 3×3(z = 6・奥行き 8・x = −2.2)。クラスタの投影半径は約 4 px(< 8 = SW)。拡大は一様(球の半径は最大軸で拡大される)。
			//  - その後ろの HW の板: 3×3(z = 28・奥行き 30・x = −8.25 = 壁の中心と同じ方向)。投影半径約 12.6 px(HW)。
			//  - HW の壁: 3×3 のクアッド(z = 2・奥行き 4・x = 2.2)。その後ろの SW の小板 3×3 個(z = 10・0.25)。
			//  - 見える SW の小板(上の帯)、見える HW の板(下へはみ出す)、その手前の SW の小板。
			// cx = −4 へ動かすと、SW の壁の後ろの HW の板と、HW の壁の後ろの SW の小板(一部)が見える(壁との視差)。
			void BuildScene()
			{
				RenderMeshData quad{ MakeFlatGrid(1) };
				BuildMeshlets(quad);
				RenderMeshData grid{ MakeFlatGrid(96) };
				BuildMeshlets(grid);
				_resources.push_back(StaticMeshRenderResource::Create(*_device, *_uploads, quad, u8"HybridTwoPhaseQuad"));
				_resources.push_back(StaticMeshRenderResource::Create(*_device, *_uploads, grid, u8"HybridTwoPhaseGrid"));
				_uploads->Flush();
				const auto add = [&](const Role role, const bool useGrid, const float x, const float y, const float z, const float scale)
				{
					_handles.push_back(_meshes->AcquireMesh(_resources[useGrid ? 1 : 0], { MakeDefaultBinding() },
						Matrix44f::FromScaleRotationTranslation(Vector3f{ scale, scale, scale }, Quaternion::Identity, Vector3f{ x, y, z })));
					_roles.push_back(role);
				};
				add(Role::SwWall, true, -2.2f, 0.0f, 6.0f, 3.0f);
				add(Role::HwBehindSwWall, false, -8.25f, 0.0f, 28.0f, 3.0f);
				add(Role::HwWall, false, 2.2f, 0.0f, 2.0f, 3.0f);
				for (const float dx : { -1.8f, 0.0f, 1.8f })
				{
					for (const float y : { -1.8f, 0.0f, 1.8f })
					{
						add(Role::SwBehindHwWall, false, 6.6f + dx, y, 10.0f, 0.25f);
					}
				}
				for (const float x : { -4.0f, -2.0f, 0.0f, 2.0f, 4.0f })
				{
					add(Role::SwVisible, false, x, 5.4f, 10.0f, 0.3f);
				}
				add(Role::HwVisible, false, 0.0f, -3.2f, 6.0f, 1.5f);
				add(Role::SwOverHw, false, 0.0f, -2.0f, 3.0f, 0.25f);
				_scene = std::make_unique<MeshletScene>(*_device);
				_scene->Update(*_meshes);
				_capacity = _scene->VisibleMeshletCapacity();
				ASSERT_GT(_capacity, 0u);
				// インスタンス番号 → 役割(MeshletScene のスロット = 記録の位置)。
				_roleOfInstance.assign(_scene->InstanceCount(), ~0u);
				for (size_t i = 0; i < _handles.size(); ++i)
				{
					const MeshletInstanceGpu* record{ _scene->FindInstanceRecord(_handles[i]) };
					ASSERT_NE(record, nullptr);
					bool found{ false };
					for (uint32_t slot = 0; slot < _scene->InstanceCount(); ++slot)
					{
						if (&_scene->InstanceRecordAt(slot) == record)
						{
							_roleOfInstance[slot] = static_cast<uint32_t>(_roles[i]);
							found = true;
						}
					}
					ASSERT_TRUE(found);
				}
			}

			void ReleaseScene()
			{
				for (const MeshHandle handle : _handles)
				{
					_meshes->ReleaseMesh(handle);
				}
				_handles.clear();
				_scene.reset();
			}

			[[nodiscard]] static Matrix44f WorldToView(const float cx)
			{
				return Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi),
					Vector3f{ cx, 0.0f, -2.0f }).InverseFast();
			}
			[[nodiscard]] static Matrix44f ViewToClip()
			{
				return Matrix44f::PerspectiveInfiniteReverseRh(Math::Pi / 3.0f, static_cast<float>(kWidth) / static_cast<float>(kHeight), 0.1f);
			}
			[[nodiscard]] static Matrix44f ViewProj(const float cx) { return ViewToClip() * WorldToView(cx); }

			/** 主ビューのカリングのビュー。hzb 無効 = 遮蔽なし。prevCx = 判定に使う Hi-Z を描いたカメラ(相2 は今フレーム)。 */
			[[nodiscard]] MeshletCullViewParams MakeView(const float cx, const float prevCx, const HzbResult& hzb, const bool twoPhaseBits,
				const uint32_t hierarchyCull, const float swThreshold = kSwThresholdPx) const
			{
				MeshletCullViewParams v{};
				const Matrix44f viewProj{ ViewProj(cx) };
				BuildMeshletFrustumPlanes(viewProj, v.frustumPlanes);
				v.cameraPos = CameraPositionFromWorldToView(WorldToView(cx));
				v.viewForward = CameraForwardFromWorldToView(WorldToView(cx));
				const Matrix44f viewToClip{ ViewToClip() };
				float m[16];
				std::memcpy(m, &viewToClip, sizeof(m));
				v.lodScale = 0.5f * static_cast<float>(kHeight) * m[5];
				v.lodPixelThreshold = 0.0f; // 常に LOD0
				v.prevViewProj = ViewProj(prevCx);
				v.swPixelThreshold = swThreshold;
				v.hierarchyCull = hierarchyCull;
				if (hzb.texture.IsValid())
				{
					v.hzb = hzb.texture;
					v.hzbWidth = HzbPass::HalfDimension(kWidth);
					v.hzbHeight = HzbPass::HalfDimension(kHeight);
					v.hzbMipCount = hzb.mipLevels;
					v.occlusionEnabled = true;
					v.occlusionMinHzbTexels = twoPhaseBits ? kProbeBitsTwoPhase : kProbeBitsSinglePhase;
				}
				return v;
			}

			[[nodiscard]] HzbResult BuildHzb(RenderGraph& graph, const RGTextureHandle depth)
			{
				_hzbPasses.push_back(std::make_unique<HzbPass>(*_device, *_shaders, *_psoCache));
				return _hzbPasses.back()->AddPass(graph, depth, kWidth, kHeight);
			}

			/** hybrid のラスタ(GBufferNode の rasterize と同じ): HW(HW 区画)→ SW + 合成(深度テスト Greater)。 */
			[[nodiscard]] VisBufferOutput RasterHybrid(RenderGraph& graph, const MeshletCullOutputs& cull, const float cx)
			{
				const Matrix44f viewProj{ ViewProj(cx) };
				const VisBufferOutput hw{ _hwRaster->AddPass(graph, kWidth, kHeight, *_scene, cull, viewProj, true) };
				_swRaster->AddMergePass(graph, kWidth, kHeight, *_scene, cull, viewProj, hw);
				return hw;
			}

			struct TwoPhaseFrame final
			{
				VisBufferOutput vis{};
				MeshletCullOutputs cull1{};
				HzbResult hzb1{};
				bool phase2{ false };
			};

			/**
			* hybrid の二相の 1 フレーム(GBufferNode と同じ順序)。prevHzb = 前フレームの hzb1(prevCx のカメラ)。
			*/
			[[nodiscard]] TwoPhaseFrame AddTwoPhaseFrame(RenderGraph& graph, const float cx, const float prevCx, const HzbResult& prevHzb,
				const uint32_t hierarchyCull)
			{
				TwoPhaseFrame f{};
				MeshletCullViewParams phase1View{ MakeView(cx, prevCx, prevHzb, true, hierarchyCull) };
				phase1View.twoPhaseDeferred = true;
				f.cull1 = _cull->AddPasses(graph, *_scene, phase1View);
				f.vis = RasterHybrid(graph, f.cull1, cx);
				f.hzb1 = BuildHzb(graph, f.vis.depth); // 合成の後の深度 = 相1 の HW と SW の両方
				const MeshletDeferredCullOutputs deferredOut{ _cull->AddDeferredCullPass(graph, *_scene, f.cull1,
					MakeView(cx, cx, f.hzb1, true, hierarchyCull)) };
				EXPECT_TRUE(deferredOut.meshDispatchArgs.IsValid());
				if (deferredOut.meshDispatchArgs.IsValid())
				{
					f.phase2 = true;
					(void)_hwRaster->AddAppendPass(graph, *_scene, f.cull1.visibleList, deferredOut.meshDispatchArgs, f.cull1.counters,
						_capacity, f.vis, ViewProj(cx));
				}
				return f;
			}

			[[nodiscard]] FrameReadback AddFrameReadback(ReadbackSet& set, const VisBufferOutput& vis, const MeshletCullOutputs& cull) const
			{
				FrameReadback r{};
				r.depth = set.AddTexture(vis.depth);
				r.visBuffer = set.AddTexture(vis.visBuffer);
				r.list = set.AddBuffer(cull.visibleList, uint64_t{ _capacity } * 8);
				r.counters = set.AddBuffer(cull.counters, 32);
				if (cull.slotClass.IsValid())
				{
					r.slotClass = set.AddBuffer(cull.slotClass, uint64_t{ _capacity } * 4);
					r.hasSlotClass = true;
				}
				return r;
			}

			/** 先に同じプールで「全部 SW 担当」のカリング(遮蔽なし)を何本も流し、密な slotClass を 1 で汚しておく。 */
			void PoisonSlotClass(const float cx, const uint32_t hierarchyCull)
			{
				RenderGraph graph{ *_device, *_pool };
				ReadbackSet set{};
				for (uint32_t i = 0; i < 12; ++i)
				{
					const MeshletCullOutputs all{ _cull->AddPasses(graph, *_scene, MakeView(cx, cx, HzbResult{}, false, hierarchyCull, 1.0e6f)) };
					ASSERT_TRUE(all.slotClass.IsValid());
					(void)set.AddBuffer(all.slotClass, uint64_t{ _capacity } * 4); // 全部を同時に生かす = 別々の物理バッファ
				}
				set.Commit(*_device, graph);
				graph.Compile();
				_device->WaitCpu(graph.Execute());
				set.Destroy(*_device);
			}

			[[nodiscard]] PixelIdentity IdentityAt(const uint8_t* data, const FrameReadback& r, const uint32_t pixel) const
			{
				const auto* vis{ reinterpret_cast<const uint32_t*>(data + r.visBuffer) };
				const auto* list{ reinterpret_cast<const uint32_t*>(data + r.list) };
				PixelIdentity id{};
				if (vis[pixel] == 0)
				{
					return id;
				}
				const uint32_t packed{ vis[pixel] - 1 };
				id.slot = packed >> 7;
				id.triangle = packed & 127u;
				if (id.slot >= _capacity)
				{
					id.instance = ~1u; // 壊れた payload(範囲外のスロット)
					return id;
				}
				id.instance = list[id.slot * 2];
				id.meshlet = list[id.slot * 2 + 1];
				return id;
			}

			[[nodiscard]] Role RoleOf(const uint32_t instance) const
			{
				return instance < _roleOfInstance.size() ? static_cast<Role>(_roleOfInstance[instance]) : static_cast<Role>(~0u);
			}

			/** 画素の識別が参照と違う画素の数。 */
			[[nodiscard]] uint32_t CountIdentityMismatch(const uint8_t* data, const FrameReadback& a, const FrameReadback& ref) const
			{
				uint32_t diff{ 0 };
				for (uint32_t i = 0; i < kWidth * kHeight; ++i)
				{
					diff += IdentityAt(data, a, i).SameAs(IdentityAt(data, ref, i)) ? 0u : 1u;
				}
				return diff;
			}

			/** 密リスト [begin, end) に、この役割のインスタンスのエントリがいくつあるか。 */
			[[nodiscard]] uint32_t CountRoleInRange(const uint8_t* data, const FrameReadback& r, const Role role, const uint32_t begin,
				const uint32_t end) const
			{
				const auto* list{ reinterpret_cast<const uint32_t*>(data + r.list) };
				uint32_t count{ 0 };
				for (uint32_t slot = begin; slot < (std::min)(end, _capacity); ++slot)
				{
					if (list[slot * 2 + 1] != 0xFFFFFFFFu && RoleOf(list[slot * 2]) == role)
					{
						++count;
					}
				}
				return count;
			}

			[[nodiscard]] static const uint32_t* Counters(const uint8_t* data, const FrameReadback& r)
			{
				return reinterpret_cast<const uint32_t*>(data + r.counters);
			}

			/**
			* 前提: カメラ cx で、SW の壁の後ろの HW の板(の球を包む画面の矩形 + 4 px)の画素は全部 SW の壁の SW 担当(slot >= HW の数)が描いている
			* = その板を隠すのは SW の画素だけ(相1 の SW が Hi-Z に入らないと板が残る)。
			*/
			void ExpectSwWallAloneHidesQuad(const uint8_t* data, const FrameReadback& ref, const float cx) const
			{
				const Matrix44f viewProj{ ViewProj(cx) };
				float m[16];
				std::memcpy(m, &viewProj, sizeof(m));
				float x0{ 1.0e9f }, y0{ 1.0e9f }, x1{ -1.0e9f }, y1{ -1.0e9f };
				for (const float dx : { -1.0f, 1.0f })
				{
					for (const float dy : { -1.0f, 1.0f })
					{
						// 板の球(半径 3·√0.5)の外接正方形の隅(z は中心)。clip = M·v(列優先)。
						const float v[4]{ -8.25f + dx * 2.13f, dy * 2.13f, 28.0f, 1.0f };
						float clip[4]{};
						for (uint32_t r = 0; r < 4; ++r)
						{
							for (uint32_t c = 0; c < 4; ++c)
							{
								clip[r] += m[c * 4 + r] * v[c];
							}
						}
						const float px{ (clip[0] / clip[3] * 0.5f + 0.5f) * static_cast<float>(kWidth) };
						const float py{ (0.5f - clip[1] / clip[3] * 0.5f) * static_cast<float>(kHeight) };
						x0 = (std::min)(x0, px); x1 = (std::max)(x1, px);
						y0 = (std::min)(y0, py); y1 = (std::max)(y1, py);
					}
				}
				const uint32_t hwCount{ Counters(data, ref)[4] };
				uint32_t pixels{ 0 };
				uint32_t notSwWall{ 0 };
				for (int32_t y = static_cast<int32_t>(y0) - 4; y <= static_cast<int32_t>(y1) + 4; ++y)
				{
					for (int32_t x = static_cast<int32_t>(x0) - 4; x <= static_cast<int32_t>(x1) + 4; ++x)
					{
						ASSERT_TRUE(x >= 0 && y >= 0 && x < static_cast<int32_t>(kWidth) && y < static_cast<int32_t>(kHeight)) << "前提: 板が画面の中";
						const PixelIdentity id{ IdentityAt(data, ref, static_cast<uint32_t>(y) * kWidth + static_cast<uint32_t>(x)) };
						++pixels;
						notSwWall += (id.Covered() && RoleOf(id.instance) == Role::SwWall && id.slot >= hwCount) ? 0u : 1u;
					}
				}
				EXPECT_GT(pixels, 16u);
				// 格子の端の形がいびつな数個のクラスタ(HW 担当)が範囲にかかることがある(meshlet の分け方に依る)。大半が SW なら、相1 の SW が
				// Hi-Z に入らないと板の矩形を覆いきれない(わざと壊す確認 hzb_before_merge で落ちることを確かめている)。
				EXPECT_LE(notSwWall * 50, pixels) << "前提: SW の壁の後ろの HW の板の範囲の 98% 以上を SW の壁の SW 担当が描いている("
					<< notSwWall << " / " << pixels << ")";
				std::printf("[hybrid2p] 板の範囲 %u 画素のうち SW の壁の SW 担当でない画素 %u\n", pixels, notSwWall);
			}

			/** 遮蔽なしの hybrid の参照で、役割ごとの担当(SW / HW)が場面の想定どおりかを確かめる(前提)。 */
			void ExpectReferenceClassification(const uint8_t* data, const FrameReadback& ref) const
			{
				ASSERT_TRUE(ref.hasSlotClass);
				const auto* list{ reinterpret_cast<const uint32_t*>(data + ref.list) };
				const auto* cls{ reinterpret_cast<const uint32_t*>(data + ref.slotClass) };
				const uint32_t* const counters{ Counters(data, ref) };
				const uint32_t live{ counters[2] };
				const uint32_t hwCount{ counters[4] };
				uint32_t wrong{ 0 };
				uint32_t wallHw{ 0 };
				std::array<uint32_t, 7> seen{};
				for (uint32_t slot = 0; slot < live; ++slot)
				{
					const Role role{ RoleOf(list[slot * 2]) };
					const bool swExpected{ role == Role::SwWall || role == Role::SwBehindHwWall || role == Role::SwVisible || role == Role::SwOverHw };
					const bool sw{ cls[slot] == 1u };
					EXPECT_EQ(sw, slot >= hwCount) << "密リストの 2 区画と slotClass が食い違う(スロット " << slot << ")";
					// SW の壁は格子の端の数個のクラスタ(形がいびつで球が大きい)が HW になる。壁が SW だけで隠す範囲は SwWallCoversHiddenQuad で確かめる。
					if (role == Role::SwWall)
					{
						wallHw += sw ? 0u : 1u;
					}
					else if (sw != swExpected)
					{
						++wrong;
						std::printf("[hybrid2p] 担当の想定外: 役割 %u インスタンス %u クラスタ %u sw %u\n", static_cast<uint32_t>(role),
							list[slot * 2], list[slot * 2 + 1], sw ? 1u : 0u);
					}
					if (static_cast<uint32_t>(role) < seen.size())
					{
						++seen[static_cast<uint32_t>(role)];
					}
				}
				EXPECT_EQ(wrong, 0u) << "前提: 役割の担当(SW / HW)が場面の想定と違う(投影半径の見積もりが外れた)";
				EXPECT_GT(seen[static_cast<uint32_t>(Role::SwWall)], 8u) << "前提: SW の壁が複数のクラスタからなる";
				EXPECT_LE(wallHw * 20, seen[static_cast<uint32_t>(Role::SwWall)]) << "前提: SW の壁のクラスタの 95% 以上が SW 担当";
				EXPECT_GT(hwCount, 0u);
				EXPECT_GT(live, hwCount) << "前提: SW 担当がある";
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<GpuUploadManager> _uploads{};
			std::unique_ptr<PsoCache> _psoCache{};
			std::unique_ptr<MaterialShaderCache> _materialShaders{};
			std::vector<StaticMeshRenderResource> _resources{};
			std::unique_ptr<MeshFeature> _meshes{};
			std::vector<MeshHandle> _handles{};
			std::vector<Role> _roles{};
			std::vector<uint32_t> _roleOfInstance{};
			std::unique_ptr<MeshletScene> _scene{};
			uint32_t _capacity{ 0 };
			std::unique_ptr<MeshletCullPass> _cull{};
			std::unique_ptr<VisBufferPass> _hwRaster{};
			std::unique_ptr<VisBufferSwRasterPass> _swRaster{};
			std::vector<std::unique_ptr<HzbPass>> _hzbPasses{};

			void CreatePasses()
			{
				_meshes = std::make_unique<MeshFeature>(*_device);
				_cull = std::make_unique<MeshletCullPass>(*_device, *_shaders, *_psoCache);
				_hwRaster = std::make_unique<VisBufferPass>(*_device, *_shaders, *_psoCache);
				_swRaster = std::make_unique<VisBufferSwRasterPass>(*_device, *_shaders, *_psoCache);
			}
		};
	}

	/**
	* 静止カメラの hybrid の二相は、全フレームで遮蔽なしの hybrid と深度がバイト一致し、VisBuffer の画素が同じ {インスタンス, クラスタ, 三角形} を指す。
	* 収束した最終フレームでは、SW の壁(SW 担当のクラスタだけ)の後ろの HW の板と、HW の壁の後ろの SW の小板が 1 つも描かれない
	* = 相1 の SW の深度が今フレームの Hi-Z(hzb1)と次フレームへ渡す Hi-Z に入っている(入らないと SW の壁の後ろの板が毎フレーム相1 で描かれる)。
	* 木の経路(r.Meshlet.HierarchyCull 1 = 既定)と平らな経路(0)の両方。
	*/
	TEST_F(MeshletHybridTwoPhaseTest, StaticCameraConvergesToNoOcclusion)
	{
		CreatePasses();
		BuildScene();
		if (HasFatalFailure()) { return; }
		for (const uint32_t hierarchyCull : { 1u, 0u })
		{
			SCOPED_TRACE(hierarchyCull != 0 ? "木の経路" : "平らな経路");
			constexpr uint32_t kFrames{ 4 };
			RenderGraph graph{ *_device, *_pool };
			ReadbackSet set{};
			// 参照: 遮蔽なしの hybrid。
			const MeshletCullOutputs refCull{ _cull->AddPasses(graph, *_scene, MakeView(0.0f, 0.0f, HzbResult{}, false, hierarchyCull)) };
			ASSERT_TRUE(refCull.swDispatchArgs.IsValid()) << "前提: hybrid の 2 区画";
			const VisBufferOutput refVis{ RasterHybrid(graph, refCull, 0.0f) };
			const FrameReadback ref{ AddFrameReadback(set, refVis, refCull) };
			// フレーム 0 = Hi-Z 無し(起動直後)の単相、以後は二相。
			std::array<FrameReadback, kFrames> frames{};
			HzbResult prevHzb{};
			{
				const MeshletCullOutputs c{ _cull->AddPasses(graph, *_scene, MakeView(0.0f, 0.0f, HzbResult{}, false, hierarchyCull)) };
				const VisBufferOutput vis{ RasterHybrid(graph, c, 0.0f) };
				prevHzb = BuildHzb(graph, vis.depth);
				frames[0] = AddFrameReadback(set, vis, c);
			}
			for (uint32_t frame = 1; frame < kFrames; ++frame)
			{
				const TwoPhaseFrame f{ AddTwoPhaseFrame(graph, 0.0f, 0.0f, prevHzb, hierarchyCull) };
				frames[frame] = AddFrameReadback(set, f.vis, f.cull1);
				prevHzb = f.hzb1;
			}
			set.Commit(*_device, graph);
			graph.Compile();
			_device->WaitCpu(graph.Execute());

			const uint8_t* data{ set.Data(*_device) };
			ExpectReferenceClassification(data, ref);
			ExpectSwWallAloneHidesQuad(data, ref, 0.0f);
			// 前提: 参照で SW と HW の両方が画素を持ち、隠れた物は画素を持たない(壁が隠している)。
			std::array<uint32_t, 7> refPixels{};
			for (uint32_t i = 0; i < kWidth * kHeight; ++i)
			{
				const PixelIdentity id{ IdentityAt(data, ref, i) };
				if (id.Covered() && static_cast<uint32_t>(RoleOf(id.instance)) < refPixels.size())
				{
					++refPixels[static_cast<uint32_t>(RoleOf(id.instance))];
				}
			}
			for (const Role role : { Role::SwWall, Role::HwWall, Role::SwVisible, Role::HwVisible, Role::SwOverHw })
			{
				EXPECT_GT(refPixels[static_cast<uint32_t>(role)], 0u) << "前提: 役割 " << static_cast<uint32_t>(role) << " が見えている";
			}
			EXPECT_EQ(refPixels[static_cast<uint32_t>(Role::HwBehindSwWall)], 0u) << "前提: SW の壁の後ろの HW の板は見えない";
			EXPECT_EQ(refPixels[static_cast<uint32_t>(Role::SwBehindHwWall)], 0u) << "前提: HW の壁の後ろの SW の小板は見えない";
			EXPECT_GT(CountRoleInRange(data, ref, Role::HwBehindSwWall, 0, Counters(data, ref)[2]), 0u) << "前提: 遮蔽なしでは描かれる";

			constexpr uint64_t kDepthBytes{ uint64_t{ kWidth } * kHeight * 4 };
			for (uint32_t frame = 0; frame < kFrames; ++frame)
			{
				EXPECT_EQ(0, std::memcmp(data + frames[frame].depth, data + ref.depth, kDepthBytes))
					<< "フレーム " << frame << " の深度が遮蔽なしの hybrid と不一致";
				EXPECT_EQ(CountIdentityMismatch(data, frames[frame], ref), 0u)
					<< "フレーム " << frame << " の VisBuffer の画素の識別が遮蔽なしの hybrid と不一致";
			}
			const FrameReadback& last{ frames[kFrames - 1] };
			const uint32_t* const counters{ Counters(data, last) };
			const uint32_t n1{ counters[2] };
			const uint32_t n2{ counters[3] };
			const uint32_t hwCount{ counters[4] };
			std::printf("[hybrid2p static h%u] 相1 %u(HW %u / SW %u)相2 %u / 遮蔽なし %u\n", hierarchyCull, n1, hwCount, n1 - hwCount, n2,
				Counters(data, ref)[2]);
			EXPECT_EQ(CountRoleInRange(data, last, Role::HwBehindSwWall, 0, n1 + n2), 0u)
				<< "SW の壁の後ろの HW の板が描かれている(相1 の SW の深度が Hi-Z に入っていない)";
			EXPECT_EQ(CountRoleInRange(data, last, Role::SwBehindHwWall, 0, n1 + n2), 0u) << "HW の壁の後ろの SW の小板が描かれている";
			EXPECT_EQ(n2, 0u) << "静止カメラの収束後に相2 の復活がある(相1 と hzb1 の判定が食い違う)";
			EXPECT_GT(CountRoleInRange(data, last, Role::SwWall, hwCount, n1), 8u) << "SW の壁が SW 区画で描かれている";
			EXPECT_LE(CountRoleInRange(data, last, Role::SwWall, 0, hwCount) * 20, CountRoleInRange(data, last, Role::SwWall, 0, n1))
				<< "SW の壁の大半が HW 区画にある";
			set.Destroy(*_device);
		}
		ReleaseScene();
	}

	/**
	* カメラが動いて(cx 0 → −4)、前フレームで SW の壁に隠れていた HW の板と、HW の壁に隠れていた SW 担当の大きさの小板が見える場面:
	*  - 相1(前フレームの Hi-Z)はそれらを退避し、相2 が今フレームの Hi-Z で拾い直して HW で追記する。
	*  - VisBuffer の画素は遮蔽なしの hybrid と同じ {インスタンス, クラスタ, 三角形} を指す(被覆は SW と HW で一致する)。深度は許容差つき
	*    (復活した SW 担当の大きさの物を、遮蔽なしでは SW、二相では HW が描く = 補間の深度のビット一致は保証されない)。
	*  - 追記範囲 [n1, n1 + n2) の密な slotClass は 0(HW)。先に同じプールで 1 に汚しておく(書かない故障が偶然 0 で通らない)。
	*  - 同じ場面の単相の hybrid は一致しない(場面が空振りでない)。
	*/
	TEST_F(MeshletHybridTwoPhaseTest, CameraPanRevivesHiddenSwAndHwClustersInPhase2)
	{
		CreatePasses();
		BuildScene();
		if (HasFatalFailure()) { return; }
		constexpr float kCxA{ 0.0f };
		constexpr float kCxB{ -4.0f };
		for (const uint32_t hierarchyCull : { 1u, 0u })
		{
			SCOPED_TRACE(hierarchyCull != 0 ? "木の経路" : "平らな経路");
			PoisonSlotClass(kCxB, hierarchyCull);
			RenderGraph graph{ *_device, *_pool };
			ReadbackSet set{};
			// カメラ A: フレーム 0(Hi-Z 無し)→ フレーム 1(二相)。
			HzbResult hzbA{};
			VisBufferOutput visA{};
			{
				const MeshletCullOutputs c{ _cull->AddPasses(graph, *_scene, MakeView(kCxA, kCxA, HzbResult{}, false, hierarchyCull)) };
				const VisBufferOutput vis{ RasterHybrid(graph, c, kCxA) };
				const TwoPhaseFrame f{ AddTwoPhaseFrame(graph, kCxA, kCxA, BuildHzb(graph, vis.depth), hierarchyCull) };
				hzbA = f.hzb1;
				visA = f.vis;
			}
			// カメラ B: 二相(前フレーム = A の hzb1・A の行列)。
			const TwoPhaseFrame b{ AddTwoPhaseFrame(graph, kCxB, kCxA, hzbA, hierarchyCull) };
			const FrameReadback twoPhase{ AddFrameReadback(set, b.vis, b.cull1) };
			// 参照: B の遮蔽なしの hybrid。単相の hybrid(A の最終深度の Hi-Z)= 旧動作。
			const MeshletCullOutputs refCull{ _cull->AddPasses(graph, *_scene, MakeView(kCxB, kCxB, HzbResult{}, false, hierarchyCull)) };
			const FrameReadback ref{ AddFrameReadback(set, RasterHybrid(graph, refCull, kCxB), refCull) };
			const MeshletCullOutputs singleCull{ _cull->AddPasses(graph, *_scene,
				MakeView(kCxB, kCxA, BuildHzb(graph, visA.depth), false, hierarchyCull)) };
			const FrameReadback single{ AddFrameReadback(set, RasterHybrid(graph, singleCull, kCxB), singleCull) };
			set.Commit(*_device, graph);
			graph.Compile();
			_device->WaitCpu(graph.Execute());

			const uint8_t* data{ set.Data(*_device) };
			ExpectReferenceClassification(data, ref);
			const uint32_t* const counters{ Counters(data, twoPhase) };
			const uint32_t n1{ counters[2] };
			const uint32_t n2{ counters[3] };
			std::printf("[hybrid2p pan h%u] 相1 %u(HW %u)相2 %u / 遮蔽なし %u\n", hierarchyCull, n1, counters[4], n2, Counters(data, ref)[2]);
			// 前提: 隠れていた物が B で見える。
			uint32_t revealedPixels{ 0 };
			uint32_t revealedSwPixels{ 0 };
			for (uint32_t i = 0; i < kWidth * kHeight; ++i)
			{
				const PixelIdentity id{ IdentityAt(data, ref, i) };
				if (id.Covered() && (RoleOf(id.instance) == Role::HwBehindSwWall || RoleOf(id.instance) == Role::SwBehindHwWall))
				{
					++revealedPixels;
					revealedSwPixels += RoleOf(id.instance) == Role::SwBehindHwWall ? 1u : 0u;
				}
			}
			ASSERT_GT(revealedPixels, revealedSwPixels) << "前提: SW の壁の後ろの HW の板が B で見える";
			ASSERT_GT(revealedSwPixels, 0u) << "前提: HW の壁の後ろの SW の小板が B で見える";
			EXPECT_GT(CountIdentityMismatch(data, single, ref), 0u) << "前提: 単相の hybrid は遅れて出る(場面が空振りでない)";

			// 相1 は退避し、相2 が拾い直す。
			EXPECT_EQ(CountRoleInRange(data, twoPhase, Role::HwBehindSwWall, 0, n1), 0u) << "前提: 相1 では隠れたまま(退避された)";
			ASSERT_GT(n2, 0u) << "相2 の復活が無い";
			EXPECT_GT(CountRoleInRange(data, twoPhase, Role::HwBehindSwWall, n1, n1 + n2), 0u) << "SW の壁の後ろの HW の板が相2 で復活していない";
			EXPECT_GT(CountRoleInRange(data, twoPhase, Role::SwBehindHwWall, n1, n1 + n2), 0u) << "SW 担当の大きさの小板が相2 で復活していない";
			EXPECT_EQ(CountIdentityMismatch(data, twoPhase, ref), 0u) << "二相の VisBuffer の画素の識別が遮蔽なしの hybrid と不一致";
			// 深度: 許容差つき(SW と HW の補間の差)。
			const auto* depth{ reinterpret_cast<const float*>(data + twoPhase.depth) };
			const auto* refDepth{ reinterpret_cast<const float*>(data + ref.depth) };
			uint32_t exactMismatch{ 0 };
			uint32_t nonFinite{ 0 };
			float maxRelative{ 0.0f };
			for (uint32_t i = 0; i < kWidth * kHeight; ++i)
			{
				if (!std::isfinite(depth[i]) || !std::isfinite(refDepth[i]))
				{
					++nonFinite; // NaN は差の最大に入らない(max が無視する)ので別に数える(Codex 実装レビューの指摘)
					continue;
				}
				if (depth[i] != refDepth[i])
				{
					++exactMismatch;
					const float scale{ (std::max)(std::fabs(refDepth[i]), 1.0e-6f) };
					maxRelative = (std::max)(maxRelative, std::fabs(depth[i] - refDepth[i]) / scale);
				}
			}
			std::printf("[hybrid2p pan h%u] 深度のビット不一致 %u 画素(最大の相対差 %g)\n", hierarchyCull, exactMismatch, maxRelative);
			EXPECT_EQ(nonFinite, 0u) << "深度に有限でない値がある";
			EXPECT_LE(maxRelative, 1.0e-6f) << "二相の深度が遮蔽なしの hybrid と大きく違う";
			// 追記範囲の密な slotClass は 0(HW)、相1 の分類は残る。
			ASSERT_TRUE(twoPhase.hasSlotClass);
			const auto* cls{ reinterpret_cast<const uint32_t*>(data + twoPhase.slotClass) };
			uint32_t nonHwAppended{ 0 };
			for (uint32_t slot = n1; slot < (std::min)(n1 + n2, _capacity); ++slot)
			{
				nonHwAppended += cls[slot] != 0u ? 1u : 0u;
			}
			EXPECT_EQ(nonHwAppended, 0u) << "相2 の追記範囲の密な slotClass が 0(HW)でない(" << n2 << " 中)";
			uint32_t phase1Wrong{ 0 };
			for (uint32_t slot = 0; slot < n1; ++slot)
			{
				phase1Wrong += (cls[slot] == 1u) != (slot >= counters[4]) ? 1u : 0u;
			}
			EXPECT_EQ(phase1Wrong, 0u) << "相1 の分類が 2 区画と食い違う(追記が相1 の範囲を上書きした)";
			set.Destroy(*_device);
		}
		ReleaseScene();
	}

	/**
	* インスタンスごとの可視ビット(MeshletInstanceVisibilityPass。テクスチャストリーミングの見積もりが「箱が隠れているインスタンス」を粗くするのに使う):
	*  - 静止カメラ: 壁の後ろの物(箱が今フレームの Hi-Z に隠れる)だけが「隠れている」になり、壁と見えている物はならない。
	*  - カメラが動いたフレーム: 壁の陰から出た物は、今フレームの Hi-Z で判定するので「隠れていない」になる。
	*  - 読み戻しは MaxFramesInFlight フレーム後にだけ展開される(早いフレーム・違うフレームでは展開しない)。
	*/
	TEST_F(MeshletHybridTwoPhaseTest, InstanceVisibilityMarksOnlyInstancesWhoseBoxIsHidden)
	{
		CreatePasses();
		BuildScene();
		if (HasFatalFailure()) { return; }
		MeshletInstanceVisibilityPass visibilityPass{ *_device, *_shaders, *_psoCache };
		constexpr uint64_t kFrame{ 10 };
		constexpr uint32_t kHierarchyCull{ 1 };
		const auto occluded = [](const ViewState& state, const MeshHandle handle)
		{
			const uint32_t index{ static_cast<uint32_t>(MeshHandle::toIndex(handle)) };
			const std::vector<uint64_t>& bits{ state.instanceVisibility.occludedByInstanceIndex };
			return (index >> 6) < bits.size() && (bits[index >> 6] & (1ull << (index & 63u))) != 0;
		};
		const auto visibilityInputs = [](const HzbResult& hzb, const float cx)
		{
			return MeshletInstanceVisibilityInputs{ .hzb = hzb.texture, .hzbWidth = HzbPass::HalfDimension(kWidth),
				.hzbHeight = HzbPass::HalfDimension(kHeight), .hzbMipCount = hzb.mipLevels, .probeFlags = kProbeBitsTwoPhase, .viewProj = ViewProj(cx) };
		};
		const auto countOccluded = [&](const ViewState& state, const Role role)
		{
			uint32_t count{ 0 };
			for (size_t i = 0; i < _handles.size(); ++i)
			{
				count += (_roles[i] == role && occluded(state, _handles[i])) ? 1u : 0u;
			}
			return count;
		};
		{
			ViewState staticState{ *_device };
			ViewState panState{ *_device };
			RenderGraph graph{ *_device, *_pool };
			// 静止カメラ: フレーム 0(Hi-Z 無し)→ 二相を 3 フレーム(収束)。最後のフレームの可視リストからビットを作る。
			HzbResult prevHzb{};
			{
				const MeshletCullOutputs c{ _cull->AddPasses(graph, *_scene, MakeView(0.0f, 0.0f, HzbResult{}, false, kHierarchyCull)) };
				prevHzb = BuildHzb(graph, RasterHybrid(graph, c, 0.0f).depth);
			}
			TwoPhaseFrame last{};
			for (uint32_t frame = 0; frame < 3; ++frame)
			{
				last = AddTwoPhaseFrame(graph, 0.0f, 0.0f, prevHzb, kHierarchyCull);
				prevHzb = last.hzb1;
			}
			visibilityPass.AddPasses(graph, *_scene, visibilityInputs(last.hzb1, 0.0f), staticState, kFrame);
			// カメラを動かしたフレーム(前フレーム = 静止の最後の Hi-Z): 壁の後ろの物が相 2 で復活する。
			const TwoPhaseFrame pan{ AddTwoPhaseFrame(graph, -4.0f, 0.0f, prevHzb, kHierarchyCull) };
			visibilityPass.AddPasses(graph, *_scene, visibilityInputs(pan.hzb1, -4.0f), panState, kFrame);
			ReadbackSet set{};
			const FrameReadback panReadback{ AddFrameReadback(set, pan.vis, pan.cull1) };
			set.Commit(*_device, graph);
			graph.Compile();
			_device->WaitCpu(graph.Execute());
			const uint32_t* const counters{ Counters(set.Data(*_device), panReadback) };
			ASSERT_GT(counters[3], 0u) << "前提: カメラを動かしたフレームで相 2 の復活がある";
			ASSERT_GT(CountRoleInRange(set.Data(*_device), panReadback, Role::HwBehindSwWall, counters[2], counters[2] + counters[3]), 0u)
				<< "前提: SW の壁の後ろの HW の板が相 2 で復活する";
			set.Destroy(*_device);

			// 早いフレームでは展開しない(GPU が写し終えている保証が無い)。
			visibilityPass.Resolve(*_scene, staticState, kFrame + 1);
			EXPECT_TRUE(staticState.instanceVisibility.occludedByInstanceIndex.empty());
			EXPECT_EQ(staticState.instanceVisibility.resolvedFrame, 0u);

			// 早い Resolve はリングの別の位置を見ただけ = 本来のフレームではまだ読める。
			visibilityPass.Resolve(*_scene, staticState, kFrame + rhi::MaxFramesInFlight);
			visibilityPass.Resolve(*_scene, panState, kFrame + rhi::MaxFramesInFlight);
			EXPECT_EQ(staticState.instanceVisibility.resolvedFrame, kFrame + rhi::MaxFramesInFlight);
			EXPECT_EQ(panState.instanceVisibility.resolvedFrame, kFrame + rhi::MaxFramesInFlight);

			EXPECT_EQ(countOccluded(staticState, Role::HwBehindSwWall), 1u) << "静止: SW の壁の後ろの HW の板は箱が隠れている";
			EXPECT_EQ(countOccluded(staticState, Role::SwBehindHwWall), 9u) << "静止: HW の壁の後ろの小板 9 枚は箱が隠れている";
			for (const Role role : { Role::SwWall, Role::HwWall, Role::SwVisible, Role::HwVisible, Role::SwOverHw })
			{
				EXPECT_EQ(countOccluded(staticState, role), 0u) << "静止: 見えている役割 " << static_cast<uint32_t>(role) << " が「隠れている」になった";
				EXPECT_EQ(countOccluded(panState, role), 0u) << "移動: 見えている役割 " << static_cast<uint32_t>(role) << " が「隠れている」になった";
			}
			EXPECT_EQ(countOccluded(panState, Role::HwBehindSwWall), 0u) << "移動: 壁の陰から出た板が「隠れている」のまま";
			EXPECT_LT(countOccluded(panState, Role::SwBehindHwWall), 9u) << "移動: 壁の陰から出た小板が「隠れている」のまま";
			_device->WaitIdle();
		}
		ReleaseScene();
	}
}
