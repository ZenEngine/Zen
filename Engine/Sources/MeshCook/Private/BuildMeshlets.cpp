#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/MeshVertexPack.h>
#include "AggregateSimplify.h"
#include "QuadricSimplify.h"
#include <ZnCore/Hal/PlatformMisc.h>
#include <ZnCore/Memory/Memory.h>
#include <ZnCore/Misc/ThirdPartyWarnings.h>
#include <cstddef>
#include <iterator>
#include <utility>

#include <ZnMeshCook/ClusterPartition.h>

ZEN_THIRD_PARTY_INCLUDES_START
#include <meshoptimizer.h>
ZEN_THIRD_PARTY_INCLUDES_END

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <numeric>
#include <vector>

// クラスタ LOD DAG。クラスタ(メッシュレット)をグループ化 → グループ外部境界を固定して
// 簡約 → 再クラスタ化、を再帰し、各クラスタに「自分のグループの誤差球」と「親グループの誤差球」を
// 焼く(並列配列 meshletCullInfo。ランタイムが per-cluster に cut を選ぶ)。
//
// 出典: [Karis 2021] "A Deep Dive into Nanite Virtualized Geometry"(SIGGRAPH Advances)= DAG 構造・
// 境界固定簡約・誤差の単調蓄積と cut の原理 / meshoptimizer [Kapoulkine] の partitionClusters/
// simplifyWithAttributes/computeSphereBounds を構築部品に使用 / CEDEC 2025「中級グラフィックス入門
// ~メッシュシェーダを用いた効率的なメッシュレット描画~」スライド 87-97 = 同アルゴリズムの解説
// (グループ化→境界ロック→簡約→再分割、groupError = simplifyError + max(child)、cut 式)。
//
// **凍結契約**: StaticMeshMeshlet(32B)・可視リスト・instance レイアウトは変えない。DAG 情報は別配列。
// **Stage A(cook)は runtime 非変更**: LOD0 クラスタを先頭に連結して meshletLods[0] に載せるので、
// 現ランタイム(meshletLods で LOD 選択)は従来通り LOD0(最細)を全描画する。cullInfo は Stage B まで休眠。
namespace zen
{
	namespace
	{
		// meshoptimizer の内部確保(meshopt_Allocator)を Zen の Memory::Allocate(Tag::Mesh)へ向ける。
		// meshopt_setAllocator はプロセス全体の設定でスレッド非安全なので、この TU の静的初期化で 1 回だけ行う
		// (meshopt_* を呼ぶのはこの TU だけ。他 TU で使うようになったら Ensure 関数に格上げする)。
		const bool GMeshoptAllocatorInstalled{ []
		{
			meshopt_setAllocator(
				[](size_t size) -> void* { return Memory::Allocate(size, __STDCPP_DEFAULT_NEW_ALIGNMENT__, Memory::Tag::Mesh); },
				[](void* pointer) { Memory::Deallocate(pointer); });
			return true;
		}() };

		constexpr float kConeWeight{ 0.25f };
		constexpr uint32_t kMaxDagLevels{ 12 };        // 安全上限(幾何級数で通常はもっと早く収束)
		constexpr size_t kGroupTargetClusters{ 8 };    // 1 グループの目標クラスタ数(partitionClusters)
		constexpr uint32_t kGroupLockedBorderWeightMax{ 1u << 16 }; // MeshletBuildOptions::groupLockedBorderWeight の上限(重みの和が uint32 に収まる)
		constexpr float kSimplifyTargetRatio{ 0.5f };  // 1 段で三角形を目標半減
		// 1 段の簡約誤差(の増分)を「元の三角形の辺の長さ × これ」で頭打ちにする(Docs/Design/MeshletCookQuality.md §1)。属性(法線・UV)の
		// 誤差が大きいグループが細かい段を遠くまで引きずるのを抑える経験的な調整(切り替え距離の保証ではない。最終の誤差は子の累積 +
		// 増分で、投影はグループ球で割る)。0 で無効。
		constexpr float kSimplifyErrorEdgeLimit{ 1.0f };
		// クラスタ分割を Flex(最小 / 最大の三角形数と分割係数)にする(同 §2)。境界の大きいクラスタを min 以上なら分ける = 球が小さくなる。
		constexpr bool kClusterFlex{ false };
		constexpr size_t kMeshletMinTriangles{ kMeshletMaxTriangles / 3 };
		constexpr float kMeshletSplitFactor{ 2.0f };
		// クラスタ分割を空間分割(`meshopt_buildMeshletsSpatial` = SAH + 埋まり具合の費用の再帰二分割。nv_cluster_builder 由来)にする
		// (同 §10)。同じ三角形数で差分画素 −28% だが、クラスタ +12%・予約 +32% でカリング +0.5 ms(木の経路でも)= 既定は従来のまま(ユーザー判断待ち)。
		// 最小 96 / fill 0.5(sp1)と 112 / 1.0(sp2)でクラスタ数は変わらない(小さいサブメッシュの端数が支配的)。
		constexpr bool kClusterSpatial{ false };
		constexpr size_t kSpatialMinTriangles{ kMeshletMaxTriangles * 7 / 8 };
		constexpr float kSpatialFillWeight{ 1.0f };
		// 簡約が目標に届かないグループを sloppy 簡約(位置だけ・頂点の格子併合)で目標まで落とす(同 §3。切り替えは
		// MeshletBuildOptions::sloppyFallback)。誤差は ×2(見た目の劣化ぶん)。
		constexpr float kSloppyErrorFactor{ 2.0f };
		// グループ誤差の積み方(Docs/Design/MeshletCookQuality.md §7)。false = 子の最大 + 今回の増分(従来)、true = max(子の最大, 今回の増分)。
		// どちらも親 ≥ 子(単調)で、切り口の一意性は球の包含と共有値で保つ。max は「元の形からの累積の変形」の上界ではない。
		constexpr bool kGroupErrorMax{ false };
		// LOD 判定用の段の誤差の出どころ(同 §7)。false = 簡約の返り値(属性込み。辺の上限で min)、true = 入力面と出力面の位置の標本距離
		// (両方向。属性は含まない。辺の上限は掛けない)。どちらも削除した部品の半径を下限にする。簡約の形は変わらない(誤差値だけ)。
		constexpr bool kLodErrorFromPositions{ false };
		// LOD 判定用の誤差を「その段の出力と、対応する LOD0 の面(子孫の三角形)との両方向の標本距離」にする(同 §7 E4)。段の増分を
		// 積まないので、平らな面が粗い段でも誤差が増えない。グループの誤差 = max(子の最大, この距離)。簡約の形は変わらない。
		constexpr bool kLodErrorFromLod0{ false };
		// meshoptimizer 1.3 の meshopt_SimplifyErrorClamped を簡約に付けるか(同 §7 E5)は MeshletBuildOptions::simplifyErrorClamped(既定 false)。
		// クラスタ内の頂点 / 三角形の並びを最適化する(同 §4。level 1 = 三角形の角を回してよい。per-primitive 値は頂点由来でない)。
		constexpr bool kOptimizeClusters{ false };
		constexpr int32_t kOptimizeClustersLevel{ 1 };
		// 集合体モード: 三角形数がこれ以下の連結成分を「葉要素」として統合簡約に回す(それ以上は幹/枝 = 通常簡約)。
		constexpr size_t kAggregateLeafMaxTriangles{ 12 };
		// 属性(法線+UV)考慮簡約の重みは MeshletBuildOptions の normal / uv0 / color / uv1AttributeWeight(既定 0.5 / 0.25 / 0.5 / 0.25。
		// BuildExtendedSimplifyAttributes が組む)。StaticMeshVertex は position(0) の後に normal+uv が連続 5 float(12)。
		constexpr size_t kBaseSimplifyAttributeCount{ 5 };
		// 尺度不変の重み付け(MeshletCookQuality.md §9 の 2): 属性の重みはグループの「平均辺長」に対する比率として掛ける。
		// 絶対単位(m)のままだと、三角形が cm 級の資産では属性誤差が幾何誤差を桁違いに上回り、資産の大きさや段で釣り合いが変わる。
		// 有効な重み = MeshletBuildOptions の重み × (平均辺長 / kAttributeWeightReferenceEdge)。基準辺長で従来と同じ値。
		constexpr float kAttributeWeightReferenceEdge{ 0.05f }; // Venice の LOD0 の典型的な辺長(1〜5 cm)。ここで従来の重みと一致
		constexpr float kAttributeWeightScaleMin{ 1.0e-3f };
		constexpr float kAttributeWeightScaleMax{ 1.0e3f };

		// グループの平均辺長(三角形の平均面積から。辺 ≈ sqrt(2 × 面積))に基づく属性の重みの係数。
		[[nodiscard]] float AttributeWeightScaleOf(const RenderMeshData& mesh, const std::vector<uint32_t>& indices, const bool enabled)
		{
			if (!enabled || indices.size() < 3)
			{
				return 1.0f;
			}
			double area{ 0.0 };
			for (size_t i = 0; i + 2 < indices.size(); i += 3)
			{
				const float* const a{ mesh.vertices[indices[i]].position };
				const float* const b{ mesh.vertices[indices[i + 1]].position };
				const float* const c{ mesh.vertices[indices[i + 2]].position };
				const double ux{ static_cast<double>(b[0]) - a[0] }, uy{ static_cast<double>(b[1]) - a[1] }, uz{ static_cast<double>(b[2]) - a[2] };
				const double vx{ static_cast<double>(c[0]) - a[0] }, vy{ static_cast<double>(c[1]) - a[1] }, vz{ static_cast<double>(c[2]) - a[2] };
				const double nx{ uy * vz - uz * vy }, ny{ uz * vx - ux * vz }, nz{ ux * vy - uy * vx };
				area += 0.5 * std::sqrt(nx * nx + ny * ny + nz * nz);
			}
			const double meanArea{ area / static_cast<double>(indices.size() / 3) };
			const double meanEdge{ std::sqrt(2.0 * meanArea) };
			return std::clamp(static_cast<float>(meanEdge / kAttributeWeightReferenceEdge), kAttributeWeightScaleMin, kAttributeWeightScaleMax);
		}

		[[nodiscard]] const float* PositionsOf(const RenderMeshData& mesh)
		{
			return &mesh.vertices[0].position[0];
		}

		/**
		* 簡約が見る頂点属性(meshopt_simplifyWithAttributes の入力)。追加の頂点属性を持たないメッシュは StaticMeshVertex の
		* 法線 + UV0(5 成分)を直接指す = 従来と同じ結果。持つメッシュは法線 + UV0 に色(4)/ UV1(2)を足した別配列
		* (VertexColorUv1.md §2.5)。継ぎ目(UV0 / 色 / UV1 の境界)は固定しない: またいで潰した分の属性の飛びが縮約の費用と段の誤差に入り
		* (重み付き・辺の上限あり)、不連続線のずれが段の誤差の下限に入る(MeshletBoundaryPricing.md D1 / D2 / D2')。
		*/
		struct SimplifyAttributeView final
		{
			const float* data{ nullptr };
			size_t stride{ 0 };
			const float* weights{ nullptr };
			size_t count{ 0 };
		};

		struct ExtendedSimplifyAttributes final
		{
			std::vector<float> values{};  // 頂点ごとに count 成分(追加の頂点属性を持たないメッシュは空 = StaticMeshVertex を直接指す)
			std::vector<float> weights{}; // 常に埋まる(法線 3・UV0 2・[色 4]・[UV1 2])。尺度不変の係数は掛けていない
		};

		// 重みは MeshletBuildOptions から作る(既定: 色は法線と同じ 0.5 = 0..1 の差がそのまま見た目の差、UV1 は UV0 と同じ 0.25)。
		[[nodiscard]] ExtendedSimplifyAttributes BuildExtendedSimplifyAttributes(const RenderMeshData& mesh, const MeshletBuildOptions& options)
		{
			ExtendedSimplifyAttributes out{};
			out.weights.assign(3, options.normalAttributeWeight);
			out.weights.insert(out.weights.end(), 2, options.uv0AttributeWeight);
			if (mesh.vertexAttributes.empty() || mesh.vertexAttributes.size() != mesh.vertices.size())
			{
				return out;
			}
			const bool color{ (mesh.vertexAttributeFlags & kMeshVertexAttributeColor0) != 0 };
			const bool uv1{ (mesh.vertexAttributeFlags & kMeshVertexAttributeUv1) != 0 };
			if (color)
			{
				out.weights.insert(out.weights.end(), 4, options.colorAttributeWeight);
			}
			if (uv1)
			{
				out.weights.insert(out.weights.end(), 2, options.uv1AttributeWeight);
			}
			out.values.reserve(mesh.vertices.size() * out.weights.size());
			for (size_t v = 0; v < mesh.vertices.size(); ++v)
			{
				const StaticMeshVertex& vertex{ mesh.vertices[v] };
				const StaticMeshVertexAttributes& attributes{ mesh.vertexAttributes[v] };
				out.values.insert(out.values.end(), { vertex.normal[0], vertex.normal[1], vertex.normal[2], vertex.uv[0], vertex.uv[1] });
				if (color)
				{
					for (const uint8_t channel : attributes.color0)
					{
						out.values.push_back(static_cast<float>(channel) / 255.0f);
					}
				}
				if (uv1)
				{
					out.values.insert(out.values.end(), { attributes.uv1[0], attributes.uv1[1] });
				}
			}
			return out;
		}

		// 呼ぶたびに作る(集合体モードは簡約中に頂点を足す = vertices の先頭アドレスが変わりうる)。
		[[nodiscard]] SimplifyAttributeView SimplifyAttributesOf(const RenderMeshData& mesh, const ExtendedSimplifyAttributes& extended)
		{
			if (!extended.values.empty())
			{
				return SimplifyAttributeView{ extended.values.data(), extended.weights.size() * sizeof(float),
					extended.weights.data(), extended.weights.size() };
			}
			return SimplifyAttributeView{ &mesh.vertices[0].normal[0], sizeof(StaticMeshVertex),
				extended.weights.data(), kBaseSimplifyAttributeCount };
		}

		// DAG 構築中のクラスタ表現(グローバル頂点 index 列 + 発行済みメッシュレット index + 自誤差)。
		struct WorkCluster final
		{
			std::vector<uint32_t> indices; // グローバル頂点 index(3/三角形)
			uint32_t meshletIndex;         // mesh.meshlets / mesh.meshletCullInfo への index(親の backfill 用)
			float error;                   // このクラスタの lodError
			// このクラスタが覆う LOD0 の三角形(index 列。kLodErrorFromLod0 の誤差の相手)。同じグループから出たクラスタは同じ列を共有。
			std::shared_ptr<const std::vector<uint32_t>> lod0{};
		};

		// 1 個の meshopt メッシュレットをフラット配列へ発行し、32B メッシュレット + cullInfo(親は TBD)を積む。
		// lodCenter/lodRadius = このクラスタの LOD バウンド球(LOD0=自身の球 / 粗レベル=グループ球)。
		[[nodiscard]] uint32_t EmitMeshlet(RenderMeshData& mesh,
			const meshopt_Meshlet& local, const unsigned int* localVertices, const unsigned char* localTriangles,
			const uint32_t materialSlot, const float lodCenter[3], const float lodRadius, const float lodError)
		{
			const meshopt_Bounds bounds{ meshopt_computeMeshletBounds(
				&localVertices[local.vertex_offset], &localTriangles[local.triangle_offset], local.triangle_count,
				PositionsOf(mesh), mesh.vertices.size(), sizeof(StaticMeshVertex)) };

			StaticMeshMeshlet out{};
			out.center[0] = bounds.center[0];
			out.center[1] = bounds.center[1];
			out.center[2] = bounds.center[2];
			out.radius = bounds.radius;
			out.coneAxisCutoff =
				static_cast<uint32_t>(static_cast<uint8_t>(bounds.cone_axis_s8[0]))
				| static_cast<uint32_t>(static_cast<uint8_t>(bounds.cone_axis_s8[1])) << 8
				| static_cast<uint32_t>(static_cast<uint8_t>(bounds.cone_axis_s8[2])) << 16
				| static_cast<uint32_t>(static_cast<uint8_t>(bounds.cone_cutoff_s8)) << 24;
			out.vertexOffset = static_cast<uint32_t>(mesh.meshletVertices.size());
			out.triangleOffset = static_cast<uint32_t>(mesh.meshletTriangles.size());
			const uint32_t slot{ std::min<uint32_t>(materialSlot, 0xFFFFu) };
			out.counts = local.vertex_count | local.triangle_count << 8 | slot << 16;

			mesh.meshletVertices.insert(mesh.meshletVertices.end(),
				localVertices + local.vertex_offset,
				localVertices + local.vertex_offset + local.vertex_count);
			for (uint32_t t = 0; t < local.triangle_count; ++t)
			{
				const unsigned char* tri{ &localTriangles[local.triangle_offset + static_cast<size_t>(t) * 3] };
				mesh.meshletTriangles.push_back(
					static_cast<uint32_t>(tri[0]) | static_cast<uint32_t>(tri[1]) << 8
					| static_cast<uint32_t>(tri[2]) << 16);
			}

			const uint32_t meshletIndex{ static_cast<uint32_t>(mesh.meshlets.size()) };
			mesh.meshlets.push_back(out);

			MeshletCullInfo info{};
			info.lodCenter[0] = lodCenter[0];
			info.lodCenter[1] = lodCenter[1];
			info.lodCenter[2] = lodCenter[2];
			info.lodRadius = lodRadius;
			info.lodError = lodError;
			info.parentError = FLT_MAX; // 親を持たない(= 最粗)クラスタは常に「親は粗すぎる」で cut される
			mesh.meshletCullInfo.push_back(info);
			return meshletIndex;
		}

