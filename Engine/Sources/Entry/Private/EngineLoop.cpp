#include <ZnEntry/EngineLoop.h>
#include <ZnCore/Profiling/Profiler.h>
#include <ZnCore/Misc/CommandLine.h>
#include <ZnRhi/Rhi.h>
#include <ZnUi/UiApplication.h>
#include <ZnUi/UiRenderer.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/DeferredRenderer.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderer/GpuMaterial.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResTexture.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Assets/MaterialSystem.h>
#include <ZnEngine/ViewportContext.h>
#include <ZnEngine/IViewportClient.h>
#include <ZnEngine/Components/LightComponent.h>
#include <ZnEngine/Components/DirectionalLightComponent.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnEditorRuntime/EditorLink.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Misc/Paths.h>
#include <vector>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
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
		// PIX固有の起動検出(PIXから起動された場合の自動検出)はRHI側(CreateDevice)が補う。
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

		// 手続きチェッカー柄(RGBA8)。テクスチャサンプリング検証用(image デコード非依存)。
		[[nodiscard]] std::vector<std::byte> MakeCheckerboardRgba8(uint32_t width, uint32_t height)
		{
			std::vector<std::byte> pixels(static_cast<size_t>(width) * height * 4);
			for (uint32_t y{ 0 }; y < height; ++y)
			{
				for (uint32_t x{ 0 }; x < width; ++x)
				{
					const bool cell{ (((x >> 5) ^ (y >> 5)) & 1u) != 0u }; // 32px セル
					const uint8_t c{ cell ? static_cast<uint8_t>(255) : static_cast<uint8_t>(64) };
					const size_t i{ (static_cast<size_t>(y) * width + x) * 4 };
					pixels[i + 0] = std::byte{ c };
					pixels[i + 1] = std::byte{ c };
					pixels[i + 2] = std::byte{ c };
					pixels[i + 3] = std::byte{ 255 };
				}
			}
			return pixels;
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
			// 各面 4 頂点へ 0..1 の UV(チェッカー可視化用)。頂点順は quad= (0,0)(1,0)(1,1)(0,1)。
			static constexpr float kFaceUv[4][2]{ { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
			for (size_t i{ 0 }; i < mesh.vertices.size(); ++i)
			{
				mesh.vertices[i].uv[0] = kFaceUv[i % 4][0];
				mesh.vertices[i].uv[1] = kFaceUv[i % 4][1];
			}
			for (uint32_t face = 0; face < 6; ++face)
			{
				const uint32_t b{ face * 4 };
				mesh.indices.insert(mesh.indices.end(), { b, b + 1, b + 2, b, b + 2, b + 3 });
			}
			mesh.subMeshes.push_back(StaticMeshSubMesh{ 0, static_cast<uint32_t>(mesh.indices.size()), 0 });
			return mesh;
		}

		// dev content をロード/生成して feature に登録する。所有は ResourceManager(mesh/material)/MaterialSystem(GpuMaterial buffer)。
		// 流れ: ResourceManager.Load<ResStaticMesh> → slot ごとに ResMaterial を MaterialSystem へ登録(materialId)
		//       → Upload → feature に共有 material buffer の SRV を設定 → AddMeshInstance。
		void CreateDevMeshContent(rhi::Device& device, MeshFeature& feature, ResourceManager& resources, MaterialSystem& materials)
		{
			// cooked テクスチャ(texcook 出力)があればそれを、無ければ手続きチェッカー柄を使う(ResourceManager 所有)。
			const Path texPath{ PathOps::Combine(Paths::EngineDirectory(), u8"Saved/Texture.znasset") };
			TResourcePtr<ResTexture> albedo{ resources.Load<ResTexture>(texPath.c_str()) };
			if (!albedo)
			{
				const std::vector<std::byte> checkerPixels{ MakeCheckerboardRgba8(256, 256) };
				albedo = resources.Add<ResTexture>(ResTexture::FromPixels(
					device, 256, 256, rhi::TextureFormat::R8G8B8A8_Unorm,
					Span<const std::byte>{ checkerPixels.data(), checkerPixels.size() }, Guid{}));
			}
			const uint32_t checkerSrv{ albedo->SrvIndex() };

			const Path meshPath{ PathOps::Combine(Paths::EngineDirectory(), u8"Saved/Mesh.znasset") };
			TResourcePtr<ResStaticMesh> mesh{ resources.Load<ResStaticMesh>(meshPath.c_str()) };
			if (!mesh)
			{
				mesh = resources.Add<ResStaticMesh>(ResStaticMesh::FromData(device, MakeCubeRenderMesh(), Guid{}));
			}

			// エディタで作った cook 済みマテリアル(Saved/Material.znasset = C# MaterialCooker 出力)があれば
			// それを全 slot に使う。無ければ従来のチェッカー×baseColor パレットへフォールバック。
			const Path matPath{ PathOps::Combine(Paths::EngineDirectory(), u8"Saved/Material.znasset") };
			TResourcePtr<ResMaterial> cooked{ resources.Load<ResMaterial>(matPath.c_str()) };

			// slot ごとに GpuMaterial を MaterialSystem へ登録し、slot→materialId の対応表を作る(一般結線)。
			uint32_t slotCount{ 1 };
			for (const SubMesh& subMesh : mesh->RenderResource().SubMeshes())
			{
				slotCount = (subMesh.materialSlot + 1 > slotCount) ? (subMesh.materialSlot + 1) : slotCount;
			}
			std::vector<uint32_t> slotMaterialIds(slotCount);
			for (uint32_t slot{ 0 }; slot < slotCount; ++slot)
			{
				GpuMaterial record{};
				if (cooked)
				{
					record = cooked->Record(); // エディタ製の固定 PBR(baseColor/roughness/metallic)
				}
				else
				{
					record = MakeSlotMaterial(slot);
					record.albedoTextureIndex = checkerSrv; // テクスチャ参照を解決して bindless index を載せる
					(void)resources.Add<ResMaterial>(ResMaterial::FromRecord(Guid{}, record)); // 所有は ResourceManager
				}
				slotMaterialIds[slot] = materials.Register(record);
			}
			materials.Upload();
			feature.SetMaterialBuffer(materials.BufferSrvIndex());

			feature.AddMeshInstance(mesh->RenderResource(), std::move(slotMaterialIds), Matrix44f::Identity);
		}

		struct SceneSyncReader
		{
			const std::byte* p{};
			const std::byte* end{};
			bool ok{ true };

			[[nodiscard]] uint8_t U8()
			{
				if (p >= end)
				{
					ok = false;
					return 0;
				}
				return static_cast<uint8_t>(*p++);
			}

			[[nodiscard]] uint32_t U32()
			{
				uint32_t value{ 0 };
				for (int i{ 0 }; i < 4; ++i)
				{
					value |= static_cast<uint32_t>(U8()) << (8 * i);
				}
				return value;
			}

			[[nodiscard]] int32_t I32()
			{
				return static_cast<int32_t>(U32());
			}

			[[nodiscard]] uint64_t U64()
			{
				uint64_t value{ 0 };
				for (int i{ 0 }; i < 8; ++i)
				{
					value |= static_cast<uint64_t>(U8()) << (8 * i);
				}
				return value;
			}

			void Skip(size_t count)
			{
				for (size_t i{ 0 }; i < count && ok; ++i)
				{
					(void)U8();
				}
			}

			[[nodiscard]] std::string String()
			{
				const int32_t length{ I32() };
				if (!ok || length <= 0)
				{
					return {};
				}
				if (static_cast<size_t>(end - p) < static_cast<size_t>(length))
				{
					ok = false;
					return {};
				}

				std::string value;
				value.resize(static_cast<size_t>(length));
				for (int32_t i{ 0 }; i < length; ++i)
				{
					value[static_cast<size_t>(i)] = static_cast<char>(U8());
				}
				return value;
			}
		};

	}

	class SceneSyncWorldApplier final
		{
		public:
			explicit SceneSyncWorldApplier(World& world)
				: _world{ world }
			{
			}

			void Apply(Span<const std::byte> payload)
			{
				if (payload.empty())
				{
					return;
				}

				SceneSyncReader reader{ payload.data(), payload.data() + payload.size() };
				const uint8_t type{ reader.U8() };
				reader.Skip(25); // ChangeStamp: 16-byte Guid + u64 sequence + u8 origin.

				switch (type)
				{
				case 1:
					reader.Skip(16); // AssetId Low/High. Level loading is snapshot-scoped for now.
					if (reader.ok)
					{
						BeginLoad();
					}
					break;
				case 2:
					EndLoad();
					break;
				case 3:
				{
					const uint64_t id{ reader.U64() };
					const uint64_t parent{ reader.U64() };
					const int32_t index{ reader.I32() };
					std::string name{ reader.String() };
					if (reader.ok)
					{
						Spawn(id, parent, index, std::move(name));
					}
					break;
				}
				case 4:
				{
					const uint64_t id{ reader.U64() };
					if (reader.ok)
					{
						Destroy(id);
					}
					break;
				}
				case 5:
				{
					const uint64_t id{ reader.U64() };
					std::string name{ reader.String() };
					if (reader.ok)
					{
						Rename(id, std::move(name));
					}
					break;
				}
				case 6:
				{
					const uint64_t id{ reader.U64() };
					const uint64_t parent{ reader.U64() };
					const int32_t index{ reader.I32() };
					if (reader.ok)
					{
						Reparent(id, parent, index);
					}
					break;
				}
				default:
					break;
				}
			}

		private:
			void BeginLoad()
			{
				const std::vector<EntityId> roots{ _world.Roots() };
				for (const EntityId root : roots)
				{
					_world.DestroyEntity(root);
				}
				_toNative.clear();
				_toEditor.clear();
			}

			void EndLoad()
			{
			}

			void Spawn(uint64_t id, uint64_t parent, int32_t index, std::string name)
			{
				const EntityId nativeId{ _world.CreateEntity(std::move(name)) };
				_toNative[id] = nativeId;
				_toEditor[Raw(nativeId)] = id;

				if (parent != 0)
				{
					const auto it{ _toNative.find(parent) };
					if (it != _toNative.end())
					{
						_world.SetParent(nativeId, it->second, index);
					}
				}
			}

			void Destroy(uint64_t id)
			{
				const auto it{ _toNative.find(id) };
				if (it == _toNative.end())
				{
					return;
				}

				const EntityId nativeRoot{ it->second };
				EraseSubtreeFromMaps(nativeRoot);
				_world.DestroyEntity(nativeRoot);
			}

			void Rename(uint64_t id, std::string name)
			{
				const auto it{ _toNative.find(id) };
				if (it == _toNative.end())
				{
					return;
				}

				if (Entity* entity{ _world.GetEntity(it->second) })
				{
					entity->SetName(std::move(name));
				}
			}

			void Reparent(uint64_t id, uint64_t parent, int32_t index)
			{
				const auto it{ _toNative.find(id) };
				if (it == _toNative.end())
				{
					return;
				}

				EntityId nativeParent{};
				if (parent != 0)
				{
					const auto parentIt{ _toNative.find(parent) };
					if (parentIt != _toNative.end())
					{
						nativeParent = parentIt->second;
					}
				}
				_world.SetParent(it->second, nativeParent, index);
			}

			void EraseSubtreeFromMaps(EntityId native)
			{
				if (const Entity* entity{ _world.GetEntity(native) })
				{
					const std::vector<EntityId> children{ entity->GetChildren() };
					for (const EntityId child : children)
					{
						EraseSubtreeFromMaps(child);
					}
				}

				const auto editorIt{ _toEditor.find(Raw(native)) };
				if (editorIt != _toEditor.end())
				{
					_toNative.erase(editorIt->second);
					_toEditor.erase(editorIt);
				}
			}

			[[nodiscard]] static uint64_t Raw(EntityId id)
			{
				return static_cast<uint64_t>(id);
			}

			World& _world;
			std::unordered_map<uint64_t, EntityId> _toNative{};
			std::unordered_map<uint64_t, uint64_t> _toEditor{};
	};

	EngineLoop::~EngineLoop() = default;

	void EngineLoop::SetViewportClient(std::unique_ptr<IViewportClient> client)
	{
		_viewportClient = std::move(client);
	}

	void EngineLoop::SetEditorLink(IEditorLink* link)
	{
		_editorLink = link;
	}

	void EngineLoop::PreInit()
	{
		// Rhiの初期化を行う。GPUプロファイラのバックエンドは起動引数から決めてDeviceDescで渡す。
		_device = rhi::CreateDevice(rhi::DeviceDesc{
			.validationLevel = rhi::ValidationLevel::Disabled,
			.gpuProfilerBackend = ResolveGpuProfilerBackend(CommandLine::Get()) });

		UiApplication::Initialize(std::make_shared<UiRenderer>(_device.get()));

		// scene 描画機能(Phase1: mesh)。ViewportContext に登録する(UI は scene を所有しない)。
		_shaderLibrary = std::make_unique<ShaderLibrary>();
		_meshFeature = std::make_unique<MeshFeature>(*_device, *_shaderLibrary);
		// Deferred のライティング資源(PSO + dev ライト)。G-Buffer は MeshFeature が書く。
		_deferred = std::make_unique<DeferredRenderer>(*_device, *_shaderLibrary);

		// 描画対象(scene)に feature を登録(features は ViewportContext から分離)。
		_scene.AddFeature(_meshFeature.get());

		// アセットの所有/解決は ResourceManager、共有マテリアルバッファは MaterialSystem(EngineLoop 所有・参照を渡す)。
		_resourceManager = std::make_unique<ResourceManager>(*_device);
		_materialSystem = std::make_unique<MaterialSystem>(*_device);
		_sceneSyncApplier = std::make_unique<SceneSyncWorldApplier>(_world);
		// dev デモ content をロードして feature に登録(合成ルートの責務)。
		CreateDevMeshContent(*_device, *_meshFeature, *_resourceManager, *_materialSystem);

		// dev ライト: World に LightComponent を持つ Entity を作る。これを毎フレーム走査して
		// GPU ライトバッファへ流す(LightComponent → Deferred の本配線。content 投入は将来エディタ/ロード)。
		{
			const EntityId sunId{ _world.CreateEntity() };
			auto* sun{ new DirectionalLightComponent{} };
			sun->SetColor(LinearColor{ 1.0f, 0.98f, 0.95f, 1.0f });
			sun->SetIntensity(3.0f);
			// 向き: 回転で表す(forward=-Z を回転)。少し上から差す向きにする。
			sun->SetLocalTransform(Vector3f{ 0.0f, 0.0f, 0.0f },
				Quaternion::FromRotationX(-0.9f), Vector3f{ 1.0f, 1.0f, 1.0f });
			_world.GetEntity(sunId)->AddComponent(sun);

			const EntityId pointId{ _world.CreateEntity() };
			auto* point{ new PointLightComponent{} };
			point->SetColor(LinearColor{ 1.0f, 0.6f, 0.3f, 1.0f });
			point->SetIntensity(5.0f);
			point->SetAttenuationRadius(15.0f);
			point->SetLocalTransform(Vector3f{ 2.0f, 2.0f, 2.0f },
				Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
			_world.GetEntity(pointId)->AddComponent(point);
		}

		// ViewportContext をレジストリ(slot_map)へ登録し、id を採番。scene を紐づける。
		_mainViewportId = _viewports.emplace();
		ViewportContext* context{ _viewports.get(_mainViewportId) };
		context->SetId(_mainViewportId);
		context->SetScene(&_scene);
		context->SetDeferredRenderer(_deferred.get());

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

	void EngineLoop::ProcessEditorRuntimeMessages()
	{
		if (_editorLink == nullptr || !_sceneSyncApplier)
		{
			return;
		}

		EditorRuntimeMessage message{};
		while (_editorLink->TryDequeue(message))
		{
			if (message.type == static_cast<int32_t>(EditorRuntimeMessageType::SceneSync))
			{
				_sceneSyncApplier->Apply(Span<const std::byte>{ message.payload.data(), message.payload.size() });
			}
		}
	}

	void EngineLoop::CollectAndUploadLights()
	{
		// World の全 Entity を走査し、LightComponent を GpuLight へ詰める(RTTI 無し: AsLight)。
		std::vector<GpuLight> lights{};
		for (Entity& entity : _world.Entities())
		{
			entity.ForEachComponent([&lights](EntityComponent& component)
			{
				LightComponent* light{ component.AsLight() };
				if (light == nullptr)
				{
					return;
				}

				GpuLight gpu{};
				const LinearColor color{ light->GetColor() };
				gpu.color[0] = color.GetR();
				gpu.color[1] = color.GetG();
				gpu.color[2] = color.GetB();
				gpu.intensity = light->GetIntensity();

				const Vector3f location{ light->GetLocalTranslation() };
				const Quaternion rotation{ light->GetLocalRotation() };
				if (light->GetLightKind() == LightKind::Point)
				{
					gpu.type = static_cast<uint32_t>(GpuLightType::Point);
					std::memcpy(gpu.position, &location, sizeof(gpu.position));
					gpu.radius = static_cast<PointLightComponent*>(light)->GetAttenuationRadius();
				}
				else
				{
					gpu.type = static_cast<uint32_t>(GpuLightType::Directional);
					// 進行方向 = 回転 × forward(-Z)。シェーダは normalize(-direction) を Ldir に使う。
					const Vector3f direction{ rotation.RotateVector(Vector3f{ 0.0f, 0.0f, -1.0f }) };
					std::memcpy(gpu.direction, &direction, sizeof(gpu.direction));
				}
				lights.push_back(gpu);
			});
		}
		_deferred->SetLights(lights.data(), static_cast<uint32_t>(lights.size()));
	}

	void EngineLoop::Tick()
	{
		if (_device)
		{
			_device->BeginFrame();
		}

		ProcessEditorRuntimeMessages();

		// client(CameraState)を更新する。RenderView は描画時に ViewportContext がサイズ確定後に生成する。
		const float deltaSeconds{ static_cast<float>(_lastTickTime.ElapsedAsSeconds()) };
		_lastTickTime = PlatformInstant::Now();
		_clientList.Update(deltaSeconds);

		// World の LightComponent を集めて GPU ライトバッファへ流す(描画より前)。
		if (_deferred)
		{
			CollectAndUploadLights();
		}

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
		_meshFeature.reset();      // mesh インスタンス(asset/material への参照)を断つ
		_deferred.reset();         // Deferred ライティング資源(PSO + light buffer)を device 破棄前に解放
		_resourceManager.reset();     // 所有アセットの GPU リソースを解放(device 破棄前)
		_materialSystem.reset();   // 共有 GpuMaterial バッファを解放(device 破棄前)
		_sceneSyncApplier.reset();
		_shaderLibrary.reset();
		_viewportClient.reset();
		_device.reset();
	}
}
