#include <ZnEntry/EngineLoop.h>
#include <ZnCore/Profiling/Profiler.h>
#include <ZnCore/Misc/CommandLine.h>
#include <ZnRhi/Rhi.h>
#include <ZnUi/UiApplication.h>
#include <ZnUi/UiRenderer.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/StaticMesh.h>
#include <ZnRenderer/GpuMaterial.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnEngine/ViewportContext.h>
#include <ZnEngine/IViewportClient.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Containers/Span.h>
#include <cstring>
#include <memory>
#include <optional>
#include <utility>
#include <vector>


// @TODO Remove
#include <ZnUi/Widgets/UiWindow.h>

namespace zen
{
	namespace
	{
		// GPUプロファイラのバックエンドを起動引数から決める(PIXとTracyは排他)。
		//   --attachPIX     → PIX(マーカー)
		//   --trace=...,gpu → Tracy(GPUタイムライン)
		// PIX固有の起動検出(PIXから起動 / ZEN_PIX_ATTACH=1)はRHI側(CreateDevice)が補う。
		[[nodiscard]] rhi::GpuProfilerBackend ResolveGpuProfilerBackend(const CommandLine& commandLine)
		{
			if (commandLine.HasOption(u8"attachPIX"))
			{
				return rhi::GpuProfilerBackend::Pix;
			}

			// --trace=<channels> に "gpu" チャンネルが含まれるか(値はカンマ分割されないため自前で分割)。
			if (const std::optional<StringView> trace{ commandLine.GetOptionValue(u8"trace") })
			{
				const StringView channels{ *trace };
				constexpr StringView target{ u8"gpu" };
				size_t start{ 0 };
				for (size_t i{ 0 }; i <= channels.size(); ++i)
				{
					if (i == channels.size() || channels.data()[i] == u8',')
					{
						if (i - start == target.size())
						{
							bool equal{ true };
							for (size_t k{ 0 }; k < target.size(); ++k)
							{
								if (channels.data()[start + k] != target.data()[k]) { equal = false; break; }
							}
							if (equal) { return rhi::GpuProfilerBackend::Tracy; }
						}
						start = i + 1;
					}
				}
			}

			return rhi::GpuProfilerBackend::None;
		}

		//----------------------------------------------------------------------
		// dev デモ content(@TODO: 将来はレベル/ワールドのロードに置き換える)。
		// 合成ルートが資産をロード→GPU リソース生成→MeshFeature に登録する。feature は資産を読まない。
		//----------------------------------------------------------------------

		// マテリアルスロットごとに視覚的に区別できる baseColor(materialId 引きの検証用・テクスチャは後続)。
		[[nodiscard]] GpuMaterial MakeSlotMaterial(uint32_t slot)
		{
			static constexpr float kPalette[][3]{
				{ 0.85f, 0.30f, 0.30f }, { 0.30f, 0.70f, 0.85f }, { 0.45f, 0.80f, 0.40f }, { 0.90f, 0.75f, 0.30f },
				{ 0.65f, 0.45f, 0.85f }, { 0.85f, 0.55f, 0.35f }, { 0.40f, 0.80f, 0.75f }, { 0.80f, 0.45f, 0.65f },
			};
			const auto& c{ kPalette[slot % (sizeof(kPalette) / sizeof(kPalette[0]))] };
			GpuMaterial material{};
			material.baseColor[0] = c[0];
			material.baseColor[1] = c[1];
			material.baseColor[2] = c[2];
			material.baseColor[3] = 1.0f;
			return material;
		}

		// submesh の materialSlot から必要数を決め、bindless で引ける GpuMaterial 配列バッファを作る。
		[[nodiscard]] rhi::BufferHandle CreateMaterialBuffer(rhi::Device& device, const StaticMesh& mesh)
		{
			uint32_t count{ 1 };
			for (const SubMesh& subMesh : mesh.SubMeshes())
			{
				count = (subMesh.materialSlot + 1 > count) ? (subMesh.materialSlot + 1) : count;
			}
			std::vector<GpuMaterial> materials(count);
			for (uint32_t slot{ 0 }; slot < count; ++slot)
			{
				materials[slot] = MakeSlotMaterial(slot);
			}

			rhi::BufferDesc desc{};
			desc.sizeInBytes = materials.size() * sizeof(GpuMaterial);
			desc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
			desc.memory = rhi::MemoryAccess::Upload;
			desc.debugName = u8"MaterialBuffer";
			const rhi::BufferHandle buffer{ device.CreateBuffer(desc) };
			std::memcpy(device.GetMappedAddress(buffer), materials.data(), desc.sizeInBytes);
			return buffer;
		}

