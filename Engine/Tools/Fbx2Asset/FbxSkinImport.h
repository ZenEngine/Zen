#pragma once
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnCore/Containers/Span.h>
#include <string>
#include <unordered_map>
#include <vector>

namespace fbxsdk
{
	class FbxNode;
	class FbxScene;
}

namespace zen
{
	class MeshDescriptor;

	/**
	* FBX からのスキン/スケルトン/クリップ抽出(Fbx2Asset のスキンメッシュ経路)。
	*
	* 空間規約(導出は FbxSkinImport.cpp 冒頭コメント):
	*  - スキンメッシュ頂点は静的ノード分割と同じ「unitScale × geometricOffset を焼いたノードローカル」
	*  - ランタイム palette = jointModel(シーングローバル・m)× inverseBind は頂点を
	*    **シーングローバル(m)のバインド配置**へ写す → スキンエンティティの transform は identity 契約
	*    (scene.json の skinned ノードは identity で書く)
	*  - joint の識別は canonical path("祖先/…/ノード名" を '/' 連結)の FNV-1a 64
	*/

	/** シーン共有スケルトン(クラスタ link+その祖先。親→子順ソート済み)。 */
	struct FbxSceneSkeleton final
	{
		SkeletonData data;
		std::vector<fbxsdk::FbxNode*> jointNodes;                        // data.joints と並列
		std::unordered_map<const fbxsdk::FbxNode*, int32_t> nodeToJoint; // FbxNode → joint index
		std::vector<std::string> jointPaths;                             // 診断用 canonical path
	};

	/**
	* シーン内の全スキンメッシュのクラスタ link とその祖先から骨格を構築する。
	* bind グローバルはクラスタの TransformLinkMatrix(クラスタ無しの祖先は rest pose)。
	* 戻り値 false = シーンにスキンメッシュが無い。pathHash 衝突は stderr 警告+false(cook エラー)。
	*/
	[[nodiscard]] bool BuildFbxSceneSkeleton(
		fbxsdk::FbxScene* scene, double metersPerFbxUnit, FbxSceneSkeleton& out);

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
		fbxsdk::FbxNode* node, const FbxSceneSkeleton& skeleton, double metersPerFbxUnit,
		MeshDescriptor& mesh, FbxNodeSkinData& out);

	/**
	* 全 anim stack を 30Hz でベイクする(スタックごとに 1 クリップ)。
	*  - トラック = スケルトンの全 joint(local TRS。translation は m、scale は uniform 平均+非一様警告)
	*  - ルートモーション in-place 化: root joint の水平移動+ヨーを rootMotion 側へ分離し、
	*    ポーズ側 root からは除去する(水平移動が無いクリップは rootMotion 空)
	*/
	void BakeFbxAnimClips(
		fbxsdk::FbxScene* scene, const FbxSceneSkeleton& skeleton, double metersPerFbxUnit,
		std::vector<AnimClipData>& outClips, std::vector<std::string>& outClipNames);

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
	* スキン経路の自己テスト(`--selftest-skin <outDir>`)。FBX SDK でスキン付きシーン
	* (2 joint+ボックス+クリップ)をメモリ上に構築し、本番と同じ抽出/ベイク/書き出し/読み戻しを
	* 通して不変量を検証する(骨格順序・ウェイト正規化・in-place 化・**palette(bind) がバインド配置を
	* 再現する数値検証**)。0=成功。
	*/
	[[nodiscard]] int RunFbxSkinSelfTest(const char* outDir);
}
