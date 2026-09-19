// FBX(ufbx)スキン/スケルトン/クリップ抽出。
//
// 空間の導出(ここが唯一の真実):
//   v_file  = control point(FBX 単位・ジオメトリ空間)
//   v_mesh  = U · R · geo · v_file       … 焼いた頂点(m・ノードローカル+軸変換+ピボット補正)
//   U = unitScale(一様・m 化)、R = 軸変換回転(root に置かれる)、geo = geometric offset
//   ufbx の「変換後ワールド」: node_to_world = R·G_raw、bind_to_world = R·B_raw
//   「深い」グローバル(FBX SDK DeepConvertScene と同形): G' = node_to_world · R⁻¹ = R·G_raw·R⁻¹
//   古典スキン式(変換後ワールド・FBX 単位):
//     v(t) = Σ w_j · L_j(t) · mnb_j · geo · v_file
//   ここで L_j = joint グローバル、mnb_j = cluster.mesh_node_to_bone = L_j(bind)⁻¹ · M(bind)
//   (メッシュノードのバインド時グローバル M(bind) との相対行列。相対なので R に依らない)。
//   ランタイムは jointModel_j = Meters(L'_j(t)) = Meters(L_j(t)·R⁻¹) を palette に使う(深い形)。
//   頂点には既に R·geo が焼かれている(v_mesh = U·R·geo·v_file)ため、
//     inverseBind_j = Meters(R · mnb_j · R⁻¹)   ※ geo を含めると二重適用になる
//   とすれば palette_j · v_mesh = Meters(L_j(t)R⁻¹)·Meters(R·mnb_j·R⁻¹)·U·R·geo·v_file
//                                = U · L_j(t)·mnb_j·geo·v_file = Meters(古典式) ✓
//   = **シーングローバル(m)のバインド配置**に一致する。
//   → スキンエンティティの transform は identity 契約(scene.json の skinned ノードは identity)。
#include "FbxSkinImport.h"
#include <ZnMeshCook/ImportedAnimation.h>
#include <ZnMeshCook/ImportedMeshGeometry.h>
#include "FbxImport.h"
#include "FbxToolLog.h"
#include <ZnMesh/MeshDescriptor.h>
#include <ZnMesh/MeshDescriptorCodec.h>
#include <ZnCore/AssertionMacros.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_set>

namespace zen
{
	namespace
	{
		//--- 素の float quat/vec ヘルパ(ポーズ合成・ヨー分解用。列ベクトル規約: R(QMul(a,b)) = R(a)·R(b))---
		struct Quat final { float x, y, z, w; };
		struct Vec3 final { float x, y, z; };

		[[nodiscard]] Quat QMul(const Quat& a, const Quat& b) noexcept
		{
			return Quat{
				a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
				a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
				a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
				a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z };
		}
		[[nodiscard]] Vec3 QRotate(const Quat& q, const Vec3& v) noexcept
		{
			// v' = v + 2·cross(q.xyz, cross(q.xyz, v) + w·v)
			const Vec3 u{ q.x, q.y, q.z };
			const Vec3 c1{ u.y * v.z - u.z * v.y + q.w * v.x,
				u.z * v.x - u.x * v.z + q.w * v.y,
				u.x * v.y - u.y * v.x + q.w * v.z };
			return Vec3{ v.x + 2.0f * (u.y * c1.z - u.z * c1.y),
				v.y + 2.0f * (u.z * c1.x - u.x * c1.z),
				v.z + 2.0f * (u.x * c1.y - u.y * c1.x) };
		}

		/**
		* ufbx_matrix(列ベクトル規約 v' = M·v、cols[i] = 基底)→ 列ベクトル規約の row-major 3x4。
		* out の row i = (cols[0][i], cols[1][i], cols[2][i], cols[3][i]·translationScale)。
		* 平行移動だけ m 化 = Meters(M)(一様 unitScale は線形部と可換)。
		*/
		void StoreAffine3x4(const ufbx_matrix& m, const double translationScale, float* const out12) noexcept
		{
			for (int row = 0; row < 3; ++row)
			{
				out12[row * 4 + 0] = static_cast<float>(m.cols[0].v[row]);
				out12[row * 4 + 1] = static_cast<float>(m.cols[1].v[row]);
				out12[row * 4 + 2] = static_cast<float>(m.cols[2].v[row]);
				out12[row * 4 + 3] = static_cast<float>(m.cols[3].v[row] * translationScale);
			}
		}

		[[nodiscard]] const char* NodeName(const ufbx_node* node) noexcept
		{
			return node != nullptr && node->name.data != nullptr ? node->name.data : "";
		}

		/**
		* canonical path("骨格トップ/…/自分")。集合内(=骨格として採用したノード)の連なりだけを
		* 遡って連結する — 骨格の**上**にある非骨格プレフィックス(メッシュノード/Armature null 等)は
		* 含めない。これによりメッシュ入り FBX とアニメ専用 FBX(AnimSequence エクスポート)の
		* エクスポート階層差があっても、同じ骨格なら同じ pathHash になる。
		*/
		[[nodiscard]] std::string NodeCanonicalPath(ufbx_node* node,
			const std::unordered_set<ufbx_node*>& jointSet)
		{
			std::vector<const char*> names{};
			for (ufbx_node* n{ node }; n != nullptr && jointSet.contains(n); n = n->parent)
			{
				names.push_back(NodeName(n));
			}
			std::string path{};
			for (size_t i = names.size(); i > 0; --i)
			{
				if (!path.empty())
				{
					path.push_back('/');
				}
				path += names[i - 1];
			}
			return path;
		}

		/** シーン内の全スキンクラスタを列挙して visitor を呼ぶ。 */
		template<class TVisitor>
		void ForEachSkinCluster(ufbx_scene* scene, TVisitor&& visitor)
		{
			for (size_t meshIndex = 0; meshIndex < scene->meshes.count; ++meshIndex)
			{
				ufbx_mesh* mesh{ scene->meshes.data[meshIndex] };
				for (size_t skinIndex = 0; skinIndex < mesh->skin_deformers.count; ++skinIndex)
				{
					ufbx_skin_deformer* skin{ mesh->skin_deformers.data[skinIndex] };
					for (size_t clusterIndex = 0; clusterIndex < skin->clusters.count; ++clusterIndex)
					{
						ufbx_skin_cluster* cluster{ skin->clusters.data[clusterIndex] };
						if (cluster != nullptr && cluster->bone_node != nullptr)
						{
							visitor(mesh, cluster);
						}
					}
				}
			}
		}

		/** joint 集合を親→子順(DFS)で並べる。 */
		void CollectJointsInOrder(ufbx_node* node, const std::unordered_set<ufbx_node*>& jointSet,
			std::vector<ufbx_node*>& outOrdered)
		{
			if (node == nullptr)
			{
				return;
			}
			if (jointSet.contains(node))
			{
				outOrdered.push_back(node);
			}
			for (size_t childIndex = 0; childIndex < node->children.count; ++childIndex)
			{
				CollectJointsInOrder(node->children.data[childIndex], jointSet, outOrdered);
			}
		}

		/** ポーズ合成のグローバル状態(uniform scale 前提)。 */
		struct PoseGlobals final
		{
			std::vector<Vec3> translation;
			std::vector<Quat> rotation;
			std::vector<float> scale;
		};