		// meshopt メッシュレットのグローバル三角形 index 列を取り出す(次レベルのグループ化/簡約の入力)。
		[[nodiscard]] std::vector<uint32_t> ExtractIndices(
			const meshopt_Meshlet& local, const unsigned int* localVertices, const unsigned char* localTriangles)
		{
			std::vector<uint32_t> out;
			out.reserve(static_cast<size_t>(local.triangle_count) * 3);
			for (uint32_t t = 0; t < local.triangle_count; ++t)
			{
				for (uint32_t c = 0; c < 3; ++c)
				{
					const unsigned char localVertex{ localTriangles[local.triangle_offset + static_cast<size_t>(t) * 3 + c] };
					out.push_back(localVertices[local.vertex_offset + localVertex]);
				}
			}
			return out;
		}

		// クラスタ分割を空間分割にするか(MeshletBuildOptions::clusterPartitioning。Default = 定数 kClusterSpatial。Flex の定数が true なら Flex が優先)。
		[[nodiscard]] bool UseSpatialClusters(const MeshletBuildOptions& options)
		{
			switch (options.clusterPartitioning)
			{
			case MeshletClusterPartitioning::Greedy:
				return false;
			case MeshletClusterPartitioning::Spatial:
				return true;
			default:
				return kClusterSpatial;
			}
		}

		// 診断: 発行した 1 クラスタを段の表へ足す(三角形 / 一意頂点のヒストグラムと葉の停止理由。MeshletCookQuality.md §12)。
		void TallyEmittedCluster(MeshletBuildLevelDiagnostics& diag, const uint32_t triangleCount, const uint32_t vertexCount)
		{
			constexpr uint32_t kBins{ MeshletBuildLevelDiagnostics::kHistogramBins };
			constexpr uint32_t kWidth{ MeshletBuildLevelDiagnostics::kHistogramBinWidth };
			++diag.clusters;
			diag.emittedTriangles += triangleCount;
			diag.emittedVertices += vertexCount;
			++diag.triangleHistogram[std::min(triangleCount / kWidth, kBins - 1u)];
			++diag.vertexHistogram[std::min(vertexCount / kWidth, kBins - 1u)];
			if (triangleCount >= MeshletBuildLevelDiagnostics::kTriangleBoundMinTriangles)
			{
				++diag.clustersTriangleBound;
			}
			else if (vertexCount >= MeshletBuildLevelDiagnostics::kVertexBoundMinVertices)
			{
				++diag.clustersVertexBound;
			}
			else
			{
				++diag.clustersPartial;
			}
		}

		// index 列をメッシュレット化して発行し、WorkCluster 群を返す。groupCenter!=nullptr なら lodBounds に
		// それを使う(粗レベル=グループ共有球)。nullptr は LOD0(各クラスタ自身の球)。
		// spatial = 空間分割(UseSpatialClusters)。diagnostics(null 可)= 発行したクラスタを足す段の表。
		[[nodiscard]] std::vector<WorkCluster> BuildAndEmit(RenderMeshData& mesh, const std::vector<uint32_t>& indices,
			const uint32_t materialSlot, const float* groupCenter, const float groupRadius, const float lodError,
			const bool spatial, MeshletBuildLevelDiagnostics* const diagnostics)
		{
			std::vector<WorkCluster> result;
			if (indices.size() < 3)
			{
				return result;
			}
			// Flex の最悪値: meshlets は min_triangles で数え、頂点 / 三角形の配列は index 数(meshoptimizer.h の buildMeshletsFlex)。
			const size_t maxMeshlets{ meshopt_buildMeshletsBound(indices.size(), kMeshletMaxVertices,
				kClusterFlex ? kMeshletMinTriangles : (spatial ? kSpatialMinTriangles : kMeshletMaxTriangles)) };
			std::vector<meshopt_Meshlet> localMeshlets(maxMeshlets);
			std::vector<uint32_t> localVertices(std::max(maxMeshlets * kMeshletMaxVertices, indices.size()));
			std::vector<unsigned char> localTriangles(std::max(maxMeshlets * kMeshletMaxTriangles * 3, indices.size()));

			const size_t meshletCount{ kClusterFlex
				? meshopt_buildMeshletsFlex(
					localMeshlets.data(), localVertices.data(), localTriangles.data(),
					indices.data(), indices.size(),
					PositionsOf(mesh), mesh.vertices.size(), sizeof(StaticMeshVertex),
					kMeshletMaxVertices, kMeshletMinTriangles, kMeshletMaxTriangles, kConeWeight, kMeshletSplitFactor)
				: spatial
				? meshopt_buildMeshletsSpatial(
					localMeshlets.data(), localVertices.data(), localTriangles.data(),
					indices.data(), indices.size(),
					PositionsOf(mesh), mesh.vertices.size(), sizeof(StaticMeshVertex),
					kMeshletMaxVertices, kSpatialMinTriangles, kMeshletMaxTriangles, kSpatialFillWeight)
				: meshopt_buildMeshlets(
					localMeshlets.data(), localVertices.data(), localTriangles.data(),
					indices.data(), indices.size(),
					PositionsOf(mesh), mesh.vertices.size(), sizeof(StaticMeshVertex),
					kMeshletMaxVertices, kMeshletMaxTriangles, kConeWeight) };

			for (size_t m = 0; m < meshletCount; ++m)
			{
				const meshopt_Meshlet& local{ localMeshlets[m] };
				if (kOptimizeClusters)
				{
					meshopt_optimizeMeshletLevel(&localVertices[local.vertex_offset], local.vertex_count,
						&localTriangles[local.triangle_offset], local.triangle_count, kOptimizeClustersLevel);
				}
				float lodCenter[3];
				float lodRadius;
				if (groupCenter != nullptr)
				{
					lodCenter[0] = groupCenter[0];
					lodCenter[1] = groupCenter[1];
					lodCenter[2] = groupCenter[2];
					lodRadius = groupRadius;
				}
				else
				{
					const meshopt_Bounds own{ meshopt_computeMeshletBounds(
						&localVertices[local.vertex_offset], &localTriangles[local.triangle_offset], local.triangle_count,
						PositionsOf(mesh), mesh.vertices.size(), sizeof(StaticMeshVertex)) };
					lodCenter[0] = own.center[0];
					lodCenter[1] = own.center[1];
					lodCenter[2] = own.center[2];
					lodRadius = own.radius;
				}
				const uint32_t meshletIndex{ EmitMeshlet(mesh, local, localVertices.data(), localTriangles.data(),
					materialSlot, lodCenter, lodRadius, lodError) };
				if (diagnostics != nullptr)
				{
					TallyEmittedCluster(*diagnostics, local.triangle_count, local.vertex_count);
				}
				result.push_back(WorkCluster{
					ExtractIndices(local, localVertices.data(), localTriangles.data()), meshletIndex, lodError });
			}
			return result;
		}

		// サブメッシュ境界で共有される頂点をロック(マテリアル境界に LOD 亀裂を開けない)。単一サブメッシュは空。
		// サブメッシュ境界(複数のサブメッシュが**同じ位置**を使う頂点)を全段で固定する。サブメッシュごとに別の DAG を
		// 積むので、固定しないと境界が両側で別々に動いてひび割れる。index の共有では判定しない: 取り込みの溶接は全属性一致の
		// ときだけなので、実アセットのマテリアル境界は UV や法線の違いで頂点が分かれていることが多い(同じ位置の複製を全部固定)。
		// 注: 分かれた境界は meshopt 1.2 の分類でも Locked になる(相方の複製が入力に無い継ぎ目)が、その内部の振る舞いに頼らない。
		[[nodiscard]] std::vector<unsigned char> BuildCrossSubmeshLock(const RenderMeshData& mesh,
			const std::vector<uint32_t>& positionRemap)
		{
			std::vector<unsigned char> lock;
			if (mesh.subMeshes.size() <= 1)
			{
				return lock;
			}
			std::vector<uint32_t> owner(mesh.vertices.size(), 0); // 位置の代表 → 0=未使用 / それ以外=サブメッシュ番号+1
			std::vector<unsigned char> shared(mesh.vertices.size(), 0);
			for (size_t s = 0; s < mesh.subMeshes.size(); ++s)
			{
				const uint32_t claim{ static_cast<uint32_t>(s) + 1 };
				const StaticMeshSubMesh& subMesh{ mesh.subMeshes[s] };
				for (uint32_t i = 0; i < subMesh.indexCount; ++i)
				{
					const uint32_t canonical{ positionRemap[mesh.indices[subMesh.firstIndex + i]] };
					if (owner[canonical] != 0 && owner[canonical] != claim)
					{
						shared[canonical] = 1;
					}
					owner[canonical] = claim;
				}
			}
			lock.assign(mesh.vertices.size(), 0);
			for (size_t v = 0; v < mesh.vertices.size(); ++v)
			{
				lock[v] = shared[positionRemap[v]] != 0 ? meshopt_SimplifyVertex_Lock : 0;
			}
			return lock;
		}

		// 簡約が見る継ぎ目の属性(UV0 と、vertexAttributeFlags が立っていれば色 / UV1)。法線だけの違い(硬いエッジ)は継ぎ目ではない。
		struct SeamAttributeView final
		{
			const RenderMeshData& mesh;
			bool color;
			bool uv1;

			explicit SeamAttributeView(const RenderMeshData& m)
				: mesh{ m }
				, color{ !m.vertexAttributes.empty() && m.vertexAttributes.size() == m.vertices.size() && (m.vertexAttributeFlags & kMeshVertexAttributeColor0) != 0 }
				, uv1{ !m.vertexAttributes.empty() && m.vertexAttributes.size() == m.vertices.size() && (m.vertexAttributeFlags & kMeshVertexAttributeUv1) != 0 }
			{
			}

			// 頂点 a と b の継ぎ目の属性が違う種類(kMeshDiscontinuity* の OR。0 = 同じ)。
			[[nodiscard]] uint32_t DifferingKinds(const uint32_t a, const uint32_t b) const
			{
				uint32_t kinds{ 0 };
				const StaticMeshVertex& va{ mesh.vertices[a] };
				const StaticMeshVertex& vb{ mesh.vertices[b] };
				if (va.uv[0] != vb.uv[0] || va.uv[1] != vb.uv[1])
				{
					kinds |= kMeshDiscontinuityUv0;
				}
				if (color || uv1)
				{
					const StaticMeshVertexAttributes& aa{ mesh.vertexAttributes[a] };
					const StaticMeshVertexAttributes& ab{ mesh.vertexAttributes[b] };
					if (color && !std::equal(std::begin(aa.color0), std::end(aa.color0), std::begin(ab.color0)))
					{
						kinds |= kMeshDiscontinuityColor;
					}
					if (uv1 && (aa.uv1[0] != ab.uv1[0] || aa.uv1[1] != ab.uv1[1]))
					{
						kinds |= kMeshDiscontinuityUv1;
					}
				}
				return kinds;
			}
		};

		// 診断用(MeshletBoundaryPricing.md D13-1): 位置の代表ごとの「継ぎ目か」= 複製のうち UV0 / 色 / UV1 が代表と違うものがある(固定ではない。
		// 継ぎ目は値段づけで守る = D1 / D2')。
		[[nodiscard]] std::vector<unsigned char> BuildSeamPositions(const RenderMeshData& mesh, const std::vector<uint32_t>& positionRemap)
		{
			const SeamAttributeView attributes{ mesh };
			std::vector<unsigned char> seamOfCanonical(mesh.vertices.size(), 0);
			for (size_t v = 0; v < mesh.vertices.size(); ++v)
			{
				const uint32_t canonical{ positionRemap[v] };
				if (canonical != v && attributes.DifferingKinds(static_cast<uint32_t>(v), canonical) != 0)
				{
					seamOfCanonical[canonical] = 1;
				}
			}
			return seamOfCanonical;
		}

		// 簡約しても目標の三角形数に届かないとき、**隣と縁を共有しない部品**(位置でつながった塊のうち固定した頂点を
		// 1 つも持たないもの = グループの内側で閉じている)を小さい順に消して目標に近づける。消した部品の半径を誤差として返す
		// (遠くで小さい部品が消える = 正しい LOD)。meshopt の Prune は固定した頂点を見ずに部品を消す(隣と共有する縁ごと
		// 消えて穴になる)ので使わず、ここで固定を見て選ぶ。小さい部品が多いメッシュ(柵・装飾)が根まで縮むために要る。
		[[nodiscard]] float PruneFreeComponents(const RenderMeshData& mesh, const std::vector<uint32_t>& positionRemap,
			const std::vector<unsigned char>& lock, const size_t targetIndexCount, std::vector<uint32_t>& indices)
		{
			const size_t triangleCount{ indices.size() / 3 };
			// 位置の代表で union-find。
			std::vector<uint32_t> parent(mesh.vertices.size());
			for (const uint32_t vertex : indices)
			{
				parent[positionRemap[vertex]] = positionRemap[vertex];
			}
			const auto find = [&](uint32_t x)
			{
				while (parent[x] != x)
				{
					parent[x] = parent[parent[x]];
					x = parent[x];
				}
				return x;
			};
			for (size_t t = 0; t < triangleCount; ++t)
			{
				const uint32_t a{ find(positionRemap[indices[t * 3 + 0]]) };
				const uint32_t b{ find(positionRemap[indices[t * 3 + 1]]) };
				const uint32_t c{ find(positionRemap[indices[t * 3 + 2]]) };
				parent[b] = a;
				parent[find(c)] = a;
			}
			struct Component
			{
				double center[3]{ 0.0, 0.0, 0.0 };
				uint32_t vertexCount{ 0 };
				uint32_t triangleCount{ 0 };
				float radius{ 0.0f };
				bool locked{ false };
			};
			std::vector<uint32_t> componentOf(mesh.vertices.size(), 0xFFFFFFFFu);
			std::vector<Component> components;
			std::vector<unsigned char> counted(mesh.vertices.size(), 0);
			for (const uint32_t vertex : indices)
			{
				const uint32_t root{ find(positionRemap[vertex]) };
				if (componentOf[root] == 0xFFFFFFFFu)
				{
					componentOf[root] = static_cast<uint32_t>(components.size());
					components.emplace_back();
				}
				Component& component{ components[componentOf[root]] };
				component.locked |= (lock[vertex] & meshopt_SimplifyVertex_Lock) != 0;
				const uint32_t canonical{ positionRemap[vertex] };
				if (counted[canonical] == 0)
				{
					counted[canonical] = 1;
					const float* p{ mesh.vertices[canonical].position };
					component.center[0] += p[0];
					component.center[1] += p[1];
					component.center[2] += p[2];
					++component.vertexCount;
				}
			}
			for (Component& component : components)
			{
				for (double& axis : component.center)
				{
					axis /= static_cast<double>(component.vertexCount);
				}
			}
			for (const uint32_t vertex : indices)
			{
				Component& component{ components[componentOf[find(positionRemap[vertex])]] };
				const float* p{ mesh.vertices[positionRemap[vertex]].position };
				const double dx{ p[0] - component.center[0] };
				const double dy{ p[1] - component.center[1] };
				const double dz{ p[2] - component.center[2] };
				component.radius = std::max(component.radius, static_cast<float>(std::sqrt(dx * dx + dy * dy + dz * dz)));
			}
			for (size_t t = 0; t < triangleCount; ++t)
			{
				++components[componentOf[find(positionRemap[indices[t * 3]])]].triangleCount;
			}
			// 消してよい部品を小さい順に、目標に届くまで選ぶ(同じ半径は番号順 = 決定的)。
			std::vector<uint32_t> order;
			for (uint32_t c = 0; c < static_cast<uint32_t>(components.size()); ++c)
			{
				if (!components[c].locked)
				{
					order.push_back(c);
				}
			}
			std::sort(order.begin(), order.end(), [&](const uint32_t a, const uint32_t b)
			{
				return components[a].radius != components[b].radius ? components[a].radius < components[b].radius : a < b;
			});
			std::vector<unsigned char> removed(components.size(), 0);
			size_t remaining{ indices.size() };
			float error{ 0.0f };
			for (const uint32_t c : order)
			{
				if (remaining <= targetIndexCount || components[c].triangleCount * 3 >= remaining)
				{
					break; // 目標に届いた / 全部は消さない(グループを空にしない)
				}
				removed[c] = 1;
				remaining -= components[c].triangleCount * 3;
				error = std::max(error, components[c].radius);
			}
			if (error == 0.0f && remaining == indices.size())
			{
				return 0.0f;
			}
			size_t write{ 0 };
			for (size_t t = 0; t < triangleCount; ++t)
			{
				if (removed[componentOf[find(positionRemap[indices[t * 3]])]] != 0)
				{
					continue;
				}
				indices[write++] = indices[t * 3 + 0];
				indices[write++] = indices[t * 3 + 1];
				indices[write++] = indices[t * 3 + 2];
			}
			indices.resize(write);
			return error;
		}

