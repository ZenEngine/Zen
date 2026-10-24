// MeshFeature::EndFrame(描画フレーム末の prevTransform 追従)の契約: 追従させるのは前回の EndFrame から transform が
// 変わったインスタンスだけだが、結果は全件を写していたときと同じ = EndFrame の後は全インスタンスで prevTransform == transform。
// velocity(Velocity リスト)は動いたフレームだけ出て、止まったフレームには出ない。解放・再取得(スロットの再利用)で
// 古いハンドルが別のインスタンスを追従させない。
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/RendererDrawListTags.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/ShaderConstantSlot.h> // MakeGlobalRootSignatureDesc
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <random>
#include <unordered_map>
#include <vector>

namespace zen::test
{
	namespace
	{
		[[nodiscard]] bool SameMatrix(const Matrix44f& a, const Matrix44f& b)
		{
			return std::memcmp(&a, &b, sizeof(Matrix44f)) == 0;
		}

		[[nodiscard]] Matrix44f Translation(const float x, const float y, const float z)
		{
			return Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ x, y, z });
		}

		class MeshFeatureEndFrameTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::DebugLayer,
					.rootSignature = MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				_device->ClearValidationMessages();
				_uploads = std::make_unique<GpuUploadManager>(*_device);
				// 1 サブメッシュ(velocity の packet はインスタンスあたり 1 個)。
				const float positions[6]{ -0.5f, -0.5f, -0.5f, 0.5f, 0.5f, 0.5f };
				const uint32_t indices[3]{ 0u, 1u, 0u };
				const SubMesh subMesh{ 3u, 0u, 0, 0u, 0.0f };
				_mesh = StaticMeshRenderResource::Create(*_device, *_uploads,
					Span<const std::byte>{ reinterpret_cast<const std::byte*>(positions), sizeof(positions) }, 12u,
					Span<const std::byte>{ reinterpret_cast<const std::byte*>(indices), sizeof(indices) }, rhi::IndexFormat::Uint32,
					Span<const SubMesh>{ &subMesh, 1 }, u8"EndFrameTestMesh");
				_uploads->Flush();
				_meshes = std::make_unique<MeshFeature>(*_device);
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				_meshes.reset();
				_mesh.Destroy(*_device);
				_uploads->Flush();
				_device->WaitIdle();
				_uploads.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ reinterpret_cast<const char*>(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			[[nodiscard]] MeshHandle Acquire(const Matrix44f& transform)
			{
				return _meshes->AcquireMesh(_mesh, { MeshMaterialBinding{} }, transform);
			}

			/** 今の状態で Velocity リストへ出る packet の数(= transform ≠ prevTransform のインスタンス数)。 */
			[[nodiscard]] size_t VelocityPackets()
			{
				RenderView view{};
				view.SetDimensions(64, 64);
				DrawListMask mask{};
				mask.Set(DrawListTags::Velocity);
				view.SetDrawListMask(mask);
				_meshes->CollectDrawPackets(view);
				return view.GetDrawPacketCount(DrawListTags::Velocity);
			}

			[[nodiscard]] const MeshInstance& Instance(const MeshHandle handle) const
			{
				const MeshInstance* const instance{ _meshes->TryGetInstance(handle) };
				EXPECT_NE(instance, nullptr);
				return *instance;
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<GpuUploadManager> _uploads{};
			StaticMeshRenderResource _mesh{};
			std::unique_ptr<MeshFeature> _meshes{};
		};
	}

	// 動いた次のフレーム・止まったフレーム・同じフレームに何度も動く・元へ戻る・解放と再取得(スロットの再利用)。
	TEST_F(MeshFeatureEndFrameTest, PrevFollowsOnlyMovedInstancesAndVelocityStopsWhenStill)
	{
		const MeshHandle a{ Acquire(Translation(0.0f, 0.0f, 0.0f)) };
		const MeshHandle b{ Acquire(Translation(5.0f, 0.0f, 0.0f)) };
		const MeshHandle c{ Acquire(Translation(10.0f, 0.0f, 0.0f)) };
		EXPECT_EQ(_meshes->PrevPendingCount(), 0u) << "取得は prev も同じ値で始まる = 追従待ちにしない";
		EXPECT_EQ(VelocityPackets(), 0u);
		_meshes->EndFrame();

		// 動いたフレーム: 1 フレームに 2 回動いても列は 1 件。velocity は最後の値と前フレームの差。
		_meshes->SetTransform(a, Translation(0.0f, 1.0f, 0.0f));
		_meshes->SetTransform(a, Translation(0.0f, 2.0f, 0.0f));
		EXPECT_EQ(_meshes->PrevPendingCount(), 1u);
		EXPECT_EQ(VelocityPackets(), 1u);
		EXPECT_TRUE(SameMatrix(Instance(a).prevTransform, Translation(0.0f, 0.0f, 0.0f)));
		_meshes->EndFrame();
		EXPECT_EQ(_meshes->PrevPendingCount(), 0u);
		EXPECT_TRUE(SameMatrix(Instance(a).prevTransform, Translation(0.0f, 2.0f, 0.0f)));
		EXPECT_TRUE(Instance(a).prevValid);

		// 止まったフレーム(SetTransform なし / 同じ値の SetTransform): velocity は出ない。
		_meshes->SetTransform(a, Translation(0.0f, 2.0f, 0.0f));
		EXPECT_EQ(_meshes->PrevPendingCount(), 0u) << "同じ値は動いていない";
		EXPECT_EQ(VelocityPackets(), 0u);
		_meshes->EndFrame();
		EXPECT_EQ(VelocityPackets(), 0u);

		// 動いて元へ戻った(同じフレーム): 列には入るが velocity は出ない。EndFrame の後も prev == transform。
		_meshes->SetTransform(b, Translation(5.0f, 3.0f, 0.0f));
		_meshes->SetTransform(b, Translation(5.0f, 0.0f, 0.0f));
		EXPECT_EQ(_meshes->PrevPendingCount(), 1u);
		EXPECT_EQ(VelocityPackets(), 0u);
		_meshes->EndFrame();
		EXPECT_TRUE(SameMatrix(Instance(b).prevTransform, Instance(b).transform));

		// 動かしてから解放し、同じフレームに取得し直す(スロットが再利用されうる)。古いハンドルは新しいインスタンスを追従させない。
		_meshes->SetTransform(c, Translation(10.0f, 4.0f, 0.0f));
		_meshes->ReleaseMesh(c);
		const MeshHandle d{ Acquire(Translation(20.0f, 0.0f, 0.0f)) };
		EXPECT_EQ(VelocityPackets(), 0u);
		_meshes->EndFrame();
		EXPECT_EQ(_meshes->PrevPendingCount(), 0u);
		EXPECT_TRUE(SameMatrix(Instance(d).prevTransform, Translation(20.0f, 0.0f, 0.0f)));

		// 解放 → 同じフレームに再取得 → その新しいインスタンスを動かす: 列に古いハンドルと新しいハンドルの両方が残るが、
		// 追従するのは新しいインスタンスだけ(古いほうは引けないので飛ばす)。
		_meshes->SetTransform(d, Translation(20.0f, 1.0f, 0.0f));
		_meshes->ReleaseMesh(d);
		const MeshHandle e{ Acquire(Translation(30.0f, 0.0f, 0.0f)) };
		_meshes->SetTransform(e, Translation(30.0f, 5.0f, 0.0f));
		EXPECT_EQ(_meshes->PrevPendingCount(), 2u);
		EXPECT_EQ(VelocityPackets(), 1u);
		_meshes->EndFrame();
		EXPECT_EQ(_meshes->PrevPendingCount(), 0u);
		EXPECT_TRUE(SameMatrix(Instance(e).prevTransform, Translation(30.0f, 5.0f, 0.0f)));
		EXPECT_EQ(VelocityPackets(), 0u);

		// 動いた次のフレームに止まる → 次のフレームは velocity なし(前フレームの動きは EndFrame で吸収済み)。
		_meshes->SetTransform(e, Translation(30.0f, 6.0f, 0.0f));
		EXPECT_EQ(VelocityPackets(), 1u);
		_meshes->EndFrame();
		EXPECT_EQ(VelocityPackets(), 0u);
		_meshes->ReleaseMesh(a);
		_meshes->ReleaseMesh(b);
		_meshes->ReleaseMesh(e);
	}

	// 乱数の操作列(移動・同じ値・元へ戻す・解放・取得)を全件を写す従来の EndFrame の模型と突き合わせる: 毎フレーム、
	// velocity の packet 数 = 模型で transform ≠ prev の数、各インスタンスの prevTransform = 模型の prev。EndFrame の後は全件で
	// prev == transform。
	TEST_F(MeshFeatureEndFrameTest, MatchesFullCopyReferenceUnderRandomOperations)
	{
		struct Model final
		{
			Matrix44f transform{ Matrix44f::Identity };
			Matrix44f prev{ Matrix44f::Identity };
		};
		std::mt19937 random{ 1013u };
		std::vector<MeshHandle> live{};
		std::unordered_map<uint64_t, Model> model{};
		const auto key = [](const MeshHandle handle) { return std::bit_cast<uint64_t>(handle); };
		const auto randomTransform = [&random]
		{
			std::uniform_real_distribution<float> position{ -50.0f, 50.0f };
			return Translation(position(random), position(random), position(random));
		};
		const auto acquire = [&]
		{
			const Matrix44f transform{ randomTransform() };
			const MeshHandle handle{ Acquire(transform) };
			live.push_back(handle);
			model[key(handle)] = Model{ transform, transform }; // 取得は prev も同じ値で始まる
		};
		for (uint32_t index{ 0 }; index < 300; ++index)
		{
			acquire();
		}

		uint64_t movedTotal{ 0 };
		for (uint32_t frame{ 0 }; frame < 120; ++frame)
		{
			const uint32_t operations{ std::uniform_int_distribution<uint32_t>{ 0u, 60u }(random) };
			for (uint32_t operation{ 0 }; operation < operations && !live.empty(); ++operation)
			{
				const size_t pick{ std::uniform_int_distribution<size_t>{ 0u, live.size() - 1u }(random) };
				const MeshHandle handle{ live[pick] };
				Model& entry{ model[key(handle)] };
				switch (std::uniform_int_distribution<uint32_t>{ 0u, 9u }(random))
				{
				case 0: // 解放
					_meshes->ReleaseMesh(handle);
					model.erase(key(handle));
					live[pick] = live.back();
					live.pop_back();
					break;
				case 1: // 取得(解放したスロットを再利用しうる)
					acquire();
					break;
				case 2: // 同じ値
					_meshes->SetTransform(handle, entry.transform);
					break;
				case 3: // 前フレームの値へ戻す(動いて元へ戻った)
					_meshes->SetTransform(handle, entry.prev);
					entry.transform = entry.prev;
					break;
				default: // 移動
					entry.transform = randomTransform();
					_meshes->SetTransform(handle, entry.transform);
					break;
				}
			}

			// EndFrame の前: 各インスタンスの prev は模型の prev(前回の EndFrame で全件を写した値)。
			size_t moved{ 0 };
			for (const MeshHandle handle : live)
			{
				const Model& entry{ model[key(handle)] };
				const MeshInstance& instance{ Instance(handle) };
				EXPECT_TRUE(SameMatrix(instance.transform, entry.transform));
				EXPECT_TRUE(SameMatrix(instance.prevTransform, entry.prev)) << "フレーム " << frame;
				moved += SameMatrix(entry.transform, entry.prev) ? 0u : 1u;
			}
			EXPECT_EQ(VelocityPackets(), moved) << "フレーム " << frame;
			movedTotal += moved;

			_meshes->EndFrame();
			for (auto& [handleKey, entry] : model)
			{
				entry.prev = entry.transform; // 従来の EndFrame = 全件を写す
			}
			for (const MeshHandle handle : live)
			{
				const MeshInstance& instance{ Instance(handle) };
				EXPECT_TRUE(SameMatrix(instance.prevTransform, instance.transform)) << "フレーム " << frame;
				EXPECT_TRUE(instance.prevValid);
				EXPECT_FALSE(instance.prevPending);
			}
			EXPECT_EQ(_meshes->PrevPendingCount(), 0u);
		}
		EXPECT_GT(movedTotal, 500u) << "動いたインスタンスが少ない(検査が空振り)";
		for (const MeshHandle handle : live)
		{
			_meshes->ReleaseMesh(handle);
		}
	}
}