		/** local TRS(frame-major 配列 or bind)→ グローバル位置(親→子順 1 パス)。 */
		void ComposePoseGlobals(const SkeletonData& skeleton,
			const float* rotations4, const float* translations3, const float* scales1, PoseGlobals& globals)
		{
			const size_t jointCount{ skeleton.joints.size() };
			globals.translation.resize(jointCount);
			globals.rotation.resize(jointCount);
			globals.scale.resize(jointCount);
			for (size_t j = 0; j < jointCount; ++j)
			{
				Quat localRotation{};
				Vec3 localTranslation{};
				float localScale{ 1.0f };
				if (rotations4 != nullptr)
				{
					localRotation = Quat{ rotations4[j * 4 + 0], rotations4[j * 4 + 1],
						rotations4[j * 4 + 2], rotations4[j * 4 + 3] };
					localTranslation = Vec3{ translations3[j * 3 + 0], translations3[j * 3 + 1], translations3[j * 3 + 2] };
					localScale = scales1[j];
				}
				else
				{
					const SkeletonJointData& joint{ skeleton.joints[j] };
					localRotation = Quat{ joint.bindRotation.GetX(), joint.bindRotation.GetY(),
						joint.bindRotation.GetZ(), joint.bindRotation.GetW() };
					localTranslation = Vec3{ joint.bindTranslation.GetX(), joint.bindTranslation.GetY(), joint.bindTranslation.GetZ() };
					localScale = (joint.bindScale.GetX() + joint.bindScale.GetY() + joint.bindScale.GetZ()) / 3.0f;
				}

				const int32_t parent{ skeleton.joints[j].parentIndex };
				if (parent < 0)
				{
					globals.translation[j] = localTranslation;
					globals.rotation[j] = localRotation;
					globals.scale[j] = localScale;
				}
				else
				{
					const Vec3 scaled{ localTranslation.x * globals.scale[parent],
						localTranslation.y * globals.scale[parent], localTranslation.z * globals.scale[parent] };
					const Vec3 rotated{ QRotate(globals.rotation[parent], scaled) };
					globals.translation[j] = Vec3{ globals.translation[parent].x + rotated.x,
						globals.translation[parent].y + rotated.y, globals.translation[parent].z + rotated.z };
					globals.rotation[j] = QMul(globals.rotation[parent], localRotation);
					globals.scale[j] = globals.scale[parent] * localScale;
				}
			}
		}

		/**
		* "Takes" 節(ファイル末尾のテイク一覧)から同名テイクの LocalTime(開始, 終了)を秒で引く。
		* `ufbx_load_opts.retain_dom` が必要。見つからなければ false。
		*/
		[[nodiscard]] bool FindTakeLocalTime(const ufbx_scene* scene, const ufbx_string& takeName, double& outStart, double& outStop) noexcept
		{
			if (scene->dom_root == nullptr || scene->metadata.ktime_second <= 0)
			{
				return false;
			}
			const ufbx_dom_node* takes{ ufbx_dom_find(scene->dom_root, "Takes") };
			if (takes == nullptr)
			{
				return false;
			}
			for (size_t i = 0; i < takes->children.count; ++i)
			{
				const ufbx_dom_node* take{ takes->children.data[i] };
				if (take->name.length != 4 || std::memcmp(take->name.data, "Take", 4) != 0
					|| take->values.count == 0 || take->values.data[0].type != UFBX_DOM_VALUE_STRING)
				{
					continue;
				}
				const ufbx_string& name{ take->values.data[0].value_str };
				if (name.length != takeName.length || std::memcmp(name.data, takeName.data, name.length) != 0)
				{
					continue;
				}
				const ufbx_dom_node* localTime{ ufbx_dom_find(take, "LocalTime") };
				if (localTime == nullptr || localTime->values.count < 2)
				{
					return false;
				}
				const double ktime{ static_cast<double>(scene->metadata.ktime_second) };
				outStart = static_cast<double>(localTime->values.data[0].value_int) / ktime;
				outStop = static_cast<double>(localTime->values.data[1].value_int) / ktime;
				return true;
			}
			return false;
		}

		/** 深い形の inverse bind(FBX 単位): R · mesh_node_to_bone · R⁻¹(冒頭の導出参照)。 */
		[[nodiscard]] ufbx_matrix DeepInverseBind(const FbxSceneSpace& space, const ufbx_matrix& meshNodeToBone) noexcept
		{
			const ufbx_matrix left{ ufbx_matrix_mul(&space.axisRotation, &meshNodeToBone) };
			return ufbx_matrix_mul(&left, &space.axisRotationInverse);
		}
	}

	bool BuildFbxSceneSkeleton(ufbx_scene* scene, const FbxSceneSpace& space, FbxSceneSkeleton& out)
	{
		out = FbxSceneSkeleton{};
		const double metersPerFbxUnit{ space.metersPerFbxUnit };

		// 1) クラスタ link とその bind グローバル(深い形)を収集。
		std::unordered_map<ufbx_node*, ufbx_matrix> linkBind{};
		ForEachSkinCluster(scene, [&](ufbx_mesh* /*mesh*/, ufbx_skin_cluster* cluster)
		{
			linkBind.try_emplace(cluster->bone_node, space.DeepWorld(cluster->bind_to_world)); // 先勝ち(複数メッシュで同 link の bind は一致が前提)
		});

		// 2) joint 集合(+祖先。シーン root 除く)を作り、DFS(親→子順)で並べる。
		// スキンが無い FBX(AnimSequence の単体エクスポート=骨+カーブのみ)は bone 属性ノード
		// (eSkeleton 相当)から構築する(bind = rest pose)。canonical path の規約は同一なので、
		// 同じ骨格ヒエラルキーならメッシュ FBX 由来の skeleton と pathHash が一致する。
		std::unordered_set<ufbx_node*> jointSet{};
		if (!linkBind.empty())
		{
			for (const auto& [link, bind] : linkBind)
			{
				for (ufbx_node* n{ link }; n != nullptr && n->parent != nullptr; n = n->parent)
				{
					jointSet.insert(n);
				}
			}
		}
		else
		{
			for (size_t nodeIndex = 0; nodeIndex < scene->nodes.count; ++nodeIndex)
			{
				ufbx_node* node{ scene->nodes.data[nodeIndex] };
				if (node == nullptr || node->bone == nullptr)
				{
					continue;
				}
				for (ufbx_node* n{ node }; n != nullptr && n->parent != nullptr; n = n->parent)
				{
					jointSet.insert(n);
				}
			}
			if (jointSet.empty())
			{
				return false; // スキンも骨格ノードも無い
			}
			FbxLog(0, "[skin] スキンクラスタ無し → 骨格(bone)ノード %zu 個から骨格を構築します(アニメ専用 FBX)\n",
				jointSet.size());
		}

		// 2.5) 骨格の**上**の非骨格プレフィックス(メッシュノード/Armature null 等)を除外する。
		// アンカー(クラスタ link or bone 属性)の最上位より上にあるノードは骨格の一部ではない —
		// 残すとエクスポート階層(メッシュ入り vs アニメ専用)で canonical path の頭が変わり、
		// 同じ骨格なのに pathHash が全滅する。除外ノードの transform は root joint の bind local へ
		// 自然に畳み込まれる(親不在時は bind グローバルをそのまま local とするため)。
		// アンカー**間**の非アンカー中間ノード(グループ null 等)は残す(親子 transform 連鎖の一部)。
		{
			const auto isAnchor{ [&](ufbx_node* n)
			{
				return linkBind.contains(n) || n->bone != nullptr;
			} };
			std::unordered_set<ufbx_node*> kept{};
			for (ufbx_node* node : jointSet)
			{
				bool anchored{ isAnchor(node) };
				for (ufbx_node* n{ node->parent }; !anchored && n != nullptr; n = n->parent)
				{
					anchored = isAnchor(n); // 祖先にアンカーがあれば骨格内部(中間 null も含めて残す)
				}
				if (anchored)
				{
					kept.insert(node);
				}
			}
			if (kept.size() != jointSet.size())
			{
				FbxLog(0, "[skin] 骨格外プレフィックスノード %zu 個を除外(canonical path は骨格トップ起点)\n",
					jointSet.size() - kept.size());
				jointSet = std::move(kept);
			}
			if (jointSet.empty())
			{
				return false;
			}
		}
		std::vector<ufbx_node*> ordered{};
		CollectJointsInOrder(scene->root_node, jointSet, ordered);

		// 3) joint テーブル構築(pathHash の重複/衝突は cook エラー)。
		std::unordered_map<uint64_t, std::string> hashToPath{};
		for (size_t i = 0; i < ordered.size(); ++i)
		{
			ufbx_node* node{ ordered[i] };
			const std::string path{ NodeCanonicalPath(node, jointSet) };
			const uint64_t pathHash{ HashJointPath(
				std::u8string_view{ reinterpret_cast<const char8_t*>(path.data()), path.size() }) };
			if (const auto it{ hashToPath.find(pathHash) }; it != hashToPath.end())
			{
				FbxLog(2, "[error] joint path が重複/衝突しています: '%s' vs '%s'(FBX 内の同名兄弟ノードを改名してください)\n",
					path.c_str(), it->second.c_str());
				return false;
			}
			hashToPath.emplace(pathHash, path);

			// bind グローバル(クラスタ無し祖先は rest pose で近似)。
			const auto bindIt{ linkBind.find(node) };
			const ufbx_matrix bindGlobal{ bindIt != linkBind.end()
				? bindIt->second : space.DeepGlobal(*node) };

			// 親 = 集合内の最近祖先(祖先は全て集合に入れたので直接の親)。
			int32_t parentIndex{ -1 };
			ufbx_matrix parentBind{ ufbx_identity_matrix };
			if (ufbx_node* parent{ node->parent }; parent != nullptr && out.nodeToJoint.contains(parent))
			{
				parentIndex = out.nodeToJoint.at(parent);
				const auto parentBindIt{ linkBind.find(parent) };
				parentBind = parentBindIt != linkBind.end()
					? parentBindIt->second : space.DeepGlobal(*parent);
			}
			const ufbx_matrix parentBindInverse{ ufbx_matrix_invert(&parentBind) };
			const ufbx_matrix bindLocal{ ufbx_matrix_mul(&parentBindInverse, &bindGlobal) };
			const ufbx_transform bindLocalTrs{ ufbx_matrix_to_transform(&bindLocal) };

			SkeletonJointData joint{};
			joint.pathHash = pathHash;
			joint.parentIndex = parentIndex;
			joint.bindTranslation = Vector3f{
				static_cast<float>(bindLocalTrs.translation.x * metersPerFbxUnit),
				static_cast<float>(bindLocalTrs.translation.y * metersPerFbxUnit),
				static_cast<float>(bindLocalTrs.translation.z * metersPerFbxUnit) };
			joint.bindRotation = Quaternion{ static_cast<float>(bindLocalTrs.rotation.x), static_cast<float>(bindLocalTrs.rotation.y),
				static_cast<float>(bindLocalTrs.rotation.z), static_cast<float>(bindLocalTrs.rotation.w) };
			joint.bindScale = Vector3f{ static_cast<float>(bindLocalTrs.scale.x), static_cast<float>(bindLocalTrs.scale.y), static_cast<float>(bindLocalTrs.scale.z) };
			joint.name = String{ AsUtf8(NodeName(node)) };

			out.nodeToJoint.emplace(node, static_cast<int32_t>(i));
			out.jointNodes.push_back(node);
			out.jointPaths.push_back(path);
			out.data.joints.push_back(std::move(joint));
		}
		return true;
	}