		// グループ間境界(位置一致で複数グループに触れる頂点)を lock に立てる。UV シーム複製の片割れだけが
		// 別グループに居るケースでも、同位置の**全複製**をロックしないと簡約が片側だけ動かして亀裂になる。
		// outCanonicalBorder = 位置の代表ごとの境界の印(次の段のグループ化の重み。§11)。
		void LockGroupBorders(const RenderMeshData& mesh, const std::vector<WorkCluster>& currentLevel,
			const std::vector<unsigned int>& partition, const std::vector<unsigned int>& positionRemap,
			std::vector<unsigned char>& lock, std::vector<unsigned char>& outCanonicalBorder)
		{
			std::vector<uint32_t> canonicalGroup(mesh.vertices.size(), 0xFFFFFFFFu);
			std::vector<unsigned char>& canonicalBorder{ outCanonicalBorder };
			canonicalBorder.assign(mesh.vertices.size(), 0);
			for (size_t c = 0; c < currentLevel.size(); ++c)
			{
				for (const uint32_t vertex : currentLevel[c].indices)
				{
					const uint32_t canonical{ positionRemap[vertex] };
					if (canonicalGroup[canonical] == 0xFFFFFFFFu)
					{
						canonicalGroup[canonical] = partition[c];
					}
					else if (canonicalGroup[canonical] != partition[c])
					{
						canonicalBorder[canonical] = 1; // グループ間で共有(位置一致)= 境界
					}
				}
			}
			for (size_t c = 0; c < currentLevel.size(); ++c)
			{
				for (const uint32_t vertex : currentLevel[c].indices)
				{
					if (canonicalBorder[positionRemap[vertex]] != 0)
					{
						lock[vertex] = meshopt_SimplifyVertex_Lock; // 亀裂防止に固定(複製も全部)
					}
				}
			}
		}

		// 位置の標本距離: 三角形列 A の標本点(頂点・辺の中点・重心)から三角形列 B の面までの距離の最大。両方向の max を返す。
		// 「標本上の最大距離」であって上界ではない(標本の間の点はこれより遠くなりうる)。属性は見ない。
		// B の三角形は AABB の一様格子に登録し、標本点のセルから輪を広げて探す(輪の距離が暫定の最小以上になったら打ち切り)。
		namespace sample_distance
		{
			struct Vec3 final
			{
				float x, y, z;
			};
			[[nodiscard]] Vec3 Sub(const Vec3& a, const Vec3& b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
			[[nodiscard]] Vec3 Add(const Vec3& a, const Vec3& b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
			[[nodiscard]] Vec3 Scale(const Vec3& a, const float s) { return { a.x * s, a.y * s, a.z * s }; }
			[[nodiscard]] float Dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

			// 点と三角形の距離の 2 乗(Ericson, Real-Time Collision Detection 5.1.5 の最近点)。
			[[nodiscard]] float PointTriangleDistanceSq(const Vec3& p, const Vec3& a, const Vec3& b, const Vec3& c)
			{
				const Vec3 ab{ Sub(b, a) };
				const Vec3 ac{ Sub(c, a) };
				const Vec3 ap{ Sub(p, a) };
				const float d1{ Dot(ab, ap) };
				const float d2{ Dot(ac, ap) };
				const auto distSq = [&](const Vec3& q) { const Vec3 d{ Sub(p, q) }; return Dot(d, d); };
				if (d1 <= 0.0f && d2 <= 0.0f)
				{
					return distSq(a);
				}
				const Vec3 bp{ Sub(p, b) };
				const float d3{ Dot(ab, bp) };
				const float d4{ Dot(ac, bp) };
				if (d3 >= 0.0f && d4 <= d3)
				{
					return distSq(b);
				}
				const float vc{ d1 * d4 - d3 * d2 };
				if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f)
				{
					const float v{ d1 / (d1 - d3) };
					return distSq(Add(a, Scale(ab, v)));
				}
				const Vec3 cp{ Sub(p, c) };
				const float d5{ Dot(ab, cp) };
				const float d6{ Dot(ac, cp) };
				if (d6 >= 0.0f && d5 <= d6)
				{
					return distSq(c);
				}
				const float vb{ d5 * d2 - d1 * d6 };
				if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f)
				{
					const float w{ d2 / (d2 - d6) };
					return distSq(Add(a, Scale(ac, w)));
				}
				const float va{ d3 * d6 - d5 * d4 };
				if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f)
				{
					const float w{ (d4 - d3) / ((d4 - d3) + (d5 - d6)) };
					return distSq(Add(b, Scale(Sub(c, b), w)));
				}
				const float denom{ 1.0f / (va + vb + vc) };
				const float v{ vb * denom };
				const float w{ vc * denom };
				return distSq(Add(a, Add(Scale(ab, v), Scale(ac, w))));
			}

			// 三角形列を一様格子に登録した問い合わせ構造。
			class TriangleGrid final
			{
			public:
				TriangleGrid(const RenderMeshData& mesh, const std::vector<uint32_t>& indices)
				{
					const float* const positions{ PositionsOf(mesh) };
					const size_t stride{ sizeof(StaticMeshVertex) / sizeof(float) };
					_triangles.reserve(indices.size() / 3);
					Vec3 lo{ FLT_MAX, FLT_MAX, FLT_MAX };
					Vec3 hi{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
					for (size_t i = 0; i + 2 < indices.size(); i += 3)
					{
						Triangle t{};
						for (uint32_t k = 0; k < 3; ++k)
						{
							const float* const p{ positions + indices[i + k] * stride };
							t.v[k] = { p[0], p[1], p[2] };
							lo = { std::min(lo.x, p[0]), std::min(lo.y, p[1]), std::min(lo.z, p[2]) };
							hi = { std::max(hi.x, p[0]), std::max(hi.y, p[1]), std::max(hi.z, p[2]) };
						}
						_triangles.push_back(t);
					}
					_lo = lo;
					const Vec3 extent{ Sub(hi, lo) };
					const float longest{ std::max(std::max(extent.x, extent.y), extent.z) };
					// セル数: 三角形数の立方根の 2 倍程度(1 セル数三角形)。最長辺で正方セル。
					const uint32_t cellsPerAxis{ std::clamp<uint32_t>(static_cast<uint32_t>(2.0 * std::cbrt(static_cast<double>(_triangles.size()))), 1u, 48u) };
					_cell = longest > 0.0f ? longest / static_cast<float>(cellsPerAxis) : 1.0f;
					_dims[0] = CellCount(extent.x);
					_dims[1] = CellCount(extent.y);
					_dims[2] = CellCount(extent.z);
					_cells.assign(static_cast<size_t>(_dims[0]) * _dims[1] * _dims[2], {});
					for (uint32_t t = 0; t < static_cast<uint32_t>(_triangles.size()); ++t)
					{
						const Triangle& tri{ _triangles[t] };
						uint32_t c0[3], c1[3];
						for (uint32_t axis = 0; axis < 3; ++axis)
						{
							const float a{ std::min(std::min(Axis(tri.v[0], axis), Axis(tri.v[1], axis)), Axis(tri.v[2], axis)) };
							const float b{ std::max(std::max(Axis(tri.v[0], axis), Axis(tri.v[1], axis)), Axis(tri.v[2], axis)) };
							c0[axis] = CellOf(a - Axis(_lo, axis), _dims[axis]);
							c1[axis] = CellOf(b - Axis(_lo, axis), _dims[axis]);
						}
						for (uint32_t z = c0[2]; z <= c1[2]; ++z)
						{
							for (uint32_t y = c0[1]; y <= c1[1]; ++y)
							{
								for (uint32_t x = c0[0]; x <= c1[0]; ++x)
								{
									_cells[Index(x, y, z)].push_back(t);
								}
							}
						}
					}
				}

				[[nodiscard]] bool Empty() const { return _triangles.empty(); }

				// 点から最も近い三角形までの距離の 2 乗。
				[[nodiscard]] float DistanceSq(const Vec3& p) const
				{
					const Vec3 rel{ Sub(p, _lo) };
					const int32_t cx{ static_cast<int32_t>(CellOf(rel.x, _dims[0])) };
					const int32_t cy{ static_cast<int32_t>(CellOf(rel.y, _dims[1])) };
					const int32_t cz{ static_cast<int32_t>(CellOf(rel.z, _dims[2])) };
					float best{ FLT_MAX };
					const int32_t maxRing{ static_cast<int32_t>(std::max(std::max(_dims[0], _dims[1]), _dims[2])) };
					for (int32_t ring = 0; ring <= maxRing; ++ring)
					{
						// 輪 ring の外側の点は少なくとも (ring − 1) セル分は離れている(点がセルの中のどこにあっても)。
						if (ring > 0)
						{
							const float lower{ static_cast<float>(ring - 1) * _cell };
							if (lower * lower >= best)
							{
								break;
							}
						}
						for (int32_t z = cz - ring; z <= cz + ring; ++z)
						{
							for (int32_t y = cy - ring; y <= cy + ring; ++y)
							{
								for (int32_t x = cx - ring; x <= cx + ring; ++x)
								{
									const bool onRing{ std::max(std::max(std::abs(x - cx), std::abs(y - cy)), std::abs(z - cz)) == ring };
									if (!onRing || x < 0 || y < 0 || z < 0 || x >= static_cast<int32_t>(_dims[0])
										|| y >= static_cast<int32_t>(_dims[1]) || z >= static_cast<int32_t>(_dims[2]))
									{
										continue;
									}
									for (const uint32_t t : _cells[Index(static_cast<uint32_t>(x), static_cast<uint32_t>(y), static_cast<uint32_t>(z))])
									{
										const Triangle& tri{ _triangles[t] };
										best = std::min(best, PointTriangleDistanceSq(p, tri.v[0], tri.v[1], tri.v[2]));
									}
								}
							}
						}
					}
					return best;
				}

				// 標本点(頂点・辺の中点・重心)を列挙して最大距離の 2 乗を返す。maxTriangles > 0 なら三角形を等間隔に間引いて
				// その枚数までにする(大きい LOD0 側の近似。間引いた三角形の点は見ない)。
				[[nodiscard]] float MaxSampleDistanceSqTo(const TriangleGrid& other, const size_t maxTriangles = 0) const
				{
					float worst{ 0.0f };
					const size_t stride{ maxTriangles > 0 && _triangles.size() > maxTriangles ? _triangles.size() / maxTriangles : 1 };
					for (size_t t = 0; t < _triangles.size(); t += stride)
					{
						const Triangle& tri{ _triangles[t] };
						const Vec3 samples[7]{ tri.v[0], tri.v[1], tri.v[2],
							Scale(Add(tri.v[0], tri.v[1]), 0.5f), Scale(Add(tri.v[1], tri.v[2]), 0.5f), Scale(Add(tri.v[2], tri.v[0]), 0.5f),
							Scale(Add(Add(tri.v[0], tri.v[1]), tri.v[2]), 1.0f / 3.0f) };
						for (const Vec3& s : samples)
						{
							worst = std::max(worst, other.DistanceSq(s));
						}
					}
					return worst;
				}

			private:
				struct Triangle final
				{
					Vec3 v[3];
				};
				[[nodiscard]] static float Axis(const Vec3& v, const uint32_t axis) { return axis == 0 ? v.x : (axis == 1 ? v.y : v.z); }
				[[nodiscard]] uint32_t CellCount(const float extent) const
				{
					return std::clamp<uint32_t>(static_cast<uint32_t>(extent / _cell) + 1u, 1u, 48u);
				}
				[[nodiscard]] uint32_t CellOf(const float rel, const uint32_t dim) const
				{
					const float f{ rel / _cell };
					if (!(f > 0.0f))
					{
						return 0u;
					}
					return std::min(static_cast<uint32_t>(f), dim - 1u);
				}
				[[nodiscard]] size_t Index(const uint32_t x, const uint32_t y, const uint32_t z) const
				{
					return (static_cast<size_t>(z) * _dims[1] + y) * _dims[0] + x;
				}
				std::vector<Triangle> _triangles{};
				std::vector<std::vector<uint32_t>> _cells{};
				Vec3 _lo{ 0.0f, 0.0f, 0.0f };
				float _cell{ 1.0f };
				uint32_t _dims[3]{ 1u, 1u, 1u };
			};
		}

		// 入力の三角形列と出力の三角形列の位置の標本距離(両方向の最大)。どちらかが空なら 0(呼び出し側が別に扱う)。
		// inputMaxTriangles > 0 なら入力側の標本をその枚数まで間引く(LOD0 全体を相手にするときの近似)。
		[[nodiscard]] float MaxSampleDistance(const RenderMeshData& mesh, const std::vector<uint32_t>& input, const std::vector<uint32_t>& output,
			const size_t inputMaxTriangles = 0)
		{
			const sample_distance::TriangleGrid a{ mesh, input };
			const sample_distance::TriangleGrid b{ mesh, output };
			if (a.Empty() || b.Empty())
			{
				return 0.0f;
			}
			return std::sqrt(std::max(a.MaxSampleDistanceSqTo(b, inputMaxTriangles), b.MaxSampleDistanceSqTo(a)));
		}

		// @thirdparty Begin - meshoptimizer clusterlod
		// 簡約誤差の辺の長さによる上限: 三角形ごとに max(最短辺, 最長辺 / 2) を取り、その最大 × kSimplifyErrorEdgeLimit。
		// 最短辺を基準にすると小さい三角形ほど強く抑えられるが、細長い三角形(ワイヤなど)だけは最長辺の半分で下支えする。
		// 基にしたもの: meshoptimizer の demo/clusterlod.h の simplify()(simplify_error_edge_limit)。
		// Copyright (c) 2016-2026 Arseny Kapoulkine. MIT License(全文: Engine/Sources/MeshCook/Private/clusterlod.LICENSE.txt)。
		[[nodiscard]] float ErrorEdgeLimit(const RenderMeshData& mesh, const std::vector<uint32_t>& indices)
		{
			const float* const positions{ PositionsOf(mesh) };
			const size_t stride{ sizeof(StaticMeshVertex) / sizeof(float) };
			float maxEdgeSq{ 0.0f };
			for (size_t i = 0; i + 2 < indices.size(); i += 3)
			{
				const float* const a{ positions + indices[i + 0] * stride };
				const float* const b{ positions + indices[i + 1] * stride };
				const float* const c{ positions + indices[i + 2] * stride };
				const auto lengthSq = [](const float* p, const float* q)
				{
					return (p[0] - q[0]) * (p[0] - q[0]) + (p[1] - q[1]) * (p[1] - q[1]) + (p[2] - q[2]) * (p[2] - q[2]);
				};
				const float ab{ lengthSq(a, b) };
				const float ac{ lengthSq(a, c) };
				const float bc{ lengthSq(b, c) };
				const float longest{ std::max(std::max(ab, ac), bc) };
				const float shortest{ std::min(std::min(ab, ac), bc) };
				maxEdgeSq = std::max(maxEdgeSq, std::max(shortest, longest / 4.0f));
			}
			return std::sqrt(maxEdgeSq) * kSimplifyErrorEdgeLimit;
		}

		// 三角形列の辺の使用回数(位置で同一視。キー = (小さい canonical index << 32) | 大きい方)。outBoundary = 1 回しか使われない辺
		// (外周。昇順)。戻り値 = 辺多様体か(どの辺も 2 回以下)。表裏を重ねた面(4 回)や T 字の継ぎ目(3 回)は false =
		// 外周の比較では穴を見分けられない入力。
		[[nodiscard]] bool PositionEdgeProfile(const std::vector<uint32_t>& indices, const std::vector<uint32_t>& positionRemap,
			std::vector<uint64_t>& outBoundary)
		{
			std::vector<uint64_t> edges{};
			edges.reserve(indices.size());
			for (size_t i = 0; i + 2 < indices.size(); i += 3)
			{
				for (uint32_t e = 0; e < 3; ++e)
				{
					const uint32_t a{ positionRemap[indices[i + e]] };
					const uint32_t b{ positionRemap[indices[i + (e + 1) % 3]] };
					if (a != b)
					{
						edges.push_back((static_cast<uint64_t>(std::min(a, b)) << 32) | std::max(a, b));
					}
				}
			}
			std::sort(edges.begin(), edges.end());
			outBoundary.clear();
			bool manifold{ true };
			for (size_t i = 0; i < edges.size();)
			{
				size_t j{ i + 1 };
				while (j < edges.size() && edges[j] == edges[i])
				{
					++j;
				}
				if (j - i == 1)
				{
					outBoundary.push_back(edges[i]);
				}
				else if (j - i > 2)
				{
					manifold = false;
				}
				i = j;
			}
			return manifold;
		}

		// メッシュ自体の開いた縁(LOD0 で 1 回しか使われない辺)の両端の頂点(canonical index ごとに 1)。sloppy 退避ではこの頂点も
		// 動かさない(縁の辺が置き換わると外周の比較が成り立たない。頂点の印だけで辺を除外すると、縁の頂点どうしを結ぶ内部の辺が
		// 消えても見逃す)。
		[[nodiscard]] std::vector<unsigned char> BuildOpenBorderFlags(const RenderMeshData& mesh,
			const std::vector<uint32_t>& positionRemap)
		{
			std::vector<unsigned char> flags(mesh.vertices.size(), 0);
			std::vector<uint64_t> boundary{};
			(void)PositionEdgeProfile(mesh.indices, positionRemap, boundary);
			for (const uint64_t edge : boundary)
			{
				flags[static_cast<uint32_t>(edge >> 32)] = 1;
				flags[static_cast<uint32_t>(edge & 0xFFFFFFFFu)] = 1;
			}
			return flags;
		}

		// 採用判定の本体(公開関数 SloppyCandidateKeepsBoundary から呼ぶ。入力の外周を再利用するために別に持つ)。
		[[nodiscard]] bool CandidateKeepsBoundary(const std::vector<uint32_t>& candidate, const std::vector<uint32_t>& positionRemap,
			const std::vector<uint64_t>& inputBoundary)
		{
			std::vector<uint64_t> candidateBoundary{};
			return PositionEdgeProfile(candidate, positionRemap, candidateBoundary) && candidateBoundary == inputBoundary;
		}

