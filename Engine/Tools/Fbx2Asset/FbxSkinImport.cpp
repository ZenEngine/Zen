// FBX スキン/スケルトン/クリップ抽出。
//
// 空間の導出(ここが唯一の真実):
//   v_file  = control point(FBX 単位・ジオメトリ空間)
//   v_mesh  = unitScale · geo · v_file           … 焼いた頂点(m・ノードローカル+ピボット補正)
//   古典スキン式(シーングローバル・FBX 単位):
//     v(t) = Σ w_j · L_j(t) · L_j(bind)⁻¹ · M(bind) · geo · v_file
//   ここで L_j = joint グローバル、M(bind) = クラスタの TransformMatrix(メッシュのバインド時グローバル)。
//   ランタイムは jointModel_j = Meters(L_j(t))(=平行移動のみ m 化)を palette に使う。
//   頂点には既に geo が焼かれている(v_mesh = U·geo·v_file)ため、
//     inverseBind_j = Meters(L_j(bind)⁻¹ · M(bind))   ※ geo を含めると二重適用になる
//   とすれば palette_j · v_mesh = Meters(L(t)·L(bind)⁻¹·M(bind))·U·geo·v_file
//                                = U · L(t)·L(bind)⁻¹·M(bind)·geo·v_file = Meters(古典式) ✓
//   = **シーングローバル(m)のバインド配置**に一致する。
//   → スキンエンティティの transform は identity 契約(scene.json の skinned ノードは identity)。
#include "FbxSkinImport.h"
#include <ZnMeshCook/ImportedMeshGeometry.h>
#include "FbxImport.h"
#include <ZnMesh/MeshDescriptor.h>
#include <ZnMesh/MeshDescriptorCodec.h>
#include <ZnCore/AssertionMacros.h>

#if ZEN_WITH_FBXSDK
#include <fbxsdk.h>
#endif

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <string>
#include <unordered_set>

namespace zen
{
#if ZEN_WITH_FBXSDK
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
		[[nodiscard]] Quat QConjugate(const Quat& q) noexcept { return Quat{ -q.x, -q.y, -q.z, q.w }; }
		[[nodiscard]] Quat QNormalize(const Quat& q) noexcept
		{
			const float length{ std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w) };
			if (length < 1e-8f)
			{
				return Quat{ 0.0f, 0.0f, 0.0f, 1.0f };
			}
			return Quat{ q.x / length, q.y / length, q.z / length, q.w / length };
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

		[[nodiscard]] Quat ToQuat(const fbxsdk::FbxQuaternion& q) noexcept
		{
			return Quat{ static_cast<float>(q[0]), static_cast<float>(q[1]),
				static_cast<float>(q[2]), static_cast<float>(q[3]) };
		}

		/**
		* FbxAMatrix(行ベクトル規約 v' = v·M)→ 列ベクトル規約の row-major 3x4。
		* out の row i = (M[0][i], M[1][i], M[2][i], M[3][i]·translationScale)。
		* 平行移動だけ m 化 = Meters(M)(一様 unitScale は線形部と可換)。
		*/
		void StoreAffine3x4(const fbxsdk::FbxAMatrix& m, const double translationScale, float* const out12) noexcept
		{
			for (int row = 0; row < 3; ++row)
			{
				out12[row * 4 + 0] = static_cast<float>(m.Get(0, row));
				out12[row * 4 + 1] = static_cast<float>(m.Get(1, row));
				out12[row * 4 + 2] = static_cast<float>(m.Get(2, row));
				out12[row * 4 + 3] = static_cast<float>(m.Get(3, row) * translationScale);
			}
		}

		[[nodiscard]] fbxsdk::FbxAMatrix GeometricOffsetOf(fbxsdk::FbxNode* node)
		{
			return fbxsdk::FbxAMatrix{
				node->GetGeometricTranslation(fbxsdk::FbxNode::eSourcePivot),
				node->GetGeometricRotation(fbxsdk::FbxNode::eSourcePivot),
				node->GetGeometricScaling(fbxsdk::FbxNode::eSourcePivot) };
		}