	bool ExtractFbxNodeSkin(ufbx_node* node, const FbxSceneSkeleton& skeleton,
		const FbxSceneSpace& space, MeshDescriptor& outMesh, FbxNodeSkinData& out)
	{
		out = FbxNodeSkinData{};
		ufbx_mesh* mesh{ node->mesh };
		if (mesh == nullptr || mesh->skin_deformers.count == 0)
		{
			return false;
		}
		const size_t controlPointCount{ mesh->num_vertices };
		if (controlPointCount == 0)
		{
			return false;
		}
		ZEN_EXPECTS(!outMesh.HasSkin()); // 1 descriptor = 1 ノード。skin joint 列は一度だけ書く

		// control point ごとの (skeleton joint, weight) 蓄積。
		std::vector<std::vector<std::pair<int32_t, double>>> influences(controlPointCount);
		std::unordered_map<int32_t, uint16_t> skeletonToSkin{}; // skeleton joint → skin-local index
		std::unordered_map<int32_t, const ufbx_skin_cluster*> jointCluster{}; // skeleton joint → 先頭クラスタ(bind 行列の出どころ)

		for (size_t skinIndex = 0; skinIndex < mesh->skin_deformers.count; ++skinIndex)
		{
			const ufbx_skin_deformer* skin{ mesh->skin_deformers.data[skinIndex] };
			// クラスタ → skeleton joint(BuildFbxSceneSkeleton が拾えなかった link は無視。通常起きない)。
			std::vector<int32_t> clusterToJoint(skin->clusters.count, -1);
			for (size_t clusterIndex = 0; clusterIndex < skin->clusters.count; ++clusterIndex)
			{
				const ufbx_skin_cluster* cluster{ skin->clusters.data[clusterIndex] };
				if (cluster == nullptr || cluster->bone_node == nullptr)
				{
					continue;
				}
				const auto jointIt{ skeleton.nodeToJoint.find(cluster->bone_node) };
				if (jointIt == skeleton.nodeToJoint.end())
				{
					continue;
				}
				clusterToJoint[clusterIndex] = jointIt->second;
				jointCluster.try_emplace(jointIt->second, cluster);
				// skin joint 列はクラスタ順に全クラスタを登録する(ウェイト 0 のクラスタも含む。FBX SDK 版と同じ並び)。
				skeletonToSkin.try_emplace(jointIt->second, static_cast<uint16_t>(skeletonToSkin.size()));
			}
			// ufbx は頂点ごとの (cluster, weight) 列を作ってくれる(vertices は常にメッシュ頂点数ぶん安全)。
			const size_t vertexCount{ std::min(controlPointCount, skin->vertices.count) };
			for (size_t controlPoint = 0; controlPoint < vertexCount; ++controlPoint)
			{
				const ufbx_skin_vertex& vertex{ skin->vertices.data[controlPoint] };
				for (uint32_t k = 0; k < vertex.num_weights; ++k)
				{
					const ufbx_skin_weight& weight{ skin->weights.data[vertex.weight_begin + k] };
					if (weight.cluster_index >= clusterToJoint.size())
					{
						continue;
					}
					const int32_t skeletonJoint{ clusterToJoint[weight.cluster_index] };
					if (skeletonJoint < 0 || !(weight.weight > 0.0))
					{
						continue;
					}
					influences[controlPoint].emplace_back(skeletonJoint, static_cast<double>(weight.weight));
				}
			}
		}
		if (skeletonToSkin.empty())
		{
			return false;
		}

		// skin-local テーブル(skin index 順に並べ直す)。
		out.skinJointToSkeleton.resize(skeletonToSkin.size());
		for (const auto& [skeletonJoint, skinIndex] : skeletonToSkin)
		{
			out.skinJointToSkeleton[skinIndex] = skeletonJoint;
		}

		// skin joint 列 → MeshDescriptor。inverse bind = Meters(R · mesh_node_to_bone · R⁻¹)
		// (冒頭の導出コメント参照。geo は頂点に焼き込み済み)。jointBounds はここでは測らない
		// (cook が descriptor の inverseBind と point 位置から joint ローカル距離として求める)。
		for (size_t skinIndex = 0; skinIndex < out.skinJointToSkeleton.size(); ++skinIndex)
		{
			const int32_t skeletonJoint{ out.skinJointToSkeleton[skinIndex] };
			ufbx_matrix meshNodeToBone{};
			if (const auto clusterIt{ jointCluster.find(skeletonJoint) }; clusterIt != jointCluster.end())
			{
				meshNodeToBone = clusterIt->second->mesh_node_to_bone;
			}
			else
			{
				// クラスタが無い joint(通常起きない): rest pose から L(bind)⁻¹ · M(bind) を組む。
				const ufbx_matrix linkGlobal{ skeleton.jointNodes[static_cast<size_t>(skeletonJoint)]->node_to_world };
				const ufbx_matrix linkGlobalInverse{ ufbx_matrix_invert(&linkGlobal) };
				meshNodeToBone = ufbx_matrix_mul(&linkGlobalInverse, &node->node_to_world);
			}
			float inverseBind[12]{};
			StoreAffine3x4(DeepInverseBind(space, meshNodeToBone), space.metersPerFbxUnit, inverseBind);
			const MeshSkinJointId added{ outMesh.AddSkinJoint(
				skeleton.data.joints[static_cast<size_t>(skeletonJoint)].pathHash, Span<const float>{ inverseBind, 12 }) };
			ZEN_EXPECTS(added.GetValue() == skinIndex);
		}

		// point ウェイト → MeshDescriptor(オーサリング値のまま。同一 joint は合算、上限超過は上位から)。
		// point ↔ control point は sourceIndex(AppendFbxMeshToMeshDescriptor が control point index を記録)。
		size_t unweightedCount{ 0 };
		size_t truncatedCount{ 0 };
		std::vector<std::pair<int32_t, double>> merged{};
		for (uint32_t p = 0; p < outMesh.GetPointCount(); ++p)
		{
			const MeshPointId point{ p };
			const uint32_t controlPoint{ outMesh.HasPointSourceIndex(point) ? outMesh.GetPointSourceIndex(point) : p };
			if (controlPoint >= influences.size() || influences[controlPoint].empty())
			{
				++unweightedCount; // 未設定のまま残す(Validate が警告・cook が joint 0 全振り)
				continue;
			}
			auto& list{ influences[controlPoint] };
			std::sort(list.begin(), list.end(),
				[](const auto& a, const auto& b) { return a.first < b.first; });
			merged.clear();
			for (const auto& [joint, w] : list)
			{
				if (!merged.empty() && merged.back().first == joint) { merged.back().second += w; }
				else { merged.emplace_back(joint, w); }
			}
			std::sort(merged.begin(), merged.end(),
				[](const auto& a, const auto& b) { return a.second > b.second; });
			if (merged.size() > kMaxMeshSkinInfluences)
			{
				++truncatedCount;
				merged.resize(kMaxMeshSkinInfluences);
			}
			MeshPointSkinWeights weights{};
			for (const auto& [joint, w] : merged)
			{
				(void)weights.Add(MeshSkinJointId{ skeletonToSkin.at(joint) }, static_cast<float>(w));
			}
			outMesh.SetPointSkinWeights(point, weights);
		}
		if (unweightedCount > 0)
		{
			FbxLog(1, "[warn] '%s': ウェイト未指定の point %zu 個(cook が skin joint 0 へ全振り)\n",
				NodeName(node), unweightedCount);
		}
		if (truncatedCount > 0)
		{
			FbxLog(1, "[warn] '%s': 影響数 %u 超の point %zu 個(上位 %u 本に切り詰め)\n",
				NodeName(node), kMaxMeshSkinInfluences, truncatedCount, kMaxMeshSkinInfluences);
		}
		return true;
	}

