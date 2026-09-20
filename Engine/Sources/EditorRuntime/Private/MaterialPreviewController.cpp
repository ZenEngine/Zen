#include "MaterialPreviewController.h"

#include <ZnRenderIntegration/PreviewScene.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <ZnRenderIntegration/RenderSceneBinder.h>

#include <ZnMeshCook/RenderMesh.h> // RenderMeshData / BuildMeshlets / WriteMeshAssetFile
#include <ZnMeshCook/MeshCook.products.generated.h> // ProductTraits<MeshProduct>(生成物の版判定)

#include <ZnAsset/AssetFile.h> // ReadAssetFileHeader(版だけ見る高速パス)
#include <ZnAsset/AssetTypeNames.h> // 正典型名 / 導出 ID

#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/IViewportClient.h>

#include <ZnFileSystem/IFileProvider.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/Paths.h>

#include <cmath>
#include <numbers>
#include <optional>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogMaterialPreview, Info, All);

		// プレビュー球の固定 identity(手続き生成資産。プロセス内どのセッションからも同じ Guid で共有)。
		constexpr Guid kPreviewSphereGuid{ 0x5A656E5072657653ull, 0x7068657265303031ull };

		/** UV 球(半径 0.5・原点中心)を組む。プレビュー専用=品質は見た目が滑らかであれば十分。 */
		RenderMeshData BuildSphereMesh()
		{
			constexpr uint32_t kRings{ 48 };
			constexpr uint32_t kSegments{ 96 };
			constexpr float kRadius{ 0.5f };
			constexpr float kPi{ std::numbers::pi_v<float> };

			RenderMeshData mesh{};
			mesh.vertices.reserve((kRings + 1) * (kSegments + 1));
			for (uint32_t ring = 0; ring <= kRings; ++ring)
			{
				const float v{ static_cast<float>(ring) / kRings };
				const float theta{ v * kPi }; // 0(上極)..π(下極)
				const float sinTheta{ std::sin(theta) };
				const float cosTheta{ std::cos(theta) };
				for (uint32_t segment = 0; segment <= kSegments; ++segment)
				{
					const float u{ static_cast<float>(segment) / kSegments };
					const float phi{ u * 2.0f * kPi };
					const float nx{ sinTheta * std::cos(phi) };
					const float ny{ cosTheta };
					const float nz{ sinTheta * std::sin(phi) };
					StaticMeshVertex vertex{};
					vertex.position[0] = nx * kRadius;
					vertex.position[1] = ny * kRadius;
					vertex.position[2] = nz * kRadius;
					vertex.normal[0] = nx;
					vertex.normal[1] = ny;
					vertex.normal[2] = nz;
					vertex.uv[0] = u;
					vertex.uv[1] = v;
					// 解析接線 = ∂P/∂u 方向。bitangent = cross(N,T) が ∂P/∂v と一致するので handedness +1。
					vertex.tangent[0] = -std::sin(phi);
					vertex.tangent[1] = 0.0f;
					vertex.tangent[2] = std::cos(phi);
					vertex.tangent[3] = 1.0f;
					mesh.vertices.push_back(vertex);
				}
			}
			for (uint32_t ring = 0; ring < kRings; ++ring)
			{
				for (uint32_t segment = 0; segment < kSegments; ++segment)
				{
					const uint32_t i0{ ring * (kSegments + 1) + segment };
					const uint32_t i1{ i0 + kSegments + 1 };
					// 反時計回り(表向き)。極の縮退三角形は面積 0 で無害(生成の単純さを優先)。
					mesh.indices.push_back(i0);
					mesh.indices.push_back(i0 + 1);
					mesh.indices.push_back(i1);
					mesh.indices.push_back(i1);
					mesh.indices.push_back(i0 + 1);
					mesh.indices.push_back(i1 + 1);
				}
			}
			mesh.subMeshes.push_back(StaticMeshSubMesh{
				.firstIndex = 0,
				.indexCount = static_cast<uint32_t>(mesh.indices.size()),
				.materialSlot = 0 });
			mesh.boundsMin = Vector3f{ -kRadius, -kRadius, -kRadius };
			mesh.boundsMax = Vector3f{ kRadius, kRadius, kRadius };
			return mesh;
		}

		/** 既存の生成済み球が、今の MeshProduct 版で読める形かどうか(ヘッダだけ見る)。 */
		bool IsSphereFileCurrent(const Path& path)
		{
			if (!IFileProvider::GetPhysicalProvider().FileExists(path.c_str()))
			{
				return false;
			}
			const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path.c_str()) };
			return header.has_value()
				&& header->assetTypeId == ResStaticMesh::kTypeId
				&& header->schemaVersion == ProductTraits<MeshProduct>::kVersion;
		}
	}

	MaterialPreviewController::MaterialPreviewController(PreviewScene& scene, ResourceManager& resources)
		: _scene{ scene }
		, _resources{ resources }
	{
	}

	Guid MaterialPreviewController::EnsureSphere()
	{
		if (_sphereReady)
		{
			return _sphereGuid;
		}
		// 生成は一度だけ(現行版で読める球が既に在れば書き直さない=起動ごとの再生成コストなし)。
		const Path directory{ PathOps::Combine(Paths::ProjectSavedDirectory(), u8"Preview") };
		const Path path{ PathOps::Combine(directory, u8"preview_sphere.znasset") };
		IFileProvider& files{ IFileProvider::GetPhysicalProvider() };
		// 「在るか」ではなく「今の product レイアウトで読めるか」で判定する。生成物はソースが無いので
		// 再 import で直らない = 版が上がったら**ここで**焼き直すしかない(古いままだと decode 失敗で
		// 球が永久に出ない)。ヘッダだけ読む高速パスで済ませる。
		if (!IsSphereFileCurrent(path))
		{
			files.MakeDirectoryTree(directory);
			RenderMeshData sphere{ BuildSphereMesh() };
			BuildMeshlets(sphere); // VisBuffer 経路にも乗せる(生成マテリアルの resolve PS 検証込み)
			if (!WriteMeshAssetFile(path.c_str(), kPreviewSphereGuid, sphere))
			{
				ZEN_LOG(LogMaterialPreview, Error, u8"プレビュー球の書き出しに失敗: {Path}",
					StringView{ path.c_str() });
				return Guid{};
			}
			ZEN_LOG(LogMaterialPreview, Info, u8"プレビュー球を生成しました: {Path}",
				StringView{ path.c_str() });
		}
		_resources.RegisterAssetPath(ResourceId{ kPreviewSphereGuid }, std::u8string{ path.c_str() });
		_sphereGuid = kPreviewSphereGuid;
		_sphereReady = true;
		return _sphereGuid;
	}

	void MaterialPreviewController::ShowMaterial(const Guid& materialGuid, const uint64_t requestId,
		const bool refocus)
	{
		const Guid sphereGuid{ EnsureSphere() };
		if (!sphereGuid.IsValid())
		{
			return;
		}
		_latestRequestId = requestId;
		_pendingMaterialGuid = materialGuid;
		_bindPending = true;
		_refocusOnReady = refocus;

		World& world{ _scene.GetWorld() };
		if (_sphereEntity == EntityHandle{})
		{
			_sphereEntity = world.CreateEntity("preview-material-sphere");
			Entity* entity{ world.GetEntity(_sphereEntity) };
			entity->AddComponent(new TransformComponent());
			entity->AddComponent(new StaticMeshComponent());
		}
		Entity* entity{ world.GetEntity(_sphereEntity) };
		StaticMeshComponent* meshComponent{ entity->FindComponentByType<StaticMeshComponent>() };
		TResourcePtr<ResStaticMesh> meshRef{};
		meshRef.SetResourceId(ResourceId{ sphereGuid });
		meshComponent->SetMesh(std::move(meshRef));
		// slot0 をプレビュー対象マテリアルで上書き(球の既定マテリアルは存在しない=上書きが唯一の割当)。
		meshComponent->OverrideMaterials().Reset();
		TResourcePtr<ResMaterial> materialRef{};
		materialRef.SetResourceId(ResourceId{ materialGuid });
		meshComponent->OverrideMaterials().Add(std::move(materialRef));

		// ルート要求(Material open 境界)。球アセットとプレビュー対象マテリアルは互いに独立した
		// 2 ルート(球の ImportMap にマテリアルは無い)。テクスチャはマテリアルの Hard 閉包が連れてくる。
		const ResourceId ids[]{ ResourceId{ sphereGuid }, ResourceId{ materialGuid } };
		_resources.RequestRoots(Span<const ResourceId>{ ids, 2 });
		world.NotifyEntityReady(_sphereEntity);
	}

	void MaterialPreviewController::Refresh()
	{
		if (_pendingMaterialGuid.IsValid())
		{
			// 同じマテリアルを再要求=未解決参照へ張り替え → Update のポーリングが新世代を掴む。
			// カメラは動かさない(初回フレーミングが未消費なら引き継ぐ)。
			ShowMaterial(_pendingMaterialGuid, _latestRequestId + 1, /*refocus*/ _refocusOnReady);
		}
	}

	void MaterialPreviewController::Hide()
	{
		// 型跨ぎの窓再利用(material → mesh/prefab)で前回の球を残さない片付け。
		// 球エンティティは破棄する(次回 ShowMaterial が作り直す。cooked 球アセットは登録済みのまま)。
		_pendingMaterialGuid = Guid{};
		_bindPending = false;
		if (_sphereEntity == EntityHandle{})
		{
			return;
		}
		World& world{ _scene.GetWorld() };
		if (world.GetEntity(_sphereEntity) != nullptr)
		{
			world.DestroyEntityImmediate(_sphereEntity); // WorldObserver 経由で binder が描画側も畳む
		}
		_sphereEntity = EntityHandle{};
	}

	void MaterialPreviewController::Update(IViewportClient* client)
	{
		if (!_bindPending || _sphereEntity == EntityHandle{})
		{
			return;
		}
		// 球は SelfOnly(ジオメトリのみ)。マテリアルは既定 TryGet=Hard 閉包込み Ready を待って初表示する
		// (テクスチャ未解決のまま結線すると黒が焼き込まれるため)。
		const TResourcePtr<ResStaticMesh> sphere{
			_resources.TryGet<ResStaticMesh>(ResourceId{ _sphereGuid }, LoadPolicy::SelfOnly) };
		const TResourcePtr<ResMaterial> material{
			_resources.TryGet<ResMaterial>(ResourceId{ _pendingMaterialGuid }) };
		if (!sphere || !material)
		{
			// パス登録後着・依存失敗の再試行は ResourceManager がイベント駆動で行う(登録時の
			// 自動再キュー+Ready 昇格の連鎖回復)。ここは解決を待つだけでよい。
			return;
		}
		_bindPending = false;

		// 球+マテリアル解決=「変更」としてマークする。binder の flush(セッション側)が結線を引き直す。
		World& world{ _scene.GetWorld() };
		if (Entity* entity{ world.GetEntity(_sphereEntity) })
		{
			if (StaticMeshComponent* meshComponent{ entity->FindComponentByType<StaticMeshComponent>() })
			{
				meshComponent->MarkChanged();
			}
		}
		if (client != nullptr && _refocusOnReady)
		{
			client->FocusOn(Vector3f{ 0.0f, 0.0f, 0.0f }, _focusDistance); // 半径 0.5 の球のフレーミング(SetFocusDistance)
			_refocusOnReady = false; // 初回フレーミングは消費済み(以降の Refresh はカメラを動かさない)
		}
		ZEN_LOG(LogMaterialPreview, Info, u8"マテリアルプレビュー Ready({GuidLow})",
			_pendingMaterialGuid.low);
	}
}
