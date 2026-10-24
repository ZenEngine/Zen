#pragma once
#include "FbxImport.h"
#include <ZnMeshCook/ImportedAnimation.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnCore/Containers/Span.h>
#include <string>
#include <unordered_map>
#include <vector>

namespace zen
{
	class MeshDescriptor;

	/**
	* FBX(ufbx)からのスキン/スケルトン/クリップ抽出(Fbx2Asset のスキンメッシュ経路)。
	*
	* 空間規約(導出は FbxSkinImport.cpp 冒頭コメント):
	*  - スキンメッシュ頂点は静的ノード分割と同じ「unitScale × R × geometricOffset を焼いたノードローカル」
	*  - ランタイム palette = jointModel(シーングローバル・m)× inverseBind は頂点を
	*    **シーングローバル(m)のバインド配置**へ写す → スキンエンティティの transform は identity 契約
	*    (scene.json の skinned ノードは identity で書く)
	*  - joint の識別は canonical path("祖先/…/ノード名" を '/' 連結)の FNV-1a 64
	*/

	/** シーン共有スケルトン(クラスタ link+その祖先。親→子順ソート済み)。 */
	struct FbxSceneSkeleton final
	{
		SkeletonData data;
		std::vector<ufbx_node*> jointNodes;                        // data.joints と並列
		std::unordered_map<const ufbx_node*, int32_t> nodeToJoint; // ufbx_node → joint index
		std::vector<std::string> jointPaths;                       // 診断用 canonical path
	};

	/**
	* シーン内の全スキンメッシュのクラスタ link とその祖先から骨格を構築する。
	* bind グローバルはクラスタの bind_to_world(クラスタ無しの祖先は rest pose)。
	* 戻り値 false = シーンにスキンメッシュが無い。pathHash 衝突は stderr 警告+false(cook エラー)。
	*/
	[[nodiscard]] bool BuildFbxSceneSkeleton(
		ufbx_scene* scene, const FbxSceneSpace& space, FbxSceneSkeleton& out);

	/**
	* ノード 1 個ぶんのスキン抽出で、MeshDescriptor に載らない付随情報(sweep 用)。
	* skin joint 列そのもの(pathHash/inverseBind)と point ウェイトは MeshDescriptor 側に書かれる。
	*/
	struct FbxNodeSkinData final
	{
		std::vector<int32_t> skinJointToSkeleton; // skin-local(MeshSkinJointId 値)→ スケルトン joint index
	};

	/**
	* ノードのスキンクラスタを MeshDescriptor へ書き込む:
	*  - skin joint 列(canonical path hash + inverse bind・m 換算)= mesh.AddSkinJoint
	*  - point ごとのオーサリング値ウェイト(同一 joint は合算・影響数上限超過は上位から切る)
	*    = mesh.SetPointSkinWeights(point ↔ control point は point の sourceIndex で対応)
	* 選別(上位 4)と Σ=65535 量子化はここでは行わず cook(BuildSkinnedRenderMesh)に委ねる。
	* mesh は同じノードを AppendFbxMeshToMeshDescriptor 済みであること。
	* 戻り値 false = このノードはスキン無し(mesh は無変更)。
	*/
	[[nodiscard]] bool ExtractFbxNodeSkin(
		ufbx_node* node, const FbxSceneSkeleton& skeleton, const FbxSceneSpace& space,
		MeshDescriptor& mesh, FbxNodeSkinData& out);

	/**
	* 全 anim stack を **シーンのフレームレート**で一様に再サンプルする(スタックごとに 1 クリップ。
	* authoring 形 'ZANA' = 非圧縮・生トラック。UE/Unity と同じく FBX のカーブ表現は持たず評価結果を持つ)。
	*  - トラック = スケルトンの全 joint(local TRS。translation は m、scale は per-axis のまま)
	*  - ルートモーションは**抽出しない**(root のトラックを生のまま持ち rootJoint を記録。抽出は cook 設定)
	*  - 時間モード不明(レート 0)は 30Hz
	*/
	void BakeFbxAnimClips(
		ufbx_scene* scene, const FbxSceneSkeleton& skeleton, const FbxSceneSpace& space,
		std::vector<ImportedAnimClipData>& outClips, std::vector<std::string>& outClipNames);

	/**
	* 量子化 AABB(シーングローバル・m)を求める: バインドポーズ+全クリップ全フレームの
	* union(jointPos ± jointBounds) + マージン。スキン済み頂点はどこかの joint に必ず追従するので
	* この合成は全頂点を保守的に覆う。
	*/
	void SweepSkinnedQuantBounds(
		const FbxSceneSkeleton& skeleton, const std::vector<AnimClipData>& clips,
		Span<const int32_t> skinJointToSkeleton, Span<const float> jointBounds, float marginMeters,
		Vector3f& outBoundsMin, Vector3f& outBoundsMax);

	/**
	* スキン経路の自己テスト(`--selftest-skin <outDir>`)。ソース埋め込みの ASCII FBX(2 joint+ボックス+
	* ブレンドシェイプ+クリップ)を ufbx でメモリからロードし、本番と同じ抽出/ベイク/書き出し/読み戻しを
	* 通して不変量を検証する(骨格順序・ウェイト正規化・in-place 化・**palette(bind) がバインド配置を
	* 再現する数値検証**)。0=成功。
	*/
	[[nodiscard]] int RunFbxSkinSelfTest(const char* outDir);
}
