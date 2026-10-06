#pragma once
// Renderer 内部の成果タグ(パス私有型を持つ。公開面には出さない)。組み込みノードだけが読む。
#include <ZnRenderer/Pipeline/RenderPipelineProducts.h>
#include "../Shadow/CascadedShadowRenderer.h"
#include "../Shadow/FarTerrainShadowRenderer.h" // ShadowOutput
#include "../Shadow/LocalShadowRenderer.h"    // LocalShadowOutput
#include "../Shadow/MeshletShadowPass.h"      // MeshletShadowContext
#include "../VisBuffer/MeshletCullPass.h"     // MeshletCullOutputs
#include "../Post/VelocityPass.h"             // MeshletVelocityDraw
#include "../Lighting/ClusteredLightCulling.h" // ClusteredLightGrid
#include "../Sky/VolumetricCloudsPass.h"      // CloudShadowMapOutput
#include "../RayTracing/GiProbeVolume.h"      // GiProbeVolume

namespace zen
{
	/** 収集の成果: メッシュレットシャドウの文脈(有効時のみ valid。cull/shadow パスは GBuffer/Shadow ノードが所有)。 */
	struct MeshletShadowContextProduct final
	{
		static constexpr const char8_t* kName{ u8"Internal.MeshletShadowContext" };
		struct Type final
		{
			bool valid{ false };
			MeshletShadowContext context{};
		};
	};

	/** シャドウの成果: CSM + ローカルライトシャドウ(count 0 / spotCount 0 = 無し)。 */
	struct ShadowMapsProduct final
	{
		static constexpr const char8_t* kName{ u8"Internal.ShadowMaps" };
		struct Type final
		{
			ShadowOutput sun{};
			LocalShadowOutput local{};
			FarShadowOutput farShadow{};                           // 遠景影(地形カスケード。valid=false = なし)
			CascadedShadowRenderer* csmRenderer{ nullptr }; // 定数充填(Settings)のためのレンダラ(Shadow ノード所有)
			LocalShadowRenderer* localRenderer{ nullptr };
		};
	};

	/** GBuffer(VisBuffer 経路)の成果: メッシュレットカリング出力と velocity 用の可視リスト。 */
	struct MeshletCullProduct final
	{
		static constexpr const char8_t* kName{ u8"Internal.MeshletCull" };
		struct Type final
		{
			MeshletCullOutputs cull{};              // S2H で counters/args/可視リストの実値を画面へ出す
			MeshletVelocityDraw velocityDraw{};     // メッシュレット経路の velocity(capacity 0 = 無効)
			bool swRasterAll{ false };              // 実効の r.VisBuffer.SwRaster == 1(全 SW。SW 非対応 GPU は false)
		};
	};

	/** RayTracing ノードの成果: プローブボリューム GI のベイク(ライティング/プローブキャプチャ/デバッグ球が読む)。 */
	struct ProbeBakeProduct final
	{
		static constexpr const char8_t* kName{ u8"Internal.ProbeBake" };
		struct Type final { GiProbeVolume* volume{ nullptr }; }; // scene 所有(RenderScene::GetGiProbeVolume)
	};

	/** 雲影マップ(valid=false = 雲影なし)。 */
	struct CloudShadowProduct final
	{
		static constexpr const char8_t* kName{ u8"Internal.CloudShadow" };
		using Type = CloudShadowMapOutput;
	};

	/** Clustered ライトカリングのグリッド(水パスが同じリストでローカルライトを引く)。 */
	struct ClusterGridProduct final
	{
		static constexpr const char8_t* kName{ u8"Internal.ClusterGrid" };
		using Type = ClusteredLightGrid;
	};
}
