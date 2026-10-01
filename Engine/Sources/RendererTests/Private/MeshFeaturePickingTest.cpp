// MeshFeature の Picking 提出の契約: ワイヤフレーム表示(view が集めるのは Wireframe + Picking だけ)でも
// ピック対象のインスタンスが Picking リストへ載ること。以前は「不透明なサブメッシュがあるか」を GBuffer 系の
// 収集の中でだけ求めていたため、GBuffer を集めない view では全インスタンスが Picking から落ち、ワイヤフレーム
// 表示でクリック選択ができなかった。
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/ShaderConstantSlot.h> // MakeGlobalRootSignatureDesc
#include <ZnMeshCook/RenderMesh.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>

#include <initializer_list>
#include <memory>

namespace zen::test
{
	namespace
	{
		RenderMeshData MakePickingQuadMesh()
		{
			RenderMeshData mesh{};
			const float positions[4][3]{ { -0.5f, -0.5f, 0.0f }, { 0.5f, -0.5f, 0.0f }, { 0.5f, 0.5f, 0.0f }, { -0.5f, 0.5f, 0.0f } };
			for (const float(&p)[3] : positions)
			{
				StaticMeshVertex v{};
				v.position[0] = p[0]; v.position[1] = p[1]; v.position[2] = p[2];
				v.normal[2] = -1.0f;
				v.tangent[0] = 1.0f; v.tangent[3] = 1.0f;
				mesh.vertices.push_back(v);
			}
			mesh.indices = { 0, 2, 1, 0, 3, 2 };
			mesh.subMeshes.push_back(StaticMeshSubMesh{ 0, 6, 0 });
			mesh.boundsMin = Vector3f{ -0.5f, -0.5f, 0.0f };
			mesh.boundsMax = Vector3f{ 0.5f, 0.5f, 0.0f };
			return mesh;
		}

		RenderView MakePickingView(const std::initializer_list<DrawListTag> tags)
		{
			RenderView view{};
			view.SetDimensions(640, 360);
			DrawListMask mask{};
			for (const DrawListTag tag : tags)
			{
				mask.Set(tag);
			}
			view.SetDrawListMask(mask);
			return view;
		}
	}

	TEST(MeshFeaturePicking, WireframeViewSubmitsPickablesIncludingTranslucentOnly)
	{
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(
			rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		{
			GpuUploadManager uploads{ *device };
			const StaticMeshRenderResource resource{ StaticMeshRenderResource::Create(
				*device, uploads, MakePickingQuadMesh(), u8"MeshFeaturePickingQuad") };
			uploads.Flush();

			MeshFeature meshes{ *device };
			MeshMaterialBinding opaque{};
			MeshMaterialBinding translucent{};
			translucent.translucent = true;
			const MeshHandle opaqueHandle{ meshes.AcquireMesh(resource, { opaque }, Matrix44f::Identity) };
			const MeshHandle translucentHandle{ meshes.AcquireMesh(resource, { translucent }, Matrix44f::Identity) };
			const MeshHandle unpickedHandle{ meshes.AcquireMesh(resource, { opaque }, Matrix44f::Identity) };
			meshes.SetPickingId(opaqueHandle, 11);
			meshes.SetPickingId(translucentHandle, 12); // unpickedHandle は 0 = ピック対象外

			// ワイヤフレーム表示: 線を描くインスタンスはすべて選べる(線の ID ラスタは深度 EQUAL を使わない)。
			{
				RenderView view{ MakePickingView({ DrawListTags::Wireframe, DrawListTags::Picking }) };
				meshes.CollectDrawPackets(view);
				EXPECT_EQ(view.GetDrawPacketCount(DrawListTags::Wireframe), 3u);
				EXPECT_EQ(view.GetDrawPacketCount(DrawListTags::Picking), 2u);
			}
			// 面の ID 再ラスタ(深度 EQUAL): GBuffer を集めない view でも不透明は載り、半透明だけのものは載らない。
			{
				RenderView view{ MakePickingView({ DrawListTags::Picking }) };
				meshes.CollectDrawPackets(view);
				EXPECT_EQ(view.GetDrawPacketCount(DrawListTags::Picking), 1u);
			}

			meshes.ReleaseMesh(opaqueHandle);
			meshes.ReleaseMesh(translucentHandle);
			meshes.ReleaseMesh(unpickedHandle);
			device->WaitIdle();
		}
	}
}
