#pragma once
#include <ZnMesh/MeshDescriptor.h>
#include <ZnMesh/MeshTypes.h>
#include <ZnMesh/MeshAttributeChannel.h>
#include <ZnCore/Misc/ThirdPartyWarnings.h>
#include <cstdint>

ZEN_THIRD_PARTY_INCLUDES_START
#include <ufbx.h>
ZEN_THIRD_PARTY_INCLUDES_END

namespace zen
{
	/**
	* Fbx2Asset の ufbx 読み込み設定(本番/自己テストで共有)。
	*  - 軸: `ufbx_load_opts.target_axes` = 右手系 Y 上(FBX SDK の OpenGL 軸系と同じ)。変換は
	*    TRANSFORM_ROOT(root ノードの transform に回転 R を置く)= 全ノードの node_to_world と
	*    クラスタの bind_to_world が「変換後ワールド」になる。`upAxisOverride`('y'/'z')指定時は
	*    宣言を無視して R を自前で置く(`use_root_transform`)。
	*  - 単位: ufbx の unit 変換は使わない(--unit-scale 上書きのため)。m 化は呼び出し側が
	*    `metersPerFbxUnit` を頂点/平行移動へ掛ける。
	*  - DOM 保持: スムージンググループの整数マスク読み直しに必要(FbxImport.cpp)。
	*/
	void ConfigureFbxLoadOptions(ufbx_load_opts& opts, char upAxisOverride = 0);

	/**
	* シーンの空間規約(FBX SDK の DeepConvertScene と同じ「深い」軸変換を ufbx 上で再現する):
	*  R = root ノードに置かれた軸変換回転。ufbx の node_to_world は R·global_raw(変換後ワールド)。
	*  各ノードの「ローカル資産の空間」は R で回した空間にする = 頂点へ R·geo を焼き、
	*  ノード/ジョイントのグローバルは node_to_world·R⁻¹(= R·global_raw·R⁻¹、局所フレームの共役)。
	*  これで Y 上へ変換したソースが「倒れたまま」入らず、かつ world = (node_to_world·R⁻¹)·(R·geo·v) が保たれる。
	*/
	struct FbxSceneSpace final
	{
		ufbx_matrix axisRotation{ ufbx_identity_matrix };        // R
		ufbx_matrix axisRotationInverse{ ufbx_identity_matrix }; // R⁻¹
		double metersPerFbxUnit{ 1.0 };

		/** ノードの「深い変換後」グローバル = node_to_world · R⁻¹(FBX 単位)。 */
		[[nodiscard]] ufbx_matrix DeepGlobal(const ufbx_node& node) const noexcept;
		/** 任意の変換後ワールド行列を深い形へ(M · R⁻¹)。 */
		[[nodiscard]] ufbx_matrix DeepWorld(const ufbx_matrix& converted) const noexcept;
		/** メッシュ頂点へ焼く変換(FBX 単位): R · geometry_to_node。 */
		[[nodiscard]] ufbx_matrix GeometryBake(const ufbx_node& node) const noexcept;
	};

	/** シーンから空間規約を作る(R = root の local transform。metersPerFbxUnit は呼び出し側指定)。 */
	[[nodiscard]] FbxSceneSpace MakeFbxSceneSpace(const ufbx_scene& scene, double metersPerFbxUnit) noexcept;

	enum class FbxMeshImportResult
	{
		Succeeded,
		NullMesh,
		InvalidPolygon,
	};

	struct FbxMeshImportOptions final
	{
		bool importNormals{ true };
		bool importTangents{ true };
		bool importBitangents{ true };
		bool importTexCoords{ true };
		bool importVertexColors{ true };
		bool importMaterials{ true };
		/** ブレンドシェイプを MeshDescriptor のモーフターゲットとして取り込む。 */
		bool importMorphTargets{ true };
		bool flipTexCoordV{ false };
		uint32_t maxTexCoordChannels{ kMaxMeshTexCoordChannels };
		uint32_t maxColorChannels{ kMaxMeshColorChannels };
	};

	/**
	* 1つの ufbx_mesh を MeshDescriptor へ追記する。
	* - polygon group は **マテリアル単位に統合**する(同一マテリアルの polygon は同一 group=
	*   materialSlot。ノード内でマテリアルが重複していても slot は増えない)。マテリアル列は
	*   `node` のインスタンス別リスト(空ならメッシュ側)。`node` は null 可(メッシュ側を使う)。
	* - `bakeTransform` を渡すと頂点(と法線/接線=方向)へ焼き込む。ノード分割では **geometric offset
	*   (ピボット補正)と軸変換のみ**を渡す(メッシュはローカル空間の再利用可能な資産。配置は焼かない)。
	*   統合(互換)モードのみ global まで焼く。法線は inverse-transpose、接線は線形部で変換する
	*   (非一様スケールでも正しい)。
	* - スムージング: FBX の ByPolygon スムージンググループ(整数マスク)は ufbx が bool へ潰すため、
	*   生の DOM(`ufbx_load_opts.retain_dom`)から整数マスクを読み直す。DOM が無ければ bool で近似する。
	*/
	FbxMeshImportResult AppendFbxMeshToMeshDescriptor(
		const ufbx_mesh& fbxMesh, const ufbx_node* node, MeshDescriptor& outMesh, const FbxMeshImportOptions& options,
		const ufbx_matrix* bakeTransform = nullptr);
}