		// sloppy 簡約への退避: 通常の簡約が目標に届かなかったグループの三角形を目標まで落とす。sloppy は疎な入力に対応しないので
		// (全頂点を渡すと頂点数に比例して重い)グループの index を位置だけの部分集合に振り直して渡し、結果を元の番号へ戻す。
		// ロックは Lock ビット + メッシュの開いた縁の頂点(どちらも動かない)。ただし sloppy は位相を保たない(ロックした頂点は動かないが、
		// その間の辺が三角形ごと消えうる)ので、入力が辺多様体(辺の使用回数 ≤ 2)のときだけ試し、結果も辺多様体で、外周(位置の辺の
		// 集合)が入力と完全に一致したときだけ採用する(違えば空を返し、呼び出し側は通常簡約の結果を残す)。外周が同じ辺多様体 = 新しい
		// 縁(穴)が無い。折り返しは起きうるが頂点の移動は誤差の範囲。
		// 誤差は meshopt_simplifyScale で絶対値にし、kSloppyErrorFactor 倍にして返す。
		// 基にしたもの: meshoptimizer の demo/clusterlod.h の simplifyFallback()。
		[[nodiscard]] float SimplifySloppyFallback(const RenderMeshData& mesh, const std::vector<uint32_t>& indices,
			const std::vector<unsigned char>& lock, const std::vector<uint32_t>& positionRemap,
			const std::vector<unsigned char>& openBorder, const size_t targetIndexCount, std::vector<uint32_t>& outSimplified)
		{
			outSimplified.clear();
			std::vector<uint64_t> inputBoundary{};
			if (!PositionEdgeProfile(indices, positionRemap, inputBoundary))
			{
				return 0.0f; // 辺多様体でない(表裏の面・T 字)= 穴を見分けられないので退避しない
			}
			const float* const positions{ PositionsOf(mesh) };
			const size_t stride{ sizeof(StaticMeshVertex) / sizeof(float) };
			std::vector<float> subset(indices.size() * 3);
			std::vector<unsigned char> subsetLock(indices.size(), 0);
			std::vector<uint32_t> local(indices.size());
			for (size_t i = 0; i < indices.size(); ++i)
			{
				const uint32_t v{ indices[i] };
				subset[i * 3 + 0] = positions[v * stride + 0];
				subset[i * 3 + 1] = positions[v * stride + 1];
				subset[i * 3 + 2] = positions[v * stride + 2];
				// sloppy のロックは「動かせない = 1」だけ(Priority の旗は渡さない)。sloppy は位置だけで併合するので継ぎ目の属性の飛びは
				// 測られない(誤差 ×2 で代用 = MeshletBoundaryPricing.md D4 c。不連続線のずれは呼び出し側が出力から測る)。メッシュの開いた縁の
				// 頂点も動かさない。
				const uint32_t canonical{ positionRemap[v] };
				const bool locked{ (v < lock.size() && (lock[v] & meshopt_SimplifyVertex_Lock) != 0)
					|| (canonical < openBorder.size() && openBorder[canonical] != 0) };
				subsetLock[i] = locked ? static_cast<unsigned char>(1) : static_cast<unsigned char>(0);
				local[i] = static_cast<uint32_t>(i);
			}
			float relativeError{ 0.0f };
			const size_t resultCount{ meshopt_simplifySloppy(local.data(), local.data(), local.size(),
				subset.data(), indices.size(), 3 * sizeof(float), subsetLock.data(), targetIndexCount, FLT_MAX, &relativeError) };
			outSimplified.resize(resultCount);
			for (size_t i = 0; i < resultCount; ++i)
			{
				outSimplified[i] = indices[local[i]];
			}
			if (!CandidateKeepsBoundary(outSimplified, positionRemap, inputBoundary))
			{
				outSimplified.clear(); // 外周が変わった(辺が消えた・新しい縁が出来た)か辺多様体でなくなった = ひび割れ・穴になるので採用しない
				return 0.0f;
			}
			return relativeError * meshopt_simplifyScale(subset.data(), indices.size(), 3 * sizeof(float)) * kSloppyErrorFactor;
		}
		// @thirdparty End - meshoptimizer clusterlod