		// フォールバック cube(±0.5、面ごと法線、uv=0)。
		[[nodiscard]] RenderMeshData MakeCubeRenderMesh()
		{
			auto v = [](float px, float py, float pz, float nx, float ny, float nz) -> StaticMeshVertex
			{
				return StaticMeshVertex{ { px, py, pz }, { nx, ny, nz }, { 0.0f, 0.0f } };
			};
			RenderMeshData mesh{};
			mesh.vertices = {
				v(-0.5f,-0.5f, 0.5f, 0,0,1), v(0.5f,-0.5f, 0.5f, 0,0,1), v(0.5f,0.5f, 0.5f, 0,0,1), v(-0.5f,0.5f, 0.5f, 0,0,1),     // +Z
				v(0.5f,-0.5f,-0.5f, 0,0,-1), v(-0.5f,-0.5f,-0.5f, 0,0,-1), v(-0.5f,0.5f,-0.5f, 0,0,-1), v(0.5f,0.5f,-0.5f, 0,0,-1), // -Z
				v(-0.5f,-0.5f,-0.5f, -1,0,0), v(-0.5f,-0.5f,0.5f, -1,0,0), v(-0.5f,0.5f,0.5f, -1,0,0), v(-0.5f,0.5f,-0.5f, -1,0,0), // -X
				v(0.5f,-0.5f,0.5f, 1,0,0), v(0.5f,-0.5f,-0.5f, 1,0,0), v(0.5f,0.5f,-0.5f, 1,0,0), v(0.5f,0.5f,0.5f, 1,0,0),         // +X
				v(-0.5f,0.5f,0.5f, 0,1,0), v(0.5f,0.5f,0.5f, 0,1,0), v(0.5f,0.5f,-0.5f, 0,1,0), v(-0.5f,0.5f,-0.5f, 0,1,0),         // +Y
				v(-0.5f,-0.5f,-0.5f, 0,-1,0), v(0.5f,-0.5f,-0.5f, 0,-1,0), v(0.5f,-0.5f,0.5f, 0,-1,0), v(-0.5f,-0.5f,0.5f, 0,-1,0), // -Y
			};
			for (uint32_t face = 0; face < 6; ++face)
			{
				const uint32_t b{ face * 4 };
				mesh.indices.insert(mesh.indices.end(), { b, b + 1, b + 2, b, b + 2, b + 3 });
			}
			mesh.subMeshes.push_back(StaticMeshSubMesh{ 0, static_cast<uint32_t>(mesh.indices.size()), 0 });
			return mesh;
		}

		[[nodiscard]] StaticMesh CreateStaticMesh(rhi::Device& device, const RenderMeshData& data)
		{
			std::vector<SubMesh> subMeshes;
			subMeshes.reserve(data.subMeshes.size());
			for (const StaticMeshSubMesh& sm : data.subMeshes)
			{
				subMeshes.push_back(SubMesh{ sm.indexCount, sm.firstIndex, 0, sm.materialSlot });
			}
			const Span<const std::byte> vertexBytes{
				reinterpret_cast<const std::byte*>(data.vertices.data()), data.vertices.size() * sizeof(StaticMeshVertex) };
			const Span<const std::byte> indexBytes{
				reinterpret_cast<const std::byte*>(data.indices.data()), data.indices.size() * sizeof(uint32_t) };
			return StaticMesh::Create(device, vertexBytes, static_cast<uint32_t>(sizeof(StaticMeshVertex)),
				indexBytes, rhi::IndexFormat::Uint32, Span<const SubMesh>{ subMeshes.data(), subMeshes.size() }, u8"StaticMesh");
		}

		// Saved/Mesh.znasset があればそれを、無ければ cube を、mesh インスタンスとして feature に登録する。
		void CreateDevMeshContent(rhi::Device& device, MeshFeature& feature)
		{
			const Path meshPath{ PathOps::Combine(Paths::EngineDirectory(), u8"Saved/Mesh.znasset") };
			RenderMeshData data{};
			if (!ReadMeshAssetFile(meshPath.c_str(), data) || data.vertices.empty())
			{
				data = MakeCubeRenderMesh();
			}
			StaticMesh mesh{ CreateStaticMesh(device, data) };
			const rhi::BufferHandle materialBuffer{ CreateMaterialBuffer(device, mesh) };
			feature.AddMeshInstance(std::move(mesh), materialBuffer, Matrix44f::Identity);
		}
	}