		/**
		* canonical path("骨格トップ/…/自分")。集合内(=骨格として採用したノード)の連なりだけを
		* 遡って連結する — 骨格の**上**にある非骨格プレフィックス(メッシュノード/Armature null 等)は
		* 含めない。これによりメッシュ入り FBX とアニメ専用 FBX(AnimSequence エクスポート)の
		* エクスポート階層差があっても、同じ骨格なら同じ pathHash になる。
		*/
		[[nodiscard]] std::string NodeCanonicalPath(fbxsdk::FbxNode* node,
			const std::unordered_set<fbxsdk::FbxNode*>& jointSet)
		{
			std::vector<const char*> names{};
			for (fbxsdk::FbxNode* n{ node }; n != nullptr && jointSet.contains(n); n = n->GetParent())
			{
				names.push_back(n->GetName() != nullptr ? n->GetName() : "");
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
		void ForEachSkinCluster(fbxsdk::FbxScene* scene, TVisitor&& visitor)
		{
			const int meshCount{ scene->GetSrcObjectCount<fbxsdk::FbxMesh>() };
			for (int meshIndex = 0; meshIndex < meshCount; ++meshIndex)
			{
				fbxsdk::FbxMesh* mesh{ scene->GetSrcObject<fbxsdk::FbxMesh>(meshIndex) };
				const int skinCount{ mesh->GetDeformerCount(fbxsdk::FbxDeformer::eSkin) };
				for (int skinIndex = 0; skinIndex < skinCount; ++skinIndex)
				{
					auto* skin{ static_cast<fbxsdk::FbxSkin*>(mesh->GetDeformer(skinIndex, fbxsdk::FbxDeformer::eSkin)) };
					const int clusterCount{ skin->GetClusterCount() };
					for (int clusterIndex = 0; clusterIndex < clusterCount; ++clusterIndex)
					{
						fbxsdk::FbxCluster* cluster{ skin->GetCluster(clusterIndex) };
						if (cluster != nullptr && cluster->GetLink() != nullptr)
						{
							visitor(mesh, cluster);
						}
					}
				}
			}
		}

		/** joint 集合を親→子順(DFS)で並べる。 */
		void CollectJointsInOrder(fbxsdk::FbxNode* node, const std::unordered_set<fbxsdk::FbxNode*>& jointSet,
			std::vector<fbxsdk::FbxNode*>& outOrdered)
		{
			if (node == nullptr)
			{
				return;
			}
			if (jointSet.contains(node))
			{
				outOrdered.push_back(node);
			}
			for (int childIndex = 0; childIndex < node->GetChildCount(); ++childIndex)
			{
				CollectJointsInOrder(node->GetChild(childIndex), jointSet, outOrdered);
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
	}

	bool BuildFbxSceneSkeleton(fbxsdk::FbxScene* scene, const double metersPerFbxUnit, FbxSceneSkeleton& out)
	{
		out = FbxSceneSkeleton{};

		// 1) クラスタ link とその bind グローバルを収集。
		std::unordered_map<fbxsdk::FbxNode*, fbxsdk::FbxAMatrix> linkBind{};
		ForEachSkinCluster(scene, [&](fbxsdk::FbxMesh* /*mesh*/, fbxsdk::FbxCluster* cluster)
		{
			fbxsdk::FbxAMatrix bind{};
			cluster->GetTransformLinkMatrix(bind);
			linkBind.try_emplace(cluster->GetLink(), bind); // 先勝ち(複数メッシュで同 link の bind は一致が前提)
		});

		// 2) joint 集合(+祖先。シーン root 除く)を作り、DFS(親→子順)で並べる。
		// スキンが無い FBX(AnimSequence の単体エクスポート=骨+カーブのみ)は eSkeleton
		// 属性ノードから構築する(bind = rest pose)。canonical path の規約は同一なので、
		// 同じ骨格ヒエラルキーならメッシュ FBX 由来の skeleton と pathHash が一致する。
		std::unordered_set<fbxsdk::FbxNode*> jointSet{};
		if (!linkBind.empty())
		{
			for (const auto& [link, bind] : linkBind)
			{
				for (fbxsdk::FbxNode* n{ link }; n != nullptr && n->GetParent() != nullptr; n = n->GetParent())
				{
					jointSet.insert(n);
				}
			}
		}
		else
		{
			const int nodeCount{ scene->GetSrcObjectCount<fbxsdk::FbxNode>() };
			for (int nodeIndex = 0; nodeIndex < nodeCount; ++nodeIndex)
			{
				fbxsdk::FbxNode* node{ scene->GetSrcObject<fbxsdk::FbxNode>(nodeIndex) };
				if (node == nullptr || node->GetNodeAttribute() == nullptr
					|| node->GetNodeAttribute()->GetAttributeType() != fbxsdk::FbxNodeAttribute::eSkeleton)
				{
					continue;
				}
				for (fbxsdk::FbxNode* n{ node }; n != nullptr && n->GetParent() != nullptr; n = n->GetParent())
				{
					jointSet.insert(n);
				}
			}
			if (jointSet.empty())
			{
				return false; // スキンも骨格ノードも無い
			}
			std::printf("[skin] スキンクラスタ無し → eSkeleton ノード %zu 個から骨格を構築します(アニメ専用 FBX)\n",
				jointSet.size());
		}

		// 2.5) 骨格の**上**の非骨格プレフィックス(メッシュノード/Armature null 等)を除外する。
		// アンカー(クラスタ link or eSkeleton 属性)の最上位より上にあるノードは骨格の一部ではない —
		// 残すとエクスポート階層(メッシュ入り vs アニメ専用)で canonical path の頭が変わり、
		// 同じ骨格なのに pathHash が全滅する。除外ノードの transform は root joint の bind local へ
		// 自然に畳み込まれる(親不在時は bind グローバルをそのまま local とするため)。
		// アンカー**間**の非アンカー中間ノード(グループ null 等)は残す(親子 transform 連鎖の一部)。
		{
			const auto isAnchor{ [&](fbxsdk::FbxNode* n)
			{
				return linkBind.contains(n)
					|| (n->GetNodeAttribute() != nullptr
						&& n->GetNodeAttribute()->GetAttributeType() == fbxsdk::FbxNodeAttribute::eSkeleton);
			} };
			std::unordered_set<fbxsdk::FbxNode*> kept{};
			for (fbxsdk::FbxNode* node : jointSet)
			{
				bool anchored{ isAnchor(node) };
				for (fbxsdk::FbxNode* n{ node->GetParent() }; !anchored && n != nullptr; n = n->GetParent())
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
				std::printf("[skin] 骨格外プレフィックスノード %zu 個を除外(canonical path は骨格トップ起点)\n",
					jointSet.size() - kept.size());
				jointSet = std::move(kept);
			}
			if (jointSet.empty())
			{
				return false;
			}
		}
		std::vector<fbxsdk::FbxNode*> ordered{};
		CollectJointsInOrder(scene->GetRootNode(), jointSet, ordered);

		// 3) joint テーブル構築(pathHash の重複/衝突は cook エラー)。
		std::unordered_map<uint64_t, std::string> hashToPath{};
		for (size_t i = 0; i < ordered.size(); ++i)
		{
			fbxsdk::FbxNode* node{ ordered[i] };
			const std::string path{ NodeCanonicalPath(node, jointSet) };
			const uint64_t pathHash{ HashJointPath(
				std::u8string_view{ reinterpret_cast<const char8_t*>(path.data()), path.size() }) };
			if (const auto it{ hashToPath.find(pathHash) }; it != hashToPath.end())
			{
				std::printf("[error] joint path が重複/衝突しています: '%s' vs '%s'(FBX 内の同名兄弟ノードを改名してください)\n",
					path.c_str(), it->second.c_str());
				return false;
			}
			hashToPath.emplace(pathHash, path);

			// bind グローバル(クラスタ無し祖先は rest pose で近似)。
			const auto bindIt{ linkBind.find(node) };
			const fbxsdk::FbxAMatrix bindGlobal{ bindIt != linkBind.end()
				? bindIt->second : node->EvaluateGlobalTransform() };

			// 親 = 集合内の最近祖先(祖先は全て集合に入れたので直接の親)。
			int32_t parentIndex{ -1 };
			fbxsdk::FbxAMatrix parentBind{};
			parentBind.SetIdentity();
			if (fbxsdk::FbxNode* parent{ node->GetParent() }; parent != nullptr && out.nodeToJoint.contains(parent))
			{
				parentIndex = out.nodeToJoint.at(parent);
				const auto parentBindIt{ linkBind.find(parent) };
				parentBind = parentBindIt != linkBind.end()
					? parentBindIt->second : parent->EvaluateGlobalTransform();
			}
			const fbxsdk::FbxAMatrix bindLocal{ parentBind.Inverse() * bindGlobal };

			SkeletonJointData joint{};
			joint.pathHash = pathHash;
			joint.parentIndex = parentIndex;
			const fbxsdk::FbxVector4 t{ bindLocal.GetT() };
			joint.bindTranslation = Vector3f{
				static_cast<float>(t[0] * metersPerFbxUnit),
				static_cast<float>(t[1] * metersPerFbxUnit),
				static_cast<float>(t[2] * metersPerFbxUnit) };
			const fbxsdk::FbxQuaternion q{ bindLocal.GetQ() };
			joint.bindRotation = Quaternion{ static_cast<float>(q[0]), static_cast<float>(q[1]),
				static_cast<float>(q[2]), static_cast<float>(q[3]) };
			const fbxsdk::FbxVector4 s{ bindLocal.GetS() };
			joint.bindScale = Vector3f{ static_cast<float>(s[0]), static_cast<float>(s[1]), static_cast<float>(s[2]) };
			joint.name = String{ AsUtf8(node->GetName() != nullptr ? node->GetName() : "") };

			out.nodeToJoint.emplace(node, static_cast<int32_t>(i));
			out.jointNodes.push_back(node);
			out.jointPaths.push_back(path);
			out.data.joints.push_back(std::move(joint));
		}
		return true;
	}

	bool ExtractFbxNodeSkin(fbxsdk::FbxNode* node, const FbxSceneSkeleton& skeleton,
		const double metersPerFbxUnit, MeshDescriptor& outMesh, FbxNodeSkinData& out)
	{
		out = FbxNodeSkinData{};
		fbxsdk::FbxMesh* mesh{ node->GetMesh() };
		if (mesh == nullptr || mesh->GetDeformerCount(fbxsdk::FbxDeformer::eSkin) == 0)
		{
			return false;
		}
		const int controlPointCount{ mesh->GetControlPointsCount() };
		if (controlPointCount <= 0)
		{
			return false;
		}
		ZEN_EXPECTS(!outMesh.HasSkin()); // 1 descriptor = 1 ノード。skin joint 列は一度だけ書く

		// control point ごとの (skeleton joint, weight) 蓄積。
		std::vector<std::vector<std::pair<int32_t, double>>> influences(static_cast<size_t>(controlPointCount));
		std::unordered_map<int32_t, uint16_t> skeletonToSkin{}; // skeleton joint → skin-local index
		fbxsdk::FbxAMatrix meshBind{};
		bool haveMeshBind{ false };

		const int skinCount{ mesh->GetDeformerCount(fbxsdk::FbxDeformer::eSkin) };
		for (int skinIndex = 0; skinIndex < skinCount; ++skinIndex)
		{
			auto* skin{ static_cast<fbxsdk::FbxSkin*>(mesh->GetDeformer(skinIndex, fbxsdk::FbxDeformer::eSkin)) };
			for (int clusterIndex = 0; clusterIndex < skin->GetClusterCount(); ++clusterIndex)
			{
				fbxsdk::FbxCluster* cluster{ skin->GetCluster(clusterIndex) };
				if (cluster == nullptr || cluster->GetLink() == nullptr)
				{
					continue;
				}
				const auto jointIt{ skeleton.nodeToJoint.find(cluster->GetLink()) };
				if (jointIt == skeleton.nodeToJoint.end())
				{
					continue; // BuildFbxSceneSkeleton が拾えなかった link(通常起きない)
				}
				if (!haveMeshBind)
				{
					cluster->GetTransformMatrix(meshBind);
					haveMeshBind = true;
				}
				const int32_t skeletonJoint{ jointIt->second };
				skeletonToSkin.try_emplace(skeletonJoint, static_cast<uint16_t>(skeletonToSkin.size()));

				const int indexCount{ cluster->GetControlPointIndicesCount() };
				const int* indices{ cluster->GetControlPointIndices() };
				const double* weights{ cluster->GetControlPointWeights() };
				for (int k = 0; k < indexCount; ++k)
				{
					const int controlPoint{ indices[k] };
					if (controlPoint >= 0 && controlPoint < controlPointCount && weights[k] > 0.0)
					{
						influences[static_cast<size_t>(controlPoint)].emplace_back(skeletonJoint, weights[k]);
					}
				}
			}
		}
		if (skeletonToSkin.empty())
		{
			return false;
		}
		if (!haveMeshBind)
		{
			meshBind = node->EvaluateGlobalTransform();
		}

		// skin-local テーブル(skin index 順に並べ直す)。
		out.skinJointToSkeleton.resize(skeletonToSkin.size());
		for (const auto& [skeletonJoint, skinIndex] : skeletonToSkin)
		{
			out.skinJointToSkeleton[skinIndex] = skeletonJoint;
		}

		// skin joint 列 → MeshDescriptor。inverse bind = Meters(L_j(bind)⁻¹ · M(bind))
		// (冒頭の導出コメント参照。geo は頂点に焼き込み済み)。jointBounds はここでは測らない
		// (cook が descriptor の inverseBind と point 位置から joint ローカル距離として求める)。
		for (size_t skinIndex = 0; skinIndex < out.skinJointToSkeleton.size(); ++skinIndex)
		{
			const int32_t skeletonJoint{ out.skinJointToSkeleton[skinIndex] };
			fbxsdk::FbxNode* link{ skeleton.jointNodes[static_cast<size_t>(skeletonJoint)] };
			// bind = スケルトン構築と同じソース(クラスタ TransformLink)。ここでは再取得せず
			// EvaluateGlobalTransform とズレないよう、クラスタから引けるものはクラスタ優先で再収集する。
			fbxsdk::FbxAMatrix linkBindGlobal{ link->EvaluateGlobalTransform() };
			for (int skinIndex2 = 0; skinIndex2 < skinCount; ++skinIndex2)
			{
				auto* skin{ static_cast<fbxsdk::FbxSkin*>(mesh->GetDeformer(skinIndex2, fbxsdk::FbxDeformer::eSkin)) };
				for (int clusterIndex = 0; clusterIndex < skin->GetClusterCount(); ++clusterIndex)
				{
					fbxsdk::FbxCluster* cluster{ skin->GetCluster(clusterIndex) };
					if (cluster != nullptr && cluster->GetLink() == link)
					{
						cluster->GetTransformLinkMatrix(linkBindGlobal);
					}
				}
			}
			float inverseBind[12]{};
			StoreAffine3x4(linkBindGlobal.Inverse() * meshBind, metersPerFbxUnit, inverseBind);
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
			std::printf("[warn] '%s': ウェイト未指定の point %zu 個(cook が skin joint 0 へ全振り)\n",
				node->GetName(), unweightedCount);
		}
		if (truncatedCount > 0)
		{
			std::printf("[warn] '%s': 影響数 %u 超の point %zu 個(上位 %u 本に切り詰め)\n",
				node->GetName(), kMaxMeshSkinInfluences, truncatedCount, kMaxMeshSkinInfluences);
		}
		return true;
	}

	void BakeFbxAnimClips(fbxsdk::FbxScene* scene, const FbxSceneSkeleton& skeleton,
		const double metersPerFbxUnit, std::vector<AnimClipData>& outClips, std::vector<std::string>& outClipNames)
	{
		outClips.clear();
		outClipNames.clear();
		constexpr double kBakeRate{ 30.0 };
		const size_t jointCount{ skeleton.data.joints.size() };

		const int stackCount{ scene->GetSrcObjectCount<fbxsdk::FbxAnimStack>() };
		for (int stackIndex = 0; stackIndex < stackCount; ++stackIndex)
		{
			fbxsdk::FbxAnimStack* stack{ scene->GetSrcObject<fbxsdk::FbxAnimStack>(stackIndex) };
			scene->SetCurrentAnimationStack(stack);
			const fbxsdk::FbxTimeSpan span{ stack->GetLocalTimeSpan() };
			const double startSeconds{ span.GetStart().GetSecondDouble() };
			const double durationSeconds{ span.GetDuration().GetSecondDouble() };
			if (durationSeconds <= 0.0)
			{
				continue;
			}
			const uint32_t frameCount{ static_cast<uint32_t>(std::lround(durationSeconds * kBakeRate)) + 1 };

			AnimClipData clip{};
			clip.frameRate = static_cast<float>(kBakeRate);
			clip.frameCount = frameCount;
			clip.duration = static_cast<float>(frameCount - 1) / clip.frameRate;
			clip.jointPathHashes.reserve(jointCount);
			for (const SkeletonJointData& joint : skeleton.data.joints)
			{
				clip.jointPathHashes.push_back(joint.pathHash);
			}
			clip.rotations.resize(static_cast<size_t>(frameCount) * jointCount * 4);
			clip.translations.resize(static_cast<size_t>(frameCount) * jointCount * 3);
			clip.scales.resize(static_cast<size_t>(frameCount) * jointCount);

			bool nonUniformWarned{ false };
			for (uint32_t frame = 0; frame < frameCount; ++frame)
			{
				fbxsdk::FbxTime time{};
				time.SetSecondDouble(startSeconds + static_cast<double>(frame) / kBakeRate);

				// グローバルを取り、集合内の親との相対で local 化する(joint 間に非 joint ノードが
				// 挟まる構成でも EvaluateLocalTransform に依存しない=常に整合)。
				std::vector<fbxsdk::FbxAMatrix> globals(jointCount);
				for (size_t j = 0; j < jointCount; ++j)
				{
					globals[j] = skeleton.jointNodes[j]->EvaluateGlobalTransform(time);
				}
				for (size_t j = 0; j < jointCount; ++j)
				{
					const int32_t parent{ skeleton.data.joints[j].parentIndex };
					const fbxsdk::FbxAMatrix local{ parent >= 0
						? globals[static_cast<size_t>(parent)].Inverse() * globals[j] : globals[j] };
					const size_t sample{ static_cast<size_t>(frame) * jointCount + j };
					const fbxsdk::FbxQuaternion q{ local.GetQ() };
					clip.rotations[sample * 4 + 0] = static_cast<float>(q[0]);
					clip.rotations[sample * 4 + 1] = static_cast<float>(q[1]);
					clip.rotations[sample * 4 + 2] = static_cast<float>(q[2]);
					clip.rotations[sample * 4 + 3] = static_cast<float>(q[3]);
					const fbxsdk::FbxVector4 t{ local.GetT() };
					clip.translations[sample * 3 + 0] = static_cast<float>(t[0] * metersPerFbxUnit);
					clip.translations[sample * 3 + 1] = static_cast<float>(t[1] * metersPerFbxUnit);
					clip.translations[sample * 3 + 2] = static_cast<float>(t[2] * metersPerFbxUnit);
					const fbxsdk::FbxVector4 s{ local.GetS() };
					clip.scales[sample] = static_cast<float>((s[0] + s[1] + s[2]) / 3.0);
					if (!nonUniformWarned && (std::abs(s[0] - s[1]) > 0.02 * std::abs(s[0])
						|| std::abs(s[0] - s[2]) > 0.02 * std::abs(s[0])))
					{
						std::printf("[warn] clip '%s' joint '%s': 非一様スケールは v1 非対応(uniform 平均へ縮退)\n",
							stack->GetName(), skeleton.jointPaths[j].c_str());
						nonUniformWarned = true;
					}
				}
			}

			// ルートモーション in-place 化: 最初の root joint の水平移動+ヨーを rootMotion へ分離。
			int32_t rootJoint{ -1 };
			for (size_t j = 0; j < jointCount; ++j)
			{
				if (skeleton.data.joints[j].parentIndex < 0) { rootJoint = static_cast<int32_t>(j); break; }
			}
			if (rootJoint >= 0)
			{
				// 移動量の検出(水平 1cm / ヨー ~0.5° 以上で「ルートモーション有り」)。
				float maxHorizontal{ 0.0f };
				float maxYawDeviation{ 0.0f };
				const size_t sample0{ static_cast<size_t>(rootJoint) };
				const float baseX{ clip.translations[sample0 * 3 + 0] };
				const float baseZ{ clip.translations[sample0 * 3 + 2] };
				for (uint32_t frame = 0; frame < frameCount; ++frame)
				{
					const size_t sample{ static_cast<size_t>(frame) * jointCount + static_cast<size_t>(rootJoint) };
					const float dx{ clip.translations[sample * 3 + 0] - baseX };
					const float dz{ clip.translations[sample * 3 + 2] - baseZ };
					const float horizontal{ std::sqrt(dx * dx + dz * dz) };
					maxHorizontal = horizontal > maxHorizontal ? horizontal : maxHorizontal;
					const Quat q{ clip.rotations[sample * 4 + 0], clip.rotations[sample * 4 + 1],
						clip.rotations[sample * 4 + 2], clip.rotations[sample * 4 + 3] };
					const Quat yaw{ QNormalize(Quat{ 0.0f, q.y, 0.0f, q.w }) };
					const Quat yaw0{ [&] {
						const size_t s0{ static_cast<size_t>(rootJoint) };
						const Quat q0{ clip.rotations[s0 * 4 + 0], clip.rotations[s0 * 4 + 1],
							clip.rotations[s0 * 4 + 2], clip.rotations[s0 * 4 + 3] };
						return QNormalize(Quat{ 0.0f, q0.y, 0.0f, q0.w });
					}() };
					const Quat deltaYaw{ QMul(QConjugate(yaw0), yaw) };
					maxYawDeviation = std::abs(deltaYaw.y) > maxYawDeviation ? std::abs(deltaYaw.y) : maxYawDeviation;
				}
				if (maxHorizontal > 0.01f || maxYawDeviation > 0.005f)
				{
					clip.rootMotion.resize(frameCount);
					for (uint32_t frame = 0; frame < frameCount; ++frame)
					{
						const size_t sample{ static_cast<size_t>(frame) * jointCount + static_cast<size_t>(rootJoint) };
						Quat q{ clip.rotations[sample * 4 + 0], clip.rotations[sample * 4 + 1],
							clip.rotations[sample * 4 + 2], clip.rotations[sample * 4 + 3] };
						const Quat yaw{ QNormalize(Quat{ 0.0f, q.y, 0.0f, q.w }) };
						const Quat rest{ QMul(QConjugate(yaw), q) }; // q = yaw · rest

						AnimRootMotionKey& key{ clip.rootMotion[frame] };
						key.translationX = clip.translations[sample * 3 + 0];
						key.translationY = 0.0f;
						key.translationZ = clip.translations[sample * 3 + 2];
						key.rotationX = yaw.x; key.rotationY = yaw.y; key.rotationZ = yaw.z; key.rotationW = yaw.w;

						// ポーズ側からは水平移動+ヨーを除去(in-place)。
						clip.translations[sample * 3 + 0] = 0.0f;
						clip.translations[sample * 3 + 2] = 0.0f;
						clip.rotations[sample * 4 + 0] = rest.x;
						clip.rotations[sample * 4 + 1] = rest.y;
						clip.rotations[sample * 4 + 2] = rest.z;
						clip.rotations[sample * 4 + 3] = rest.w;
					}
					const AnimRootMotionKey& first{ clip.rootMotion.front() };
					const AnimRootMotionKey& last{ clip.rootMotion.back() };
					const float dx{ last.translationX - first.translationX };
					const float dz{ last.translationZ - first.translationZ };
					clip.averageLinearVelocity = clip.duration > 0.0f
						? std::sqrt(dx * dx + dz * dz) / clip.duration : 0.0f;
				}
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
						&& std::equal(clip.scales.begin(), clip.scales.begin() + jointCount,
							clip.scales.begin() + static_cast<size_t>(frame) * jointCount);
				}
				if (isStatic)
				{
					std::printf("[warn] clip '%s': 全 %u フレームが同一ポーズ(静止)です。"
						"ソース FBX にアニメーションカーブがありません(メッシュのみのエクスポート?)。"
						"アニメ付きで再エクスポートしてください\n",
						stack->GetName() != nullptr ? stack->GetName() : "clip", frameCount);
					std::fprintf(stderr, "[warn] clip '%s' は静止データ(カーブ無し)\n",
						stack->GetName() != nullptr ? stack->GetName() : "clip");
				}
			}

			outClips.push_back(std::move(clip));
			outClipNames.emplace_back(stack->GetName() != nullptr ? stack->GetName() : "clip");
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
	}

	int RunFbxSkinSelfTest(const char* outDir)
	{
		using namespace fbxsdk;
		FbxManager* manager{ FbxManager::Create() };
		FbxScene* scene{ FbxScene::Create(manager, "skinSelfTest") };

		// --- 骨格: pelvis(原点)→ spine(y=1)---
		FbxNode* pelvis{ FbxNode::Create(scene, "pelvis") };
		FbxNode* spine{ FbxNode::Create(scene, "spine") };
		{
			auto* pelvisAttr{ FbxSkeleton::Create(scene, "pelvisAttr") };
			pelvisAttr->SetSkeletonType(FbxSkeleton::eRoot);
			pelvis->SetNodeAttribute(pelvisAttr);
			auto* spineAttr{ FbxSkeleton::Create(scene, "spineAttr") };
			spineAttr->SetSkeletonType(FbxSkeleton::eLimbNode);
			spine->SetNodeAttribute(spineAttr);
			spine->LclTranslation.Set(FbxDouble3{ 0.0, 1.0, 0.0 });
			scene->GetRootNode()->AddChild(pelvis);
			pelvis->AddChild(spine);
		}

		// --- メッシュ: 高さ 0..2 の四角柱(8 頂点・側面 4 面)。下半分=pelvis、上半分=spine ---
		FbxNode* body{ FbxNode::Create(scene, "body") };
		FbxMesh* mesh{ FbxMesh::Create(scene, "bodyMesh") };
		{
			const FbxVector4 points[8]{
				{ -0.2, 0.0, -0.2 }, { 0.2, 0.0, -0.2 }, { 0.2, 0.0, 0.2 }, { -0.2, 0.0, 0.2 },
				{ -0.2, 2.0, -0.2 }, { 0.2, 2.0, -0.2 }, { 0.2, 2.0, 0.2 }, { -0.2, 2.0, 0.2 } };
			mesh->InitControlPoints(8);
			for (int i = 0; i < 8; ++i)
			{
				mesh->SetControlPointAt(points[i], i);
			}
			const int quads[4][4]{ { 0, 1, 5, 4 }, { 1, 2, 6, 5 }, { 2, 3, 7, 6 }, { 3, 0, 4, 7 } };
			for (const auto& quad : quads)
			{
				mesh->BeginPolygon();
				for (const int index : quad) { mesh->AddPolygon(index); }
				mesh->EndPolygon();
			}
			body->SetNodeAttribute(mesh);
			scene->GetRootNode()->AddChild(body);
		}

		// --- スキン: 下 4 頂点=pelvis 100%、上 4 頂点=spine 100% ---
		{
			auto* skin{ FbxSkin::Create(scene, "skin") };
			auto* clusterPelvis{ FbxCluster::Create(scene, "clusterPelvis") };
			clusterPelvis->SetLink(pelvis);
			clusterPelvis->SetLinkMode(FbxCluster::eNormalize);
			auto* clusterSpine{ FbxCluster::Create(scene, "clusterSpine") };
			clusterSpine->SetLink(spine);
			clusterSpine->SetLinkMode(FbxCluster::eNormalize);
			for (int i = 0; i < 4; ++i)
			{
				clusterPelvis->AddControlPointIndex(i, 1.0);
				clusterSpine->AddControlPointIndex(i + 4, 1.0);
			}
			const FbxAMatrix meshBind{ body->EvaluateGlobalTransform() };
			clusterPelvis->SetTransformMatrix(meshBind);
			clusterSpine->SetTransformMatrix(meshBind);
			clusterPelvis->SetTransformLinkMatrix(pelvis->EvaluateGlobalTransform());
			clusterSpine->SetTransformLinkMatrix(spine->EvaluateGlobalTransform());
			skin->AddCluster(clusterPelvis);
			skin->AddCluster(clusterSpine);
			mesh->AddDeformer(skin);
		}

		// --- ブレンドシェイプ: チャンネル "puff" 1 本(上面 4 頂点を X へ +0.1)---
		{
			auto* blendShape{ FbxBlendShape::Create(scene, "blend") };
			auto* channel{ FbxBlendShapeChannel::Create(scene, "puff") };
			auto* shape{ FbxShape::Create(scene, "puffShape") };
			shape->InitControlPoints(8);
			for (int i = 0; i < 8; ++i)
			{
				FbxVector4 p{ mesh->GetControlPointAt(i) };
				if (i >= 4) { p[0] += 0.1; }
				shape->SetControlPointAt(p, i);
			}
			channel->AddTargetShape(shape);
			blendShape->AddBlendShapeChannel(channel);
			mesh->AddDeformer(blendShape);
		}

		// --- クリップ: 1 秒。pelvis が X へ 1m 移動(ルートモーション)+ spine が X 軸 90° 曲げ ---
		{
			auto* stack{ FbxAnimStack::Create(scene, "testclip") };
			auto* layer{ FbxAnimLayer::Create(scene, "base") };
			stack->AddMember(layer);
			FbxTime end{};
			end.SetSecondDouble(1.0);
			FbxTimeSpan span{ FBXSDK_TIME_ZERO, end };
			stack->SetLocalTimeSpan(span);

			const auto addKeys{ [&](FbxPropertyT<FbxDouble3>& property, const char* component,
				double value0, double value1)
			{
				FbxAnimCurve* curve{ property.GetCurve(layer, component, true) };
				curve->KeyModifyBegin();
				FbxTime t0{};
				t0.SetSecondDouble(0.0);
				const int k0{ curve->KeyAdd(t0) };
				curve->KeySetValue(k0, static_cast<float>(value0));
				curve->KeySetInterpolation(k0, FbxAnimCurveDef::eInterpolationLinear);
				const int k1{ curve->KeyAdd(end) };
				curve->KeySetValue(k1, static_cast<float>(value1));
				curve->KeySetInterpolation(k1, FbxAnimCurveDef::eInterpolationLinear);
				curve->KeyModifyEnd();
			} };
			addKeys(pelvis->LclTranslation, FBXSDK_CURVENODE_COMPONENT_X, 0.0, 1.0);
			addKeys(spine->LclRotation, FBXSDK_CURVENODE_COMPONENT_X, 0.0, 90.0);
			scene->SetCurrentAnimationStack(stack);
		}

		// --- 本番と同じ経路 ---
		int failures{ 0 };
		const auto check{ [&failures](const bool condition, const char* what)
		{
			if (!condition)
			{
				std::printf("[selftest-skin][FAIL] %s\n", what);
				++failures;
			}
		} };
		const double metersPerUnit{ 1.0 }; // 自己テストは m でオーサリング

		FbxSceneSkeleton skeleton{};
		check(BuildFbxSceneSkeleton(scene, metersPerUnit, skeleton), "BuildFbxSceneSkeleton");
		check(skeleton.data.joints.size() == 2, "joint 数 = 2");
		if (skeleton.data.joints.size() == 2)
		{
			check(skeleton.data.joints[0].parentIndex == -1 && skeleton.data.joints[1].parentIndex == 0,
				"親→子順(pelvis→spine)");
		}

		// descriptor = ジオメトリ + スキン(joint 列・point ウェイト)を 1 つに持つ。
		MeshDescriptor descriptor{};
		{
			FbxMeshImportOptions options{};
			const FbxAMatrix geo{ GeometricOffsetOf(body) };
			(void)AppendFbxMeshToMeshDescriptor(*mesh, descriptor, options, &geo);
		}
		FbxNodeSkinData nodeSkin{};
		check(ExtractFbxNodeSkin(body, skeleton, metersPerUnit, descriptor, nodeSkin), "ExtractFbxNodeSkin");
		check(nodeSkin.skinJointToSkeleton.size() == 2, "skin joint 数 = 2");
		check(descriptor.HasSkin() && descriptor.GetSkinJointCount() == 2, "descriptor に skin joint 2 本");
		std::vector<MeshValidationIssue> skinIssues{};
		check(descriptor.Validate(&skinIssues), "descriptor Validate(skin 込み)");
		for (const MeshValidationIssue& issue : skinIssues)
		{
			check(issue.code != MeshValidationCode::MissingSkinWeight, "全 point にウェイトあり");
		}

		// --- モーフターゲット(FbxBlendShape → descriptor)---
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

		std::vector<AnimClipData> clips{};
		std::vector<std::string> clipNames{};
		BakeFbxAnimClips(scene, skeleton, metersPerUnit, clips, clipNames);
		check(clips.size() == 1, "クリップ数 = 1");
		if (clips.size() == 1)
		{
			const AnimClipData& clip{ clips[0] };
			check(clip.frameCount == 31, "30Hz×1s = 31 フレーム");
			check(!clip.rootMotion.empty(), "ルートモーション抽出");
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
				// palette = Meters(L(bind)) ∘ invBind をウェイト合成して適用。
				float blended[3]{ 0.0f, 0.0f, 0.0f };
				for (int influence = 0; influence < 4; ++influence)
				{
					if (weight.weights[influence] == 0) { continue; }
					const float w{ static_cast<float>(weight.weights[influence]) / 65535.0f };
					const size_t skinJoint{ weight.joints[influence] };
					FbxNode* link{ skeleton.jointNodes[static_cast<size_t>(nodeSkin.skinJointToSkeleton[skinJoint])] };
					float jointModel[12]{};
					StoreAffine3x4(link->EvaluateGlobalTransform(), metersPerUnit, jointModel);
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

		manager->Destroy();
		std::printf("[selftest-skin] %s(failures=%d)\n", failures == 0 ? "PASS" : "FAIL", failures);
		return failures == 0 ? 0 : 11;
	}
#else
	bool BuildFbxSceneSkeleton(fbxsdk::FbxScene*, double, FbxSceneSkeleton&) { return false; }
	bool ExtractFbxNodeSkin(fbxsdk::FbxNode*, const FbxSceneSkeleton&, double, MeshDescriptor&, FbxNodeSkinData&) { return false; }
	void BakeFbxAnimClips(fbxsdk::FbxScene*, const FbxSceneSkeleton&, double,
		std::vector<AnimClipData>& outClips, std::vector<std::string>& outClipNames)
	{
		outClips.clear();
		outClipNames.clear();
	}
	void SweepSkinnedQuantBounds(const FbxSceneSkeleton&, const std::vector<AnimClipData>&,
		Span<const int32_t>, Span<const float>, float, Vector3f& outBoundsMin, Vector3f& outBoundsMax)
	{
		outBoundsMin = Vector3f{ -1.0f, -1.0f, -1.0f };
		outBoundsMax = Vector3f{ 1.0f, 1.0f, 1.0f };
	}
	int RunFbxSkinSelfTest(const char*) { return 11; }
#endif
}