		// 診断(MeshletCookQuality.md §12): 段の誤差 stepError を決めた項と、グループを持ち越した理由。
		enum class StepErrorSource : uint8_t
		{
			Simplify,      // 通常簡約の返り値がそのまま
			Sloppy,        // sloppy の誤差(× 2)が上回った
			EdgeCapped,    // 辺の長さの上限で頭打ち
			Prune,         // 消した部品の半径が下限として勝った
			Discontinuity, // 不連続線のずれ(MeshletBoundaryPricing.md D2')が下限として勝った
			Other,         // 集合体の経路 / 位置の標本距離
		};
		enum class CarryReason : uint8_t
		{
			TooSmall,   // 三角形 4 枚未満
			NoProgress, // 簡約が進まない
			EmptyEmit,  // 簡約が退化してクラスタを生めない
		};
		void TallyStepError(MeshletBuildLevelDiagnostics& diag, const StepErrorSource source, const float stepError, const float groupError)
		{
			switch (source)
			{
			case StepErrorSource::Simplify:
				++diag.stepErrorFromSimplify;
				break;
			case StepErrorSource::Sloppy:
				++diag.stepErrorFromSloppy;
				break;
			case StepErrorSource::EdgeCapped:
				++diag.stepErrorEdgeCapped;
				break;
			case StepErrorSource::Prune:
				++diag.stepErrorFromPrune;
				break;
			case StepErrorSource::Discontinuity:
				++diag.stepErrorFromDiscontinuity;
				break;
			case StepErrorSource::Other:
				++diag.stepErrorOther;
				break;
			}
			diag.stepErrorSum += static_cast<double>(stepError);
			diag.stepErrorMax = std::max(diag.stepErrorMax, stepError);
			diag.groupErrorMax = std::max(diag.groupErrorMax, groupError);
		}
		// 診断: LOD 球の肥大の比(VeniceGpuGapPlan.md §4 P0(1))。退化(分母 0)は、分子も 0 なら比 1、そうでなければ +∞(最後の箱)。
		[[nodiscard]] float LodSphereRatio(const float radius, const float denominator)
		{
			if (denominator > 0.0f)
			{
				return radius / denominator;
			}
			return radius > 0.0f ? std::numeric_limits<float>::infinity() : 1.0f;
		}
		// 診断: グループの入力三角形(メンバーの三角形の和)の AABB の対角の半分。グループ球をこれで割ると「幾何の広がりに対する球の肥大」になる。
		[[nodiscard]] float HalfAabbDiagonalOf(const RenderMeshData& mesh, const std::vector<uint32_t>& indices)
		{
			if (indices.empty())
			{
				return 0.0f;
			}
			float boxMin[3]{ FLT_MAX, FLT_MAX, FLT_MAX };
			float boxMax[3]{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
			for (const uint32_t vertex : indices)
			{
				const float* const p{ mesh.vertices[vertex].position };
				for (uint32_t k = 0; k < 3; ++k)
				{
					boxMin[k] = std::min(boxMin[k], p[k]);
					boxMax[k] = std::max(boxMax[k], p[k]);
				}
			}
			const float dx{ boxMax[0] - boxMin[0] };
			const float dy{ boxMax[1] - boxMin[1] };
			const float dz{ boxMax[2] - boxMin[2] };
			return 0.5f * std::sqrt(dx * dx + dy * dy + dz * dz);
		}

		// このレベルのクラスタ群をグループへ分割し、DAG の 1 段を積む(currentLevel を次レベルへ差し替える)。
		// permanentLock は全段で固定する頂点の Lock(サブメッシュ境界 + テスト専用の pinnedVertexLock。全頂点サイズ or 空)。
		// positionRemap は UV シーム等の重複頂点を同一視する canonical index(呼び出し側がメッシュ毎に 1 回計算)。グルーピングの
		// 隣接判定と境界ロックの両方に使う: index ベースの隣接だと UV シームで複製された頂点が「共有なし」になり、
		// 連続サーフェスが DAG 上で分断される(Bevy 0.15/0.16 の教訓 = 位置のみでグルーピング)。
		// seamOfCanonical = 診断用の継ぎ目の印(位置の代表ごと。診断なしなら空)。
		void BuildDagLevel(RenderMeshData& mesh, std::vector<WorkCluster>& currentLevel, const uint32_t memberLevel,
			const uint32_t materialSlot, const std::vector<unsigned char>& permanentLock,
			std::vector<uint32_t>& positionRemap, const std::vector<unsigned char>& openBorder,
			const std::vector<unsigned char>& seamOfCanonical,
			const ExtendedSimplifyAttributes& extendedAttributes, const float simplifyMaxError, const MeshletBuildOptions& options,
			std::vector<unsigned char>& groupBorder, MeshletBuildLevelDiagnostics* const levelDiag, bool& outAnyProgress)
		{
			// groupBorder(入出力)= 位置の代表ごとの「前の段のグループ境界」の印(段 1 は空)。このレベルのグループ化の重みに使い、
			// このレベルの境界で置き換えて返す。levelDiag(null 可)= この段(= 発行するクラスタの段)の診断の行。null なら何も数えない。
			outAnyProgress = false;
			const bool spatial{ UseSpatialClusters(options) };
			if (levelDiag != nullptr)
			{
				levelDiag->inputClusters += currentLevel.size();
			}
			// Prune(非連結成分を消す)は使わない。誤差上限が無い(simplifyMaxError = FLT_MAX)ので、目標の三角形数に届くまで
			// 連結成分(位置でつながった塊)をまるごと消す。グループ化で同じグループに入った離れた島が、隣と共有する縁
			// (固定した頂点)ごと消えて穴になる(MeshletCookTest DagKeepsBorderWithStalledRootsWatertight)。
			// 集合体(葉群)は元から外す(微小な非連結成分 = 葉そのもの。Foliage.md §1/§4)。
			// Permissive = 属性の継ぎ目(UV0 / 色 / UV1。法線だけの硬いエッジも)をまたいで潰す。継ぎ目は固定しない(Protect は立てない =
			// MeshletBoundaryPricing.md D1): またいだ分の属性の飛びは meshoptimizer の返り値(属性の二次誤差)に入り(D2)、不連続線のずれは
			// 下の DiscontinuityDeviation で段の誤差の下限に入れる(D2')。
			// ErrorClamped(meshoptimizer 1.3): 属性の変動が大きい所で返す誤差が過大になるのを抑える(LOD 選択が保守的すぎなくなる。
			// 属性つき簡約には推奨。Docs/Design/MeshletCookQuality.md §7 E5)。MeshletBuildOptions::simplifyErrorClamped(既定 false = 段階 1 では付けない = D5)。
#if MESHOPTIMIZER_VERSION >= 1030
			const uint32_t errorClampedFlag{ options.simplifyErrorClamped ? static_cast<uint32_t>(meshopt_SimplifyErrorClamped) : 0u };
#else
			const uint32_t errorClampedFlag{ 0u }; // 1.2 の配布物には無い(ZenDeps.json が 1.3 を指すまで)。指定されたら BuildMeshlets の入口で警告する
#endif
			const uint32_t simplifyFlags{ static_cast<uint32_t>(meshopt_SimplifyErrorAbsolute | meshopt_SimplifyPermissive) | errorClampedFlag };

			// partitionClusters 入力: 全クラスタの index 列(位置 remap 済み)を連結 + per-cluster 数。
			std::vector<unsigned int> clusterIndices;
			std::vector<unsigned int> clusterIndexCounts(currentLevel.size());
			for (size_t c = 0; c < currentLevel.size(); ++c)
			{
				for (const uint32_t vertex : currentLevel[c].indices)
				{
					clusterIndices.push_back(positionRemap[vertex]);
				}
				clusterIndexCounts[c] = static_cast<unsigned int>(currentLevel[c].indices.size());
			}
			// 前の段でグループ境界だった頂点(固定されて簡約できなかった。位置の代表)を共有する隣接を優先する重み(Docs/Design/MeshletCookQuality.md
			// §11): 古い境界をグループの内側に入れて、この段で簡約できるようにする。段 1 は境界が無いので重み無し。
			// 全段で固定される位置(permanentLock の Lock ビット = サブメッシュ境界・テスト専用の固定)は内側に入れても簡約できないので重みに入れない
			// (診断も数えない)。継ぎ目は固定しない(MeshletBoundaryPricing.md D1)ので重みと解放率の母数に入る(D13-1)。
			std::vector<unsigned char> permanentCanonical(mesh.vertices.size(), 0);
			for (size_t v = 0; v < permanentLock.size() && v < positionRemap.size(); ++v)
			{
				if ((permanentLock[v] & meshopt_SimplifyVertex_Lock) != 0)
				{
					permanentCanonical[positionRemap[v]] = 1;
				}
			}
			std::vector<uint32_t> vertexWeights;
			if (options.groupLockedBorderWeight > 0 && !groupBorder.empty())
			{
				// 重みの和は uint32 に収まる契約(ClusterPartition.h)。1 クラスタの頂点 ≤ 256 なので重み ≤ 2^16 に抑える。
				const uint32_t borderWeight{ 1u + std::min<uint32_t>(options.groupLockedBorderWeight, kGroupLockedBorderWeightMax) };
				vertexWeights.assign(mesh.vertices.size(), 1u);
				for (size_t v = 0; v < groupBorder.size() && v < vertexWeights.size(); ++v)
				{
					if (groupBorder[v] != 0 && permanentCanonical[v] == 0)
					{
						vertexWeights[v] = borderWeight;
					}
				}
			}
			std::vector<unsigned int> partition(currentLevel.size());
			const size_t groupCount{ PartitionClustersWeighted(partition.data(), ClusterPartitionInput{
				.clusterIndices = clusterIndices.data(),
				.totalIndexCount = clusterIndices.size(),
				.clusterIndexCounts = clusterIndexCounts.data(),
				.clusterCount = currentLevel.size(),
				.vertexPositions = PositionsOf(mesh),
				.vertexCount = mesh.vertices.size(),
				.vertexPositionsStride = sizeof(StaticMeshVertex),
				.vertexWeights = vertexWeights.empty() ? nullptr : vertexWeights.data(),
				.minSharedVertices = options.groupMinSharedVertices,
				.targetPartitionSize = kGroupTargetClusters }) };
			if (groupCount >= currentLevel.size())
			{
				if (levelDiag != nullptr)
				{
					levelDiag->clustersUngroupable += currentLevel.size();
				}
				return; // 全部が単独グループ = これ以上グループ化できない(各クラスタは root)
			}
			if (levelDiag != nullptr)
			{
				levelDiag->groups += groupCount;
			}

			// このレベルの inter-group ロック: 2 つ以上のグループに触れる頂点(= グループ間境界)を固定。
			std::vector<unsigned char> lock{ permanentLock };
			lock.resize(mesh.vertices.size(), 0); // 空(単一サブメッシュ)も、集合体で伸びた頂点分も 0 で埋める
			const std::vector<unsigned char> previousBorder{ options.diagnostics != nullptr ? groupBorder : std::vector<unsigned char>{} };
			LockGroupBorders(mesh, currentLevel, partition, positionRemap, lock, groupBorder);
			if (options.diagnostics != nullptr && !previousBorder.empty())
			{
				// 診断: 前の段の境界のうち、この段のクラスタが参照した頂点と、そのうちグループの内側に入った(この段で簡約できる)頂点。
				std::vector<unsigned char> referenced(mesh.vertices.size(), 0);
				for (const uint32_t canonical : clusterIndices)
				{
					referenced[canonical] = 1;
				}
				for (size_t v = 0; v < previousBorder.size() && v < referenced.size(); ++v)
				{
					if (previousBorder[v] == 0 || referenced[v] == 0 || permanentCanonical[v] != 0)
					{
						continue;
					}
					++options.diagnostics->previousBorderVertices;
					options.diagnostics->releasedBorderVertices += groupBorder[v] == 0 ? 1u : 0u;
				}
			}
			if (levelDiag != nullptr)
			{
				// 診断: この段のクラスタが参照する一意位置(位置の代表)のうち、固定されるものの内訳(1 位置は 1 つの欄だけ: サブメッシュ境界 >
				// グループ境界)と、Lock の内訳とは独立に数える継ぎ目(複製間で UV0 / 色 / UV1 が違う位置。固定ではない = MeshletBoundaryPricing.md D13-1)。
				// Lock の印は複製の全部に同じ値が立つので代表で見てよい(BuildCrossSubmeshLock / pinnedVertexLock は位置ではなく頂点ごとなので代表の
				// 値を見る)。簡約で足した頂点(permanentLock より後ろ)は印なし。
				std::vector<unsigned char> seen(mesh.vertices.size(), 0);
				for (const uint32_t canonical : clusterIndices)
				{
					if (seen[canonical] != 0)
					{
						continue;
					}
					seen[canonical] = 1;
					++levelDiag->uniquePositions;
					const unsigned char permanent{ canonical < permanentLock.size() ? permanentLock[canonical] : static_cast<unsigned char>(0) };
					if ((permanent & meshopt_SimplifyVertex_Lock) != 0)
					{
						++levelDiag->lockedSubmeshBorder;
					}
					else if (groupBorder[canonical] != 0)
					{
						++levelDiag->lockedGroupBorder;
					}
					if (canonical < seamOfCanonical.size() && seamOfCanonical[canonical] != 0)
					{
						++levelDiag->seamPositions;
					}
				}
			}

			std::vector<WorkCluster> nextLevel;
			for (uint32_t g = 0; g < groupCount; ++g)
			{
				// グループの三角形を連結 + 子の最大誤差 + 子メッシュレット index + 子球(グループ球用)。
				std::vector<uint32_t> groupIndices;
				float maxChildError{ 0.0f };
				std::vector<uint32_t> childMeshlets;
				std::vector<float> childCenters; // center3/child(連続)
				std::vector<float> childRadii;
				std::vector<size_t> memberSlots; // currentLevel 上の位置(持ち越し用)
				for (size_t c = 0; c < currentLevel.size(); ++c)
				{
					if (partition[c] != g)
					{
						continue;
					}
					memberSlots.push_back(c);
					groupIndices.insert(groupIndices.end(), currentLevel[c].indices.begin(), currentLevel[c].indices.end());
					maxChildError = std::max(maxChildError, currentLevel[c].error);
					childMeshlets.push_back(currentLevel[c].meshletIndex);
					// グループ球は子の **LOD 球**(cullInfo)から作る。幾何球(meshlets[].center/radius)だと
					// 粗レベルで「親球 ⊇ 子 LOD 球」が破れ、投影誤差の単調性(全カメラ位置で
					// proj(parent) ≥ proj(self))が保証されず、cut が複数レベルで同時成立=二重描画が起きうる。
					// LOD0 は lod 球 = 自幾何球なので従来と同一。
					// 出典: [Karis 2021] Nanite の「親バウンドは子バウンドを包含する」不変条件
					// (meshoptimizer の nanite デモも子 LOD bounds をマージして同不変条件を守る)。
					const MeshletCullInfo& ci{ mesh.meshletCullInfo[currentLevel[c].meshletIndex] };
					childCenters.push_back(ci.lodCenter[0]);
					childCenters.push_back(ci.lodCenter[1]);
					childCenters.push_back(ci.lodCenter[2]);
					childRadii.push_back(ci.lodRadius);
				}
				// 簡約が進まなかったグループのクラスタは**次の段へ持ち越す**(ここで根に確定させない)。持ち越したクラスタは
				// 次の段のグループ化と境界ロック(LockGroupBorders)に参加するので、(1) 隣のグループが後の段で簡約されても
				// 共有する縁が固定され、ひび割れない (2) 別の相手と組み直して簡約が進む機会が残る。最後まで進まなければ根になる。
				const auto carryMembers = [&](const CarryReason reason)
				{
					for (const size_t c : memberSlots)
					{
						nextLevel.push_back(currentLevel[c]);
					}
					if (levelDiag != nullptr)
					{
						levelDiag->clustersCarried += memberSlots.size();
						levelDiag->carriedTriangles += groupIndices.size() / 3;
						switch (reason)
						{
						case CarryReason::TooSmall:
							++levelDiag->groupsCarriedTooSmall;
							break;
						case CarryReason::NoProgress:
							++levelDiag->groupsCarriedNoProgress;
							break;
						case CarryReason::EmptyEmit:
							++levelDiag->groupsCarriedEmptyEmit;
							break;
						}
					}
				};
				if (groupIndices.size() < 12) // 三角形 4 枚未満は簡約しない
				{
					carryMembers(CarryReason::TooSmall);
					continue;
				}

				std::vector<uint32_t> simplified;
				float absoluteError{ 0.0f };
				StepErrorSource stepSource{ StepErrorSource::Simplify }; // 診断: stepError を決めた項
				if (options.aggregateGeometry)
				{
					// 集合体: 連結成分に分け、葉要素(小成分)は統合置換、それ以外(幹/枝)は通常簡約。
					const std::vector<AggregateElement> elements{ SplitConnectedComponents(groupIndices, positionRemap) };
					std::vector<AggregateElement> leafElements;
					std::vector<uint32_t> connected;
					for (const AggregateElement& element : elements)
					{
						if (element.size() / 3 <= kAggregateLeafMaxTriangles)
						{
							leafElements.push_back(element);
						}
						else
						{
							connected.insert(connected.end(), element.begin(), element.end());
						}
					}
					const AggregateMergeResult merged{ MergeLeafElements(mesh, positionRemap, leafElements) };
					lock.resize(mesh.vertices.size(), 0); // 新頂点分を伸ばす(ロック無し)
					bool connectedProgressed{ false };
					std::vector<uint32_t> connectedSimplified{ connected };
					float connectedError{ 0.0f };
					if (connected.size() >= 12)
					{
						const size_t connectedTarget{ std::max<size_t>(
							3, static_cast<size_t>(static_cast<float>(connected.size()) * kSimplifyTargetRatio) / 3 * 3) };
						connectedSimplified.assign(connected.size(), 0);
						const SimplifyAttributeView attributes{ SimplifyAttributesOf(mesh, extendedAttributes) };
						const size_t connectedCount{ meshopt_simplifyWithAttributes(
							connectedSimplified.data(), connected.data(), connected.size(),
							PositionsOf(mesh), mesh.vertices.size(), sizeof(StaticMeshVertex),
							attributes.data, attributes.stride, attributes.weights, attributes.count,
							lock.data(), connectedTarget, simplifyMaxError,
							simplifyFlags, &connectedError) };
						connectedSimplified.resize(connectedCount);
						connectedProgressed = connectedCount < connected.size();
					}
					if (levelDiag != nullptr)
					{
						// 診断: 集合体の経路は目標 / prune / sloppy を持たないので、目標は足さず、簡約後 / 削除後 / 最終の 3 欄に同じ最終の値を入れる
						// (入力 ≥ 簡約後 ≥ 削除後 ≥ 最終 の並びを保つ。最終 = 進まなければ入力のまま。RenderMesh.h の恒等式の注記)。
						const uint64_t inputTriangleCount{ groupIndices.size() / 3 };
						const uint64_t finalTriangleCount{ (!merged.progressed && !connectedProgressed)
							? inputTriangleCount : (merged.indices.size() + connectedSimplified.size()) / 3 };
						levelDiag->inputTriangles += inputTriangleCount;
						levelDiag->simplifiedTriangles += finalTriangleCount;
						levelDiag->prunedTriangles += finalTriangleCount;
						levelDiag->finalTriangles += finalTriangleCount;
					}
					if (!merged.progressed && !connectedProgressed)
					{
						carryMembers(CarryReason::NoProgress); // どちらも進まない = 次の段へ持ち越す
						continue;
					}
					simplified = merged.indices;
					simplified.insert(simplified.end(), connectedSimplified.begin(), connectedSimplified.end());
					absoluteError = std::max(merged.maxError, connectedError);
					stepSource = StepErrorSource::Other;
				}
				else
				{
					const size_t targetIndexCount{ std::max<size_t>(
						3, static_cast<size_t>(static_cast<float>(groupIndices.size()) * kSimplifyTargetRatio) / 3 * 3) };
					// 属性の重み(MeshletBuildOptions の重み + 尺度不変の係数。両経路で同じ)。
					std::vector<float> weights{ extendedAttributes.weights };
					{
						const float scale{ AttributeWeightScaleOf(mesh, groupIndices, options.scaleInvariantWeights) };
						for (float& w : weights)
						{
							w *= scale;
						}
					}
					if (options.quadricSimplify) // 同 §8。集合体モードと sloppy の退避は meshoptimizer のまま
					{
						// 動いた頂点は mesh.vertices の末尾へ足される(positionRemap も伸びる)。lock はこの後の prune が引くので伸ばす。
						QuadricSimplifyResult quadric{ SimplifyQuadric(mesh, positionRemap, lock, groupIndices, weights, targetIndexCount) };
						simplified = std::move(quadric.indices);
						absoluteError = quadric.error;
						lock.resize(mesh.vertices.size(), 0);
					}
					else
					{
						simplified.assign(groupIndices.size(), 0);
						const SimplifyAttributeView attributes{ SimplifyAttributesOf(mesh, extendedAttributes) };
						const size_t resultCount{ meshopt_simplifyWithAttributes(
							simplified.data(), groupIndices.data(), groupIndices.size(),
							PositionsOf(mesh), mesh.vertices.size(), sizeof(StaticMeshVertex),
							attributes.data, attributes.stride, weights.data(), attributes.count,
							lock.data(), targetIndexCount, simplifyMaxError,
							simplifyFlags, &absoluteError) };
						simplified.resize(resultCount);
					}
					// 今回の段の誤差(Docs/Design/MeshletCookQuality.md §1・§3 と MeshletBoundaryPricing.md D2' の式):
					//   stepError = max(min(max(簡約の誤差, sloppy の誤差 × 2), 辺の長さの上限), 削除した部品の誤差, 不連続線のずれ)
					// 辺の長さの上限は面と属性の誤差だけに掛ける(消した部品の大きさと不連続線のずれは実際に測った距離 = 下限として残す)。
					// 不連続線のずれの項は MeshletBuildOptions::discontinuityBound で変わる: Full = そのまま / EdgeCapped = min(ずれ, 辺の長さの上限)/
					// Off = 入れない(測らない)。どれでも簡約の結果は同じ(誤差の値だけ)。
					// 診断用の途中の値(simplifyError / 三角形数)は式を変えない(足し込むだけ)。
					const float simplifyError{ absoluteError };
					// 不連続線(継ぎ目)の入力側の辺。出力側は簡約 / 部品の削除 / sloppy の採用の後に測る(経路に依らず出力から)。
					const bool measureDiscontinuity{ options.discontinuityBound != MeshletDiscontinuityBound::Off };
					const std::vector<MeshDiscontinuityEdge> inputDiscontinuity{ measureDiscontinuity
						? DiscontinuityEdges(mesh, groupIndices, positionRemap) : std::vector<MeshDiscontinuityEdge>{} };
					const size_t simplifiedTriangleCount{ simplified.size() / 3 };
					float pruneError{ 0.0f };
					if (simplified.size() > targetIndexCount)
					{
						pruneError = PruneFreeComponents(mesh, positionRemap, lock, targetIndexCount, simplified);
					}
					const size_t prunedTriangleCount{ simplified.size() / 3 };
					bool sloppyAdopted{ false };
					if (options.sloppyFallback && simplified.size() > targetIndexCount)
					{
						// 通常の簡約(+ 自由な成分の削除)でも目標に届かない = 硬いエッジ・継ぎ目で止まっている。sloppy で目標まで落とす
						// (誤差は ×2 で粗い段への切り替えを遅らせる)。sloppy が空(外周が変わった)や元より良くない結果を返したら通常の
						// 簡約の結果を残す(= 既に減らせた分と誤差を捨てない)。それでも進まなければ従来どおり持ち越す。
						std::vector<uint32_t> sloppy{};
						const float sloppyError{ SimplifySloppyFallback(mesh, groupIndices, lock, positionRemap, openBorder,
							targetIndexCount, sloppy) };
						if (!sloppy.empty() && sloppy.size() < simplified.size())
						{
							simplified = std::move(sloppy);
							absoluteError = std::max(absoluteError, sloppyError);
							sloppyAdopted = true;
						}
					}
					if (levelDiag != nullptr)
					{
						levelDiag->inputTriangles += groupIndices.size() / 3;
						levelDiag->targetTriangles += targetIndexCount / 3;
						levelDiag->simplifiedTriangles += simplifiedTriangleCount;
						levelDiag->prunedTriangles += prunedTriangleCount;
						levelDiag->finalTriangles += simplified.size() / 3;
						levelDiag->groupsPruned += prunedTriangleCount < simplifiedTriangleCount ? 1u : 0u;
						levelDiag->groupsSloppyAdopted += sloppyAdopted ? 1u : 0u;
					}
					if (simplified.size() >= groupIndices.size())
					{
						carryMembers(CarryReason::NoProgress); // 簡約が進まない = 親を付けず次の段へ持ち越す
						continue;
					}
					// 診断: max(簡約, sloppy) で sloppy が勝った = 簡約の返り値より大きい(std::max は a < b のとき b)。
					stepSource = sloppyAdopted && simplifyError < absoluteError ? StepErrorSource::Sloppy : StepErrorSource::Simplify;
					if (kLodErrorFromPositions)
					{
						// 位置の標本距離(属性を含まない。辺の上限は掛けない。消した部品の半径を下限にする)。
						absoluteError = MaxSampleDistance(mesh, groupIndices, simplified);
						stepSource = StepErrorSource::Other;
					}
					else if (kSimplifyErrorEdgeLimit > 0.0f)
					{
						const float edgeLimit{ ErrorEdgeLimit(mesh, groupIndices) };
						if (edgeLimit < absoluteError) // std::min が上限側を返す条件そのもの
						{
							stepSource = StepErrorSource::EdgeCapped;
						}
						absoluteError = std::min(absoluteError, edgeLimit);
					}
					if (absoluteError < pruneError) // std::max が部品の誤差を返す条件そのもの
					{
						stepSource = StepErrorSource::Prune;
					}
					absoluteError = std::max(absoluteError, pruneError);
					// 不連続線のずれ(D2')。Full は辺の上限を掛けない(実際に測った距離)。累積(子の最大 + stepError)はそのまま = 単調。
					if (measureDiscontinuity)
					{
						float discontinuityDeviation{ DiscontinuityDeviation(mesh, inputDiscontinuity,
							DiscontinuityEdges(mesh, simplified, positionRemap)) };
						// EdgeCapped: 簡約の誤差と同じ辺の上限で頭打ち。辺の上限が無効(kSimplifyErrorEdgeLimit = 0)なら頭打ちも無い = Full と同じ。
						if (options.discontinuityBound == MeshletDiscontinuityBound::EdgeCapped && kSimplifyErrorEdgeLimit > 0.0f)
						{
							discontinuityDeviation = std::min(discontinuityDeviation, ErrorEdgeLimit(mesh, groupIndices));
						}
						if (absoluteError < discontinuityDeviation)
						{
							stepSource = StepErrorSource::Discontinuity;
						}
						absoluteError = std::max(absoluteError, discontinuityDeviation);
					}
				}

				// このグループが覆う LOD0 の三角形(子の列の和。同じ列を共有する子は 1 回)。
				std::shared_ptr<std::vector<uint32_t>> groupLod0{};
				if (kLodErrorFromLod0 && !options.aggregateGeometry)
				{
					groupLod0 = std::make_shared<std::vector<uint32_t>>();
					std::vector<const std::vector<uint32_t>*> seen{};
					for (const size_t c : memberSlots)
					{
						const std::vector<uint32_t>* const list{ currentLevel[c].lod0.get() };
						if (list == nullptr || std::find(seen.begin(), seen.end(), list) != seen.end())
						{
							continue;
						}
						seen.push_back(list);
						groupLod0->insert(groupLod0->end(), list->begin(), list->end());
					}
					// 出力と LOD0 の面の両方向の標本距離(消えた部品も LOD0 側の標本が遠くなるので含まれる)。LOD0 側は
					// 出力の三角形数の 8 倍(下限 4096 枚)まで間引く(全部見ると cook が 20 倍以上遅い)。
					absoluteError = MaxSampleDistance(mesh, *groupLod0, simplified, std::max<size_t>(4096, simplified.size() / 3 * 8));
					stepSource = StepErrorSource::Other;
				}
				// 誤差は単調増加を保証(子の最大 + 今回の簡約誤差)。runtime の cut(parent>child)の前提。
				// 集合体は max(子, 今回): 統合の重心移動は段ごとに独立で、加算すると段数分だけ過大になり
				// 葉 LOD が遠景でしか効かなくなる。max でも parent >= child(単調)は保たれる。
				// LOD0 からの距離(kLodErrorFromLod0)は累積ではないので max(子, 距離)で単調にする。
				const float groupError{ (options.aggregateGeometry || kGroupErrorMax || (kLodErrorFromLod0 && groupLod0 != nullptr))
					? std::max(maxChildError, absoluteError) : maxChildError + absoluteError };
				// グループ球 = 子クラスタ球群を包む球(誤差投影用。グループ内の全新クラスタで共有 → 境界一致)。
				const meshopt_Bounds groupBounds{ meshopt_computeSphereBounds(
					childCenters.data(), childRadii.size(), 3 * sizeof(float), childRadii.data(), sizeof(float)) };
				const float groupCenter[3]{ groupBounds.center[0], groupBounds.center[1], groupBounds.center[2] };
				// 診断: LOD 球の肥大の比(VeniceGpuGapPlan.md §4 P0(1))。グループ球 ÷ 子の LOD 球の最大半径(この段のグループ化で膨らんだ分)と
				// グループ球 ÷ 入力三角形の AABB の対角の半分(幾何の広がりに対する肥大 = 下の段から持ち込んだ分も含む)。ここで比を出し、
				// 足すのは親を作れたグループだけ(下の groupsProgressed と同じ所。発行が空で持ち越すグループは数えない = 合計が groupsProgressed に一致)。
				float lodSphereToChild{ 1.0f };
				float lodSphereToExtent{ 1.0f };
				if (levelDiag != nullptr)
				{
					const float maxChildRadius{ *std::max_element(childRadii.begin(), childRadii.end()) };
					lodSphereToChild = LodSphereRatio(groupBounds.radius, maxChildRadius);
					lodSphereToExtent = LodSphereRatio(groupBounds.radius, HalfAabbDiagonalOf(mesh, groupIndices));
				}

				// 簡約結果を再クラスタ化して発行(新クラスタの lodBounds = グループ球・lodError = groupError)。
				std::vector<WorkCluster> newClusters{ BuildAndEmit(mesh, simplified, materialSlot,
					groupCenter, groupBounds.radius, groupError, spatial, levelDiag) };
				if (newClusters.empty())
				{
					carryMembers(CarryReason::EmptyEmit); // 簡約が退化してクラスタを生めなかった = 親を付けず次の段へ持ち越す
					continue;
				}
				if (groupLod0 != nullptr)
				{
					for (WorkCluster& cluster : newClusters)
					{
						cluster.lod0 = groupLod0;
					}
				}

				// DAG リンク: 子クラスタの parent = このグループの球/誤差(coarser クラスタが生成できた時のみ)。
				for (const uint32_t childMeshlet : childMeshlets)
				{
					MeshletCullInfo& info{ mesh.meshletCullInfo[childMeshlet] };
					info.parentCenter[0] = groupCenter[0];
					info.parentCenter[1] = groupCenter[1];
					info.parentCenter[2] = groupCenter[2];
					info.parentRadius = groupBounds.radius;
					info.parentError = groupError;
				}
				// グループ構造を記録(ページ化の入力。members と generated は同じ面を覆う)。
				MeshletDagGroup record{};
				record.level = memberLevel;
				record.members = childMeshlets;
				record.generated.reserve(newClusters.size());
				for (const WorkCluster& cluster : newClusters)
				{
					record.generated.push_back(cluster.meshletIndex);
				}
				record.error = groupError;
				record.center[0] = groupCenter[0];
				record.center[1] = groupCenter[1];
				record.center[2] = groupCenter[2];
				record.radius = groupBounds.radius;
				mesh.dagGroups.push_back(std::move(record));
				if (levelDiag != nullptr)
				{
					++levelDiag->groupsProgressed;
					levelDiag->clustersParented += childMeshlets.size();
					TallyStepError(*levelDiag, stepSource, absoluteError, groupError);
					++levelDiag->lodSphereToChildHistogram[MeshletBuildLevelDiagnostics::LodSphereRatioBin(lodSphereToChild)];
					++levelDiag->lodSphereToExtentHistogram[MeshletBuildLevelDiagnostics::LodSphereRatioBin(lodSphereToExtent)];
					// 和は有限の比だけ。有限でない比(+∞ / NaN)は箱(5+。LodSphereRatioBin が同じ判定)と件数に入れる(平均 = 和 ÷ 有限の件数。印字側が件数を引く)。
					if (std::isfinite(lodSphereToChild))
					{
						levelDiag->lodSphereToChildSum += static_cast<double>(lodSphereToChild);
					}
					else
					{
						++levelDiag->lodSphereToChildDegenerate;
					}
					if (std::isfinite(lodSphereToExtent))
					{
						levelDiag->lodSphereToExtentSum += static_cast<double>(lodSphereToExtent);
					}
					else
					{
						++levelDiag->lodSphereToExtentDegenerate;
					}
				}

				nextLevel.insert(nextLevel.end(),
					std::make_move_iterator(newClusters.begin()), std::make_move_iterator(newClusters.end()));
				outAnyProgress = true;
			}
			currentLevel = std::move(nextLevel);
		}
	}

