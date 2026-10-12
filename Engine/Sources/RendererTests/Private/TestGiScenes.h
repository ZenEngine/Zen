#pragma once

#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/GpuMaterial.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/PostProcess/PostProcessSnapshot.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnRhi/Rhi.h>
#include <RayTracing/GiProbeVolume.h> // Renderer の Private(ベイクの進行の判定だけに使う)
#include "TestCVars.h"
#include "TestPipelineCapture.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

// RendererTests 共有: GI の検証シーン(箱だけで組む部屋)と、撮影・ベイクの補助(Docs/Design/DynamicGlobalIlluminationPlan.md M0)。
// 箱は既定マテリアル(GpuMaterial)= RT のベースカラーの所在が合成される(rtDefaultMaterialLayout)ので、レイのヒットにも色が付く。
namespace zen::test
{
	/**
	* レイトレース対応の RHI デバイスを作れるか(GI プローブのベイク・更新に DXR が要る)。テストはこれで SKIP を決め、
	* 対応機でベイクが始まらない / 終わらないのは失敗として扱う(機能の故障を SKIP に隠さない)。
	*/
	[[nodiscard]] inline bool IsRayTracingDeviceAvailable()
	{
		const std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(
			rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		return device != nullptr && device->SupportsRayTracing();
	}

	/** 中心原点・辺 1 の立方体(面ごとに頂点を分けた 24 頂点。外向き法線)。寸法と位置はインスタンスの変換で決める。 */
	[[nodiscard]] inline RenderMeshData MakeUnitBox()
	{
		RenderMeshData mesh{};
		const float normals[6][3]{ { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
		for (uint32_t face = 0; face < 6; ++face)
		{
			const float* normal{ normals[face] };
			const uint32_t axis{ face / 2 };
			const uint32_t u{ (axis + 1) % 3 };
			const uint32_t v{ (axis + 2) % 3 };
			const uint32_t base{ static_cast<uint32_t>(mesh.vertices.size()) };
			for (uint32_t corner = 0; corner < 4; ++corner)
			{
				StaticMeshVertex vertex{};
				vertex.position[axis] = normal[axis] * 0.5f;
				vertex.position[u] = (corner & 1u) != 0 ? 0.5f : -0.5f;
				vertex.position[v] = (corner & 2u) != 0 ? 0.5f : -0.5f;
				vertex.normal[0] = normal[0];
				vertex.normal[1] = normal[1];
				vertex.normal[2] = normal[2];
				vertex.uv[0] = (corner & 1u) != 0 ? 1.0f : 0.0f;
				vertex.uv[1] = (corner & 2u) != 0 ? 1.0f : 0.0f;
				mesh.vertices.push_back(vertex);
			}
			// u × v = +axis。法線が負の面は巻き順を反転して外向きに揃える。
			if (normal[axis] > 0.0f)
			{
				mesh.indices.insert(mesh.indices.end(), { base, base + 1, base + 2, base + 2, base + 1, base + 3 });
			}
			else
			{
				mesh.indices.insert(mesh.indices.end(), { base, base + 2, base + 1, base + 1, base + 2, base + 3 });
			}
		}
		mesh.subMeshes.push_back(StaticMeshSubMesh{ .firstIndex = 0, .indexCount = static_cast<uint32_t>(mesh.indices.size()), .materialSlot = 0 });
		mesh.boundsMin = Vector3f{ -0.5f, -0.5f, -0.5f };
		mesh.boundsMax = Vector3f{ 0.5f, 0.5f, 0.5f };
		return mesh;
	}

	/** 中心原点・辺 1 の 1 枚の四角形(片面。幾何法線 +Z、巻き順は +Z から見て反時計回り)。薄い布・カーテンの代わり。 */
	[[nodiscard]] inline RenderMeshData MakeUnitQuad()
	{
		RenderMeshData mesh{};
		for (uint32_t corner = 0; corner < 4; ++corner)
		{
			StaticMeshVertex vertex{};
			vertex.position[0] = (corner & 1u) != 0 ? 0.5f : -0.5f;
			vertex.position[1] = (corner & 2u) != 0 ? 0.5f : -0.5f;
			vertex.position[2] = 0.0f;
			vertex.normal[2] = 1.0f;
			vertex.uv[0] = (corner & 1u) != 0 ? 1.0f : 0.0f;
			vertex.uv[1] = (corner & 2u) != 0 ? 1.0f : 0.0f;
			mesh.vertices.push_back(vertex);
		}
		mesh.indices.insert(mesh.indices.end(), { 0, 1, 2, 2, 1, 3 }); // MakeUnitBox の +Z 面と同じ巻き順
		mesh.subMeshes.push_back(StaticMeshSubMesh{ .firstIndex = 0, .indexCount = 6, .materialSlot = 0 });
		mesh.boundsMin = Vector3f{ -0.5f, -0.5f, 0.0f };
		mesh.boundsMax = Vector3f{ 0.5f, 0.5f, 0.0f };
		return mesh;
	}

	/** 手動露出(EV100)のポストプロセス。 */
	[[nodiscard]] inline PostProcessSnapshot MakeManualExposure(const float ev100)
	{
		PostProcessSnapshot postProcess{};
		(void)postProcess.Edit<ExposureParams>([ev100](ExposureParams& exposure)
		{
			exposure.mode = ExposureMode::Manual;
			exposure.manualEV100 = ev100;
		});
		return postProcess;
	}

	/** 撮影の線形平均(sRGB を線形へ戻してから平均する = 明るさの比を比べられる)。 */
	struct LinearMean final
	{
		double r{ 0.0 };
		double g{ 0.0 };
		double b{ 0.0 };
		[[nodiscard]] double Rgb() const { return (r + g + b) / 3.0; }
	};

	[[nodiscard]] inline LinearMean MeanLinearRgb(const PipelineCapture& capture)
	{
		double sum[3]{ 0.0, 0.0, 0.0 }; // BGRA の並び
		const size_t pixels{ capture.bgra.size() / 4 };
		for (size_t i = 0; i < pixels; ++i)
		{
			for (size_t channel = 0; channel < 3; ++channel)
			{
				const double c{ static_cast<double>(capture.bgra[i * 4 + channel]) / 255.0 };
				sum[channel] += c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
			}
		}
		LinearMean mean{};
		if (pixels != 0)
		{
			mean.b = sum[0] / static_cast<double>(pixels);
			mean.g = sum[1] / static_cast<double>(pixels);
			mean.r = sum[2] / static_cast<double>(pixels);
		}
		return mean;
	}

	/** GI の検証で止める時間方向・画面空間の項(照明の差だけを見る)。トーンマップは中間調が線形の GT(比を露出に依存させない)。 */
	inline void SetGiTestCVars(ScopedCVars& cvars)
	{
		(void)cvars.Set(u8"r.AA", u8"0");
		(void)cvars.Set(u8"r.AutoExposure", u8"0");
		(void)cvars.Set(u8"r.Bloom", u8"0");
		(void)cvars.Set(u8"r.VolumetricClouds", u8"0");
		(void)cvars.Set(u8"r.VolumetricFog", u8"0");
		(void)cvars.Set(u8"r.SSR", u8"0");
		(void)cvars.Set(u8"r.SSAO.Quality", u8"0");
		(void)cvars.Set(u8"r.VisBuffer.Occlusion", u8"0");
		(void)cvars.Set(u8"r.Tonemap", u8"1");
	}

	/**
	* 箱を並べて作る検証シーン。色ごとに既定マテリアルのブロックを登録し、箱 1 個 = 1 インスタンス。
	* 破棄は Release()(メッシュ → アップロードの完了待ち → GPU 実体)。
	*/
	class GiBoxScene final
	{
	public:
		GiBoxScene(RenderSystem& system, RenderScene& scene)
			: _system{ system }
			, _scene{ scene }
			, _materialShaders{ system.GetDevice(), system.GetShaderLibrary() }
		{
			RenderMeshData boxData{ MakeUnitBox() };
			BuildMeshlets(boxData);
			_box = StaticMeshRenderResource::Create(system.GetDevice(), system.GetUploads(), boxData, u8"GiTestBox");
			RenderMeshData quadData{ MakeUnitQuad() };
			BuildMeshlets(quadData);
			_quad = StaticMeshRenderResource::Create(system.GetDevice(), system.GetUploads(), quadData, u8"GiTestQuad");
		}

		GiBoxScene(const GiBoxScene&) = delete;
		GiBoxScene& operator=(const GiBoxScene&) = delete;

		/** 中心 center・寸法 size の箱(軸平行)を置く。color = 線形のベースカラー。粗さ・金属度は既定で完全拡散(反射の検証は鏡を作る)。 */
		MeshHandle AddBox(const Vector3f& center, const Vector3f& size, const float r, const float g, const float b,
			const float roughness = 1.0f, const float metallic = 0.0f)
		{
			return AddMesh(_box, center, size, Quaternion::Identity, r, g, b, roughness, metallic, false);
		}

		/**
		* 1 枚の四角形(幅 width・高さ height。幾何法線 = rotation で回した +Z)を置く。twoSided = 両面マテリアル
		* (ラスタは両面で描き、RT は裏面ヒットを表として扱う)。薄い布・カーテンの代わり。完全拡散。
		*/
		MeshHandle AddQuad(const Vector3f& center, const float width, const float height, const Quaternion& rotation,
			const float r, const float g, const float b, const bool twoSided)
		{
			return AddMesh(_quad, center, Vector3f{ width, height, 1.0f }, rotation, r, g, b, 1.0f, 0.0f, twoSided);
		}

		void Release()
		{
			for (const MeshHandle handle : _meshes) { _scene.GetMeshFeature().ReleaseMesh(handle); }
			_meshes.clear();
			_system.GetUploads().Flush();
			_system.GetDevice().WaitIdle();
			_system.GetUploads().RetireCompleted();
			_box.Destroy(_system.GetDevice());
			_quad.Destroy(_system.GetDevice());
		}

	private:
		MeshHandle AddMesh(const StaticMeshRenderResource& mesh, const Vector3f& center, const Vector3f& size, const Quaternion& rotation,
			const float r, const float g, const float b, const float roughness, const float metallic, const bool twoSided)
		{
			GpuMaterial material{};
			material.baseColor[0] = r;
			material.baseColor[1] = g;
			material.baseColor[2] = b;
			material.baseColor[3] = 1.0f;
			material.roughness = roughness;
			material.metallic = metallic;
			MeshMaterialBinding binding{};
			binding.pipeline = _materialShaders.DefaultPipeline(MaterialVertexPath::Standard);
			binding.resolvePipeline = _materialShaders.DefaultPipeline(MaterialVertexPath::VisBufferResolve);
			binding.rtDefaultMaterialLayout = true;
			binding.twoSided = twoSided;
			binding.paramOffset = _scene.GetMaterialSystem().RegisterBlock(Span<const std::byte>{
				reinterpret_cast<const std::byte*>(&material), sizeof(material) });
			const MeshHandle handle{ _scene.GetMeshFeature().AcquireMesh(mesh, { binding },
				Matrix44f::FromScaleRotationTranslation(size, rotation, center)) };
			_meshes.push_back(handle);
			return handle;
		}

		RenderSystem& _system;
		RenderScene& _scene;
		MaterialShaderCache _materialShaders;
		StaticMeshRenderResource _box{};
		StaticMeshRenderResource _quad{};
		std::vector<MeshHandle> _meshes{};
	};

	/**
	* 仕切り部屋: 閉じた部屋(内寸 x = -3..3、y = 0..3、z = -2..2)を x = 0 の仕切り(厚さ 0.2)で左右に分ける。
	* gapOpen = 仕切りの高さ 2(上に 1 m の隙間 = 左右をつなぐ唯一の光の経路)/ false = 天井まで(経路なし)。albedo = 全面の反射率。
	* 仕切りの右面(+X 面)は左に置いたライトの反対を向く = 直接光が幾何的に 0 の受光面(MakePartitionReceiverView で撮る)。
	*/
	enum class PartitionKind : uint8_t
	{
		Box,           // 厚さ 0.2 の箱(閉じたジオメトリ)
		QuadTwoSided,  // 厚さ 0 の 1 枚の面。両面マテリアル(布・カーテン)
		None,
	};

	inline void AddPartitionRoom(GiBoxScene& boxes, const float albedo, const bool gapOpen, const PartitionKind partition = PartitionKind::Box)
	{
		const float a{ albedo };
		boxes.AddBox(Vector3f{ 0.0f, -0.15f, 0.0f }, Vector3f{ 6.6f, 0.3f, 4.6f }, a, a, a);  // 床
		boxes.AddBox(Vector3f{ 0.0f, 3.15f, 0.0f }, Vector3f{ 6.6f, 0.3f, 4.6f }, a, a, a);   // 天井
		boxes.AddBox(Vector3f{ -3.15f, 1.5f, 0.0f }, Vector3f{ 0.3f, 3.0f, 4.6f }, a, a, a);  // -X の壁
		boxes.AddBox(Vector3f{ 3.15f, 1.5f, 0.0f }, Vector3f{ 0.3f, 3.0f, 4.6f }, a, a, a);   // +X の壁
		boxes.AddBox(Vector3f{ 0.0f, 1.5f, 2.15f }, Vector3f{ 6.6f, 3.0f, 0.3f }, a, a, a);   // +Z の壁
		boxes.AddBox(Vector3f{ 0.0f, 1.5f, -2.15f }, Vector3f{ 6.6f, 3.0f, 0.3f }, a, a, a);  // -Z の壁
		const float partitionHeight{ gapOpen ? 2.0f : 3.0f };
		switch (partition)
		{
		case PartitionKind::Box:
			boxes.AddBox(Vector3f{ 0.0f, partitionHeight * 0.5f, 0.0f }, Vector3f{ 0.2f, partitionHeight, 4.0f }, a, a, a);
			break;
		case PartitionKind::QuadTwoSided:
			// +Z 向きの四角形を Y 軸で -90° 回して法線を -X(ライト側)へ。裏(+X 側)が受光面のカメラから見える面。
			boxes.AddQuad(Vector3f{ 0.0f, partitionHeight * 0.5f, 0.0f }, 4.0f, partitionHeight,
				Quaternion::FromRotationY(-Math::Pi * 0.5f), a, a, a, true);
			break;
		case PartitionKind::None:
			break;
		}
	}

	/** 仕切り部屋のライトの位置(左の低い位置 = 仕切りの上端より下。右側へ直接届くのは、隙間越しに見える天井の一部だけ)。 */
	inline constexpr float kPartitionRoomLight[3]{ -1.5f, 0.5f, 0.0f };

	/** camera から forward(単位ベクトル。±X / ±Y / ±Z のどれか)を見る正方形の透視ビュー。 */
	[[nodiscard]] inline PipelineCaptureDesc MakeGiView(const Vector3f& camera, const Quaternion& rotation,
		const float fovRadians, const PostProcessSnapshot& postProcess, const uint32_t viewId = 1)
	{
		PipelineCaptureDesc desc{};
		desc.width = 64;
		desc.height = 64;
		const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, rotation, camera) };
		desc.worldToView = cameraToWorld.InverseFast();
		desc.viewToClip = Matrix44f::PerspectiveInfiniteReverseRh(fovRadians, 1.0f, 0.1f);
		desc.cameraWs = camera;
		desc.postProcess = &postProcess;
		desc.timeSeconds = 1.0;
		desc.viewId = viewId;
		return desc;
	}

	/** 仕切り部屋の右側から、仕切りの右面(+X 面)を正面に見る(画面の全面が仕切り。高さ 2 のうち y = 0.13..1.87)。 */
	[[nodiscard]] inline PipelineCaptureDesc MakePartitionReceiverView(const PostProcessSnapshot& postProcess)
	{
		return MakeGiView(Vector3f{ 2.5f, 1.0f, 0.0f }, Quaternion::FromRotationY(Math::Pi * 0.5f), Math::Pi * 40.0f / 180.0f, postProcess);
	}

	/**
	* 静的ベイク(gi.bakevolume)を全スイープ終わるまで回す。戻り値 = かかったフレーム数(0 = 始まらなかった / 終わらなかった)。
	* VolumeSampleReady() は 1 スイープ目の完了で true になるので、多バウンスまで見るテストは HasPendingVolumeWork() が落ちるまで待つ。
	*/
	[[nodiscard]] inline uint32_t BakeStaticGiVolume(RenderSystem& system, RenderScene& scene, RenderGraphResourcePool& pool,
		const PipelineCaptureDesc& view, uint64_t& frameCounter, const char8_t* command, const uint32_t maxFrames = 4000)
	{
		(void)ConsoleRegistry::Get().Execute(command); // 受理されたかは下の進行で確かめる
		const GiProbeVolume& probes{ scene.GetGiProbeVolume() };
		(void)CapturePipelineFrames(system, scene, pool, view, 1, frameCounter); // 要求の取り込み
		if (!probes.HasPendingVolumeWork() && !probes.VolumeSampleReady())
		{
			return 0;
		}
		uint32_t frames{ 1 };
		while (probes.HasPendingVolumeWork() && frames < maxFrames)
		{
			(void)CapturePipelineFrames(system, scene, pool, view, 1, frameCounter);
			++frames;
		}
		return probes.HasPendingVolumeWork() ? 0 : frames;
	}
}
