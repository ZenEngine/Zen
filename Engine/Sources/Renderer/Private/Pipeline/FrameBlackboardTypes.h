#pragma once
// RenderFrame::blackboard に置く共通の値のうち、パス私有型を持つもの(公開面には出さない。Renderer 内部だけが読む)。
// 公開できる型(G-Buffer / シーンカラー / 最終出力 等)は ZnRenderer/Pipeline/RenderFrame.h。
#include <ZnRenderer/Pipeline/RenderFrame.h>
#include "../Shadow/CascadedShadowRenderer.h"
#include "../Shadow/FarTerrainShadowRenderer.h" // ShadowOutput
#include "../Shadow/LocalShadowRenderer.h"    // LocalShadowOutput
#include "../Shadow/MeshletShadowPass.h"      // MeshletShadowContext
#include "../VisBuffer/MeshletCullPass.h"     // MeshletCullOutputs
#include "../Post/VelocityPass.h"             // MeshletVelocityDraw
#include "../Lighting/ClusteredLightCulling.h" // ClusteredLightGrid
#include "../Sky/VolumetricCloudsPass.h"      // CloudShadowMapOutput
#include "../Hair/HairSunShadowPass.h"         // HairShadowOutput
#include "../RayTracing/GiProbeVolume.h"      // GiProbeVolume

namespace zen
{
	/** 収集の結果: メッシュレットシャドウの文脈(有効時のみ valid。cull/shadow パスは GBuffer/Shadow 段が所有)。 */
	struct FrameMeshletShadow final
	{
		bool valid{ false };
		MeshletShadowContext context{};
	};
	ZEN_RENDER_BLACKBOARD_TYPE(FrameMeshletShadow);

	/** シャドウの結果: CSM + ローカルライトシャドウ(count 0 / spotCount 0 = 無し)。 */
	struct FrameShadowMaps final
	{
		ShadowOutput sun{};
		LocalShadowOutput local{};
		FarShadowOutput farShadow{};                           // 遠景影(地形カスケード。valid=false = なし)
		CascadedShadowRenderer* csmRenderer{ nullptr }; // 定数充填(Settings)のためのレンダラ(Shadow 段所有)
		LocalShadowRenderer* localRenderer{ nullptr };
	};
	ZEN_RENDER_BLACKBOARD_TYPE(FrameShadowMaps);

	/** GBuffer(VisBuffer 経路)の結果: メッシュレットカリング出力と velocity 用の可視リスト。 */
	struct FrameMeshletCull final
	{
		MeshletCullOutputs cull{};              // S2H で counters/args/可視リストの実値を画面へ出す
		MeshletVelocityDraw velocityDraw{};     // メッシュレット経路の velocity(capacity 0 = 無効)
		bool swRasterAll{ false };              // 実効の r.VisBuffer.SwRaster == 1(全 SW。SW 非対応 GPU は false)
	};
	ZEN_RENDER_BLACKBOARD_TYPE(FrameMeshletCull);

	/**
	* 髪の太陽の影(HairShadow 段。StrandHair.md §6.3)。shadow.valid = false ならタイル数 0(受ける側は従来どおり)。
	* grooms = このフレームで import したグルームの GPU バッファ(Hair 段が同じハンドルを使う = 2 回 import しない)。
	*/
	struct FrameHairShadowMaps final
	{
		struct ImportedGroom final
		{
			uint32_t groom{ 0 };
			RGBufferHandle points{};
			RGBufferHandle strands{};
			RGBufferHandle clusters{};
			RGTextureHandle density{}; // 密度ボリューム(作っていなければ無効)
		};
		static constexpr uint32_t kMaxImportedGrooms{ 32 }; // あふれたグルームは Hair 段が自分で import する

		ImportedGroom grooms[kMaxImportedGrooms]{};
		uint32_t groomCount{ 0 };
		HairShadowOutput shadow{};
	};
	ZEN_RENDER_BLACKBOARD_TYPE(FrameHairShadowMaps);

	/** プローブボリューム GI(ResolveProbeVolume。scene 所有 = RenderScene::GetGiProbeVolume)。volume が null = なし。 */
	struct FrameProbeVolume final
	{
		GiProbeVolume* volume{ nullptr };
	};
	ZEN_RENDER_BLACKBOARD_TYPE(FrameProbeVolume);

	// パスの出力型をそのまま置くもの。
	ZEN_RENDER_BLACKBOARD_TYPE(CloudShadowMapOutput); // SkyRenderer::AddCloudShadowMap(valid=false = 雲影なし)
	ZEN_RENDER_BLACKBOARD_TYPE(ClusteredLightGrid);   // LightingRenderer(水 / フォグ / 半透明が同じリストでローカルライトを引く)
}