	namespace
	{
		// 仕上げ: 境界を **GPU が描く位置**(最終の量子化定数で pack → 復号した頂点)から作り直す(Docs/Design/MeshletRevision.md A1)。
		// 位相・誤差は fp32 のまま作ってあり、ここでは球とコーンだけを差し替える。頂点が出そろった後(集合体の追加頂点・
		// AABB の包み直しの後)に呼ぶ。量子化定数の入力は実行時と同じ mesh.boundsMin/Max。
		void FinalizeMeshletBoundsForQuantization(RenderMeshData& mesh)
		{
			const float quantMin[3]{ mesh.boundsMin.GetX(), mesh.boundsMin.GetY(), mesh.boundsMin.GetZ() };
			const float quantMax[3]{ mesh.boundsMax.GetX(), mesh.boundsMax.GetY(), mesh.boundsMax.GetZ() };
			const MeshVertexQuantization quant{ ComputeMeshVertexQuantization(quantMin, quantMax) };
			std::vector<float> drawn(mesh.vertices.size() * 3);
			for (size_t i = 0; i < mesh.vertices.size(); ++i)
			{
				SnapMeshVertexPosition(mesh.vertices[i].position, quant, &drawn[i * 3]);
			}

			// クラスタの球とコーン。
			std::vector<unsigned char> localTriangles{};
			for (StaticMeshMeshlet& meshlet : mesh.meshlets)
			{
				const uint32_t vertexCount{ meshlet.counts & 0xFFu };
				const uint32_t triangleCount{ (meshlet.counts >> 8) & 0xFFu };
				localTriangles.resize(static_cast<size_t>(triangleCount) * 3);
				for (uint32_t t = 0; t < triangleCount; ++t)
				{
					const uint32_t packed{ mesh.meshletTriangles[meshlet.triangleOffset + t] };
					localTriangles[static_cast<size_t>(t) * 3 + 0] = static_cast<unsigned char>(packed & 0xFFu);
					localTriangles[static_cast<size_t>(t) * 3 + 1] = static_cast<unsigned char>((packed >> 8) & 0xFFu);
					localTriangles[static_cast<size_t>(t) * 3 + 2] = static_cast<unsigned char>((packed >> 16) & 0xFFu);
				}
				const meshopt_Bounds bounds{ meshopt_computeMeshletBounds(
					&mesh.meshletVertices[meshlet.vertexOffset], localTriangles.data(), triangleCount,
					drawn.data(), mesh.vertices.size(), 3 * sizeof(float)) };
				meshlet.center[0] = bounds.center[0];
				meshlet.center[1] = bounds.center[1];
				meshlet.center[2] = bounds.center[2];
				// 球は float で作られるので、球面上の頂点が丸めでわずかに外へ出うる。描く頂点を必ず含む半径へ広げる。
				double maxDistanceSq{ 0.0 };
				for (uint32_t v = 0; v < vertexCount; ++v)
				{
					const float* const position{ &drawn[static_cast<size_t>(mesh.meshletVertices[meshlet.vertexOffset + v]) * 3] };
					const double dx{ static_cast<double>(position[0]) - static_cast<double>(bounds.center[0]) };
					const double dy{ static_cast<double>(position[1]) - static_cast<double>(bounds.center[1]) };
					const double dz{ static_cast<double>(position[2]) - static_cast<double>(bounds.center[2]) };
					maxDistanceSq = std::max(maxDistanceSq, dx * dx + dy * dy + dz * dz);
				}
				const float needed{ static_cast<float>(std::sqrt(maxDistanceSq)) };
				meshlet.radius = needed >= bounds.radius
					? std::nextafter(needed, std::numeric_limits<float>::infinity()) : bounds.radius;
				meshlet.coneAxisCutoff =
					static_cast<uint32_t>(static_cast<uint8_t>(bounds.cone_axis_s8[0]))
					| static_cast<uint32_t>(static_cast<uint8_t>(bounds.cone_axis_s8[1])) << 8
					| static_cast<uint32_t>(static_cast<uint8_t>(bounds.cone_axis_s8[2])) << 16
					| static_cast<uint32_t>(static_cast<uint8_t>(bounds.cone_cutoff_s8)) << 24;
			}

			// LOD 球。切り口が鎖を 1 回だけ覆う条件 = 親の LOD 球が子の LOD 球を含む + グループ内で値が同一。
			// LOD0 は自分の幾何球。粗い段は段の昇順に「members の更新済み LOD 球」を包み、members の parent 球・
			// generated の LOD 球・グループの記録へ同じ値を書く。誤差には触れない。
			if (mesh.meshletCullInfo.size() != mesh.meshlets.size() || mesh.meshletChildGroup.size() != mesh.meshlets.size())
			{
				return;
			}
			for (size_t m = 0; m < mesh.meshlets.size(); ++m)
			{
				if (mesh.meshletChildGroup[m] != kNoMeshletDagGroup)
				{
					continue;
				}
				MeshletCullInfo& info{ mesh.meshletCullInfo[m] };
				info.lodCenter[0] = mesh.meshlets[m].center[0];
				info.lodCenter[1] = mesh.meshlets[m].center[1];
				info.lodCenter[2] = mesh.meshlets[m].center[2];
				info.lodRadius = mesh.meshlets[m].radius;
			}
			std::vector<uint32_t> order(mesh.dagGroups.size());
			std::iota(order.begin(), order.end(), 0u);
			std::stable_sort(order.begin(), order.end(),
				[&](const uint32_t a, const uint32_t b) { return mesh.dagGroups[a].level < mesh.dagGroups[b].level; });
			std::vector<float> memberCenters{};
			std::vector<float> memberRadii{};
			for (const uint32_t g : order)
			{
				MeshletDagGroup& group{ mesh.dagGroups[g] };
				memberCenters.clear();
				memberRadii.clear();
				for (const uint32_t member : group.members)
				{
					const MeshletCullInfo& info{ mesh.meshletCullInfo[member] };
					memberCenters.insert(memberCenters.end(), std::begin(info.lodCenter), std::end(info.lodCenter));
					memberRadii.push_back(info.lodRadius);
				}
				if (memberRadii.empty())
				{
					continue;
				}
				const meshopt_Bounds sphere{ meshopt_computeSphereBounds(
					memberCenters.data(), memberRadii.size(), 3 * sizeof(float), memberRadii.data(), sizeof(float)) };
				// 包む球は float で作られる(原点から遠いメッシュでは丸めが mm 級)。member の LOD 球を必ず含む半径へ広げる。
				double reach{ 0.0 };
				for (const uint32_t member : group.members)
				{
					const MeshletCullInfo& info{ mesh.meshletCullInfo[member] };
					const double dx{ static_cast<double>(info.lodCenter[0]) - static_cast<double>(sphere.center[0]) };
					const double dy{ static_cast<double>(info.lodCenter[1]) - static_cast<double>(sphere.center[1]) };
					const double dz{ static_cast<double>(info.lodCenter[2]) - static_cast<double>(sphere.center[2]) };
					reach = std::max(reach, std::sqrt(dx * dx + dy * dy + dz * dz) + static_cast<double>(info.lodRadius));
				}
				const float neededRadius{ static_cast<float>(reach) };
				const float groupRadius{ neededRadius >= sphere.radius
					? std::nextafter(neededRadius, std::numeric_limits<float>::infinity()) : sphere.radius };
				group.center[0] = sphere.center[0];
				group.center[1] = sphere.center[1];
				group.center[2] = sphere.center[2];
				group.radius = groupRadius;
				for (const uint32_t member : group.members)
				{
					MeshletCullInfo& info{ mesh.meshletCullInfo[member] };
					info.parentCenter[0] = sphere.center[0];
					info.parentCenter[1] = sphere.center[1];
					info.parentCenter[2] = sphere.center[2];
					info.parentRadius = groupRadius;
				}
				for (const uint32_t generated : group.generated)
				{
					MeshletCullInfo& info{ mesh.meshletCullInfo[generated] };
					info.lodCenter[0] = sphere.center[0];
					info.lodCenter[1] = sphere.center[1];
					info.lodCenter[2] = sphere.center[2];
					info.lodRadius = groupRadius;
				}
			}
		}
	}

	namespace
	{
		// @thirdparty Begin - meshoptimizer clusterlod
		// 階層カリングの木: DAG の段ごとに、その段のグループを葉にして meshopt_spatialClusterPoints で空間的に 8 個ずつまとめ、
		// 1 段ずつ上へ積む(段ごとの森)。基にしたもの: meshoptimizer の demo/clusterlod.h の clodBuildHierarchy(木の作り方)。
		// Copyright (c) 2016-2026 Arseny Kapoulkine. MIT License(全文: Engine/Thirdparty/meshoptimizer の LICENSE.md)。
		// Zen 側の変更: 幅優先の番号付け(子が連続 = 段のカーネルがレーン = 子で読む)、メンバー一覧、根のクラスタの葉、包む球の丸めの補正。
		struct HierarchyBuildNode
		{
			float center[3]{ 0.0f, 0.0f, 0.0f };
			float radius{ 0.0f };
			float maxParentError{ 0.0f };
			float minSelfError{ FLT_MAX };
			uint32_t group{ kNoMeshletDagGroup }; // 葉 = グループ番号(根のクラスタの葉は kNoMeshletDagGroup)
			bool rootClusters{ false };           // 根のクラスタの葉
			std::vector<uint32_t> children{};    // 内部ノード = 子(build の番号)
		};

		constexpr uint32_t kHierarchyNodeWidth{ 8 };

		// 子の球を全部包む球(float の丸めで子がはみ出さないよう、double で測った到達距離まで半径を広げる)。誤差は子の最大。
		HierarchyBuildNode MergeHierarchyNodes(const std::vector<HierarchyBuildNode>& nodes, const std::vector<uint32_t>& children)
		{
			std::vector<float> centers{};
			std::vector<float> radii{};
			HierarchyBuildNode merged{};
			for (const uint32_t c : children)
			{
				centers.insert(centers.end(), std::begin(nodes[c].center), std::end(nodes[c].center));
				radii.push_back(nodes[c].radius);
				merged.maxParentError = std::max(merged.maxParentError, nodes[c].maxParentError);
				merged.minSelfError = std::min(merged.minSelfError, nodes[c].minSelfError);
			}
			const meshopt_Bounds sphere{ meshopt_computeSphereBounds(
				centers.data(), radii.size(), 3 * sizeof(float), radii.data(), sizeof(float)) };
			double reach{ 0.0 };
			for (const uint32_t c : children)
			{
				const double dx{ static_cast<double>(nodes[c].center[0]) - static_cast<double>(sphere.center[0]) };
				const double dy{ static_cast<double>(nodes[c].center[1]) - static_cast<double>(sphere.center[1]) };
				const double dz{ static_cast<double>(nodes[c].center[2]) - static_cast<double>(sphere.center[2]) };
				reach = std::max(reach, std::sqrt(dx * dx + dy * dy + dz * dz) + static_cast<double>(nodes[c].radius));
			}
			merged.center[0] = sphere.center[0];
			merged.center[1] = sphere.center[1];
			merged.center[2] = sphere.center[2];
			merged.radius = std::nextafter(static_cast<float>(std::max(reach, static_cast<double>(sphere.radius))), FLT_MAX);
			merged.children = children;
			return merged;
		}

		// 葉の列から 1 本の木を作り、根の build 番号を返す。
		uint32_t BuildHierarchyTree(std::vector<HierarchyBuildNode>& nodes, std::vector<uint32_t> row)
		{
			std::vector<float> centers{};
			std::vector<uint32_t> order{};
			while (row.size() > 1)
			{
				centers.clear();
				for (const uint32_t n : row)
				{
					centers.insert(centers.end(), std::begin(nodes[n].center), std::end(nodes[n].center));
				}
				order.assign(row.size(), 0u);
				meshopt_spatialClusterPoints(order.data(), centers.data(), row.size(), 3 * sizeof(float), kHierarchyNodeWidth);
				std::vector<uint32_t> next{};
				for (size_t i = 0; i < row.size(); i += kHierarchyNodeWidth)
				{
					std::vector<uint32_t> children{};
					for (size_t k = i; k < std::min(row.size(), i + kHierarchyNodeWidth); ++k)
					{
						children.push_back(row[order[k]]);
					}
					const HierarchyBuildNode merged{ MergeHierarchyNodes(nodes, children) };
					nodes.push_back(merged);
					next.push_back(static_cast<uint32_t>(nodes.size() - 1));
				}
				row = std::move(next);
			}
			return row.front();
		}
		// @thirdparty End - meshoptimizer clusterlod

		// 幅優先で書き出す(子は [firstChild, firstChild + childCount) に連続。形式の版 4)。
		void EmitHierarchyTree(const std::vector<HierarchyBuildNode>& nodes, const uint32_t rootBuildIndex, const RenderMeshData& mesh,
			const std::vector<uint32_t>& rootClusters, std::vector<MeshletHierarchyNode>& out, std::vector<uint32_t>& members)
		{
			std::vector<uint32_t> queue{ rootBuildIndex }; // build の番号。out の番号 = 木の先頭 + queue の位置
			const size_t base{ out.size() };
			out.push_back(MeshletHierarchyNode{});
			for (size_t q = 0; q < queue.size(); ++q)
			{
				const HierarchyBuildNode& node{ nodes[queue[q]] };
				MeshletHierarchyNode emitted{};
				emitted.center[0] = node.center[0];
				emitted.center[1] = node.center[1];
				emitted.center[2] = node.center[2];
				emitted.radius = node.radius;
				emitted.maxParentError = node.maxParentError;
				emitted.minSelfError = node.minSelfError;
				if (node.children.empty())
				{
					const std::vector<uint32_t>& list{ node.rootClusters ? rootClusters : mesh.dagGroups[node.group].members };
					emitted.memberOffset = static_cast<uint32_t>(members.size());
					emitted.memberCount = static_cast<uint32_t>(list.size());
					members.insert(members.end(), list.begin(), list.end());
				}
				else
				{
					emitted.firstChild = static_cast<uint32_t>(base + queue.size());
					emitted.childCount = static_cast<uint32_t>(node.children.size());
					for (const uint32_t child : node.children)
					{
						queue.push_back(child);
						out.push_back(MeshletHierarchyNode{});
					}
				}
				out[base + q] = emitted;
			}
		}