	void BakeFbxAnimClips(ufbx_scene* scene, const FbxSceneSkeleton& skeleton,
		const FbxSceneSpace& space, std::vector<ImportedAnimClipData>& outClips, std::vector<std::string>& outClipNames)
	{
		outClips.clear();
		outClipNames.clear();
		const double metersPerFbxUnit{ space.metersPerFbxUnit };
		// サンプルレート = シーンの時間モード(FBX の "フレームレート")。不明/0 は 30Hz。
		double bakeRate{ scene->settings.frames_per_second };
		if (!(bakeRate > 0.0))
		{
			bakeRate = 30.0;
		}
		const size_t jointCount{ skeleton.data.joints.size() };
		// ルートモーション抽出の対象(cook が使う): 最初の root joint(親→子順なので通常 0)。
		uint32_t rootJoint{ kImportedAnimClipNoRootJoint };
		for (size_t j = 0; j < jointCount; ++j)
		{
			if (skeleton.data.joints[j].parentIndex < 0) { rootJoint = static_cast<uint32_t>(j); break; }
		}

		for (size_t stackIndex = 0; stackIndex < scene->anim_stacks.count; ++stackIndex)
		{
			const ufbx_anim_stack* stack{ scene->anim_stacks.data[stackIndex] };
			const char* stackName{ stack->name.data != nullptr && stack->name.length > 0 ? stack->name.data : "clip" };
			double startSeconds{ stack->time_begin };
			double durationSeconds{ stack->time_end - stack->time_begin };
			if (durationSeconds <= 0.0)
			{
				// スタックの LocalStart/LocalStop が空(UE エクスポート等)でも、ファイル末尾の "Takes" 節には
				// 再生範囲(LocalTime)が書かれている。FBX SDK はインポート時にこれで LocalTimeSpan を埋めるので
				// 同じフォールバックを DOM から行う(ufbx はスタックにプロパティが 1 つも無い場合しか参照しない)。
				double takeStart{ 0.0 };
				double takeStop{ 0.0 };
				if (FindTakeLocalTime(scene, stack->name, takeStart, takeStop) && takeStop > takeStart)
				{
					startSeconds = takeStart;
					durationSeconds = takeStop - takeStart;
					FbxLog(0, "[skin] clip '%s': スタックの時間範囲が空のため Takes 節の LocalTime(%.3f..%.3f s)を使います\n",
						stackName, takeStart, takeStop);
				}
			}
			if (durationSeconds <= 0.0)
			{
				FbxLog(0, "[skin] clip '%s': 時間範囲が空のためスキップ\n", stackName);
				continue;
			}
			const uint32_t frameCount{ static_cast<uint32_t>(std::lround(durationSeconds * bakeRate)) + 1 };

			ImportedAnimClipData clip{};
			clip.sampleRate = static_cast<float>(bakeRate);
			clip.frameCount = frameCount;
			clip.rootJoint = rootJoint;
			clip.jointPathHashes.reserve(jointCount);
			for (const SkeletonJointData& joint : skeleton.data.joints)
			{
				clip.jointPathHashes.push_back(joint.pathHash);
			}
			clip.rotations.resize(static_cast<size_t>(frameCount) * jointCount * 4);
			clip.translations.resize(static_cast<size_t>(frameCount) * jointCount * 3);
			clip.scales.resize(static_cast<size_t>(frameCount) * jointCount * 3);

			bool evaluationFailed{ false };
			std::vector<ufbx_matrix> globals(jointCount);
			for (uint32_t frame = 0; frame < frameCount && !evaluationFailed; ++frame)
			{
				const double time{ startSeconds + static_cast<double>(frame) / bakeRate };

				// シーン全体を時刻 t で評価してグローバルを取り、集合内の親との相対で local 化する
				// (joint 間に非 joint ノードが挟まる構成や inherit mode も ufbx の node_to_world に任せる=常に整合)。
				ufbx_error error{};
				ufbx_scene* evaluated{ ufbx_evaluate_scene(scene, stack->anim, time, nullptr, &error) };
				if (evaluated == nullptr)
				{
					char message[256]{};
					ufbx_format_error(message, sizeof(message), &error);
					FbxLog(2, "[error] clip '%s': frame %u の評価に失敗: %s\n", stackName, frame, message);
					evaluationFailed = true;
					break;
				}
				for (size_t j = 0; j < jointCount; ++j)
				{
					const ufbx_node* evaluatedNode{ evaluated->nodes.data[skeleton.jointNodes[j]->typed_id] };
					globals[j] = space.DeepWorld(evaluatedNode->node_to_world);
				}
				ufbx_free_scene(evaluated);

				for (size_t j = 0; j < jointCount; ++j)
				{
					const int32_t parent{ skeleton.data.joints[j].parentIndex };
					ufbx_matrix local{ globals[j] };
					if (parent >= 0)
					{
						const ufbx_matrix parentInverse{ ufbx_matrix_invert(&globals[static_cast<size_t>(parent)]) };
						local = ufbx_matrix_mul(&parentInverse, &globals[j]);
					}
					const ufbx_transform trs{ ufbx_matrix_to_transform(&local) };
					const size_t sample{ static_cast<size_t>(frame) * jointCount + j };
					clip.rotations[sample * 4 + 0] = static_cast<float>(trs.rotation.x);
					clip.rotations[sample * 4 + 1] = static_cast<float>(trs.rotation.y);
					clip.rotations[sample * 4 + 2] = static_cast<float>(trs.rotation.z);
					clip.rotations[sample * 4 + 3] = static_cast<float>(trs.rotation.w);
					clip.translations[sample * 3 + 0] = static_cast<float>(trs.translation.x * metersPerFbxUnit);
					clip.translations[sample * 3 + 1] = static_cast<float>(trs.translation.y * metersPerFbxUnit);
					clip.translations[sample * 3 + 2] = static_cast<float>(trs.translation.z * metersPerFbxUnit);
					clip.scales[sample * 3 + 0] = static_cast<float>(trs.scale.x);
					clip.scales[sample * 3 + 1] = static_cast<float>(trs.scale.y);
					clip.scales[sample * 3 + 2] = static_cast<float>(trs.scale.z);
				}
			}
			if (evaluationFailed)
			{
				continue;
			}

			// 静止クリップ検出: 全フレームが frame 0 と一致 = ソースにカーブが無い(メッシュのみ
			// エクスポート等。UE は空の 1 秒テイクを常に書くため、時間軸だけあるクリップができる)。
			// 「取り込めたのに再生しても動かない」の正体なので、黙って書かず必ず警告する。
			{
				const size_t frameStride3{ jointCount * 3 };
				const size_t frameStride4{ jointCount * 4 };
				bool isStatic{ true };
				for (uint32_t frame = 1; frame < frameCount && isStatic; ++frame)
				{
					isStatic = std::equal(clip.rotations.begin(), clip.rotations.begin() + frameStride4,
							clip.rotations.begin() + static_cast<size_t>(frame) * frameStride4)
						&& std::equal(clip.translations.begin(), clip.translations.begin() + frameStride3,
							clip.translations.begin() + static_cast<size_t>(frame) * frameStride3)
						&& std::equal(clip.scales.begin(), clip.scales.begin() + frameStride3,
							clip.scales.begin() + static_cast<size_t>(frame) * frameStride3);
				}
				if (isStatic)
				{
					FbxLog(1, "[warn] clip '%s': 全 %u フレームが同一ポーズ(静止)です。"
						"ソース FBX にアニメーションカーブがありません(メッシュのみのエクスポート?)。"
						"アニメ付きで再エクスポートしてください\n", stackName, frameCount);
					}
			}

			outClips.push_back(std::move(clip));
			outClipNames.emplace_back(stackName);
		}
	}