	EngineLoop::~EngineLoop() = default;

	void EngineLoop::SetViewportClient(std::unique_ptr<IViewportClient> client)
	{
		_viewportClient = std::move(client);
	}

	void EngineLoop::PreInit()
	{
		// Rhiの初期化を行う。GPUプロファイラのバックエンドは起動引数から決めてDeviceDescで渡す。
		_device = rhi::CreateDevice(rhi::DeviceDesc{
			.validationLevel = rhi::ValidationLevel::Full,
			.gpuProfilerBackend = ResolveGpuProfilerBackend(CommandLine::Get()) });

		UiApplication::Initialize(std::make_shared<UiRenderer>(_device.get()));

		// scene 描画機能(Phase1: mesh)。ViewportContext に登録する(UI は scene を所有しない)。
		_shaderLibrary = std::make_unique<ShaderLibrary>();
		_meshFeature = std::make_unique<MeshFeature>(*_device, *_shaderLibrary);

		// 描画対象(scene)に feature を登録(features は ViewportContext から分離)。
		_scene.AddFeature(_meshFeature.get());

		// dev デモ content を生成して feature に登録(合成ルートの責務。feature は資産を読まない)。
		CreateDevMeshContent(*_device, *_meshFeature);

		// ViewportContext をレジストリ(slot_map)へ登録し、id を採番。scene を紐づける。
		_mainViewportId = _viewports.emplace();
		ViewportContext* context{ _viewports.get(_mainViewportId) };
		context->SetId(_mainViewportId);
		context->SetScene(&_scene);

		// 注入された client を id で context に疎結合し、ClientList に載せる。入力は ClientList を1つ登録。
		// context は client の CameraState を参照する(RenderView は描画時に context が生成)。
		_clientList.SetRegistry(&_viewports); // hit-test 用に viewport 矩形を参照できるように
		if (_viewportClient)
		{
			_viewportClient->SetViewport(_mainViewportId);
			context->SetCamera(&_viewportClient->Camera());
			_clientList.Add(_viewportClient.get());
			_clientList.SetFocus(_mainViewportId);
		}
		UiApplication::GetInstance()->AddInputListener(&_clientList);

		if (UiRenderer* renderer{ UiApplication::GetInstance()->GetRenderer() })
		{
			renderer->SetShaderLibrary(_shaderLibrary.get());
			renderer->SetViewport(&_viewports, _mainViewportId);
		}

		_lastTickTime = PlatformInstant::Now();

		// @TODO Remove
		std::shared_ptr<UiWindow> uiWindow{ std::make_shared<UiWindow>() };
		UiApplication::GetInstance()->AddWindow(uiWindow);
	}

	void EngineLoop::Tick()
	{
		if (_device)
		{
			_device->BeginFrame();
		}

		// client(CameraState)を更新する。RenderView は描画時に ViewportContext がサイズ確定後に生成する。
		const float deltaSeconds{ static_cast<float>(_lastTickTime.ElapsedAsSeconds()) };
		_lastTickTime = PlatformInstant::Now();
		_clientList.Update(deltaSeconds);

		// OSメッセージのポンプと描画処理を実行。
		UiApplication::GetInstance()->Tick();

		if (_device)
		{
			_device->EndFrame();
		}
		ZEN_PROFILE_FRAME_MARK(); // Engine/RHIのフレーム境界をTracyへ通知する。
		++_frameCount;
	}

	bool EngineLoop::IsExitRequested() const
	{
		return UiApplication::GetInstance() && UiApplication::GetInstance()->IsExitRequested();
	}

	void EngineLoop::Shutdown()
	{
		// デバイスより先にUI側(スワップチェーン・リソースプール)を破棄する。
		UiApplication::Shutdown();
		// scene 機能の GPU リソースはデバイス破棄前に解放する。
		_viewports.reset();        // ViewportContext 群(features 参照を断つ)
		_meshFeature.reset();
		_shaderLibrary.reset();
		_viewportClient.reset();
		_device.reset();
	}
}