		// 階層カリングの木(Docs/Design/MeshletHierarchyCull.md §2.1)。FinalizeMeshletBoundsForQuantization の後に呼ぶ
		// (葉の球・誤差 = 量子化後の members の parent 球・parentError)。グループが無いメッシュは木なし(空)。
		std::vector<uint32_t> BuildMeshletHierarchy(const RenderMeshData& mesh)
		{
			if (mesh.dagGroups.empty() || mesh.meshletGroup.size() != mesh.meshlets.size()
				|| mesh.meshletCullInfo.size() != mesh.meshlets.size())
			{
				return {};
			}
			uint32_t maxLevel{ 0 };
			for (const MeshletDagGroup& group : mesh.dagGroups)
			{
				maxLevel = std::max(maxLevel, group.level);
			}
			std::vector<HierarchyBuildNode> nodes{};
			std::vector<uint32_t> roots{};
			for (uint32_t level = 0; level <= maxLevel; ++level)
			{
				std::vector<uint32_t> row{};
				for (uint32_t g = 0; g < static_cast<uint32_t>(mesh.dagGroups.size()); ++g)
				{
					const MeshletDagGroup& group{ mesh.dagGroups[g] };
					if (group.level != level || group.members.empty())
					{
						continue;
					}
					// 葉の誤差 = members の parentError(量子化後に全メンバーで同じ値)。球 = members の parent 球(= LOD 球を包む)と
					// members の描画の球を全部包む球(形式の版 3。ノード単位の視錐台・寄与の刈り込みの前提。§8.1)。
					const MeshletCullInfo& info{ mesh.meshletCullInfo[group.members.front()] };
					HierarchyBuildNode leaf{};
					{
						std::vector<HierarchyBuildNode> spheres{};
						std::vector<uint32_t> indices{};
						HierarchyBuildNode parent{};
						parent.center[0] = info.parentCenter[0];
						parent.center[1] = info.parentCenter[1];
						parent.center[2] = info.parentCenter[2];
						parent.radius = info.parentRadius;
						indices.push_back(static_cast<uint32_t>(spheres.size()));
						spheres.push_back(parent);
						for (const uint32_t member : group.members)
						{
							HierarchyBuildNode drawn{};
							drawn.center[0] = mesh.meshlets[member].center[0];
							drawn.center[1] = mesh.meshlets[member].center[1];
							drawn.center[2] = mesh.meshlets[member].center[2];
							drawn.radius = mesh.meshlets[member].radius;
							indices.push_back(static_cast<uint32_t>(spheres.size()));
							spheres.push_back(drawn);
						}
						const HierarchyBuildNode enclosing{ MergeHierarchyNodes(spheres, indices) };
						leaf.center[0] = enclosing.center[0];
						leaf.center[1] = enclosing.center[1];
						leaf.center[2] = enclosing.center[2];
						leaf.radius = enclosing.radius;
					}
					leaf.maxParentError = info.parentError;
					for (const uint32_t member : group.members)
					{
						leaf.minSelfError = std::min(leaf.minSelfError, mesh.meshletCullInfo[member].lodError);
					}
					leaf.group = g;
					nodes.push_back(leaf);
					row.push_back(static_cast<uint32_t>(nodes.size() - 1));
				}
				if (!row.empty())
				{
					roots.push_back(BuildHierarchyTree(nodes, std::move(row)));
				}
			}
			// 根のクラスタ(グループに属さない = parentError = FLT_MAX)は 1 枚の葉(常に残る)。
			std::vector<uint32_t> rootClusters{};
			for (uint32_t m = 0; m < static_cast<uint32_t>(mesh.meshlets.size()); ++m)
			{
				if (mesh.meshletGroup[m] == kNoMeshletDagGroup)
				{
					rootClusters.push_back(m);
				}
			}
			if (!rootClusters.empty())
			{
				// 球は根のクラスタの LOD 球(「粗すぎ」の下限の判定は葉の球がメンバーの LOD 球を包むことが前提)と描画の球(形式の版 3)を全部包む。
				std::vector<HierarchyBuildNode> rootSpheres{};
				std::vector<uint32_t> rootIndices{};
				for (const uint32_t cluster : rootClusters)
				{
					const MeshletCullInfo& info{ mesh.meshletCullInfo[cluster] };
					HierarchyBuildNode sphere{};
					sphere.center[0] = info.lodCenter[0];
					sphere.center[1] = info.lodCenter[1];
					sphere.center[2] = info.lodCenter[2];
					sphere.radius = info.lodRadius;
					rootIndices.push_back(static_cast<uint32_t>(rootSpheres.size()));
					rootSpheres.push_back(sphere);
					HierarchyBuildNode drawn{};
					drawn.center[0] = mesh.meshlets[cluster].center[0];
					drawn.center[1] = mesh.meshlets[cluster].center[1];
					drawn.center[2] = mesh.meshlets[cluster].center[2];
					drawn.radius = mesh.meshlets[cluster].radius;
					rootIndices.push_back(static_cast<uint32_t>(rootSpheres.size()));
					rootSpheres.push_back(drawn);
				}
				const HierarchyBuildNode enclosing{ MergeHierarchyNodes(rootSpheres, rootIndices) };
				HierarchyBuildNode leaf{};
				leaf.center[0] = enclosing.center[0];
				leaf.center[1] = enclosing.center[1];
				leaf.center[2] = enclosing.center[2];
				leaf.radius = enclosing.radius;
				leaf.maxParentError = FLT_MAX;
				for (const uint32_t cluster : rootClusters)
				{
					leaf.minSelfError = std::min(leaf.minSelfError, mesh.meshletCullInfo[cluster].lodError);
				}
				leaf.rootClusters = true;
				nodes.push_back(leaf);
				roots.push_back(static_cast<uint32_t>(nodes.size() - 1));
			}

			// 森(段ごとの木 + 根のクラスタの葉)を 1 本の木にまとめる(超根。§8.1: seed がインスタンスごとに判定する根は 1 つ。
			// 超根の誤差は子の最大 / 最小、球は子を包む = 段ごとの LOD の刈り込みは部分木ごとに落ちる)。
			if (roots.size() > 1)
			{
				const uint32_t superRoot{ BuildHierarchyTree(nodes, roots) };
				roots.assign(1, superRoot);
			}
			std::vector<MeshletHierarchyNode> emitted{};
			std::vector<uint32_t> members{};
			std::vector<uint32_t> rootIndices{};
			for (const uint32_t root : roots)
			{
				rootIndices.push_back(static_cast<uint32_t>(emitted.size()));
				EmitHierarchyTree(nodes, root, mesh, rootClusters, emitted, members);
			}
			const uint32_t levelCount{ static_cast<uint32_t>(rootIndices.size()) };
			const uint32_t nodesOffset{ meshlet_hierarchy::NodesWordOffset(levelCount) };
			std::vector<uint32_t> words(nodesOffset + emitted.size() * meshlet_hierarchy::kNodeWords + members.size(), 0u);
			words[0] = levelCount;
			words[1] = static_cast<uint32_t>(emitted.size());
			words[2] = static_cast<uint32_t>(members.size());
			words[3] = meshlet_hierarchy::kFormatVersion;
			for (uint32_t l = 0; l < levelCount; ++l)
			{
				words[meshlet_hierarchy::kHeaderWords + l] = rootIndices[l];
			}
			words[meshlet_hierarchy::kHeaderWords + levelCount] = static_cast<uint32_t>(emitted.size());
			std::memcpy(words.data() + nodesOffset, emitted.data(), emitted.size() * sizeof(MeshletHierarchyNode));
			std::memcpy(words.data() + nodesOffset + emitted.size() * meshlet_hierarchy::kNodeWords, members.data(),
				members.size() * sizeof(uint32_t));
			return words;
		}
	}

	std::vector<MeshDiscontinuityEdge> DiscontinuityEdges(const RenderMeshData& mesh, const std::vector<uint32_t>& indices,
		const std::vector<uint32_t>& positionRemap)
	{
		// 位置の辺ごとに「その辺を使う三角形の端点の wedge(頂点 index)」を集め、同じ辺の使用どうしで継ぎ目の属性を比べる。
		// 比べる相手は先頭の使用だけでよい(等しさは推移的 = どれか 2 枚が違う ⇔ どれかが先頭と違う)= 集合で決まり走査順に依らない。
		struct Use final
		{
			uint64_t key;      // (小さい代表 << 32) | 大きい代表
			uint32_t wedgeLow; // 小さい代表の側の頂点 index
			uint32_t wedgeHigh;
		};
		std::vector<Use> uses{};
		uses.reserve(indices.size());
		for (size_t i = 0; i + 2 < indices.size(); i += 3)
		{
			for (uint32_t e = 0; e < 3; ++e)
			{
				const uint32_t v0{ indices[i + e] };
				const uint32_t v1{ indices[i + (e + 1) % 3] };
				const uint32_t c0{ positionRemap[v0] };
				const uint32_t c1{ positionRemap[v1] };
				if (c0 == c1)
				{
					continue; // 位置の潰れた辺
				}
				uses.push_back(c0 < c1 ? Use{ (static_cast<uint64_t>(c0) << 32) | c1, v0, v1 } : Use{ (static_cast<uint64_t>(c1) << 32) | c0, v1, v0 });
			}
		}
		std::sort(uses.begin(), uses.end(), [](const Use& a, const Use& b) { return a.key < b.key; });
		const SeamAttributeView attributes{ mesh };
		std::vector<MeshDiscontinuityEdge> out{};
		for (size_t i = 0; i < uses.size();)
		{
			size_t j{ i + 1 };
			while (j < uses.size() && uses[j].key == uses[i].key)
			{
				++j;
			}
			uint32_t kinds{ 0 };
			for (size_t k = i + 1; k < j; ++k)
			{
				kinds |= attributes.DifferingKinds(uses[i].wedgeLow, uses[k].wedgeLow) | attributes.DifferingKinds(uses[i].wedgeHigh, uses[k].wedgeHigh);
			}
			if (kinds != 0)
			{
				out.push_back(MeshDiscontinuityEdge{ static_cast<uint32_t>(uses[i].key >> 32), static_cast<uint32_t>(uses[i].key & 0xFFFFFFFFu), kinds });
			}
			i = j;
		}
		return out;
	}

	namespace
	{
		namespace discontinuity
		{
			using sample_distance::Vec3;

			// 1 種類の不連続線のグラフ: 端点(位置の代表。昇順で一意)と辺(端点の局所番号)と、端点の共有で結んだ連結成分。
			struct Graph final
			{
				std::vector<uint32_t> endpoints{};                  // 位置の代表 index(昇順)
				std::vector<std::array<uint32_t, 2>> edges{};       // 端点の局所番号
				std::vector<uint32_t> componentOfEndpoint{};        // 端点 → 成分
				std::vector<uint32_t> componentOfEdge{};
				uint32_t componentCount{ 0 };

				// 位置の代表 → 端点の局所番号(無ければ UINT32_MAX)。
				[[nodiscard]] uint32_t LocalOf(const uint32_t canonical) const
				{
					const auto it{ std::lower_bound(endpoints.begin(), endpoints.end(), canonical) };
					return it != endpoints.end() && *it == canonical ? static_cast<uint32_t>(it - endpoints.begin()) : UINT32_MAX;
				}
			};

			[[nodiscard]] Graph BuildGraph(const std::vector<MeshDiscontinuityEdge>& all, const uint32_t kind)
			{
				Graph g{};
				for (const MeshDiscontinuityEdge& edge : all)
				{
					if ((edge.kinds & kind) != 0)
					{
						g.endpoints.push_back(edge.a);
						g.endpoints.push_back(edge.b);
					}
				}
				std::sort(g.endpoints.begin(), g.endpoints.end());
				g.endpoints.erase(std::unique(g.endpoints.begin(), g.endpoints.end()), g.endpoints.end());
				std::vector<uint32_t> parent(g.endpoints.size());
				std::iota(parent.begin(), parent.end(), 0u);
				const auto find = [&](uint32_t x)
				{
					while (parent[x] != x)
					{
						parent[x] = parent[parent[x]];
						x = parent[x];
					}
					return x;
				};
				for (const MeshDiscontinuityEdge& edge : all)
				{
					if ((edge.kinds & kind) == 0)
					{
						continue;
					}
					const uint32_t a{ g.LocalOf(edge.a) };
					const uint32_t b{ g.LocalOf(edge.b) };
					g.edges.push_back({ a, b });
					parent[find(b)] = find(a);
				}
				g.componentOfEndpoint.assign(g.endpoints.size(), UINT32_MAX);
				for (uint32_t v = 0; v < static_cast<uint32_t>(g.endpoints.size()); ++v)
				{
					const uint32_t root{ find(v) };
					if (g.componentOfEndpoint[root] == UINT32_MAX)
					{
						g.componentOfEndpoint[root] = g.componentCount++;
					}
					g.componentOfEndpoint[v] = g.componentOfEndpoint[root];
				}
				g.componentOfEdge.reserve(g.edges.size());
				for (const std::array<uint32_t, 2>& edge : g.edges)
				{
					g.componentOfEdge.push_back(g.componentOfEndpoint[edge[0]]);
				}
				return g;
			}

			[[nodiscard]] Vec3 PositionOf(const RenderMeshData& mesh, const uint32_t canonical)
			{
				const float* const p{ mesh.vertices[canonical].position };
				return Vec3{ p[0], p[1], p[2] };
			}

			// 点と線分の距離の 2 乗。
			[[nodiscard]] float PointSegmentDistanceSq(const Vec3& p, const Vec3& a, const Vec3& b)
			{
				const Vec3 ab{ sample_distance::Sub(b, a) };
				const Vec3 ap{ sample_distance::Sub(p, a) };
				const float lengthSq{ sample_distance::Dot(ab, ab) };
				const float t{ lengthSq > 0.0f ? std::clamp(sample_distance::Dot(ap, ab) / lengthSq, 0.0f, 1.0f) : 0.0f };
				const Vec3 d{ sample_distance::Sub(p, sample_distance::Add(a, sample_distance::Scale(ab, t))) };
				return sample_distance::Dot(d, d);
			}

			// 成分 c の標本(端点と辺の中点)から、target の辺のうち targetComponents が立っている成分の線分までの距離の最大(2 乗)。
			// targetComponents が空なら target の全ての辺が相手。
			[[nodiscard]] float MaxSampleDistanceSq(const RenderMeshData& mesh, const Graph& source, const uint32_t c, const Graph& target,
				const std::vector<unsigned char>& targetComponents)
			{
				const auto nearestSq = [&](const Vec3& p)
				{
					float best{ FLT_MAX };
					for (size_t e = 0; e < target.edges.size(); ++e)
					{
						if (!targetComponents.empty() && targetComponents[target.componentOfEdge[e]] == 0)
						{
							continue;
						}
						best = std::min(best, PointSegmentDistanceSq(p, PositionOf(mesh, target.endpoints[target.edges[e][0]]),
							PositionOf(mesh, target.endpoints[target.edges[e][1]])));
					}
					return best;
				};
				float worst{ 0.0f };
				for (uint32_t v = 0; v < static_cast<uint32_t>(source.endpoints.size()); ++v)
				{
					if (source.componentOfEndpoint[v] == c)
					{
						worst = std::max(worst, nearestSq(PositionOf(mesh, source.endpoints[v])));
					}
				}
				for (size_t e = 0; e < source.edges.size(); ++e)
				{
					if (source.componentOfEdge[e] == c)
					{
						const Vec3 mid{ sample_distance::Scale(sample_distance::Add(PositionOf(mesh, source.endpoints[source.edges[e][0]]),
							PositionOf(mesh, source.endpoints[source.edges[e][1]])), 0.5f) };
						worst = std::max(worst, nearestSq(mid));
					}
				}
				return worst;
			}

			// 成分の半径: 端点の重心からの最大距離(PruneFreeComponents と同じ式)。
			[[nodiscard]] float ComponentRadius(const RenderMeshData& mesh, const Graph& g, const uint32_t c)
			{
				double center[3]{ 0.0, 0.0, 0.0 };
				uint32_t count{ 0 };
				for (uint32_t v = 0; v < static_cast<uint32_t>(g.endpoints.size()); ++v)
				{
					if (g.componentOfEndpoint[v] == c)
					{
						const Vec3 p{ PositionOf(mesh, g.endpoints[v]) };
						center[0] += p.x;
						center[1] += p.y;
						center[2] += p.z;
						++count;
					}
				}
				if (count == 0)
				{
					return 0.0f;
				}
				for (double& axis : center)
				{
					axis /= static_cast<double>(count);
				}
				float radius{ 0.0f };
				for (uint32_t v = 0; v < static_cast<uint32_t>(g.endpoints.size()); ++v)
				{
					if (g.componentOfEndpoint[v] == c)
					{
						const Vec3 p{ PositionOf(mesh, g.endpoints[v]) };
						const double dx{ p.x - center[0] };
						const double dy{ p.y - center[1] };
						const double dz{ p.z - center[2] };
						radius = std::max(radius, static_cast<float>(std::sqrt(dx * dx + dy * dy + dz * dz)));
					}
				}
				return radius;
			}

			// 片方向: source の各成分について、端点を共有する target の成分(対応)があれば標本距離、無ければ fallback(消えた線 = 半径 / 跳び =
			// target の全辺までの距離、target に辺が無ければ半径)。
			[[nodiscard]] float OneWayDeviation(const RenderMeshData& mesh, const Graph& source, const Graph& target, const bool vanishedIsRadius)
			{
				float worst{ 0.0f };
				std::vector<unsigned char> corresponding(target.componentCount, 0);
				std::vector<unsigned char> none{};
				for (uint32_t c = 0; c < source.componentCount; ++c)
				{
					std::fill(corresponding.begin(), corresponding.end(), static_cast<unsigned char>(0));
					bool any{ false };
					for (uint32_t v = 0; v < static_cast<uint32_t>(source.endpoints.size()); ++v)
					{
						if (source.componentOfEndpoint[v] != c)
						{
							continue;
						}
						const uint32_t local{ target.LocalOf(source.endpoints[v]) };
						if (local != UINT32_MAX)
						{
							corresponding[target.componentOfEndpoint[local]] = 1;
							any = true;
						}
					}
					if (any)
					{
						worst = std::max(worst, std::sqrt(MaxSampleDistanceSq(mesh, source, c, target, corresponding)));
					}
					else if (vanishedIsRadius || target.edges.empty())
					{
						worst = std::max(worst, ComponentRadius(mesh, source, c));
					}
					else
					{
						worst = std::max(worst, std::sqrt(MaxSampleDistanceSq(mesh, source, c, target, none)));
					}
				}
				return worst;
			}
		}
	}