	void SweepSkinnedQuantBounds(
		const FbxSceneSkeleton& skeleton, const std::vector<AnimClipData>& clips,
		const Span<const int32_t> skinJointToSkeleton, const Span<const float> jointBounds, const float marginMeters,
		Vector3f& outBoundsMin, Vector3f& outBoundsMax)
	{
		ZEN_EXPECTS(skinJointToSkeleton.size() == jointBounds.size());
		float minX{ FLT_MAX }, minY{ FLT_MAX }, minZ{ FLT_MAX };
		float maxX{ -FLT_MAX }, maxY{ -FLT_MAX }, maxZ{ -FLT_MAX };
		PoseGlobals globals{};
		const size_t jointCount{ skeleton.data.joints.size() };

		const auto expand{ [&](const PoseGlobals& pose)
		{
			for (size_t skinIndex = 0; skinIndex < skinJointToSkeleton.size(); ++skinIndex)
			{
				const size_t j{ static_cast<size_t>(skinJointToSkeleton[skinIndex]) };
				const Vec3 p{ pose.translation[j] };
				const float r{ jointBounds[skinIndex] * (pose.scale[j] > 1.0f ? pose.scale[j] : 1.0f) };
				minX = p.x - r < minX ? p.x - r : minX;
				minY = p.y - r < minY ? p.y - r : minY;
				minZ = p.z - r < minZ ? p.z - r : minZ;
				maxX = p.x + r > maxX ? p.x + r : maxX;
				maxY = p.y + r > maxY ? p.y + r : maxY;
				maxZ = p.z + r > maxZ ? p.z + r : maxZ;
			}
		} };

		// バインドポーズ。
		ComposePoseGlobals(skeleton.data, nullptr, nullptr, nullptr, globals);
		expand(globals);

		// 全クリップ全フレーム(クリップのトラック = スケルトン全 joint を同順で焼いている前提)。
		for (const AnimClipData& clip : clips)
		{
			if (clip.jointPathHashes.size() != jointCount)
			{
				continue;
			}
			for (uint32_t frame = 0; frame < clip.frameCount; ++frame)
			{
				const size_t sampleBase{ static_cast<size_t>(frame) * jointCount };
				ComposePoseGlobals(skeleton.data,
					clip.rotations.data() + sampleBase * 4,
					clip.translations.data() + sampleBase * 3,
					clip.scales.data() + sampleBase,
					globals);
				expand(globals);
			}
		}

		if (minX > maxX) // スキン joint が無い等の縮退
		{
			minX = minY = minZ = -1.0f;
			maxX = maxY = maxZ = 1.0f;
		}
		outBoundsMin = Vector3f{ minX - marginMeters, minY - marginMeters, minZ - marginMeters };
		outBoundsMax = Vector3f{ maxX + marginMeters, maxY + marginMeters, maxZ + marginMeters };
	}
	//==================================================================
	// 自己テスト(--selftest-skin)
	//==================================================================
	namespace
	{
		/** row-major 3x4 affine の合成 c = a ∘ b(c·v = a·(b·v))。 */
		void Mul3x4(const float* a, const float* b, float* out)
		{
			for (int row = 0; row < 3; ++row)
			{
				for (int col = 0; col < 3; ++col)
				{
					out[row * 4 + col] = a[row * 4 + 0] * b[0 * 4 + col]
						+ a[row * 4 + 1] * b[1 * 4 + col]
						+ a[row * 4 + 2] * b[2 * 4 + col];
				}
				out[row * 4 + 3] = a[row * 4 + 0] * b[0 * 4 + 3]
					+ a[row * 4 + 1] * b[1 * 4 + 3]
					+ a[row * 4 + 2] * b[2 * 4 + 3]
					+ a[row * 4 + 3];
			}
		}
		void Apply3x4(const float* m, const float* v3, float* out3)
		{
			for (int row = 0; row < 3; ++row)
			{
				out3[row] = m[row * 4 + 0] * v3[0] + m[row * 4 + 1] * v3[1] + m[row * 4 + 2] * v3[2] + m[row * 4 + 3];
			}
		}