	float DiscontinuityDeviation(const RenderMeshData& mesh, const std::vector<MeshDiscontinuityEdge>& input,
		const std::vector<MeshDiscontinuityEdge>& output)
	{
		if (input.empty() && output.empty())
		{
			return 0.0f;
		}
		float worst{ 0.0f };
		for (const uint32_t kind : { static_cast<uint32_t>(kMeshDiscontinuityUv0), static_cast<uint32_t>(kMeshDiscontinuityColor),
			static_cast<uint32_t>(kMeshDiscontinuityUv1) })
		{
			const discontinuity::Graph in{ discontinuity::BuildGraph(input, kind) };
			const discontinuity::Graph out{ discontinuity::BuildGraph(output, kind) };
			if (in.edges.empty() && out.edges.empty())
			{
				continue;
			}
			// (1) 入力 → 出力: 対応があれば頭打ちなしのずれ、無ければ消えた線 = 半径。
			worst = std::max(worst, discontinuity::OneWayDeviation(mesh, in, out, /*vanishedIsRadius*/ true));
			// (2) 出力 → 入力: 対応があれば同じ式、無ければ跳び = 入力の同種の全辺までの距離(入力に無ければ半径)。
			worst = std::max(worst, discontinuity::OneWayDeviation(mesh, out, in, /*vanishedIsRadius*/ false));
		}
		return worst;
	}

	float MaxSampleDistanceToSurface(const RenderMeshData& mesh, const std::vector<uint32_t>& from, const std::vector<uint32_t>& to)
	{
		const sample_distance::TriangleGrid a{ mesh, from };
		const sample_distance::TriangleGrid b{ mesh, to };
		if (a.Empty() || b.Empty())
		{
			return 0.0f;
		}
		return std::sqrt(a.MaxSampleDistanceSqTo(b));
	}

	bool SloppyCandidateKeepsBoundary(const std::vector<uint32_t>& input, const std::vector<uint32_t>& candidate,
		const std::vector<uint32_t>& positionRemap)
	{
		std::vector<uint64_t> inputBoundary{};
		return PositionEdgeProfile(input, positionRemap, inputBoundary) && CandidateKeepsBoundary(candidate, positionRemap, inputBoundary);
	}

	std::vector<uint32_t> SimplifySloppyIndices(const RenderMeshData& mesh, const std::vector<uint32_t>& indices,
		const std::vector<unsigned char>& lock, const std::vector<uint32_t>& positionRemap, const std::vector<unsigned char>& openBorder,
		const size_t targetIndexCount, float* const outError)
	{
		std::vector<uint32_t> result{};
		const float error{ SimplifySloppyFallback(mesh, indices, lock, positionRemap, openBorder, targetIndexCount, result) };
		if (outError != nullptr)
		{
			*outError = error;
		}
		return result;
	}

	void BuildMeshlets(RenderMeshData& mesh)
	{
		BuildMeshlets(mesh, MeshletBuildOptions{});
	}

	void BuildMeshlets(RenderMeshData& mesh, const MeshletBuildOptions& options)
	{
		mesh.meshlets.clear();
		mesh.meshletVertices.clear();
		mesh.meshletTriangles.clear();
		mesh.meshletLods.clear();
		mesh.meshletCullInfo.clear();
		mesh.dagGroups.clear();
		mesh.meshletGroup.clear();
		mesh.meshletChildGroup.clear();
		mesh.meshletSubMesh.clear();
		if (mesh.vertices.empty() || mesh.indices.empty() || mesh.subMeshes.empty())
		{
			return;
		}
		// 集合体は簡約中に頂点(統合四角形)を足す = 並列の追加属性と数が合わなくなる。v1 は追加属性を持たない
		// (VertexColorUv1.md §1。呼び手 = cook ホストが捨てる前に警告を出す。ここは不変条件の守り)。
		if (options.aggregateGeometry)
		{
			mesh.vertexAttributes.clear();
			mesh.vertexAttributeFlags = 0;
		}

		const size_t subMeshCount{ mesh.subMeshes.size() };
		std::vector<std::vector<uint32_t>> submeshIndices(subMeshCount);
		for (size_t s = 0; s < subMeshCount; ++s)
		{
			const StaticMeshSubMesh& subMesh{ mesh.subMeshes[s] };
			submeshIndices[s].assign(
				mesh.indices.begin() + subMesh.firstIndex,
				mesh.indices.begin() + subMesh.firstIndex + subMesh.indexCount);
		}

		// **Phase 1: 全サブメッシュの LOD0 を先頭に連結発行**(現ランタイムが meshletLods[0] で全描画する互換)。
		const bool spatial{ UseSpatialClusters(options) };
		std::vector<std::vector<WorkCluster>> submeshLevel0(subMeshCount);
		for (size_t s = 0; s < subMeshCount; ++s)
		{
			submeshLevel0[s] = BuildAndEmit(mesh, submeshIndices[s], mesh.subMeshes[s].materialSlot,
				nullptr, 0.0f, 0.0f, spatial, options.diagnostics != nullptr ? &options.diagnostics->Level(0) : nullptr);
			mesh.meshletSubMesh.resize(mesh.meshlets.size(), static_cast<uint32_t>(s));
			if (kLodErrorFromLod0 && !options.aggregateGeometry)
			{
				for (WorkCluster& cluster : submeshLevel0[s])
				{
					cluster.lod0 = std::make_shared<const std::vector<uint32_t>>(cluster.indices);
				}
			}
		}
		if (mesh.meshlets.empty())
		{
			return;
		}
		// meshletLods は LOD0 単一エントリ(Stage A の runtime 互換。Stage B で cullInfo cut に置換予定)。
		mesh.meshletLods.push_back(StaticMeshMeshletLod{
			.meshletOffset = 0,
			.meshletCount = static_cast<uint32_t>(mesh.meshlets.size()),
			.error = 0.0f });

		// **Phase 2: サブメッシュ毎に DAG(グループ→簡約→再クラスタ)を積む**。cullInfo の親を backfill。
		const float simplifyMaxError{ FLT_MAX }; // 目標 index 数で制御(誤差上限なし。粗 LOD は runtime cut が使う)
		// 位置 remap はメッシュ不変(レベル/サブメッシュ毎の再計算は無駄)なのでここで 1 回。
		std::vector<unsigned int> positionRemap(mesh.vertices.size());
		meshopt_generatePositionRemap(positionRemap.data(),
			PositionsOf(mesh), mesh.vertices.size(), sizeof(StaticMeshVertex));
		// 全段で共通の頂点フラグ: サブメッシュ境界の Lock + テスト専用の固定(pinnedVertexLock)。継ぎ目は固定しない(値段づけ =
		// MeshletBoundaryPricing.md D1 / D2 / D2')。
		std::vector<unsigned char> permanentLock{ BuildCrossSubmeshLock(mesh, positionRemap) };
		if (!options.pinnedVertexLock.empty())
		{
			permanentLock.resize(mesh.vertices.size(), 0);
			for (size_t v = 0; v < mesh.vertices.size() && v < options.pinnedVertexLock.size(); ++v)
			{
				permanentLock[v] |= static_cast<unsigned char>(options.pinnedVertexLock[v] & meshopt_SimplifyVertex_Lock);
			}
		}
		// 診断用の継ぎ目の印(D13-1。診断なしなら数えない)。
		const std::vector<unsigned char> seamOfCanonical{ options.diagnostics != nullptr ? BuildSeamPositions(mesh, positionRemap)
			: std::vector<unsigned char>{} };
		const ExtendedSimplifyAttributes extendedAttributes{ BuildExtendedSimplifyAttributes(mesh, options) };
#if MESHOPTIMIZER_VERSION < 1030
		if (options.simplifyErrorClamped)
		{
			// 黙って無視しない(MeshletBuildOptions::simplifyErrorClamped の契約)。1.2 には meshopt_SimplifyErrorClamped が無い。
			PlatformMisc::WriteToStdErr(u8"[BuildMeshlets] 警告: simplifyErrorClamped は meshoptimizer 1.3 以降が要る(このビルドは古い)ので付けずに簡約した\n");
		}
#endif
		// メッシュの開いた縁(sloppy 退避の外周の検査が比べない辺の印)。LOD0 から 1 回。
		const std::vector<unsigned char> openBorder{ options.sloppyFallback ? BuildOpenBorderFlags(mesh, positionRemap)
			: std::vector<unsigned char>{} };
		for (size_t s = 0; s < subMeshCount; ++s)
		{
			std::vector<WorkCluster> currentLevel{ std::move(submeshLevel0[s]) };
			std::vector<unsigned char> groupBorder{}; // 前の段のグループ境界(§11 の重み)。段 1 は無し
			for (uint32_t level = 1; level < kMaxDagLevels; ++level)
			{
				if (currentLevel.size() <= 1)
				{
					break; // グループ化できない = 最粗(root)に到達
				}
				bool anyProgress{ false };
				// 診断の行 = 発行するクラスタの段(level)。段の表はサブメッシュをまたいで足す。
				BuildDagLevel(mesh, currentLevel, level - 1, mesh.subMeshes[s].materialSlot,
					permanentLock, positionRemap, openBorder, seamOfCanonical, extendedAttributes, simplifyMaxError, options, groupBorder,
					options.diagnostics != nullptr ? &options.diagnostics->Level(level) : nullptr, anyProgress);
				mesh.meshletSubMesh.resize(mesh.meshlets.size(), static_cast<uint32_t>(s));
				if (!anyProgress)
				{
					break;
				}
				if (options.diagnostics != nullptr)
				{
					options.diagnostics->dagLevels = std::max(options.diagnostics->dagLevels, level);
				}
			}
		}

		// クラスタごとのグループ番号(members 側 / generated 側)。
		mesh.meshletGroup.assign(mesh.meshlets.size(), kNoMeshletDagGroup);
		mesh.meshletChildGroup.assign(mesh.meshlets.size(), kNoMeshletDagGroup);
		for (uint32_t g = 0; g < static_cast<uint32_t>(mesh.dagGroups.size()); ++g)
		{
			for (const uint32_t member : mesh.dagGroups[g].members)
			{
				mesh.meshletGroup[member] = g;
			}
			for (const uint32_t generated : mesh.dagGroups[g].generated)
			{
				mesh.meshletChildGroup[generated] = g;
			}
		}

		// 集合体モードは統合四角形の頂点を末尾に追加する(面積等価の正方形は元要素の外へ僅かにはみ出す)。
		// インスタンス球/AABB の外に出た頂点はカリングで消えるので、境界を全頂点で包み直す。
		// 併せて植生頂点ストリーム(風の要素重心/位相/種別)を全メッシュレットの連結成分から作る(M3)。
		// QEM 簡約も動かした頂点を末尾に足す(局所 AABB に閉じ込めるが float への丸めで僅かに外へ出うる)。
		if (options.aggregateGeometry || options.quadricSimplify)
		{
			if (options.aggregateGeometry)
			{
				BuildFoliageVertexStream(mesh, positionRemap, kAggregateLeafMaxTriangles);
			}
			float lo[3]{ mesh.boundsMin.GetX(), mesh.boundsMin.GetY(), mesh.boundsMin.GetZ() };
			float hi[3]{ mesh.boundsMax.GetX(), mesh.boundsMax.GetY(), mesh.boundsMax.GetZ() };
			for (const StaticMeshVertex& v : mesh.vertices)
			{
				for (uint32_t axis = 0; axis < 3; ++axis)
				{
					lo[axis] = std::min(lo[axis], v.position[axis]);
					hi[axis] = std::max(hi[axis], v.position[axis]);
				}
			}
			mesh.boundsMin = Vector3f{ lo[0], lo[1], lo[2] };
			mesh.boundsMax = Vector3f{ hi[0], hi[1], hi[2] };
		}
		FinalizeMeshletBoundsForQuantization(mesh);
		// 階層カリングの木(量子化後の球・誤差で作る。Docs/Design/MeshletHierarchyCull.md §2.1)。
		mesh.meshletHierarchy = BuildMeshletHierarchy(mesh);
	}
	MeshletDagMetrics ComputeMeshletDagMetrics(const RenderMeshData& mesh)
	{
		MeshletDagMetrics metrics{};
		if (mesh.meshletLods.empty() || mesh.meshlets.empty())
		{
			return metrics;
		}
		metrics.lod0MeshletCount = mesh.meshletLods.front().meshletCount;
		metrics.dagMeshletCount = static_cast<uint32_t>(mesh.meshlets.size()) - metrics.lod0MeshletCount;
		metrics.dagRatio = metrics.lod0MeshletCount > 0
			? static_cast<float>(metrics.dagMeshletCount) / static_cast<float>(metrics.lod0MeshletCount) : 0.0f;

		float lod0FillSum{ 0.0f };
		float coarseFillSum{ 0.0f };
		for (size_t m = 0; m < mesh.meshlets.size(); ++m)
		{
			const uint32_t triangleCount{ (mesh.meshlets[m].counts >> 8) & 0xFFu };
			const float fill{ static_cast<float>(triangleCount) / static_cast<float>(kMeshletMaxTriangles) };
			if (m < metrics.lod0MeshletCount)
			{
				lod0FillSum += fill;
			}
			else
			{
				coarseFillSum += fill;
			}
			if (triangleCount < 16)
			{
				++metrics.tinyMeshletCount; // 簡約不全の兆候(グループ化が小さなクラスタを量産している)
			}
		}
		metrics.lod0FillRate = metrics.lod0MeshletCount > 0
			? lod0FillSum / static_cast<float>(metrics.lod0MeshletCount) : 0.0f;
		metrics.coarseFillRate = metrics.dagMeshletCount > 0
			? coarseFillSum / static_cast<float>(metrics.dagMeshletCount) : 0.0f;

		// root = 親を持たない(parentError=∞)クラスタ。完全収束ならサブメッシュ毎に 1 本の木。
		for (const MeshletCullInfo& info : mesh.meshletCullInfo)
		{
			if (info.parentError > 1.0e30f)
			{
				++metrics.rootClusterCount;
			}
		}
		return metrics;
	}

	void AccumulateMeshletBuildDiagnostics(MeshletBuildDiagnostics& into, const MeshletBuildDiagnostics& from)
	{
		into.previousBorderVertices += from.previousBorderVertices;
		into.releasedBorderVertices += from.releasedBorderVertices;
		into.dagLevels = std::max(into.dagLevels, from.dagLevels);
		for (uint32_t level = 0; level < static_cast<uint32_t>(from.levels.size()); ++level)
		{
			const MeshletBuildLevelDiagnostics& a{ from.levels[level] };
			MeshletBuildLevelDiagnostics& b{ into.Level(level) };
			b.inputClusters += a.inputClusters;
			b.clustersUngroupable += a.clustersUngroupable;
			b.groups += a.groups;
			b.groupsProgressed += a.groupsProgressed;
			b.groupsCarriedTooSmall += a.groupsCarriedTooSmall;
			b.groupsCarriedNoProgress += a.groupsCarriedNoProgress;
			b.groupsCarriedEmptyEmit += a.groupsCarriedEmptyEmit;
			b.clustersParented += a.clustersParented;
			b.clustersCarried += a.clustersCarried;
			b.inputTriangles += a.inputTriangles;
			b.targetTriangles += a.targetTriangles;
			b.simplifiedTriangles += a.simplifiedTriangles;
			b.prunedTriangles += a.prunedTriangles;
			b.finalTriangles += a.finalTriangles;
			b.carriedTriangles += a.carriedTriangles;
			b.groupsPruned += a.groupsPruned;
			b.groupsSloppyAdopted += a.groupsSloppyAdopted;
			b.uniquePositions += a.uniquePositions;
			b.lockedSubmeshBorder += a.lockedSubmeshBorder;
			b.lockedGroupBorder += a.lockedGroupBorder;
			b.seamPositions += a.seamPositions;
			b.stepErrorFromSimplify += a.stepErrorFromSimplify;
			b.stepErrorFromSloppy += a.stepErrorFromSloppy;
			b.stepErrorEdgeCapped += a.stepErrorEdgeCapped;
			b.stepErrorFromPrune += a.stepErrorFromPrune;
			b.stepErrorFromDiscontinuity += a.stepErrorFromDiscontinuity;
			b.stepErrorOther += a.stepErrorOther;
			b.stepErrorSum += a.stepErrorSum;
			b.stepErrorMax = std::max(b.stepErrorMax, a.stepErrorMax);
			b.groupErrorMax = std::max(b.groupErrorMax, a.groupErrorMax);
			for (uint32_t bin = 0; bin < MeshletBuildLevelDiagnostics::kLodSphereRatioBins; ++bin)
			{
				b.lodSphereToChildHistogram[bin] += a.lodSphereToChildHistogram[bin];
				b.lodSphereToExtentHistogram[bin] += a.lodSphereToExtentHistogram[bin];
			}
			b.lodSphereToChildSum += a.lodSphereToChildSum;
			b.lodSphereToExtentSum += a.lodSphereToExtentSum;
			b.lodSphereToChildDegenerate += a.lodSphereToChildDegenerate;
			b.lodSphereToExtentDegenerate += a.lodSphereToExtentDegenerate;
			b.clusters += a.clusters;
			b.emittedTriangles += a.emittedTriangles;
			b.emittedVertices += a.emittedVertices;
			for (uint32_t bin = 0; bin < MeshletBuildLevelDiagnostics::kHistogramBins; ++bin)
			{
				b.triangleHistogram[bin] += a.triangleHistogram[bin];
				b.vertexHistogram[bin] += a.vertexHistogram[bin];
			}
			b.clustersTriangleBound += a.clustersTriangleBound;
			b.clustersVertexBound += a.clustersVertexBound;
			b.clustersPartial += a.clustersPartial;
		}
	}

}