		// 自己テスト用シーン(ASCII FBX 7.4)。旧 FBX SDK 版のプログラム生成シーンと同じ内容:
		//   骨格: pelvis(原点)→ spine(y=1)  /  メッシュ: 高さ 0..2 の四角柱(8 頂点・側面 4 面)
		//   スキン: 下 4 頂点=pelvis 100%、上 4 頂点=spine 100%(Transform = link⁻¹·meshBind)
		//   ブレンドシェイプ: チャンネル "puff" 1 本(上面 4 頂点を X へ +0.1。FBX 7 の Shape は位置デルタ)
		//   クリップ: 1 秒(KTime 46186158000 = 1 秒)。pelvis が X へ 1m 移動(ルートモーション)+
		//             spine が X 軸 90° 曲げ(線形補間)。TimeMode=6(30fps)・単位 m・Y 上右手系。
		constexpr const char kSkinSelfTestFbx[]{ R"FBX(; FBX 7.4.0 project file
FBXHeaderExtension:  {
	FBXHeaderVersion: 1003
	FBXVersion: 7400
	Creator: "Zen Fbx2Asset selftest"
}
GlobalSettings:  {
	Version: 1000
	Properties70:  {
		P: "UpAxis", "int", "Integer", "",1
		P: "UpAxisSign", "int", "Integer", "",1
		P: "FrontAxis", "int", "Integer", "",2
		P: "FrontAxisSign", "int", "Integer", "",1
		P: "CoordAxis", "int", "Integer", "",0
		P: "CoordAxisSign", "int", "Integer", "",1
		P: "OriginalUpAxis", "int", "Integer", "",1
		P: "OriginalUpAxisSign", "int", "Integer", "",1
		P: "UnitScaleFactor", "double", "Number", "",100
		P: "OriginalUnitScaleFactor", "double", "Number", "",100
		P: "TimeMode", "enum", "", "",6
		P: "TimeSpanStart", "KTime", "Time", "",0
		P: "TimeSpanStop", "KTime", "Time", "",46186158000
	}
}
Objects:  {
	Geometry: 100, "Geometry::bodyMesh", "Mesh" {
		Vertices: *24 {
			a: -0.2,0,-0.2,0.2,0,-0.2,0.2,0,0.2,-0.2,0,0.2,-0.2,2,-0.2,0.2,2,-0.2,0.2,2,0.2,-0.2,2,0.2
		}
		PolygonVertexIndex: *16 {
			a: 0,1,5,-5,1,2,6,-6,2,3,7,-7,3,0,4,-8
		}
		GeometryVersion: 124
	}
	Geometry: 101, "Geometry::puffShape", "Shape" {
		Version: 100
		Indexes: *4 {
			a: 4,5,6,7
		}
		Vertices: *12 {
			a: 0.1,0,0,0.1,0,0,0.1,0,0,0.1,0,0
		}
		Normals: *12 {
			a: 0,0,0,0,0,0,0,0,0,0,0,0
		}
	}
	Model: 200, "Model::body", "Mesh" {
		Version: 232
		Properties70:  {
		}
		Shading: T
		Culling: "CullingOff"
	}
	Model: 201, "Model::pelvis", "LimbNode" {
		Version: 232
		Properties70:  {
			P: "Lcl Translation", "Lcl Translation", "", "A",0,0,0
		}
	}
	Model: 202, "Model::spine", "LimbNode" {
		Version: 232
		Properties70:  {
			P: "Lcl Translation", "Lcl Translation", "", "A",0,1,0
		}
	}
	NodeAttribute: 301, "NodeAttribute::pelvisAttr", "LimbNode" {
		TypeFlags: "Skeleton"
	}
	NodeAttribute: 302, "NodeAttribute::spineAttr", "LimbNode" {
		TypeFlags: "Skeleton"
	}
	Deformer: 400, "Deformer::skin", "Skin" {
		Version: 101
		Link_DeformAcuracy: 50
	}
	Deformer: 401, "SubDeformer::clusterPelvis", "Cluster" {
		Version: 100
		UserData: "", ""
		Indexes: *4 {
			a: 0,1,2,3
		}
		Weights: *4 {
			a: 1,1,1,1
		}
		Transform: *16 {
			a: 1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1
		}
		TransformLink: *16 {
			a: 1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1
		}
	}
	Deformer: 402, "SubDeformer::clusterSpine", "Cluster" {
		Version: 100
		UserData: "", ""
		Indexes: *4 {
			a: 4,5,6,7
		}
		Weights: *4 {
			a: 1,1,1,1
		}
		Transform: *16 {
			a: 1,0,0,0,0,1,0,0,0,0,1,0,0,-1,0,1
		}
		TransformLink: *16 {
			a: 1,0,0,0,0,1,0,0,0,0,1,0,0,1,0,1
		}
	}
	Deformer: 500, "Deformer::blend", "BlendShape" {
		Version: 100
	}
	Deformer: 501, "SubDeformer::puff", "BlendShapeChannel" {
		Version: 100
		DeformPercent: 0
		FullWeights: *1 {
			a: 100
		}
	}
	AnimationStack: 600, "AnimStack::testclip", "" {
		Properties70:  {
			P: "LocalStart", "KTime", "Time", "",0
			P: "LocalStop", "KTime", "Time", "",46186158000
			P: "ReferenceStart", "KTime", "Time", "",0
			P: "ReferenceStop", "KTime", "Time", "",46186158000
		}
	}
	AnimationLayer: 601, "AnimLayer::base", "" {
	}
	AnimationCurveNode: 700, "AnimCurveNode::T", "" {
		Properties70:  {
			P: "d|X", "Number", "", "A",0
			P: "d|Y", "Number", "", "A",0
			P: "d|Z", "Number", "", "A",0
		}
	}
	AnimationCurve: 701, "AnimCurve::", "" {
		Default: 0
		KeyVer: 4008
		KeyTime: *2 {
			a: 0,46186158000
		}
		KeyValueFloat: *2 {
			a: 0,1
		}
		KeyAttrFlags: *1 {
			a: 4
		}
		KeyAttrDataFloat: *4 {
			a: 0,0,0,0
		}
		KeyAttrRefCount: *1 {
			a: 2
		}
	}
	AnimationCurveNode: 702, "AnimCurveNode::R", "" {
		Properties70:  {
			P: "d|X", "Number", "", "A",0
			P: "d|Y", "Number", "", "A",0
			P: "d|Z", "Number", "", "A",0
		}
	}
	AnimationCurve: 703, "AnimCurve::", "" {
		Default: 0
		KeyVer: 4008
		KeyTime: *2 {
			a: 0,46186158000
		}
		KeyValueFloat: *2 {
			a: 0,90
		}
		KeyAttrFlags: *1 {
			a: 4
		}
		KeyAttrDataFloat: *4 {
			a: 0,0,0,0
		}
		KeyAttrRefCount: *1 {
			a: 2
		}
	}
}
Connections:  {
	C: "OO",200,0
	C: "OO",201,0
	C: "OO",202,201
	C: "OO",100,200
	C: "OO",301,201
	C: "OO",302,202
	C: "OO",400,100
	C: "OO",401,400
	C: "OO",402,400
	C: "OO",201,401
	C: "OO",202,402
	C: "OO",500,100
	C: "OO",501,500
	C: "OO",101,501
	C: "OO",601,600
	C: "OO",700,601
	C: "OP",700,201, "Lcl Translation"
	C: "OP",701,700, "d|X"
	C: "OO",702,601
	C: "OP",702,202, "Lcl Rotation"
	C: "OP",703,702, "d|X"
}
)FBX" };
	}

	int RunFbxSkinSelfTest(const char* outDir)
	{
		int failures{ 0 };
		const auto check{ [&failures](const bool condition, const char* what)
		{
			if (!condition)
			{
				FbxLog(2, "[selftest-skin][FAIL] %s\n", what);
				++failures;
			}
		} };

		ufbx_load_opts opts{};
		ConfigureFbxLoadOptions(opts);
		ufbx_error error{};
		ufbx_scene* scene{ ufbx_load_memory(kSkinSelfTestFbx, std::strlen(kSkinSelfTestFbx), &opts, &error) };
		if (scene == nullptr)
		{
			char message[512]{};
			ufbx_format_error(message, sizeof(message), &error);
			FbxLog(2, "[selftest-skin][FAIL] 埋め込み FBX のロードに失敗: %s\n", message);
			return 11;
		}
		const double metersPerUnit{ 1.0 }; // 自己テストは m でオーサリング(UnitScaleFactor=100 だが係数は明示)
		const FbxSceneSpace space{ MakeFbxSceneSpace(*scene, metersPerUnit) };

		ufbx_node* pelvis{ ufbx_find_node(scene, "pelvis") };
		ufbx_node* spine{ ufbx_find_node(scene, "spine") };
		ufbx_node* body{ ufbx_find_node(scene, "body") };
		check(pelvis != nullptr && spine != nullptr && body != nullptr, "ノード pelvis/spine/body が見つかる");
		check(pelvis != nullptr && pelvis->bone != nullptr && spine != nullptr && spine->bone != nullptr, "骨ノードに bone 属性");
		ufbx_mesh* mesh{ body != nullptr ? body->mesh : nullptr };
		check(mesh != nullptr && mesh->num_vertices == 8 && mesh->num_faces == 4, "メッシュ 8 頂点・4 面");
		check(mesh != nullptr && mesh->skin_deformers.count == 1 && mesh->blend_deformers.count == 1, "スキン 1・ブレンドシェイプ 1");
		if (failures != 0)
		{
			ufbx_free_scene(scene);
			FbxLog(0, "[selftest-skin] FAIL(failures=%d)\n", failures);
			return 11;
		}

		// --- 本番と同じ経路 ---
		FbxSceneSkeleton skeleton{};
		check(BuildFbxSceneSkeleton(scene, space, skeleton), "BuildFbxSceneSkeleton");
		check(skeleton.data.joints.size() == 2, "joint 数 = 2");
		if (skeleton.data.joints.size() == 2)
		{
			check(skeleton.data.joints[0].parentIndex == -1 && skeleton.data.joints[1].parentIndex == 0,
				"親→子順(pelvis→spine)");
			check(std::abs(skeleton.data.joints[1].bindTranslation.GetY() - 1.0f) < 1e-5f, "spine の bind local = (0,1,0)");
		}

		// descriptor = ジオメトリ + スキン(joint 列・point ウェイト)を 1 つに持つ。
		MeshDescriptor descriptor{};
		{
			FbxMeshImportOptions options{};
			const ufbx_matrix geo{ space.GeometryBake(*body) };
			check(AppendFbxMeshToMeshDescriptor(*mesh, body, descriptor, options, &geo) == FbxMeshImportResult::Succeeded,
				"AppendFbxMeshToMeshDescriptor");
		}
		FbxNodeSkinData nodeSkin{};
		check(ExtractFbxNodeSkin(body, skeleton, space, descriptor, nodeSkin), "ExtractFbxNodeSkin");
		check(nodeSkin.skinJointToSkeleton.size() == 2, "skin joint 数 = 2");
		check(descriptor.HasSkin() && descriptor.GetSkinJointCount() == 2, "descriptor に skin joint 2 本");
		std::vector<MeshValidationIssue> skinIssues{};
		check(descriptor.Validate(&skinIssues), "descriptor Validate(skin 込み)");
		for (const MeshValidationIssue& issue : skinIssues)
		{
			check(issue.code != MeshValidationCode::MissingSkinWeight, "全 point にウェイトあり");
		}

		// --- モーフターゲット(ブレンドシェイプ → descriptor)---
		check(descriptor.GetMorphTargetCount() == 1, "モーフターゲット 1 本");
		{
			const MeshMorphTargetId puff{ descriptor.FindMorphTarget(u8"puff") };
			check(puff.IsValid(), "モーフ 'puff' が見つかる");
			if (puff.IsValid())
			{
				// point 0..3 = 底面(デルタ無し)、4..7 = 上面(X +0.1)。point ↔ control point は sourceIndex。
				bool deltasOk{ true };
				for (uint32_t p = 0; p < descriptor.GetPointCount(); ++p)
				{
					const MeshPointId point{ p };
					const uint32_t cp{ descriptor.GetPointSourceIndex(point) };
					const Vector3f delta{ descriptor.GetMorphPointDelta(puff, point) };
					if (cp >= 4)
					{
						deltasOk = deltasOk && descriptor.HasMorphPointDelta(puff, point)
							&& std::abs(delta.GetX() - 0.1f) < 1e-5f && std::abs(delta.GetY()) < 1e-6f && std::abs(delta.GetZ()) < 1e-6f;
					}
					else
					{
						deltasOk = deltasOk && !descriptor.HasMorphPointDelta(puff, point);
					}
				}
				check(deltasOk, "モーフデルタ(上面のみ X+0.1)");
			}
		}

		// --- 保存 codec 往復(スキン・モーフ込みの descriptor が情報を落とさず戻る)---
		{
			const std::vector<std::byte> blob{ BuildMeshDescriptorBlob(descriptor) };
			MeshDescriptor back{};
			check(ParseMeshDescriptorBlob(Span<const std::byte>{ blob.data(), blob.size() }, back), "ZMDS Parse");
			check(back.GetPointCount() == descriptor.GetPointCount() && back.GetPolygonCount() == descriptor.GetPolygonCount()
				&& back.GetSkinJointCount() == 2 && back.GetMorphTargetCount() == 1, "ZMDS 往復(要素数・skin・morph)");
			const std::vector<std::byte> blob2{ BuildMeshDescriptorBlob(back) };
			check(blob == blob2, "ZMDS 再保存がバイト一致");
		}

		// authoring 形(生トラック・per-axis スケール・ルートモーション未抽出)→ cook で product 形へ。
		check(std::abs(scene->settings.frames_per_second - 30.0) < 1e-9, "シーンレート = 30Hz(TimeMode)");
		std::vector<ImportedAnimClipData> importedClips{};
		std::vector<std::string> clipNames{};
		BakeFbxAnimClips(scene, skeleton, space, importedClips, clipNames);
		check(importedClips.size() == 1, "クリップ数 = 1");
		check(clipNames.size() == 1 && clipNames[0] == "testclip", "クリップ名 = testclip");
		std::vector<AnimClipData> clips{};
		for (const ImportedAnimClipData& imported : importedClips)
		{
			check(imported.rootJoint == 0, "rootJoint = 先頭(親→子順の root)");
			check(imported.scales.size() == imported.SampleCount() * 3, "スケールは per-axis");
			// 最終フレーム: pelvis が X=1m、spine の local が X 軸 90°(線形補間の終端)。
			if (imported.frameCount == 31 && imported.jointPathHashes.size() == 2)
			{
				const size_t last{ static_cast<size_t>(30) * 2 };
				check(std::abs(imported.translations[last * 3 + 0] - 1.0f) < 1e-3f, "終端で pelvis X ≈ 1m");
				const float qx{ imported.rotations[(last + 1) * 4 + 0] };
				const float qw{ imported.rotations[(last + 1) * 4 + 3] };
				check(std::abs(std::abs(qx) - 0.70710678f) < 1e-3f && std::abs(std::abs(qw) - 0.70710678f) < 1e-3f,
					"終端で spine が X 軸 90°");
			}
			// artifact('ZANA')往復がバイト一致(Fbx2Asset ⇄ C# ⇄ cook の輸送物の契約)。
			const std::vector<std::byte> blob{ BuildImportedAnimClip(imported) };
			ImportedAnimClipData back{};
			check(ParseImportedAnimClip(Span<const std::byte>{ blob.data(), blob.size() }, back), "ZANA Parse");
			check(BuildImportedAnimClip(back) == blob, "ZANA 再保存がバイト一致");
			AnimClipData cooked{};
			CookAnimClip(imported, AnimClipCookOptions{ .extractRootMotion = true }, cooked);
			clips.push_back(std::move(cooked));
		}
		{
			const std::vector<std::byte> skelBlob{ BuildImportedSkeleton(skeleton.data) };
			SkeletonData skelBack{};
			check(ParseImportedSkeleton(Span<const std::byte>{ skelBlob.data(), skelBlob.size() }, skelBack)
				&& skelBack.joints.size() == skeleton.data.joints.size()
				&& BuildImportedSkeleton(skelBack) == skelBlob, "ZSKA 往復がバイト一致");
		}
		if (clips.size() == 1)
		{
			const AnimClipData& clip{ clips[0] };
			check(clip.frameCount == 31, "30Hz×1s = 31 フレーム");
			check(!clip.rootMotion.empty(), "ルートモーション抽出(cook)");
			// in-place 化: ポーズ側 root の水平移動はゼロ。rootMotion 終端 ≈ 1m。
			bool rootInPlace{ true };
			for (uint32_t frame = 0; frame < clip.frameCount; ++frame)
			{
				const size_t sample{ static_cast<size_t>(frame) * clip.jointPathHashes.size() };
				rootInPlace = rootInPlace && std::abs(clip.translations[sample * 3 + 0]) < 1e-4f
					&& std::abs(clip.translations[sample * 3 + 2]) < 1e-4f;
			}
			check(rootInPlace, "in-place 化(ポーズ root の水平移動 = 0)");
			if (!clip.rootMotion.empty())
			{
				check(std::abs(clip.rootMotion.back().translationX - 1.0f) < 1e-3f, "rootMotion 終端 X ≈ 1m");
			}
		}

		// --- palette(bind) 検証: Meters(L(bind))·invBind が頂点をバインドのシーングローバルへ写す ---
		{
			const SkinnedRenderMeshData skinned{ BuildSkinnedRenderMesh(descriptor) };
			check(skinned.base.vertices.size() == 8, "溶接後 8 頂点(ボックス角)");
			check(skinned.weights.size() == skinned.base.vertices.size(), "ウェイト並列");
			check(skinned.skinJointPathHashes.size() == 2 && skinned.inverseBind.size() == 24
				&& skinned.jointBounds.size() == 2, "SkinBinding が cook 出力に載る");
			for (const SkinWeight& weight : skinned.weights)
			{
				uint32_t sum{ 0 };
				for (int i = 0; i < 4; ++i) { sum += weight.weights[i]; }
				check(sum == 65535, "ウェイト Σ=65535");
			}

			for (size_t v = 0; v < skinned.base.vertices.size(); ++v)
			{
				const StaticMeshVertex& vertex{ skinned.base.vertices[v] };
				const SkinWeight& weight{ skinned.weights[v] };
				// palette = Meters(L'(bind)) ∘ invBind をウェイト合成して適用(L' = 深いグローバル)。
				float blended[3]{ 0.0f, 0.0f, 0.0f };
				for (int influence = 0; influence < 4; ++influence)
				{
					if (weight.weights[influence] == 0) { continue; }
					const float w{ static_cast<float>(weight.weights[influence]) / 65535.0f };
					const size_t skinJoint{ weight.joints[influence] };
					const ufbx_node* link{ skeleton.jointNodes[static_cast<size_t>(nodeSkin.skinJointToSkeleton[skinJoint])] };
					float jointModel[12]{};
					StoreAffine3x4(space.DeepGlobal(*link), metersPerUnit, jointModel);
					float palette[12]{};
					Mul3x4(jointModel, skinned.inverseBind.data() + skinJoint * 12, palette);
					float transformed[3]{};
					Apply3x4(palette, vertex.position, transformed);
					for (int c = 0; c < 3; ++c) { blended[c] += w * transformed[c]; }
				}
				// バインドポーズでは変形しない(頂点はバインドのシーングローバル = ノードローカル一致の構成)。
				const bool matches{ std::abs(blended[0] - vertex.position[0]) < 1e-4f
					&& std::abs(blended[1] - vertex.position[1]) < 1e-4f
					&& std::abs(blended[2] - vertex.position[2]) < 1e-4f };
				check(matches, "palette(bind) がバインド配置を再現");
			}

			// --- 書き出し/読み戻し(3 アセット)---
			SkinnedRenderMeshData writeMesh{ skinned };
			writeMesh.skeletonGuid = Guid::Generate();
			SweepSkinnedQuantBounds(skeleton, clips,
				Span<const int32_t>{ nodeSkin.skinJointToSkeleton.data(), nodeSkin.skinJointToSkeleton.size() },
				Span<const float>{ writeMesh.jointBounds.data(), writeMesh.jointBounds.size() }, 0.25f,
				writeMesh.quantBoundsMin, writeMesh.quantBoundsMax);
			check(writeMesh.quantBoundsMax.GetY() >= 2.0f, "量子化 AABB がメッシュ上端を含む");

			const std::string directory{ outDir };
			const std::string skeletonPath{ directory + "/selftest_skeleton.znasset" };
			const std::string meshPath{ directory + "/selftest_skinned.znasset" };
			const std::string clipPath{ directory + "/selftest_clip.znasset" };
			check(WriteSkeletonAssetFile(reinterpret_cast<const char8_t*>(skeletonPath.c_str()),
				Guid::Generate(), skeleton.data), "WriteSkeletonAssetFile");
			check(WriteSkinnedMeshAssetFile(reinterpret_cast<const char8_t*>(meshPath.c_str()),
				writeMesh.skeletonGuid, writeMesh), "WriteSkinnedMeshAssetFile");
			if (!clips.empty())
			{
				check(WriteAnimClipAssetFile(reinterpret_cast<const char8_t*>(clipPath.c_str()),
					Guid::Generate(), clips[0]), "WriteAnimClipAssetFile");
			}

			SkeletonData skeletonBack{};
			check(ReadSkeletonAssetFile(reinterpret_cast<const char8_t*>(skeletonPath.c_str()), skeletonBack)
				&& skeletonBack.joints.size() == skeleton.data.joints.size(), "Skeleton 読み戻し");
			SkinnedRenderMeshData meshBack{};
			check(ReadSkinnedMeshAssetFile(reinterpret_cast<const char8_t*>(meshPath.c_str()), meshBack)
				&& meshBack.base.vertices.size() == writeMesh.base.vertices.size()
				&& meshBack.weights.size() == writeMesh.weights.size()
				&& meshBack.inverseBind == writeMesh.inverseBind, "SkinnedMesh 読み戻し");
			AnimClipData clipBack{};
			check(clips.empty() || (ReadAnimClipAssetFile(reinterpret_cast<const char8_t*>(clipPath.c_str()), clipBack)
				&& clipBack.frameCount == clips[0].frameCount
				&& clipBack.rootMotion.size() == clips[0].rootMotion.size()), "AnimClip 読み戻し");

			// --- import artifact(ImportedMeshGeometry blob)の往復(新 import 経路の契約)---
			const std::vector<std::byte> geoBlob{ BuildImportedSkinnedMeshGeometry(writeMesh) };
			SkinnedRenderMeshData geoBack{};
			check(ParseImportedSkinnedMeshGeometry(
					Span<const std::byte>{ geoBlob.data(), geoBlob.size() }, geoBack)
				&& geoBack.base.vertices.size() == writeMesh.base.vertices.size()
				&& geoBack.weights.size() == writeMesh.weights.size()
				&& geoBack.inverseBind == writeMesh.inverseBind
				&& !geoBack.skeletonGuid.IsValid(), "ImportedSkinnedMeshGeometry 往復(skeletonGuid は codec 外)");
		}

		ufbx_free_scene(scene);
		FbxLog(0, "[selftest-skin] %s(failures=%d)\n", failures == 0 ? "PASS" : "FAIL", failures);
		return failures == 0 ? 0 : 11;
	}
}
