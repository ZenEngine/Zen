#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/MeshVertexPack.h>
#include "AggregateSimplify.h"
#include "AttributeResolve.h"
#include "FillAwareClusterizer.h"
#include "QuadricSimplify.h"
#include <ZnMeshCook/HoppeSimplify.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Hal/PlatformMisc.h>
#include <ZnCore/Memory/Memory.h>
#include <ZnCore/Misc/ThirdPartyWarnings.h>
#include <cstddef>
#include <iterator>
#include <utility>

#include <ZnMeshCook/ClusterPartition.h>
#include <ZnMeshCook/GraphPartition.h>

ZEN_THIRD_PARTY_INCLUDES_START
#include <meshoptimizer.h>
ZEN_THIRD_PARTY_INCLUDES_END

#include <numbers>
#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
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
		// 最小三角形(64〜120)と fill(0.25〜1.0)を振ってもクラスタ数は Greedy +16〜19% のまま(§14.1)。増分は小さいサブメッシュではなく、
		// 大きいサブメッシュの LOD0 と親の段(グループの簡約結果 128〜511 枚)で下限 max(ceil(三角形 / 128), ceil(頂点 / 128))を超えて割る分。
		// 充填を考える Zen の分割は MeshletClusterPartitioning::FillAware(FillAwareClusterizer.cpp、§14.3)。
		constexpr bool kClusterSpatial{ false };
		constexpr size_t kSpatialMinTriangles{ kMeshletMaxTriangles * 7 / 8 };
		constexpr float kSpatialFillWeight{ 1.0f };
		// 簡約が目標に届かないグループを sloppy 簡約(位置だけ・頂点の格子併合)で目標まで落とす(同 §3。切り替えは
		// MeshletBuildOptions::sloppyFallback)。誤差は ×2(見た目の劣化ぶん)。
		constexpr float kSloppyErrorFactor{ 2.0f };
		// グループ誤差の積み方(Docs/Design/MeshletCookQuality.md §7)。false = 子の最大 + 今回の増分、true = max(子の最大, 今回の増分)。
		// どちらも親 ≥ 子(単調)で、切り口の一意性は球の包含と共有値で保つ。max は「元の形からの累積の変形」の上界ではない。
		// 実行時の切り替えは MeshletBuildOptions::groupErrorMax(§99 から既定 true)。この定数は診断用の強制(常に false のまま)。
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

		// §41: 三角形の面積の中央値 ÷ 平均(大きさの揃い方。一様なら 1、小さな三角形が多いほど小さい)。面積 0 の三角形も数に入れる。
		[[nodiscard]] double TriangleAreaSpreadOf(const RenderMeshData& mesh, const std::vector<uint32_t>& indices)
		{
			std::vector<double> areas{};
			areas.reserve(indices.size() / 3);
			double sum{ 0.0 };
			for (size_t i = 0; i + 2 < indices.size(); i += 3)
			{
				const float* const a{ mesh.vertices[indices[i]].position };
				const float* const b{ mesh.vertices[indices[i + 1]].position };
				const float* const c{ mesh.vertices[indices[i + 2]].position };
				const double ux{ static_cast<double>(b[0]) - a[0] }, uy{ static_cast<double>(b[1]) - a[1] }, uz{ static_cast<double>(b[2]) - a[2] };
				const double vx{ static_cast<double>(c[0]) - a[0] }, vy{ static_cast<double>(c[1]) - a[1] }, vz{ static_cast<double>(c[2]) - a[2] };
				const double nx{ uy * vz - uz * vy }, ny{ uz * vx - ux * vz }, nz{ ux * vy - uy * vx };
				areas.push_back(0.5 * std::sqrt(nx * nx + ny * ny + nz * nz));
				sum += areas.back();
			}
			if (areas.empty() || !(sum > 0.0))
			{
				return 1.0;
			}
			const size_t middle{ areas.size() / 2 };
			std::nth_element(areas.begin(), areas.begin() + static_cast<std::ptrdiff_t>(middle), areas.end());
			return std::clamp(areas[middle] / (sum / static_cast<double>(areas.size())), 0.0, 1.0e3);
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

		// 追加の頂点属性の配列(values)を mesh.vertices の数まで伸ばす(属性の取り直し = §18 や頂点を動かす簡約 = §16 が末尾へ足した頂点の分。
		// 足した頂点の値は mesh.vertices / vertexAttributes から読む)。values が空(追加の属性を持たないメッシュ)なら何もしない。
		void SyncExtendedSimplifyAttributes(const RenderMeshData& mesh, ExtendedSimplifyAttributes& extended)
		{
			if (extended.values.empty())
			{
				return;
			}
			const size_t count{ extended.weights.size() };
			const bool color{ (mesh.vertexAttributeFlags & kMeshVertexAttributeColor0) != 0 };
			const bool uv1{ (mesh.vertexAttributeFlags & kMeshVertexAttributeUv1) != 0 };
			ZEN_ASSERT(count == kBaseSimplifyAttributeCount + (color ? 4u : 0u) + (uv1 ? 2u : 0u));
			ZEN_ASSERT(mesh.vertexAttributes.size() == mesh.vertices.size());
			for (size_t v = extended.values.size() / count; v < mesh.vertices.size(); ++v)
			{
				const StaticMeshVertex& vertex{ mesh.vertices[v] };
				const StaticMeshVertexAttributes& attributes{ mesh.vertexAttributes[v] };
				extended.values.insert(extended.values.end(), { vertex.normal[0], vertex.normal[1], vertex.normal[2], vertex.uv[0], vertex.uv[1] });
				if (color)
				{
					for (const uint8_t channel : attributes.color0)
					{
						extended.values.push_back(static_cast<float>(channel) / 255.0f);
					}
				}
				if (uv1)
				{
					extended.values.insert(extended.values.end(), { attributes.uv1[0], attributes.uv1[1] });
				}
			}
		}

		/**
		* 材質の罰金(全体 DAG の経路で、2 材質以上のグループの通常簡約だけ。MeshletMultiMaterialClusters.md K3)。slot を単位球の点
		* (フィボナッチ球。メッシュの slot の数で配る)へ写した 3 成分を簡約の属性に足す。頂点の値 = その頂点を使う LOD0 の三角形の slot の
		* 点の平均(材質の境界の頂点は両側の平均)= 境界に沿う縮約は 0、境界を動かす縮約は点の距離に比例して費用がかかる。
		* グループごとの局所の one-hot と違い全頂点で 1 つの配列(属性の数がメッシュの材質数に依らず 3)。
		*/
		struct MaterialSimplifyAttributes final
		{
			std::vector<float> values{};  // 頂点ごとに count 成分(簡約の属性 + 材質 3)。空 = 使わない
			std::vector<float> weights{}; // 簡約の属性の重み + 材質 3(尺度不変の係数は掛けていない)
			size_t count{ 0 };
		};
		constexpr size_t kMaterialAttributeCount{ 3 };

		// 簡約の属性(SimplifyAttributesOf と同じ値)の頂点 v の成分を out へ足す。
		void AppendSimplifyAttributesOf(const RenderMeshData& mesh, const ExtendedSimplifyAttributes& extended, const size_t v, std::vector<float>& out)
		{
			const StaticMeshVertex& vertex{ mesh.vertices[v] };
			out.insert(out.end(), { vertex.normal[0], vertex.normal[1], vertex.normal[2], vertex.uv[0], vertex.uv[1] });
			if (extended.weights.size() == kBaseSimplifyAttributeCount)
			{
				return;
			}
			const StaticMeshVertexAttributes& attributes{ mesh.vertexAttributes[v] };
			if ((mesh.vertexAttributeFlags & kMeshVertexAttributeColor0) != 0)
			{
				for (const uint8_t channel : attributes.color0)
				{
					out.push_back(static_cast<float>(channel) / 255.0f);
				}
			}
			if ((mesh.vertexAttributeFlags & kMeshVertexAttributeUv1) != 0)
			{
				out.insert(out.end(), { attributes.uv1[0], attributes.uv1[1] });
			}
		}

		[[nodiscard]] MaterialSimplifyAttributes BuildMaterialSimplifyAttributes(const RenderMeshData& mesh, const ExtendedSimplifyAttributes& extended,
			const float materialWeight)
		{
			MaterialSimplifyAttributes out{};
			std::vector<uint32_t> slots{};
			for (const StaticMeshSubMesh& subMesh : mesh.subMeshes)
			{
				slots.push_back(subMesh.materialSlot);
			}
			std::sort(slots.begin(), slots.end());
			slots.erase(std::unique(slots.begin(), slots.end()), slots.end());
			if (slots.size() < 2 || !(materialWeight > 0.0f))
			{
				return out;
			}
			// slot → 点(フィボナッチ球。2 材質なら y = ±0.5 の 2 点 = 距離 √3 / 黄金角で散る)。
			std::vector<float> point(slots.size() * 3);
			for (size_t i = 0; i < slots.size(); ++i)
			{
				const double y{ 1.0 - 2.0 * (static_cast<double>(i) + 0.5) / static_cast<double>(slots.size()) };
				const double r{ std::sqrt(std::max(0.0, 1.0 - y * y)) };
				const double phi{ static_cast<double>(i) * static_cast<double>(Math::Pi) * (3.0 - std::sqrt(5.0)) }; // 黄金角
				point[i * 3 + 0] = static_cast<float>(r * std::cos(phi));
				point[i * 3 + 1] = static_cast<float>(y);
				point[i * 3 + 2] = static_cast<float>(r * std::sin(phi));
			}
			std::vector<double> sum(mesh.vertices.size() * 3, 0.0);
			std::vector<uint32_t> uses(mesh.vertices.size(), 0);
			for (const StaticMeshSubMesh& subMesh : mesh.subMeshes)
			{
				const size_t k{ static_cast<size_t>(std::lower_bound(slots.begin(), slots.end(), subMesh.materialSlot) - slots.begin()) };
				for (uint32_t i = 0; i < subMesh.indexCount; ++i)
				{
					const uint32_t v{ mesh.indices[subMesh.firstIndex + i] };
					for (size_t axis = 0; axis < 3; ++axis)
					{
						sum[static_cast<size_t>(v) * 3 + axis] += point[k * 3 + axis];
					}
					++uses[v];
				}
			}
			out.weights = extended.weights;
			out.weights.insert(out.weights.end(), kMaterialAttributeCount, materialWeight);
			out.count = out.weights.size();
			out.values.reserve(mesh.vertices.size() * out.count);
			for (size_t v = 0; v < mesh.vertices.size(); ++v)
			{
				AppendSimplifyAttributesOf(mesh, extended, v, out.values);
				for (size_t axis = 0; axis < 3; ++axis)
				{
					out.values.push_back(uses[v] != 0 ? static_cast<float>(sum[v * 3 + axis] / uses[v]) : 0.0f);
				}
			}
			return out;
		}

		// 材質の罰金の配列を mesh.vertices の数まで伸ばす(属性の取り直しなどが末尾へ足した頂点。材質の点は位置の代表から写す)。
		void SyncMaterialSimplifyAttributes(const RenderMeshData& mesh, const ExtendedSimplifyAttributes& extended,
			const std::vector<uint32_t>& positionRemap, MaterialSimplifyAttributes& material)
		{
			if (material.values.empty())
			{
				return;
			}
			for (size_t v = material.values.size() / material.count; v < mesh.vertices.size(); ++v)
			{
				AppendSimplifyAttributesOf(mesh, extended, v, material.values);
				const size_t canonical{ v < positionRemap.size() ? positionRemap[v] : v };
				for (size_t axis = 0; axis < kMaterialAttributeCount; ++axis)
				{
					const size_t source{ canonical * material.count + (material.count - kMaterialAttributeCount) + axis };
					material.values.push_back(canonical < v ? material.values[source] : 0.0f);
				}
			}
		}

		/**
		* 簡約(+ 部品の削除・sloppy・属性の取り直し)の出力三角形に材質を付ける(MeshletMultiMaterialClusters.md K3 の多数決)。
		* 角ごとの候補 = 入力でその頂点を使う三角形の slot の集合(無ければ取り直しの複製元、頂点を動かす簡約が足した頂点はそのウェッジの元の入力頂点
		* = appendedOrigins(足した頂点の昇順)、それも無ければ位置の代表で引く)。
		* appendedOrigins が無いと、3 つの角が全部足した頂点の三角形はグループで最多の slot になり、別の材質の面が最多の材質で描かれる(§117.4)。
		* exactSlots(頂点の三つ組 = 最小の頂点を先頭に回した並び → slot)があれば多数決より先に引く: 簡約器が「出力の三角形 → 入力の三角形」を
		* 返せるとき(Hoppe)の材質そのもの。部品の削除は三角形を変えないので引ける。sloppy・属性の取り直しで作り直された三角形は多数決に落ちる。
		* 3 つの角の候補を数え、最多の slot(同数は小さい方)。どの角にも候補が無ければグループで最多の slot。入力が 1 材質なら全部それ。
		*/
		/** 三角形の頂点の三つ組を、向きを保ったまま最小の頂点が先頭になるように回したもの(三角形の同一性の鍵)。 */
		[[nodiscard]] std::array<uint32_t, 3> TriangleKeyOf(const uint32_t a, const uint32_t b, const uint32_t c) noexcept
		{
			if (a <= b && a <= c)
			{
				return { a, b, c };
			}
			return b <= c ? std::array<uint32_t, 3>{ b, c, a } : std::array<uint32_t, 3>{ c, a, b };
		}

		[[nodiscard]] std::vector<uint32_t> AssignSimplifiedTriangleSlots(const std::vector<uint32_t>& input, const std::vector<uint32_t>& inputSlots,
			const std::vector<uint32_t>& output, const std::vector<uint32_t>& positionRemap, const std::vector<uint32_t>& resolveOrigin,
			const std::vector<std::pair<uint32_t, uint32_t>>& appendedOrigins = {}, const std::map<std::array<uint32_t, 3>, uint32_t>* const exactSlots = nullptr)
		{
			ZEN_ASSERT(inputSlots.size() == input.size() / 3);
			std::vector<uint32_t> result(output.size() / 3, inputSlots.empty() ? 0u : inputSlots[0]);
			if (inputSlots.empty() || std::all_of(inputSlots.begin(), inputSlots.end(), [&](const uint32_t slot) { return slot == inputSlots[0]; }))
			{
				return result;
			}
			const auto canonicalOf = [&](const uint32_t v) { return v < positionRemap.size() ? positionRemap[v] : v; };
			std::vector<std::pair<uint32_t, uint32_t>> byVertex{};    // (頂点, slot)
			std::vector<std::pair<uint32_t, uint32_t>> byCanonical{}; // (位置の代表, slot)
			byVertex.reserve(input.size());
			byCanonical.reserve(input.size());
			std::vector<std::pair<uint32_t, uint32_t>> slotTriangles{}; // (slot, 三角形数)
			for (size_t t = 0; t < inputSlots.size(); ++t)
			{
				for (size_t corner = 0; corner < 3; ++corner)
				{
					const uint32_t v{ input[t * 3 + corner] };
					byVertex.emplace_back(v, inputSlots[t]);
					byCanonical.emplace_back(canonicalOf(v), inputSlots[t]);
				}
				slotTriangles.emplace_back(inputSlots[t], 1u);
			}
			const auto sortUnique = [](std::vector<std::pair<uint32_t, uint32_t>>& pairs)
			{
				std::sort(pairs.begin(), pairs.end());
				pairs.erase(std::unique(pairs.begin(), pairs.end()), pairs.end());
			};
			sortUnique(byVertex);
			sortUnique(byCanonical);
			// グループで最多の slot(同数は小さい方)。
			std::sort(slotTriangles.begin(), slotTriangles.end());
			uint32_t dominant{ slotTriangles[0].first };
			{
				uint32_t best{ 0 };
				for (size_t i = 0; i < slotTriangles.size();)
				{
					size_t j{ i };
					while (j < slotTriangles.size() && slotTriangles[j].first == slotTriangles[i].first)
					{
						++j;
					}
					if (j - i > best)
					{
						best = static_cast<uint32_t>(j - i);
						dominant = slotTriangles[i].first;
					}
					i = j;
				}
			}
			const auto candidatesOf = [](const std::vector<std::pair<uint32_t, uint32_t>>& pairs, const uint32_t key)
			{
				return std::equal_range(pairs.begin(), pairs.end(), std::pair<uint32_t, uint32_t>{ key, 0u },
					[](const std::pair<uint32_t, uint32_t>& x, const std::pair<uint32_t, uint32_t>& y) { return x.first < y.first; });
			};
			std::vector<std::pair<uint32_t, uint32_t>> tally{}; // (slot, 角の数)
			for (size_t t = 0; t < result.size(); ++t)
			{
				if (exactSlots != nullptr)
				{
					const auto found{ exactSlots->find(TriangleKeyOf(output[t * 3], output[t * 3 + 1], output[t * 3 + 2])) };
					if (found != exactSlots->end())
					{
						result[t] = found->second;
						continue;
					}
				}
				tally.clear();
				for (size_t corner = 0; corner < 3; ++corner)
				{
					uint32_t v{ output[t * 3 + corner] };
					auto range{ candidatesOf(byVertex, v) };
					if (range.first == range.second && v < resolveOrigin.size() && resolveOrigin[v] != v)
					{
						v = resolveOrigin[v];
						range = candidatesOf(byVertex, v);
					}
					if (range.first == range.second && !appendedOrigins.empty())
					{
						const auto origin{ std::lower_bound(appendedOrigins.begin(), appendedOrigins.end(), std::pair<uint32_t, uint32_t>{ v, 0u }) };
						if (origin != appendedOrigins.end() && origin->first == v)
						{
							range = candidatesOf(byVertex, origin->second);
						}
					}
					if (range.first == range.second)
					{
						range = candidatesOf(byCanonical, canonicalOf(v));
					}
					for (auto it = range.first; it != range.second; ++it)
					{
						const auto found{ std::find_if(tally.begin(), tally.end(), [&](const auto& entry) { return entry.first == it->second; }) };
						if (found != tally.end())
						{
							++found->second;
						}
						else
						{
							tally.emplace_back(it->second, 1u);
						}
					}
				}
				uint32_t slot{ dominant };
				uint32_t best{ 0 };
				for (const auto& [candidate, count] : tally)
				{
					if (count > best || (count == best && candidate < slot))
					{
						best = count;
						slot = candidate;
					}
				}
				result[t] = slot;
			}
			return result;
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
			std::vector<uint32_t> triangleSlots; // 三角形ごとの materialSlot(indices と同じ並び。MeshletMultiMaterialClusters.md K3)
			uint32_t meshletIndex;         // mesh.meshlets / mesh.meshletCullInfo への index(親の backfill 用)
			float error;                   // このクラスタの lodError
			// このクラスタが覆う LOD0 の三角形(index 列。kLodErrorFromLod0 の誤差の相手)。同じグループから出たクラスタは同じ列を共有。
			// 属性の取り直し(MeshletBuildOptions::attributeResolve。§18)を使うときは、グループの範囲を発行したクラスタへ分けた列
			// (PartitionSourceTriangles。段ごとに LOD0 の分割になる = 段が上がっても範囲が膨らまない)。
			std::shared_ptr<const std::vector<uint32_t>> lod0{};
		};

		// 1 個の meshopt メッシュレットをフラット配列へ発行し、32B メッシュレット + cullInfo(親は TBD)を積む。
		// lodCenter/lodRadius = このクラスタの LOD バウンド球(LOD0=自身の球 / 粗レベル=グループ球)。
		// ranges = 範囲表(2 項以上 = 多材質。三角形は既に slot 順に並んでいること)。空か 1 項なら単一材質(materialSlot)。
		[[nodiscard]] uint32_t EmitMeshlet(RenderMeshData& mesh,
			const meshopt_Meshlet& local, const unsigned int* localVertices, const unsigned char* localTriangles,
			const uint32_t materialSlot, const std::vector<MeshletMaterialRange>& ranges,
			const float lodCenter[3], const float lodRadius, const float lodError)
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
			// slot は黙って飽和させない(印 0xFF00.. と衝突する。上限超えは BuildMeshlets の入口で拒む。F1)。
			const bool multiMaterial{ ranges.size() >= 2 };
			ZEN_ASSERT(ranges.size() <= kMeshletMaxMaterialRanges);
			ZEN_ASSERT(multiMaterial || materialSlot <= kMeshletMaxMaterialSlot);
			const uint32_t slotField{ multiMaterial ? (kMeshletMultiMaterialTag | static_cast<uint32_t>(ranges.size())) : materialSlot };
			out.counts = local.vertex_count | local.triangle_count << 8 | slotField << 16;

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
			if (multiMaterial)
			{
				// 範囲表 = 三角形語の直後(F2)。
				for (const MeshletMaterialRange& range : ranges)
				{
					ZEN_ASSERT(range.slot <= kMeshletMaxMaterialSlot);
					mesh.meshletTriangles.push_back(PackMeshletMaterialRange(range));
				}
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

		// クラスタ分割の設定(1 回の BuildAndEmit に渡す。Flex の定数が true なら Flex が優先)。
		struct ClusterizerSettings final
		{
			bool spatial{ false };
			bool fillAware{ false };
			bool graphCut{ false }; // 境界の辺を最小にするグラフ分割(§53)
			float graphCutFillTarget{ 1.0f };
			GraphPartitionBackend graphBackend{ GraphPartitionBackend::Own }; // §100: 二分割の実装(Own / Metis)
			size_t spatialMinTriangles{ kSpatialMinTriangles };
			float spatialFillWeight{ kSpatialFillWeight };
			float fillAwareFillWeight{ 1.0f };
			float fillAwareConnectivityWeight{ 0.0f };
			uint32_t fillAwareGreedyLeafClusters{ 0 };
			uint32_t maxVertices{ kMeshletMaxVertices }; // §114.12: MeshletBuildOptions::maxClusterVertices
			uint32_t maxTriangles{ kMeshletMaxTriangles }; // §114.12: MeshletBuildOptions::maxClusterTriangles
		};

		[[nodiscard]] bool IsSpatial(const MeshletClusterPartitioning partitioning)
		{
			switch (partitioning)
			{
			case MeshletClusterPartitioning::Greedy:
				return false;
			case MeshletClusterPartitioning::Spatial:
				return true;
			default:
				return kClusterSpatial;
			}
		}

		// lod0 = LOD0 のクラスタ化か(MeshletBuildOptions::lod0ClusterPartitioning。Default = clusterPartitioning と同じ)。
		[[nodiscard]] ClusterizerSettings ClusterizerOf(const MeshletBuildOptions& options, const bool lod0)
		{
			ClusterizerSettings settings{};
			const MeshletClusterPartitioning partitioning{ lod0 && options.lod0ClusterPartitioning != MeshletClusterPartitioning::Default
				? options.lod0ClusterPartitioning : options.clusterPartitioning };
			settings.fillAware = partitioning == MeshletClusterPartitioning::FillAware;
			settings.graphCut = partitioning == MeshletClusterPartitioning::GraphCut;
			settings.graphCutFillTarget = options.graphCutFillTarget;
			settings.graphBackend = static_cast<GraphPartitionBackend>(options.graphPartitionBackend);
			settings.spatial = !settings.fillAware && !settings.graphCut && IsSpatial(partitioning);
			settings.fillAwareFillWeight = options.fillAwareFillWeight;
			settings.fillAwareConnectivityWeight = options.fillAwareConnectivityWeight;
			settings.fillAwareGreedyLeafClusters = options.fillAwareGreedyLeafClusters;
			settings.maxVertices = std::clamp<uint32_t>(options.maxClusterVertices, 3u, kMeshletMaxVerticesLimit);
			settings.maxTriangles = std::clamp<uint32_t>(options.maxClusterTriangles, 4u, kMeshletMaxTriangles);
			if (options.spatialMinTriangles != 0)
			{
				settings.spatialMinTriangles = std::clamp<size_t>(options.spatialMinTriangles, 1, kMeshletMaxTriangles);
			}
			if (options.spatialFillWeight >= 0.0f)
			{
				settings.spatialFillWeight = options.spatialFillWeight;
			}
			return settings;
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

		// 診断: 1 回のクラスタ化(MeshletCookQuality.md §14)。入力の大きさと下限 max(ceil(三角形 / 128), ceil(一意頂点 / 128))、
		// 未充填の三角形スロット(Σ (128 − 三角形))の出どころ、クラスタのカリング球の半径の和。sameMaterialSibling = このサブメッシュと同じ
		// materialSlot の別サブメッシュがある(入力を統合できる分)。
		void TallyEmitCall(MeshletBuildLevelDiagnostics& diag, const RenderMeshData& mesh, const std::vector<uint32_t>& indices,
			const std::vector<WorkCluster>& clusters, const bool sameMaterialSibling, const uint32_t maxVertices, const uint32_t maxTriangles)
		{
			using Level = MeshletBuildLevelDiagnostics;
			const uint64_t triangles{ indices.size() / 3 };
			std::vector<uint32_t> unique{ indices };
			std::sort(unique.begin(), unique.end());
			unique.erase(std::unique(unique.begin(), unique.end()), unique.end());
			const uint64_t vertices{ unique.size() };
			const uint64_t lowerBound{ std::max((triangles + maxTriangles - 1) / maxTriangles,
				(vertices + maxVertices - 1) / maxVertices) };
			const uint32_t bin{ Level::EmitCallSizeBin(triangles) };
			++diag.emitCallsBySize[bin];
			diag.clustersBySize[bin] += clusters.size();
			diag.clustersLowerBoundBySize[bin] += lowerBound;

			// 位置でつないだ連結成分(部品)の三角形数。同じ座標の頂点は 1 つにまとめる(継ぎ目の複製をまたいでつなぐ)。
			const auto positionOf = [&](const uint32_t local) { return mesh.vertices[unique[local]].position; };
			std::vector<uint32_t> byPosition(unique.size());
			std::iota(byPosition.begin(), byPosition.end(), 0u);
			std::sort(byPosition.begin(), byPosition.end(), [&](const uint32_t a, const uint32_t b)
			{
				const float* const pa{ positionOf(a) };
				const float* const pb{ positionOf(b) };
				if (pa[0] != pb[0])
				{
					return pa[0] < pb[0];
				}
				if (pa[1] != pb[1])
				{
					return pa[1] < pb[1];
				}
				if (pa[2] != pb[2])
				{
					return pa[2] < pb[2];
				}
				return a < b;
			});
			std::vector<uint32_t> parent(unique.size());
			for (size_t i = 0; i < byPosition.size(); ++i)
			{
				const float* const p{ positionOf(byPosition[i]) };
				const float* const q{ i > 0 ? positionOf(byPosition[i - 1]) : p };
				const bool samePosition{ i > 0 && p[0] == q[0] && p[1] == q[1] && p[2] == q[2] };
				parent[byPosition[i]] = samePosition ? parent[byPosition[i - 1]] : byPosition[i];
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
			const auto localOf = [&](const uint32_t global)
			{
				return static_cast<uint32_t>(std::lower_bound(unique.begin(), unique.end(), global) - unique.begin());
			};
			for (size_t i = 0; i + 2 < indices.size(); i += 3)
			{
				for (uint32_t c = 1; c < 3; ++c)
				{
					const uint32_t a{ find(localOf(indices[i])) };
					const uint32_t b{ find(localOf(indices[i + c])) };
					if (a != b)
					{
						parent[b] = a;
					}
				}
			}
			std::vector<uint32_t> componentTriangles(unique.size(), 0);
			for (size_t i = 0; i + 2 < indices.size(); i += 3)
			{
				++componentTriangles[find(localOf(indices[i]))];
			}

			// 未充填のスロットをクラスタごとに出どころへ振る(順に): 入力が 128 枚未満 → 頂点で止まった → 小さい部品だけのクラスタ →
			// 残りを呼び出しごとに「入力の三角形数が 128 の倍数でない分(128 × ceil(n / 128) − n)」まで rounding、超えた分を cut へ。
			uint64_t remaining{ 0 };
			for (const WorkCluster& cluster : clusters)
			{
				const StaticMeshMeshlet& meshlet{ mesh.meshlets[cluster.meshletIndex] };
				const uint32_t clusterTriangles{ static_cast<uint32_t>(cluster.indices.size() / 3) };
				const uint32_t clusterVertices{ meshlet.counts & 0xFFu };
				const uint64_t unfilled{ kMeshletMaxTriangles - std::min(clusterTriangles, kMeshletMaxTriangles) };
				const bool partial{ clusterTriangles < Level::kTriangleBoundMinTriangles && clusterVertices < Level::kVertexBoundMinVertices };
				diag.clustersPartialBySize[bin] += partial ? 1u : 0u;
				diag.clusterRadiusSum += static_cast<double>(meshlet.radius);
				diag.unfilledSlots += unfilled;
				if (unfilled == 0)
				{
					continue;
				}
				if (triangles < kMeshletMaxTriangles)
				{
					diag.unfilledSmallInput += unfilled;
					diag.unfilledSmallInputSameMaterial += sameMaterialSibling ? unfilled : 0u;
					continue;
				}
				if (clusterVertices >= Level::kVertexBoundMinVertices)
				{
					diag.unfilledVertexBound += unfilled;
					continue;
				}
				bool smallParts{ true };
				for (size_t i = 0; i + 2 < cluster.indices.size() && smallParts; i += 3)
				{
					smallParts = componentTriangles[find(localOf(cluster.indices[i]))] < kMeshletMaxTriangles;
				}
				if (smallParts)
				{
					diag.unfilledSmallParts += unfilled;
					continue;
				}
				remaining += unfilled;
			}
			const uint64_t rounding{ kMeshletMaxTriangles * ((triangles + kMeshletMaxTriangles - 1) / kMeshletMaxTriangles) - triangles };
			const uint64_t toRounding{ triangles < kMeshletMaxTriangles ? 0u : std::min(remaining, rounding) };
			diag.unfilledRounding += toRounding;
			diag.unfilledCut += remaining - toRounding;
		}

		// index 列をメッシュレット化して発行し、WorkCluster 群を返す。groupCenter!=nullptr なら lodBounds に
		// それを使う(粗レベル=グループ共有球)。nullptr は LOD0(各クラスタ自身の球)。
		// clusterizer = 分割の方式(ClusterizerOf)。diagnostics(null 可)= 発行したクラスタを足す段の表。
		// triangleSlots = 入力の三角形ごとの materialSlot(indices と同じ並び)。クラスタは材質で分けない: 材質をまたぐクラスタは三角形を
		// slot 順に並べ、範囲表を持つ(MeshletMultiMaterialClusters.md K5 / K6)。出力三角形 → 入力三角形の対応は同一性の引きで取る。
		[[nodiscard]] std::vector<WorkCluster> BuildAndEmit(RenderMeshData& mesh, const std::vector<uint32_t>& indices,
			const std::vector<uint32_t>& triangleSlots, const float* groupCenter, const float groupRadius, const float lodError,
			const ClusterizerSettings& clusterizer, MeshletBuildLevelDiagnostics* const diagnostics, const bool sameMaterialSibling)
		{
			std::vector<WorkCluster> result;
			if (indices.size() < 3)
			{
				return result;
			}
			ZEN_ASSERT(triangleSlots.size() == indices.size() / 3);
			const bool uniformSlot{ std::all_of(triangleSlots.begin(), triangleSlots.end(), [&](const uint32_t slot) { return slot == triangleSlots[0]; }) };
			// 単一材質の入力(LOD0・1 材質のグループ)は引きを作らない(今と同じ発行 = バイト一致)。
			std::optional<MeshletTriangleIdentityIndex> identity{};
			if (!uniformSlot)
			{
				identity.emplace(indices);
			}
			const bool spatial{ clusterizer.spatial };
			std::vector<meshopt_Meshlet> localMeshlets{};
			std::vector<uint32_t> localVertices{};
			std::vector<unsigned char> localTriangles{};
			size_t meshletCount{ 0 };
			if (clusterizer.graphCut && !kClusterFlex)
			{
				GraphCutClusterSettings graphCut{};
				graphCut.maxVertices = clusterizer.maxVertices;
				graphCut.maxTriangles = clusterizer.maxTriangles;
				graphCut.fillTarget = clusterizer.graphCutFillTarget;
				graphCut.backend = clusterizer.graphBackend; // §100
				GraphCutClusters clusters{ BuildGraphCutClusters(indices, PositionsOf(mesh), sizeof(StaticMeshVertex), mesh.vertices.size(), graphCut) };
				meshletCount = clusters.clusters.size();
				localMeshlets.resize(meshletCount);
				for (size_t m = 0; m < meshletCount; ++m)
				{
					const GraphCutCluster& cluster{ clusters.clusters[m] };
					localMeshlets[m] = meshopt_Meshlet{ cluster.vertexOffset, cluster.triangleOffset, cluster.vertexCount, cluster.triangleCount };
				}
				localVertices = std::move(clusters.vertices);
				localTriangles.assign(clusters.triangles.begin(), clusters.triangles.end());
			}
			else if (clusterizer.fillAware && !kClusterFlex)
			{
				FillAwareClusterSettings fillAware{};
				fillAware.maxVertices = clusterizer.maxVertices;
				fillAware.maxTriangles = clusterizer.maxTriangles;
				fillAware.fillWeight = clusterizer.fillAwareFillWeight;
				fillAware.connectivityWeight = clusterizer.fillAwareConnectivityWeight;
				fillAware.greedyLeafClusters = clusterizer.fillAwareGreedyLeafClusters;
				FillAwareClusters clusters{ BuildFillAwareClusters(indices, PositionsOf(mesh), sizeof(StaticMeshVertex), fillAware) };
				meshletCount = clusters.clusters.size();
				localMeshlets.resize(meshletCount);
				for (size_t m = 0; m < meshletCount; ++m)
				{
					const FillAwareCluster& cluster{ clusters.clusters[m] };
					localMeshlets[m] = meshopt_Meshlet{ cluster.vertexOffset, cluster.triangleOffset, cluster.vertexCount, cluster.triangleCount };
				}
				localVertices = std::move(clusters.vertices);
				localTriangles.assign(clusters.triangles.begin(), clusters.triangles.end());
			}
			else
			{
				// Flex の最悪値: meshlets は min_triangles で数え、頂点 / 三角形の配列は index 数(meshoptimizer.h の buildMeshletsFlex)。
				const size_t maxMeshlets{ meshopt_buildMeshletsBound(indices.size(), clusterizer.maxVertices,
					kClusterFlex ? kMeshletMinTriangles : (spatial ? std::min<size_t>(clusterizer.spatialMinTriangles, clusterizer.maxTriangles) : clusterizer.maxTriangles)) };
				localMeshlets.resize(maxMeshlets);
				localVertices.resize(std::max(maxMeshlets * clusterizer.maxVertices, indices.size()));
				localTriangles.resize(std::max(maxMeshlets * kMeshletMaxTriangles * 3, indices.size()));

				meshletCount = kClusterFlex
					? meshopt_buildMeshletsFlex(
						localMeshlets.data(), localVertices.data(), localTriangles.data(),
						indices.data(), indices.size(),
						PositionsOf(mesh), mesh.vertices.size(), sizeof(StaticMeshVertex),
						clusterizer.maxVertices, kMeshletMinTriangles, kMeshletMaxTriangles, kConeWeight, kMeshletSplitFactor)
					: spatial
					? meshopt_buildMeshletsSpatial(
						localMeshlets.data(), localVertices.data(), localTriangles.data(),
						indices.data(), indices.size(),
						PositionsOf(mesh), mesh.vertices.size(), sizeof(StaticMeshVertex),
						clusterizer.maxVertices, std::min<size_t>(clusterizer.spatialMinTriangles, clusterizer.maxTriangles), clusterizer.maxTriangles, clusterizer.spatialFillWeight)
					: meshopt_buildMeshlets(
						localMeshlets.data(), localVertices.data(), localTriangles.data(),
						indices.data(), indices.size(),
						PositionsOf(mesh), mesh.vertices.size(), sizeof(StaticMeshVertex),
						clusterizer.maxVertices, clusterizer.maxTriangles, kConeWeight);
			}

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
				// 三角形ごとの slot(最適化の後に引く = 並びの変更は「局所頂点 → 入力 index」の復元で、角の回転は巡回の引きで吸収する。K5)。
				std::vector<uint32_t> localSlots(local.triangle_count, triangleSlots[0]);
				std::vector<MeshletMaterialRange> ranges{};
				if (identity.has_value())
				{
					std::vector<uint32_t> localTriangleWords{};
					localTriangleWords.reserve(static_cast<size_t>(local.triangle_count) * 3);
					for (uint32_t t = 0; t < local.triangle_count; ++t)
					{
						const unsigned char* const tri{ &localTriangles[local.triangle_offset + static_cast<size_t>(t) * 3] };
						const uint32_t found{ identity->Take(localVertices[local.vertex_offset + tri[0]], localVertices[local.vertex_offset + tri[1]],
							localVertices[local.vertex_offset + tri[2]]) };
						ZEN_ASSERT(found != UINT32_MAX); // クラスタ化が入力に無い三角形を出した(K5 の前提が崩れた = cook を止める)
						localSlots[t] = triangleSlots[found];
						localTriangleWords.insert(localTriangleWords.end(), { tri[0], tri[1], tri[2] });
					}
					MeshletMaterialTable table{ BuildMeshletMaterialTable(localTriangleWords, localSlots) };
					ZEN_ASSERT(table.ranges.size() <= kMeshletMaxMaterialRanges); // 128 三角形に 65 材質以上(到達しない想定。黙って丸めない)
					if (table.ranges.size() >= 2)
					{
						// 三角形を slot 順に並べ替えて書き戻す(頂点集合は変わらない)。
						for (size_t k = 0; k < table.triangles.size(); ++k)
						{
							localTriangles[local.triangle_offset + k] = static_cast<unsigned char>(table.triangles[k]);
						}
						localSlots = std::move(table.triangleSlots);
						ranges = std::move(table.ranges);
					}
				}
				const uint32_t meshletIndex{ EmitMeshlet(mesh, local, localVertices.data(), localTriangles.data(),
					localSlots[0], ranges, lodCenter, lodRadius, lodError) };
				if (diagnostics != nullptr)
				{
					TallyEmittedCluster(*diagnostics, local.triangle_count, local.vertex_count);
					diagnostics->clustersMultiMaterial += ranges.size() >= 2 ? 1u : 0u;
					diagnostics->emittedMaterialRanges += std::max<size_t>(ranges.size(), 1u);
				}
				result.push_back(WorkCluster{
					ExtractIndices(local, localVertices.data(), localTriangles.data()), std::move(localSlots), meshletIndex, lodError });
			}
			ZEN_ASSERT(!identity.has_value() || identity->AllConsumed()); // 全入力三角形がちょうど 1 回発行された(K5)
			if (diagnostics != nullptr)
			{
				TallyEmitCall(*diagnostics, mesh, indices, result, sameMaterialSibling, clusterizer.maxVertices, clusterizer.maxTriangles);
			}
			return result;
		}

		// サブメッシュ境界で共有される頂点をロック(マテリアル境界に LOD 亀裂を開けない)。単一サブメッシュは空。
		// **従来経路(集合体・QEM / Hoppe・段の差し替え・wholeMeshDag = false)だけ**。全体 DAG の経路では材質境界は固定せず、材質の違いは
		// 罰金(MaterialSimplifyAttributes)と多数決で運ぶ(MeshletMultiMaterialClusters.md K1 / K3)。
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

		/**
		* §96(opt-in = MeshletBuildOptions::softNormalsWithinCharts): UV の島の中の法線の割れを滑らかにして溶接する。
		* 同じ位置で、UV0・接線の向き(w の符号)・色 / UV1・植生の欄が同じ頂点の組の法線を平均し、接線を新しい法線へ直交し直す。
		* その後、全部の欄が同じになった頂点を 1 つにまとめる(index を張り替えて詰める)。返り値 = 減った頂点の数。
		* 並列の欄(追加属性・植生)の数が頂点と合わないメッシュは触らない(0 を返す)。
		*/
		size_t SoftenNormalsWithinCharts(RenderMeshData& mesh)
		{
			const size_t vertexCount{ mesh.vertices.size() };
			const bool hasAttributes{ mesh.vertexAttributes.size() == vertexCount };
			const bool hasFoliage{ mesh.foliageVertices.size() == vertexCount };
			if ((!mesh.vertexAttributes.empty() && !hasAttributes) || (!mesh.foliageVertices.empty() && !hasFoliage) || vertexCount == 0)
			{
				return 0;
			}
			std::vector<uint32_t> positionRemap(vertexCount);
			meshopt_generatePositionRemap(positionRemap.data(), PositionsOf(mesh), vertexCount, sizeof(StaticMeshVertex));
			const auto sameChart = [&](const uint32_t a, const uint32_t b)
			{
				const StaticMeshVertex& va{ mesh.vertices[a] };
				const StaticMeshVertex& vb{ mesh.vertices[b] };
				if (va.uv[0] != vb.uv[0] || va.uv[1] != vb.uv[1] || (va.tangent[3] < 0.0f) != (vb.tangent[3] < 0.0f))
				{
					return false;
				}
				if (hasAttributes && std::memcmp(&mesh.vertexAttributes[a], &mesh.vertexAttributes[b], sizeof(StaticMeshVertexAttributes)) != 0)
				{
					return false;
				}
				return !hasFoliage || std::memcmp(&mesh.foliageVertices[a], &mesh.foliageVertices[b], sizeof(FoliageVertexData)) == 0;
			};
			// 位置の代表ごとに並べ、同じ位置の中で組(代表 = 最初に出た頂点)を作る。
			std::vector<uint32_t> order(vertexCount);
			std::iota(order.begin(), order.end(), 0u);
			std::stable_sort(order.begin(), order.end(), [&](const uint32_t a, const uint32_t b) { return positionRemap[a] < positionRemap[b]; });
			std::vector<uint32_t> chartOf(vertexCount);
			std::vector<uint32_t> heads;
			for (size_t begin = 0; begin < vertexCount;)
			{
				size_t end{ begin + 1 };
				while (end < vertexCount && positionRemap[order[end]] == positionRemap[order[begin]])
				{
					++end;
				}
				heads.clear();
				for (size_t i = begin; i < end; ++i)
				{
					const uint32_t v{ order[i] };
					uint32_t chart{ v };
					for (const uint32_t head : heads)
					{
						if (sameChart(head, v))
						{
							chart = head;
							break;
						}
					}
					if (chart == v)
					{
						heads.push_back(v);
					}
					chartOf[v] = chart;
				}
				begin = end;
			}
			// 組ごとに法線と接線の xyz を足す(同じ頂点の重複も 1 票ずつ)。組が 1 頂点だけなら触らない(法線も接線もそのまま)。
			std::vector<float> sums(vertexCount * 6, 0.0f);
			std::vector<uint32_t> chartSize(vertexCount, 0);
			for (uint32_t v = 0; v < vertexCount; ++v)
			{
				++chartSize[chartOf[v]];
				float* sum{ sums.data() + static_cast<size_t>(chartOf[v]) * 6 };
				for (uint32_t k = 0; k < 3; ++k)
				{
					sum[k] += mesh.vertices[v].normal[k];
					sum[3 + k] += mesh.vertices[v].tangent[k];
				}
			}
			for (uint32_t v = 0; v < vertexCount; ++v)
			{
				if (chartSize[chartOf[v]] < 2)
				{
					continue; // 割れていない頂点 = 触らない
				}
				const float* sum{ sums.data() + static_cast<size_t>(chartOf[v]) * 6 };
				const float normalLength{ std::sqrt(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]) };
				if (!(normalLength > 1e-6f))
				{
					continue; // 打ち消し合う(表裏の重なり)= 触らない
				}
				StaticMeshVertex& vertex{ mesh.vertices[v] };
				const float n[3]{ sum[0] / normalLength, sum[1] / normalLength, sum[2] / normalLength };
				float t[3]{ sum[3], sum[4], sum[5] };
				const float tn{ t[0] * n[0] + t[1] * n[1] + t[2] * n[2] };
				for (uint32_t k = 0; k < 3; ++k)
				{
					t[k] -= n[k] * tn;
				}
				const float tangentLength{ std::sqrt(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]) };
				for (uint32_t k = 0; k < 3; ++k)
				{
					vertex.normal[k] = n[k];
					if (tangentLength > 1e-6f)
					{
						vertex.tangent[k] = t[k] / tangentLength;
					}
				}
			}
			// 全部の欄が同じになった頂点を溶接する。
			meshopt_Stream streams[3]{};
			size_t streamCount{ 0 };
			streams[streamCount++] = meshopt_Stream{ mesh.vertices.data(), sizeof(StaticMeshVertex), sizeof(StaticMeshVertex) };
			if (hasAttributes)
			{
				streams[streamCount++] = meshopt_Stream{ mesh.vertexAttributes.data(), sizeof(StaticMeshVertexAttributes), sizeof(StaticMeshVertexAttributes) };
			}
			if (hasFoliage)
			{
				streams[streamCount++] = meshopt_Stream{ mesh.foliageVertices.data(), sizeof(FoliageVertexData), sizeof(FoliageVertexData) };
			}
			std::vector<uint32_t> remap(vertexCount);
			const size_t unique{ meshopt_generateVertexRemapMulti(remap.data(), mesh.indices.data(), mesh.indices.size(), vertexCount, streams, streamCount) };
			meshopt_remapIndexBuffer(mesh.indices.data(), mesh.indices.data(), mesh.indices.size(), remap.data());
			meshopt_remapVertexBuffer(mesh.vertices.data(), mesh.vertices.data(), vertexCount, sizeof(StaticMeshVertex), remap.data());
			mesh.vertices.resize(unique);
			if (hasAttributes)
			{
				meshopt_remapVertexBuffer(mesh.vertexAttributes.data(), mesh.vertexAttributes.data(), vertexCount, sizeof(StaticMeshVertexAttributes), remap.data());
				mesh.vertexAttributes.resize(unique);
			}
			if (hasFoliage)
			{
				meshopt_remapVertexBuffer(mesh.foliageVertices.data(), mesh.foliageVertices.data(), vertexCount, sizeof(FoliageVertexData), remap.data());
				mesh.foliageVertices.resize(unique);
			}
			return vertexCount - unique;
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

			// 点と三角形の最近点の重心座標 (u, v, w)(最近点 = u a + v b + w c。PointTriangleDistanceSq と同じ場合分け)。退化した三角形で
			// 有限にならなければ頂点 a を返す。
			[[nodiscard]] Vec3 ClosestPointBarycentric(const Vec3& p, const Vec3& a, const Vec3& b, const Vec3& c)
			{
				// 退化した三角形(重なる頂点・一直線)は 3 辺の線分への最近点のうち近いもの(面の公式は 0 / 0 になる)。
				const auto onEdges = [&]() -> Vec3
				{
					const auto segment = [&](const Vec3& u, const Vec3& w, float& outT)
					{
						const Vec3 uw{ Sub(w, u) };
						const float length{ Dot(uw, uw) };
						outT = length > 0.0f ? std::clamp(Dot(Sub(p, u), uw) / length, 0.0f, 1.0f) : 0.0f;
						const Vec3 d{ Sub(p, Add(u, Scale(uw, outT))) };
						return Dot(d, d);
					};
					float tab{ 0.0f }, tbc{ 0.0f }, tca{ 0.0f };
					const float dab{ segment(a, b, tab) };
					const float dbc{ segment(b, c, tbc) };
					const float dca{ segment(c, a, tca) };
					if (dab <= dbc && dab <= dca)
					{
						return Vec3{ 1.0f - tab, tab, 0.0f };
					}
					if (dbc <= dca)
					{
						return Vec3{ 0.0f, 1.0f - tbc, tbc };
					}
					return Vec3{ tca, 0.0f, 1.0f - tca };
				};
				const auto finite = [&](const Vec3& bary) -> Vec3
				{
					return (std::isfinite(bary.x) && std::isfinite(bary.y) && std::isfinite(bary.z)) ? bary : onEdges();
				};
				{
					const Vec3 e0{ Sub(b, a) };
					const Vec3 e1{ Sub(c, a) };
					const Vec3 n{ e0.y * e1.z - e0.z * e1.y, e0.z * e1.x - e0.x * e1.z, e0.x * e1.y - e0.y * e1.x };
					// 面積 0(相対 1e-12 以下)は退化として線分で測る。
					if (Dot(n, n) <= 1.0e-12f * Dot(e0, e0) * Dot(e1, e1))
					{
						return onEdges();
					}
				}
				const Vec3 ab{ Sub(b, a) };
				const Vec3 ac{ Sub(c, a) };
				const Vec3 ap{ Sub(p, a) };
				const float d1{ Dot(ab, ap) };
				const float d2{ Dot(ac, ap) };
				if (d1 <= 0.0f && d2 <= 0.0f)
				{
					return { 1.0f, 0.0f, 0.0f };
				}
				const Vec3 bp{ Sub(p, b) };
				const float d3{ Dot(ab, bp) };
				const float d4{ Dot(ac, bp) };
				if (d3 >= 0.0f && d4 <= d3)
				{
					return { 0.0f, 1.0f, 0.0f };
				}
				const float vc{ d1 * d4 - d3 * d2 };
				if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f)
				{
					const float v{ d1 / (d1 - d3) };
					return finite({ 1.0f - v, v, 0.0f });
				}
				const Vec3 cp{ Sub(p, c) };
				const float d5{ Dot(ab, cp) };
				const float d6{ Dot(ac, cp) };
				if (d6 >= 0.0f && d5 <= d6)
				{
					return { 0.0f, 0.0f, 1.0f };
				}
				const float vb{ d5 * d2 - d1 * d6 };
				if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f)
				{
					const float w{ d2 / (d2 - d6) };
					return finite({ 1.0f - w, 0.0f, w });
				}
				const float va{ d3 * d6 - d5 * d4 };
				if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f)
				{
					const float w{ (d4 - d3) / ((d4 - d3) + (d5 - d6)) };
					return finite({ 0.0f, 1.0f - w, w });
				}
				const float denom{ 1.0f / (va + vb + vc) };
				const float v{ vb * denom };
				const float w{ vc * denom };
				return finite({ 1.0f - v - w, v, w });
			}

			// §24 の法線の項の角度の上限(tan が発散しない。裏側の面・直交する面はここで頭打ち)。
			constexpr float kLod0NormalMaxDegrees{ 75.0f };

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

			// §24: 三角形列の AABB の木(葉 ≤ 4 枚。重心の広がりの最長軸の中央値で二分。並びは決定的)。問い合わせ = 点から「距離 + 法線の項」の最小で、
			// 誤差 ≥ 距離なので箱までの距離が暫定の最小以上の枝は見ない。一様格子(セル = 最長辺 ÷ 48 以下)は細長い資産でセルに三角形が集まって遅い
			// (LampStreet で既定の 30 倍)ので、こちらを使う。頂点の法線(withNormals)と三角形の平均辺長も持つ。
			class TriangleBvh final
			{
			public:
				TriangleBvh(const RenderMeshData& mesh, const std::vector<uint32_t>& indices, const bool withNormals)
				{
					const size_t count{ indices.size() / 3 };
					_triangles.resize(count);
					_meanEdge.resize(count);
					if (withNormals)
					{
						_normals.resize(count);
					}
					std::vector<Vec3> centroids(count);
					for (size_t t = 0; t < count; ++t)
					{
						for (uint32_t k = 0; k < 3; ++k)
						{
							const StaticMeshVertex& vertex{ mesh.vertices[indices[t * 3 + k]] };
							_triangles[t].v[k] = { vertex.position[0], vertex.position[1], vertex.position[2] };
							if (withNormals)
							{
								_normals[t].v[k] = { vertex.normal[0], vertex.normal[1], vertex.normal[2] };
							}
						}
						const Triangle& tri{ _triangles[t] };
						const auto length = [](const Vec3& d) { return std::sqrt(Dot(d, d)); };
						_meanEdge[t] = (length(Sub(tri.v[1], tri.v[0])) + length(Sub(tri.v[2], tri.v[1])) + length(Sub(tri.v[0], tri.v[2]))) / 3.0f;
						centroids[t] = Scale(Add(Add(tri.v[0], tri.v[1]), tri.v[2]), 1.0f / 3.0f);
					}
					if (count == 0)
					{
						return;
					}
					_order.resize(count);
					for (uint32_t t = 0; t < static_cast<uint32_t>(count); ++t)
					{
						_order[t] = t;
					}
					_nodes.reserve(count / kLeafTriangles * 2 + 1);
					Build(0, static_cast<uint32_t>(count), centroids, 0);
				}

				[[nodiscard]] bool Empty() const { return _triangles.empty(); }

				// 点 p から、この木の三角形への誤差の最小 = min_t (距離 + normalScale × 尺度 × tan(min(法線の角度差, 上限)))。
				// pn = p の法線(null か normalScale = 0 なら距離だけ)、sampleEdge = 尺度(負なら相手の三角形 t の平均辺長)。
				// maxForm(§57): min_t max(距離, normalScale × 尺度 × min(法線の角度差 [rad], 上限))(尺度 = sampleEdge。≥ 距離なので枝刈りはそのまま)。
				[[nodiscard]] float MinError(const Vec3& p, const Vec3* const pn, const float sampleEdge, const float normalScale, const float maxCos,
					const float maxTan, const bool maxForm = false) const
				{
					const bool useNormals{ normalScale > 0.0f && pn != nullptr && !_normals.empty() };
					float best{ FLT_MAX };
					uint32_t stack[kMaxStack];
					uint32_t top{ 0 };
					stack[top++] = 0;
					while (top > 0)
					{
						const Node& node{ _nodes[stack[--top]] };
						if (BoxDistanceSq(p, node) >= best * best)
						{
							continue;
						}
						if (node.count == 0)
						{
							const float left{ BoxDistanceSq(p, _nodes[node.left]) };
							const float right{ BoxDistanceSq(p, _nodes[node.right]) };
							// 近い方を後に積む(先に見る)。
							const bool leftFirst{ left <= right };
							ZEN_ASSERT(top + 2 <= kMaxStack);
							stack[top++] = leftFirst ? node.right : node.left;
							stack[top++] = leftFirst ? node.left : node.right;
							continue;
						}
						for (uint32_t i = node.first; i < node.first + node.count; ++i)
						{
							const uint32_t t{ _order[i] };
							const Triangle& tri{ _triangles[t] };
							const Vec3 bary{ ClosestPointBarycentric(p, tri.v[0], tri.v[1], tri.v[2]) };
							const Vec3 q{ Add(Add(Scale(tri.v[0], bary.x), Scale(tri.v[1], bary.y)), Scale(tri.v[2], bary.z)) };
							const Vec3 d{ Sub(p, q) };
							float error{ std::sqrt(Dot(d, d)) };
							if (useNormals && error < best)
							{
								const Triangle& n{ _normals[t] };
								const Vec3 normal{ Add(Add(Scale(n.v[0], bary.x), Scale(n.v[1], bary.y)), Scale(n.v[2], bary.z)) };
								const float lengths{ std::sqrt(Dot(normal, normal) * Dot(*pn, *pn)) };
								if (lengths > 1.0e-12f)
								{
									const float c{ Dot(normal, *pn) / lengths };
									if (maxForm)
									{
										const float angle{ c > maxCos ? std::acos(std::min(c, 1.0f)) : std::acos(maxCos) };
										error = std::max(error, normalScale * sampleEdge * angle);
									}
									else
									{
										const float tanAngle{ c > maxCos ? std::sqrt(std::max(0.0f, 1.0f - c * c)) / c : maxTan };
										error += normalScale * (sampleEdge >= 0.0f ? sampleEdge : _meanEdge[t]) * tanAngle;
									}
								}
							}
							best = std::min(best, error);
						}
					}
					return best;
				}

				// この木の三角形の標本点(頂点・辺の中点・重心)から other への誤差(MinError)を out に積む。maxTriangles > 0 なら三角形を等間隔に
				// 間引いてその枚数までにする(TriangleGrid::MaxSampleDistanceSqTo と同じ間引き)。thisIsOutput = この木が段の出力(法線の項の尺度 =
				// 標本の三角形の平均辺長)、false なら相手(出力)の三角形の平均辺長。
				// fixedLength ≥ 0(§57)= 法線の項を maxForm にし、尺度をこの値(グループで 1 つ)にする。
				void SampleErrorsTo(const TriangleBvh& other, const size_t maxTriangles, const float normalScale, const bool thisIsOutput,
					std::vector<float>& out, const float fixedLength = -1.0f) const
				{
					const float maxCos{ std::cos(Math::DegreesToRadians(kLod0NormalMaxDegrees)) };
					const float maxTan{ std::tan(Math::DegreesToRadians(kLod0NormalMaxDegrees)) };
					// 切り上げ(標本の三角形は maxTriangles 枚以下)。
					const size_t stride{ maxTriangles > 0 && _triangles.size() > maxTriangles ? (_triangles.size() + maxTriangles - 1) / maxTriangles : 1 };
					const bool useNormals{ normalScale > 0.0f && !_normals.empty() };
					constexpr float kThird{ 1.0f / 3.0f };
					constexpr float kWeights[7][3]{ { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.5f, 0.5f, 0.0f },
						{ 0.0f, 0.5f, 0.5f }, { 0.5f, 0.0f, 0.5f }, { kThird, kThird, kThird } };
					for (size_t t = 0; t < _triangles.size(); t += stride)
					{
						const Triangle& tri{ _triangles[t] };
						const float sampleEdge{ fixedLength >= 0.0f ? fixedLength : (thisIsOutput ? _meanEdge[t] : -1.0f) };
						for (const auto& w : kWeights)
						{
							const Vec3 s{ Add(Add(Scale(tri.v[0], w[0]), Scale(tri.v[1], w[1])), Scale(tri.v[2], w[2])) };
							Vec3 n{};
							if (useNormals)
							{
								const Triangle& tn{ _normals[t] };
								n = Add(Add(Scale(tn.v[0], w[0]), Scale(tn.v[1], w[1])), Scale(tn.v[2], w[2]));
							}
							out.push_back(other.MinError(s, useNormals ? &n : nullptr, sampleEdge, normalScale, maxCos, maxTan, fixedLength >= 0.0f));
						}
					}
				}

			private:
				struct Triangle final
				{
					Vec3 v[3];
				};
				struct Node final
				{
					Vec3 lo{ 0.0f, 0.0f, 0.0f };
					Vec3 hi{ 0.0f, 0.0f, 0.0f };
					uint32_t first{ 0 };
					uint32_t count{ 0 }; // 0 = 内部の節(left / right)、> 0 = 葉(_order[first .. first + count))
					uint32_t left{ 0 };
					uint32_t right{ 0 };
				};
				static constexpr uint32_t kLeafTriangles{ 4 };
				static constexpr uint32_t kMaxDepth{ 48 };
				static constexpr uint32_t kMaxStack{ kMaxDepth + 2 };
				[[nodiscard]] static float Axis(const Vec3& v, const uint32_t axis) { return axis == 0 ? v.x : (axis == 1 ? v.y : v.z); }
				[[nodiscard]] static float BoxDistanceSq(const Vec3& p, const Node& node)
				{
					const float dx{ std::max(std::max(node.lo.x - p.x, p.x - node.hi.x), 0.0f) };
					const float dy{ std::max(std::max(node.lo.y - p.y, p.y - node.hi.y), 0.0f) };
					const float dz{ std::max(std::max(node.lo.z - p.z, p.z - node.hi.z), 0.0f) };
					return dx * dx + dy * dy + dz * dz;
				}
				uint32_t Build(const uint32_t first, const uint32_t count, const std::vector<Vec3>& centroids, const uint32_t depth)
				{
					Node node{};
					node.lo = { FLT_MAX, FLT_MAX, FLT_MAX };
					node.hi = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
					Vec3 clo{ FLT_MAX, FLT_MAX, FLT_MAX };
					Vec3 chi{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
					for (uint32_t i = first; i < first + count; ++i)
					{
						const Triangle& tri{ _triangles[_order[i]] };
						for (const Vec3& v : tri.v)
						{
							node.lo = { std::min(node.lo.x, v.x), std::min(node.lo.y, v.y), std::min(node.lo.z, v.z) };
							node.hi = { std::max(node.hi.x, v.x), std::max(node.hi.y, v.y), std::max(node.hi.z, v.z) };
						}
						const Vec3& c{ centroids[_order[i]] };
						clo = { std::min(clo.x, c.x), std::min(clo.y, c.y), std::min(clo.z, c.z) };
						chi = { std::max(chi.x, c.x), std::max(chi.y, c.y), std::max(chi.z, c.z) };
					}
					const uint32_t index{ static_cast<uint32_t>(_nodes.size()) };
					_nodes.push_back(node);
					// 深さの上限(問い合わせの積み上げの上限)。中央値の二分なので 2^48 枚までは届かない。
					if (count <= kLeafTriangles || depth + 1 >= kMaxDepth)
					{
						_nodes[index].first = first;
						_nodes[index].count = count;
						return index;
					}
					const Vec3 extent{ Sub(chi, clo) };
					const uint32_t axis{ extent.x >= extent.y && extent.x >= extent.z ? 0u : (extent.y >= extent.z ? 1u : 2u) };
					const uint32_t mid{ first + count / 2 };
					std::nth_element(_order.begin() + first, _order.begin() + mid, _order.begin() + first + count, [&](const uint32_t a, const uint32_t b)
					{
						const float ca{ Axis(centroids[a], axis) };
						const float cb{ Axis(centroids[b], axis) };
						return ca < cb || (ca == cb && a < b);
					});
					const uint32_t left{ Build(first, mid - first, centroids, depth + 1) };
					const uint32_t right{ Build(mid, first + count - mid, centroids, depth + 1) };
					_nodes[index].left = left;
					_nodes[index].right = right;
					return index;
				}
				std::vector<Triangle> _triangles{};
				std::vector<Triangle> _normals{}; // withNormals のときだけ
				std::vector<float> _meanEdge{};
				std::vector<uint32_t> _order{};
				std::vector<Node> _nodes{};
			};
		}

		// 入力の三角形列と出力の三角形列の位置の標本距離(両方向の最大)。どちらかが空なら 0(呼び出し側が別に扱う)。
		// inputMaxTriangles > 0 なら入力側の標本をその枚数まで間引く(LOD0 全体を相手にするときの近似)。
		// 三角形の列の辺の平均の長さ(§57 の GroupMeanEdge・§101 の StepSampled の長さの基準)。
		[[nodiscard]] float GroupMeanEdgeOf(const RenderMeshData& mesh, const std::vector<uint32_t>& indices)
		{
			double edgeSum{ 0.0 };
			size_t edgeCount{ 0 };
			for (size_t i = 0; i + 2 < indices.size(); i += 3)
			{
				for (uint32_t k = 0; k < 3; ++k)
				{
					const float* a{ mesh.vertices[indices[i + k]].position };
					const float* b{ mesh.vertices[indices[i + (k + 1) % 3]].position };
					edgeSum += std::sqrt(static_cast<double>((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2])));
					++edgeCount;
				}
			}
			return edgeCount != 0 ? static_cast<float>(edgeSum / static_cast<double>(edgeCount)) : 0.0f;
		}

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

		// 標本の誤差の分位(quantile ≥ 1 = 最大)。values の並びは変わる。空なら 0。
		[[nodiscard]] float QuantileOf(std::vector<float>& values, const float quantile)
		{
			if (values.empty())
			{
				return 0.0f;
			}
			if (quantile >= 1.0f)
			{
				return *std::max_element(values.begin(), values.end());
			}
			const double rank{ std::ceil(static_cast<double>(std::max(quantile, 0.0f)) * static_cast<double>(values.size())) };
			const size_t at{ std::min(values.size() - 1, static_cast<size_t>(std::max(rank, 1.0)) - 1) };
			std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(at), values.end());
			return values[at];
		}

		// §24(MeshletLodErrorSource::Lod0Sampled): 段の出力と、そのグループが覆う LOD0 の面との両方向の標本誤差(方向ごとの分位の大きい方)。
		// 標本点の誤差 = 相手の面までの距離(normalScale > 0 なら + 法線の項。TriangleBvh::MinError)。LOD0 側の標本は lod0MaxTriangles 枚まで
		// 等間隔に間引く(相手としての LOD0 は全部の三角形)。どちらかが空なら 0。
		// normalLength ≥ 0(§57)= 標本点の誤差 = min_t max(距離, normalScale × normalLength × 法線の角度差 [rad])(尺度はグループで 1 つ)。
		[[nodiscard]] float Lod0SampleError(const RenderMeshData& mesh, const std::vector<uint32_t>& lod0, const std::vector<uint32_t>& output,
			const size_t lod0MaxTriangles, const float quantile, const float normalScale, const float normalLength = -1.0f)
		{
			const bool normals{ normalScale > 0.0f };
			const sample_distance::TriangleBvh source{ mesh, lod0, normals };
			const sample_distance::TriangleBvh result{ mesh, output, normals };
			if (source.Empty() || result.Empty())
			{
				return 0.0f;
			}
			std::vector<float> errors{};
			source.SampleErrorsTo(result, lod0MaxTriangles, normalScale, /*thisIsOutput*/ false, errors, normalLength);
			const float fromLod0{ QuantileOf(errors, quantile) };
			errors.clear();
			result.SampleErrorsTo(source, 0, normalScale, /*thisIsOutput*/ true, errors, normalLength);
			return std::max(fromLod0, QuantileOf(errors, quantile));
		}

		// §43: 被覆(シルエット)の差。参照と出力を 13 方向の正射影でラスタし、失った / 増えた被覆を長さに換算する(RenderMesh.h の説明)。
		namespace coverage
		{
			// 距離が無い画素の印(被覆の画素は 0)。格子の対角の 2 乗(≤ 2 × resolution²)より十分大きい有限値にして、放物線の下包絡の計算を分岐なしにする。
			constexpr double kFar{ 1.0e12 };

			// 1 次元の二乗距離変換(Felzenszwalb & Huttenlocher 2012, "Distance Transforms of Sampled Functions" の放物線の下包絡)。
			// f = 入力(被覆の画素 0・それ以外 kFar 以上)、out[q] = min_p ((q − p)² + f[p])。n ≥ 1。
			void DistanceTransform1D(const double* const f, const size_t n, double* const out, std::vector<int32_t>& v, std::vector<double>& z)
			{
				v.assign(n, 0);
				z.assign(n + 1, 0.0);
				int32_t k{ 0 };
				z[0] = -DBL_MAX;
				z[1] = DBL_MAX;
				const auto intersect = [&](const int32_t q, const int32_t p)
				{
					return ((f[q] + static_cast<double>(q) * q) - (f[p] + static_cast<double>(p) * p)) / (2.0 * static_cast<double>(q - p));
				};
				for (int32_t q = 1; q < static_cast<int32_t>(n); ++q)
				{
					double s{ intersect(q, v[static_cast<size_t>(k)]) };
					while (k > 0 && s <= z[static_cast<size_t>(k)])
					{
						--k;
						s = intersect(q, v[static_cast<size_t>(k)]);
					}
					++k;
					v[static_cast<size_t>(k)] = q;
					z[static_cast<size_t>(k)] = s;
					z[static_cast<size_t>(k) + 1] = DBL_MAX;
				}
				k = 0;
				for (int32_t q = 0; q < static_cast<int32_t>(n); ++q)
				{
					while (z[static_cast<size_t>(k) + 1] < static_cast<double>(q))
					{
						++k;
					}
					const int32_t p{ v[static_cast<size_t>(k)] };
					out[q] = static_cast<double>(q - p) * (q - p) + f[p];
				}
			}

			// 2 次元の二乗距離変換(行 → 列の分離)。covered の画素は 0、他は最も近い covered の画素中心までの二乗距離(画素単位)。被覆が無い列・行は kFar 以上。
			void DistanceTransform2D(const std::vector<uint8_t>& covered, const uint32_t width, const uint32_t height, std::vector<double>& outSq)
			{
				outSq.assign(static_cast<size_t>(width) * height, kFar);
				std::vector<double> f(std::max(width, height)), g(std::max(width, height));
				std::vector<int32_t> v{};
				std::vector<double> z{};
				for (uint32_t y = 0; y < height; ++y)
				{
					for (uint32_t x = 0; x < width; ++x)
					{
						f[x] = covered[static_cast<size_t>(y) * width + x] != 0 ? 0.0 : kFar;
					}
					DistanceTransform1D(f.data(), width, g.data(), v, z);
					for (uint32_t x = 0; x < width; ++x)
					{
						outSq[static_cast<size_t>(y) * width + x] = g[x];
					}
				}
				for (uint32_t x = 0; x < width; ++x)
				{
					for (uint32_t y = 0; y < height; ++y)
					{
						f[y] = outSq[static_cast<size_t>(y) * width + x];
					}
					DistanceTransform1D(f.data(), height, g.data(), v, z);
					for (uint32_t y = 0; y < height; ++y)
					{
						outSq[static_cast<size_t>(y) * width + x] = g[y];
					}
				}
			}

			struct Basis final
			{
				float u[3];
				float v[3];
			};
			// 方向 d に直交する正規直交基底(u, v)。d は単位ベクトル。
			[[nodiscard]] Basis BasisOf(const float d[3])
			{
				const float ax{ std::fabs(d[0]) }, ay{ std::fabs(d[1]) }, az{ std::fabs(d[2]) };
				const float helper[3]{ ax <= ay && ax <= az ? 1.0f : 0.0f, ay < ax && ay <= az ? 1.0f : 0.0f, az < ax && az < ay ? 1.0f : 0.0f };
				float u[3]{ helper[1] * d[2] - helper[2] * d[1], helper[2] * d[0] - helper[0] * d[2], helper[0] * d[1] - helper[1] * d[0] };
				const float lengthU{ std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]) };
				for (float& c : u)
				{
					c /= lengthU;
				}
				Basis b{};
				std::copy(u, u + 3, b.u);
				b.v[0] = d[1] * u[2] - d[2] * u[1];
				b.v[1] = d[2] * u[0] - d[0] * u[2];
				b.v[2] = d[0] * u[1] - d[1] * u[0];
				return b;
			}

			// 三角形列を格子へラスタ(画素中心が三角形の内側か。辺の上は内側。向きは問わない)。
			void Rasterize(const RenderMeshData& mesh, const std::vector<uint32_t>& indices, const Basis& basis, const float originU, const float originV,
				const float pixel, const uint32_t width, const uint32_t height, std::vector<uint8_t>& covered)
			{
				const float* const positions{ PositionsOf(mesh) };
				const size_t stride{ sizeof(StaticMeshVertex) / sizeof(float) };
				const auto project = [&](const uint32_t vertex, float& outX, float& outY)
				{
					const float* const p{ positions + vertex * stride };
					outX = ((p[0] * basis.u[0] + p[1] * basis.u[1] + p[2] * basis.u[2]) - originU) / pixel;
					outY = ((p[0] * basis.v[0] + p[1] * basis.v[1] + p[2] * basis.v[2]) - originV) / pixel;
				};
				for (size_t t = 0; t + 2 < indices.size(); t += 3)
				{
					float x[3], y[3];
					for (uint32_t k = 0; k < 3; ++k)
					{
						project(indices[t + k], x[k], y[k]);
					}
					const float area{ (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]) };
					if (!(std::fabs(area) > 1.0e-12f))
					{
						continue; // この方向では退化(辺で見ている)= 被覆なし
					}
					const float sign{ area > 0.0f ? 1.0f : -1.0f };
					const int32_t x0{ std::max(0, static_cast<int32_t>(std::floor(std::min({ x[0], x[1], x[2] }) - 0.5f))) };
					const int32_t x1{ std::min(static_cast<int32_t>(width) - 1, static_cast<int32_t>(std::ceil(std::max({ x[0], x[1], x[2] }) - 0.5f))) };
					const int32_t y0{ std::max(0, static_cast<int32_t>(std::floor(std::min({ y[0], y[1], y[2] }) - 0.5f))) };
					const int32_t y1{ std::min(static_cast<int32_t>(height) - 1, static_cast<int32_t>(std::ceil(std::max({ y[0], y[1], y[2] }) - 0.5f))) };
					for (int32_t py = y0; py <= y1; ++py)
					{
						const float cy{ static_cast<float>(py) + 0.5f };
						for (int32_t px = x0; px <= x1; ++px)
						{
							const float cx{ static_cast<float>(px) + 0.5f };
							const float e0{ ((x[1] - x[0]) * (cy - y[0]) - (cx - x[0]) * (y[1] - y[0])) * sign };
							const float e1{ ((x[2] - x[1]) * (cy - y[1]) - (cx - x[1]) * (y[2] - y[1])) * sign };
							const float e2{ ((x[0] - x[2]) * (cy - y[2]) - (cx - x[2]) * (y[0] - y[2])) * sign };
							if (e0 >= 0.0f && e1 >= 0.0f && e2 >= 0.0f)
							{
								covered[static_cast<size_t>(py) * width + static_cast<size_t>(px)] = 1;
							}
						}
					}
				}
			}

			// 被覆の輪郭長(画素単位): 4 近傍で被覆が違う辺の数(格子の外は被覆なし)。
			[[nodiscard]] uint64_t PerimeterOf(const std::vector<uint8_t>& covered, const uint32_t width, const uint32_t height)
			{
				uint64_t edges{ 0 };
				for (uint32_t y = 0; y < height; ++y)
				{
					for (uint32_t x = 0; x < width; ++x)
					{
						if (covered[static_cast<size_t>(y) * width + x] == 0)
						{
							continue;
						}
						edges += (x == 0 || covered[static_cast<size_t>(y) * width + x - 1] == 0) ? 1u : 0u;
						edges += (x + 1 == width || covered[static_cast<size_t>(y) * width + x + 1] == 0) ? 1u : 0u;
						edges += (y == 0 || covered[(static_cast<size_t>(y) - 1) * width + x] == 0) ? 1u : 0u;
						edges += (y + 1 == height || covered[(static_cast<size_t>(y) + 1) * width + x] == 0) ? 1u : 0u;
					}
				}
				return edges;
			}

			// 13 方向(軸 3・辺の対角 6・頂点の対角 4。単位ベクトル)。
			constexpr uint32_t kDirectionCount{ 13 };
			constexpr float kR2{ 0.70710678f };
			constexpr float kR3{ 0.57735027f };
			constexpr float kDirections[kDirectionCount][3]{
				{ 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f },
				{ kR2, kR2, 0.0f }, { kR2, -kR2, 0.0f }, { kR2, 0.0f, kR2 }, { kR2, 0.0f, -kR2 }, { 0.0f, kR2, kR2 }, { 0.0f, kR2, -kR2 },
				{ kR3, kR3, kR3 }, { kR3, kR3, -kR3 }, { kR3, -kR3, kR3 }, { kR3, -kR3, -kR3 },
			};
		}

		[[nodiscard]] MeshletCoverageDeviation CoverageDeviationOf(const RenderMeshData& mesh, const std::vector<uint32_t>& reference,
			const std::vector<uint32_t>& output, const uint32_t resolution)
		{
			MeshletCoverageDeviation result{};
			if (reference.size() < 3 || output.size() < 3 || resolution < 2)
			{
				return result;
			}
			const float* const positions{ PositionsOf(mesh) };
			const size_t stride{ sizeof(StaticMeshVertex) / sizeof(float) };
			std::vector<uint8_t> coveredReference{}, coveredOutput{};
			std::vector<double> distanceSq{};
			for (uint32_t direction = 0; direction < coverage::kDirectionCount; ++direction)
			{
				const coverage::Basis basis{ coverage::BasisOf(coverage::kDirections[direction]) };
				// 両方を包む矩形(余白 1 画素)。
				float minU{ FLT_MAX }, maxU{ -FLT_MAX }, minV{ FLT_MAX }, maxV{ -FLT_MAX };
				for (const std::vector<uint32_t>* const list : { &reference, &output })
				{
					for (const uint32_t vertex : *list)
					{
						const float* const p{ positions + vertex * stride };
						const float u{ p[0] * basis.u[0] + p[1] * basis.u[1] + p[2] * basis.u[2] };
						const float v{ p[0] * basis.v[0] + p[1] * basis.v[1] + p[2] * basis.v[2] };
						minU = std::min(minU, u);
						maxU = std::max(maxU, u);
						minV = std::min(minV, v);
						maxV = std::max(maxV, v);
					}
				}
				const float extent{ std::max(maxU - minU, maxV - minV) };
				if (!(extent > 0.0f) || !std::isfinite(extent))
				{
					continue;
				}
				const float pixel{ extent / static_cast<float>(resolution) };
				const uint32_t width{ static_cast<uint32_t>(std::ceil((maxU - minU) / pixel)) + 2u };
				const uint32_t height{ static_cast<uint32_t>(std::ceil((maxV - minV) / pixel)) + 2u };
				const float originU{ minU - pixel }, originV{ minV - pixel };
				coveredReference.assign(static_cast<size_t>(width) * height, 0);
				coveredOutput.assign(static_cast<size_t>(width) * height, 0);
				coverage::Rasterize(mesh, reference, basis, originU, originV, pixel, width, height, coveredReference);
				coverage::Rasterize(mesh, output, basis, originU, originV, pixel, width, height, coveredOutput);
				uint64_t referenceArea{ 0 }, lost{ 0 }, gained{ 0 };
				for (size_t i = 0; i < coveredReference.size(); ++i)
				{
					referenceArea += coveredReference[i];
					lost += (coveredReference[i] != 0 && coveredOutput[i] == 0) ? 1u : 0u;
					gained += (coveredOutput[i] != 0 && coveredReference[i] == 0) ? 1u : 0u;
				}
				if (lost == 0 && gained == 0)
				{
					continue;
				}
				const uint64_t perimeter{ coverage::PerimeterOf(coveredReference, width, height) + coverage::PerimeterOf(coveredOutput, width, height) };
				if (perimeter > 0)
				{
					result.areaPerPerimeter = std::max(result.areaPerPerimeter,
						static_cast<float>(static_cast<double>(lost + gained) / (0.5 * static_cast<double>(perimeter))) * pixel);
				}
				if (referenceArea > 0)
				{
					result.lostAreaFraction = std::max(result.lostAreaFraction, static_cast<float>(static_cast<double>(lost) / static_cast<double>(referenceArea)));
				}
				// 失った画素 → 出力の被覆 / 増えた画素 → 参照の被覆 の最遠距離(画素中心の距離 − 0.5 画素 ≈ 輪郭までの距離)。
				double farthestSq{ 0.0 };
				const auto farthest = [&](const std::vector<uint8_t>& from, const std::vector<uint8_t>& to)
				{
					coverage::DistanceTransform2D(to, width, height, distanceSq);
					for (size_t i = 0; i < from.size(); ++i)
					{
						if (from[i] != 0 && to[i] == 0 && distanceSq[i] < 0.5 * coverage::kFar)
						{
							farthestSq = std::max(farthestSq, distanceSq[i]);
						}
					}
				};
				if (lost > 0)
				{
					farthest(coveredReference, coveredOutput);
				}
				if (gained > 0)
				{
					farthest(coveredOutput, coveredReference);
				}
				result.hausdorff = std::max(result.hausdorff, static_cast<float>(std::max(std::sqrt(farthestSq) - 0.5, 0.0)) * pixel);
			}
			return result;
		}

		// §45: cook 時の多方向レンダリングによる切り替えの重要度(MeshletViewImportance)。資産の LOD0 を N 方向の正射影で深度 + 法線に
		// ラスタして持ち(Context)、グループごとに子の切り口と親の切り口を同じ格子にラスタして、資産の深度で隠れた分を除いて差の画素を数える。
		namespace view_importance
		{
			// 1 方向の格子(資産全体)。深度 = 方向 d に沿った距離(小さいほど手前)。FLT_MAX = 無し。法線は × 127 の int8(描く向き = 視点側へ向ける)。
			struct View final
			{
				float d[3]{};
				coverage::Basis basis{};
				float originU{ 0.0f }, originV{ 0.0f };
				uint32_t width{ 0 }, height{ 0 };
				std::vector<float> depth{};
				std::vector<int8_t> normal{};
			};

			// ラスタの書き先(格子の中の矩形。資産全体の格子なら x0 = y0 = 0)。
			struct Target final
			{
				uint32_t x0{ 0 }, y0{ 0 }, width{ 0 }, height{ 0 };
				float* depth{ nullptr };
				int8_t* normal{ nullptr };
			};

			// N 方向(フィボナッチ球。単位ベクトル)。
			void FibonacciDirections(const uint32_t count, std::vector<std::array<float, 3>>& out)
			{
				out.resize(count);
				const double golden{ std::numbers::pi * (3.0 - std::sqrt(5.0)) };
				for (uint32_t i = 0; i < count; ++i)
				{
					const double z{ 1.0 - 2.0 * (static_cast<double>(i) + 0.5) / static_cast<double>(count) };
					const double r{ std::sqrt(std::max(0.0, 1.0 - z * z)) };
					const double phi{ golden * static_cast<double>(i) };
					out[i] = { static_cast<float>(r * std::cos(phi)), static_cast<float>(z), static_cast<float>(r * std::sin(phi)) };
				}
			}

			// 三角形列を深度テスト付きでラスタ(画素中心。辺の上は内側。向きは問わない。法線は頂点法線の重心補間 = 無ければ面の法線)。
			void Rasterize(const RenderMeshData& mesh, const std::vector<uint32_t>& indices, const View& view, const float pixel, Target& target)
			{
				const float* const positions{ PositionsOf(mesh) };
				const size_t stride{ sizeof(StaticMeshVertex) / sizeof(float) };
				const int32_t rx0{ static_cast<int32_t>(target.x0) }, ry0{ static_cast<int32_t>(target.y0) };
				const int32_t rx1{ rx0 + static_cast<int32_t>(target.width) - 1 }, ry1{ ry0 + static_cast<int32_t>(target.height) - 1 };
				for (size_t t = 0; t + 2 < indices.size(); t += 3)
				{
					float x[3], y[3], z[3], n[3][3];
					const float* p[3];
					for (uint32_t k = 0; k < 3; ++k)
					{
						p[k] = positions + indices[t + k] * stride;
						x[k] = ((p[k][0] * view.basis.u[0] + p[k][1] * view.basis.u[1] + p[k][2] * view.basis.u[2]) - view.originU) / pixel;
						y[k] = ((p[k][0] * view.basis.v[0] + p[k][1] * view.basis.v[1] + p[k][2] * view.basis.v[2]) - view.originV) / pixel;
						z[k] = p[k][0] * view.d[0] + p[k][1] * view.d[1] + p[k][2] * view.d[2];
						const StaticMeshVertex& vertex{ mesh.vertices[indices[t + k]] };
						n[k][0] = vertex.normal[0];
						n[k][1] = vertex.normal[1];
						n[k][2] = vertex.normal[2];
					}
					const float area{ (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]) };
					if (!(std::fabs(area) > 1.0e-12f))
					{
						continue;
					}
					// 面の法線(頂点法線が無いときの代わり)。
					const float e1[3]{ p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2] };
					const float e2[3]{ p[2][0] - p[0][0], p[2][1] - p[0][1], p[2][2] - p[0][2] };
					float face[3]{ e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
					const float faceLength{ std::sqrt(face[0] * face[0] + face[1] * face[1] + face[2] * face[2]) };
					if (faceLength > 0.0f)
					{
						face[0] /= faceLength;
						face[1] /= faceLength;
						face[2] /= faceLength;
					}
					const float sign{ area > 0.0f ? 1.0f : -1.0f };
					const float invArea{ 1.0f / std::fabs(area) };
					const int32_t x0{ std::max(rx0, static_cast<int32_t>(std::floor(std::min({ x[0], x[1], x[2] }) - 0.5f))) };
					const int32_t x1{ std::min(rx1, static_cast<int32_t>(std::ceil(std::max({ x[0], x[1], x[2] }) - 0.5f))) };
					const int32_t y0{ std::max(ry0, static_cast<int32_t>(std::floor(std::min({ y[0], y[1], y[2] }) - 0.5f))) };
					const int32_t y1{ std::min(ry1, static_cast<int32_t>(std::ceil(std::max({ y[0], y[1], y[2] }) - 0.5f))) };
					for (int32_t py = y0; py <= y1; ++py)
					{
						const float cy{ static_cast<float>(py) + 0.5f };
						for (int32_t px = x0; px <= x1; ++px)
						{
							const float cx{ static_cast<float>(px) + 0.5f };
							const float e0{ ((x[1] - x[0]) * (cy - y[0]) - (cx - x[0]) * (y[1] - y[0])) * sign };
							const float f1{ ((x[2] - x[1]) * (cy - y[1]) - (cx - x[1]) * (y[2] - y[1])) * sign };
							const float f2{ ((x[0] - x[2]) * (cy - y[2]) - (cx - x[2]) * (y[0] - y[2])) * sign };
							if (e0 < 0.0f || f1 < 0.0f || f2 < 0.0f)
							{
								continue;
							}
							// 重心座標: 辺 (v1, v2) の関数 = v0 の重み。
							const float w0{ f1 * invArea }, w1{ f2 * invArea }, w2{ e0 * invArea };
							const float depth{ w0 * z[0] + w1 * z[1] + w2 * z[2] };
							const size_t i{ static_cast<size_t>(py - ry0) * target.width + static_cast<size_t>(px - rx0) };
							if (!(depth < target.depth[i]))
							{
								continue;
							}
							target.depth[i] = depth;
							float normal[3]{ w0 * n[0][0] + w1 * n[1][0] + w2 * n[2][0], w0 * n[0][1] + w1 * n[1][1] + w2 * n[2][1],
								w0 * n[0][2] + w1 * n[1][2] + w2 * n[2][2] };
							const float lengthSq{ normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2] };
							if (lengthSq > 1.0e-12f)
							{
								const float inv{ 1.0f / std::sqrt(lengthSq) };
								normal[0] *= inv;
								normal[1] *= inv;
								normal[2] *= inv;
							}
							else
							{
								std::copy(face, face + 3, normal);
							}
							// 視点側(−d)へ向ける(両面を同じ向きで比べる)。
							if (normal[0] * view.d[0] + normal[1] * view.d[1] + normal[2] * view.d[2] > 0.0f)
							{
								normal[0] = -normal[0];
								normal[1] = -normal[1];
								normal[2] = -normal[2];
							}
							for (uint32_t k = 0; k < 3; ++k)
							{
								target.normal[i * 3 + k] = static_cast<int8_t>(std::lround(std::clamp(normal[k], -1.0f, 1.0f) * 127.0f));
							}
						}
					}
				}
			}

			class Context final
			{
			public:
				Context(const RenderMeshData& mesh, const std::vector<uint32_t>& occluders, const uint32_t directions, const uint32_t resolution)
				{
					std::vector<std::array<float, 3>> dirs{};
					FibonacciDirections(std::max(directions, 1u), dirs);
					const float* const positions{ PositionsOf(mesh) };
					const size_t stride{ sizeof(StaticMeshVertex) / sizeof(float) };
					views_.resize(dirs.size());
					std::vector<std::array<float, 4>> bounds(dirs.size()); // minU, maxU, minV, maxV
					float extent{ 0.0f };
					for (size_t k = 0; k < dirs.size(); ++k)
					{
						View& view{ views_[k] };
						std::copy(dirs[k].begin(), dirs[k].end(), view.d);
						view.basis = coverage::BasisOf(view.d);
						float minU{ FLT_MAX }, maxU{ -FLT_MAX }, minV{ FLT_MAX }, maxV{ -FLT_MAX };
						for (const uint32_t vertex : occluders)
						{
							const float* const p{ positions + vertex * stride };
							const float u{ p[0] * view.basis.u[0] + p[1] * view.basis.u[1] + p[2] * view.basis.u[2] };
							const float v{ p[0] * view.basis.v[0] + p[1] * view.basis.v[1] + p[2] * view.basis.v[2] };
							minU = std::min(minU, u);
							maxU = std::max(maxU, u);
							minV = std::min(minV, v);
							maxV = std::max(maxV, v);
						}
						if (occluders.empty())
						{
							minU = maxU = minV = maxV = 0.0f;
						}
						bounds[k] = { minU, maxU, minV, maxV };
						extent = std::max(extent, std::max(maxU - minU, maxV - minV));
					}
					if (!(extent > 0.0f) || !std::isfinite(extent))
					{
						views_.clear();
						return;
					}
					pixel_ = extent / static_cast<float>(std::max(resolution, 2u));
					for (size_t k = 0; k < views_.size(); ++k)
					{
						View& view{ views_[k] };
						view.width = static_cast<uint32_t>(std::ceil((bounds[k][1] - bounds[k][0]) / pixel_)) + 2u;
						view.height = static_cast<uint32_t>(std::ceil((bounds[k][3] - bounds[k][2]) / pixel_)) + 2u;
						view.originU = bounds[k][0] - pixel_;
						view.originV = bounds[k][2] - pixel_;
						view.depth.assign(static_cast<size_t>(view.width) * view.height, FLT_MAX);
						view.normal.assign(static_cast<size_t>(view.width) * view.height * 3, 0);
						Target target{ 0, 0, view.width, view.height, view.depth.data(), view.normal.data() };
						Rasterize(mesh, occluders, view, pixel_, target);
					}
				}

				[[nodiscard]] float PixelWorld() const { return pixel_; }

				// 子の切り口 children → 親の切り口 output の切り替え。eps = 深度のゆるみ(world)。
				[[nodiscard]] MeshletViewImportance Measure(const RenderMeshData& mesh, const std::vector<uint32_t>& children,
					const std::vector<uint32_t>& output, const float eps) const
				{
					MeshletViewImportance result{};
					result.pixelWorld = pixel_;
					if (views_.empty() || children.size() < 3)
					{
						return result;
					}
					const float* const positions{ PositionsOf(mesh) };
					const size_t stride{ sizeof(StaticMeshVertex) / sizeof(float) };
					std::vector<float> childDepth{}, outDepth{};
					std::vector<int8_t> childNormal{}, outNormal{};
					for (const View& view : views_)
					{
						// 子 ∪ 親を包む矩形(余白 1 画素)を格子の中に切る。
						float minU{ FLT_MAX }, maxU{ -FLT_MAX }, minV{ FLT_MAX }, maxV{ -FLT_MAX };
						for (const std::vector<uint32_t>* const list : { &children, &output })
						{
							for (const uint32_t vertex : *list)
							{
								const float* const p{ positions + vertex * stride };
								const float u{ p[0] * view.basis.u[0] + p[1] * view.basis.u[1] + p[2] * view.basis.u[2] };
								const float v{ p[0] * view.basis.v[0] + p[1] * view.basis.v[1] + p[2] * view.basis.v[2] };
								minU = std::min(minU, u);
								maxU = std::max(maxU, u);
								minV = std::min(minV, v);
								maxV = std::max(maxV, v);
							}
						}
						const int32_t gx1{ static_cast<int32_t>(view.width) - 1 }, gy1{ static_cast<int32_t>(view.height) - 1 };
						const int32_t x0{ std::clamp(static_cast<int32_t>(std::floor((minU - view.originU) / pixel_)) - 1, 0, gx1) };
						const int32_t x1{ std::clamp(static_cast<int32_t>(std::ceil((maxU - view.originU) / pixel_)) + 1, 0, gx1) };
						const int32_t y0{ std::clamp(static_cast<int32_t>(std::floor((minV - view.originV) / pixel_)) - 1, 0, gy1) };
						const int32_t y1{ std::clamp(static_cast<int32_t>(std::ceil((maxV - view.originV) / pixel_)) + 1, 0, gy1) };
						if (x1 < x0 || y1 < y0)
						{
							continue;
						}
						const uint32_t width{ static_cast<uint32_t>(x1 - x0 + 1) }, height{ static_cast<uint32_t>(y1 - y0 + 1) };
						childDepth.assign(static_cast<size_t>(width) * height, FLT_MAX);
						outDepth.assign(static_cast<size_t>(width) * height, FLT_MAX);
						childNormal.assign(static_cast<size_t>(width) * height * 3, 0);
						outNormal.assign(static_cast<size_t>(width) * height * 3, 0);
						Target childTarget{ static_cast<uint32_t>(x0), static_cast<uint32_t>(y0), width, height, childDepth.data(), childNormal.data() };
						Target outTarget{ static_cast<uint32_t>(x0), static_cast<uint32_t>(y0), width, height, outDepth.data(), outNormal.data() };
						Rasterize(mesh, children, view, pixel_, childTarget);
						Rasterize(mesh, output, view, pixel_, outTarget);
						const auto maxAbsDiff = [](const int8_t* const a, const int8_t* const b)
						{
							int32_t m{ 0 };
							for (uint32_t k = 0; k < 3; ++k)
							{
								m = std::max(m, std::abs(static_cast<int32_t>(a[k]) - static_cast<int32_t>(b[k])));
							}
							return m;
						};
						const auto tallyDiff = [&](const int32_t m)
						{
							result.diff8Pixels += m >= 8 ? 1u : 0u;
							result.diff32Pixels += m >= 32 ? 1u : 0u;
						};
						// 見える子の画素の印(輪郭の数え上げ用)。
						std::vector<uint8_t> childVisible(static_cast<size_t>(width) * height, 0);
						uint64_t visibleHere{ 0 };
						for (uint32_t ly = 0; ly < height; ++ly)
						{
							for (uint32_t lx = 0; lx < width; ++lx)
							{
								const size_t i{ static_cast<size_t>(ly) * width + lx };
								const size_t gi{ static_cast<size_t>(y0 + static_cast<int32_t>(ly)) * view.width + static_cast<size_t>(x0 + static_cast<int32_t>(lx)) };
								const float g{ view.depth[gi] };
								const bool cCovered{ childDepth[i] < FLT_MAX };
								const bool cVisible{ cCovered && childDepth[i] <= g + eps };
								const bool oVisible{ outDepth[i] < FLT_MAX && outDepth[i] <= g + eps };
								result.coveredPixels += cCovered ? 1u : 0u;
								if (cVisible)
								{
									childVisible[i] = 1;
									++visibleHere;
								}
								if (cVisible && oVisible)
								{
									tallyDiff(maxAbsDiff(&childNormal[i * 3], &outNormal[i * 3]));
								}
								else if (cVisible)
								{
									// 失った被覆: 子の奥に資産の別の面があればその法線と比べる。無ければ(背景か、資産の面 = 子そのもの)差。
									tallyDiff(g > childDepth[i] + eps && g < FLT_MAX ? maxAbsDiff(&childNormal[i * 3], &view.normal[gi * 3]) : 255);
								}
								else if (oVisible)
								{
									// 増えた被覆: 手前に出た親と、その画素に見えていた面(資産の面か背景)との差。
									tallyDiff(g < FLT_MAX ? maxAbsDiff(&outNormal[i * 3], &view.normal[gi * 3]) : 255);
								}
							}
						}
						if (visibleHere == 0)
						{
							continue;
						}
						++result.directionsVisible;
						result.visiblePixels += visibleHere;
						// 輪郭(見える子の被覆の 4 近傍の辺)とシルエット(4 近傍に背景か明らかに遠い面がある見える画素)。
						for (uint32_t ly = 0; ly < height; ++ly)
						{
							for (uint32_t lx = 0; lx < width; ++lx)
							{
								const size_t i{ static_cast<size_t>(ly) * width + lx };
								if (childVisible[i] == 0)
								{
									continue;
								}
								const int32_t gx{ x0 + static_cast<int32_t>(lx) }, gy{ y0 + static_cast<int32_t>(ly) };
								bool silhouette{ false };
								const int32_t offsets[4][2]{ { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
								for (const auto& o : offsets)
								{
									const int32_t nx{ static_cast<int32_t>(lx) + o[0] }, ny{ static_cast<int32_t>(ly) + o[1] };
									const bool inside{ nx >= 0 && ny >= 0 && nx < static_cast<int32_t>(width) && ny < static_cast<int32_t>(height) };
									const bool neighbourVisible{ inside && childVisible[static_cast<size_t>(ny) * width + static_cast<size_t>(nx)] != 0 };
									result.perimeterPixels += neighbourVisible ? 0u : 1u;
									const int32_t ggx{ gx + o[0] }, ggy{ gy + o[1] };
									const float neighbourDepth{ (ggx >= 0 && ggy >= 0 && ggx <= gx1 && ggy <= gy1)
										? view.depth[static_cast<size_t>(ggy) * view.width + static_cast<size_t>(ggx)] : FLT_MAX };
									silhouette = silhouette || neighbourDepth > childDepth[i] + eps;
								}
								result.silhouettePixels += silhouette ? 1u : 0u;
							}
						}
					}
					return result;
				}

			private:
				std::vector<View> views_{};
				float pixel_{ 0.0f };
			};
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
			Coverage,      // 被覆(シルエット)の差の項(§43・opt-in)が下限として勝った / 足された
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
			case StepErrorSource::Coverage:
				++diag.stepErrorFromCoverage;
				break;
			case StepErrorSource::Other:
				++diag.stepErrorOther;
				break;
			}
			diag.stepErrorSum += static_cast<double>(stepError);
			diag.stepErrorMax = std::max(diag.stepErrorMax, stepError);
			diag.groupErrorMax = std::max(diag.groupErrorMax, groupError);
		}

		// 診断(MeshletBuildOptions::groupTermDumpFile。MeshletCookQuality.md §116.12): 親を作れたグループ 1 つを 1 行(空白区切り)で追記する。
		// 列: level group inTris outTris maxChild simplify sloppy edgeLimit prune discontinuity source stepError groupError radius cx cy cz
		//     shapeDev normalDev areaIn areaOut normalDev50 positionOnly positionOnlyTris positionNormal positionUv members <n> <id...> generated <n> <id...>
		// 項は「その段で測った値」(無い = -1。例: sloppy を試していない)。source = StepErrorSource の番号。
		// positionOnly = 同じ入力・目標・固定を属性の重み 0 で簡約した返り値(通常の簡約の経路だけ。別の切り口なので参考)。
		// shapeDev = 入力と出力の両方向の標本距離の最大(m)。normalDev = 両方向の標本の max(距離, 法線の角度差 [rad])の最大(角度は 75° で頭打ち。
		// 平らな面では距離 ≪ 角度なので値 ≈ 角度)。面積は三角形の面積の和(被覆の粗い代わり。消えた部品・穴は面積に出る)。
		struct GroupTermValues final
		{
			float simplify{ -1.0f };
			float sloppy{ -1.0f };
			float edgeLimit{ -1.0f };
			float prune{ -1.0f };
			float discontinuity{ -1.0f };
			float positionOnly{ -1.0f };   // 同じ入力・同じ目標を属性の重み 0 で簡約した返り値(別の切り口。簡約の返り値のうち属性の項の目安)
			uint32_t positionOnlyTriangles{ 0 };
			float positionNormal{ -1.0f }; // 法線の重みだけ残した(UV0 / 色 / UV1 の重み 0)返り値
			float positionUv{ -1.0f };     // 法線の重みだけ 0 にした(UV0 / 色 / UV1 はそのまま)返り値
		};
		void AppendGroupTermDump(const std::string& path, const RenderMeshData& mesh, const std::vector<uint32_t>& input, const std::vector<uint32_t>& output,
			const MeshletDagGroup& record, const float maxChildError, const GroupTermValues& terms, const StepErrorSource source, const float stepError)
		{
			const auto areaOf = [&](const std::vector<uint32_t>& indices)
			{
				double sum{ 0.0 };
				for (size_t i = 0; i + 2 < indices.size(); i += 3)
				{
					const float* const a{ mesh.vertices[indices[i]].position };
					const float* const b{ mesh.vertices[indices[i + 1]].position };
					const float* const c{ mesh.vertices[indices[i + 2]].position };
					const double ux{ static_cast<double>(b[0]) - a[0] }, uy{ static_cast<double>(b[1]) - a[1] }, uz{ static_cast<double>(b[2]) - a[2] };
					const double vx{ static_cast<double>(c[0]) - a[0] }, vy{ static_cast<double>(c[1]) - a[1] }, vz{ static_cast<double>(c[2]) - a[2] };
					const double nx{ uy * vz - uz * vy }, ny{ uz * vx - ux * vz }, nz{ ux * vy - uy * vx };
					sum += 0.5 * std::sqrt(nx * nx + ny * ny + nz * nz);
				}
				return sum;
			};
			const float shapeDev{ MaxSampleDistance(mesh, input, output) };
			// normalScale × normalLength = 1 → 標本点の誤差 = max(距離, 角度 [rad])。最大と中央値(最大は硬い縁の標本で 75° の頭打ちに貼り付く)。
			const float normalDev{ Lod0SampleError(mesh, input, output, 0, 1.0f, 1.0f, 1.0f) };
			const float normalDev50{ Lod0SampleError(mesh, input, output, 0, 0.5f, 1.0f, 1.0f) };
			std::ofstream file{ std::filesystem::path{ std::u8string{ reinterpret_cast<const char8_t*>(path.c_str()) } }, std::ios::app };
			if (!file)
			{
				PlatformMisc::WriteToStdErr(u8"[BuildMeshlets] 警告: groupTermDumpFile に追記できない\n");
				return;
			}
			file << record.level << ' ' << (mesh.dagGroups.size() - 1) << ' ' << input.size() / 3 << ' ' << output.size() / 3 << ' ' << maxChildError << ' '
				<< terms.simplify << ' ' << terms.sloppy << ' ' << terms.edgeLimit << ' ' << terms.prune << ' ' << terms.discontinuity << ' '
				<< static_cast<uint32_t>(source) << ' ' << stepError << ' ' << record.error << ' ' << record.radius << ' '
				<< record.center[0] << ' ' << record.center[1] << ' ' << record.center[2] << ' '
				<< shapeDev << ' ' << normalDev << ' ' << areaOf(input) << ' ' << areaOf(output) << ' ' << normalDev50 << ' '
				<< terms.positionOnly << ' ' << terms.positionOnlyTriangles << ' ' << terms.positionNormal << ' ' << terms.positionUv
				<< " members " << record.members.size();
			for (const uint32_t m : record.members)
			{
				file << ' ' << m;
			}
			file << " generated " << record.generated.size();
			for (const uint32_t m : record.generated)
			{
				file << ' ' << m;
			}
			file << '\n';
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

		// 頂点を動かす簡約(§16)が足した頂点(sourceVertexCount 以降)のうち、どのクラスタ(meshletVertices)も参照しないものを詰める
		// (残す頂点の順は保つ = 決定的)。vertexAttributes も同じ並びで詰める。
		void CompactAppendedVertices(RenderMeshData& mesh, const size_t sourceVertexCount)
		{
			std::vector<unsigned char> referenced(mesh.vertices.size() - sourceVertexCount, 0);
			for (const uint32_t vertex : mesh.meshletVertices)
			{
				if (vertex >= sourceVertexCount)
				{
					referenced[vertex - sourceVertexCount] = 1;
				}
			}
			std::vector<uint32_t> newIndexOf(referenced.size(), UINT32_MAX);
			const bool attributes{ mesh.vertexAttributes.size() == mesh.vertices.size() };
			size_t write{ sourceVertexCount };
			for (size_t v = sourceVertexCount; v < mesh.vertices.size(); ++v)
			{
				if (referenced[v - sourceVertexCount] == 0)
				{
					continue;
				}
				newIndexOf[v - sourceVertexCount] = static_cast<uint32_t>(write);
				mesh.vertices[write] = mesh.vertices[v];
				if (attributes)
				{
					mesh.vertexAttributes[write] = mesh.vertexAttributes[v];
				}
				++write;
			}
			mesh.vertices.resize(write);
			if (attributes)
			{
				mesh.vertexAttributes.resize(write);
			}
			for (uint32_t& vertex : mesh.meshletVertices)
			{
				if (vertex >= sourceVertexCount)
				{
					vertex = newIndexOf[vertex - sourceVertexCount];
				}
			}
		}

		// 頂点の位置と属性を動かす簡約(meshopt_simplifyWithUpdate。MeshletBuildOptions::vertexUpdateFromLevel、MeshletCookQuality.md §16)。
		// グループの頂点だけの局所配列(位置 + 簡約の属性 = 法線 3・UV0 2・[色 4]・[UV1 2]。BuildExtendedSimplifyAttributes と同じ並び)へ写して
		// 呼ぶ(局所配列なので Sparse は要らない。誤差は ErrorAbsolute の絶対値)。meshoptimizer は配列をその場で書き換えるので、元の頂点は
		// 書き換えず、位置か属性が変わった頂点だけ mesh.vertices(と vertexAttributes)の末尾へ足す(細かい段のクラスタが元の頂点を参照している)。
		// 変わらない頂点は元の index のまま。固定(lock の Lock ビット = グループ境界・サブメッシュ境界・pinnedVertexLock)は局所配列へ引き継ぐ =
		// meshoptimizer は位置も属性も動かさない(念のため、固定した頂点は返った値に依らず元の頂点を使う = 外周は元の頂点のまま)。
		// 足した頂点: 法線は正規化(長さ 0 なら元のまま)、接線は新しい法線に直交化(w = MikkTSpace の符号は元のまま)、色は 0..1 にクランプ、
		// UV は返った値のまま。位置の代表(positionRemap)は同じ位置の頂点(局所配列の元の位置 → 足した順)を同じ代表にし、lock / openBorder を
		// 足した頂点の分だけ伸ばす(lock は 0。開いた縁は元の頂点の印を引き継ぐ)。
		struct VertexUpdateResult final
		{
			std::vector<uint32_t> indices{}; // グローバル頂点 index
			float error{ 0.0f };
			uint32_t appendedVertices{ 0 };
			// 診断: 足した頂点のうち、元の頂点がメッシュの開いた縁にあって位置が動いたものの数と、その移動量の最大(m)。
			uint32_t openBorderMoved{ 0 };
			float openBorderMaxMove{ 0.0f };
		};
		[[nodiscard]] VertexUpdateResult SimplifyWithVertexUpdate(RenderMeshData& mesh, std::vector<uint32_t>& positionRemap,
			std::vector<unsigned char>& lock, std::vector<unsigned char>& openBorder, const std::vector<uint32_t>& groupIndices,
			const std::vector<float>& weights, const size_t targetIndexCount, const float maxError, const uint32_t flags)
		{
			VertexUpdateResult result{};
			const size_t attributeCount{ weights.size() };
			// 追加の頂点属性を持つメッシュだけ色 / UV1 の欄がある(BuildExtendedSimplifyAttributes と同じ判定 = weights の長さ)。
			const bool extended{ attributeCount > kBaseSimplifyAttributeCount };
			const bool color{ extended && (mesh.vertexAttributeFlags & kMeshVertexAttributeColor0) != 0 };
			const bool uv1{ extended && (mesh.vertexAttributeFlags & kMeshVertexAttributeUv1) != 0 };
			ZEN_ASSERT(attributeCount == kBaseSimplifyAttributeCount + (color ? 4u : 0u) + (uv1 ? 2u : 0u));
			ZEN_ASSERT(!extended || mesh.vertexAttributes.size() == mesh.vertices.size());

			std::vector<uint32_t> globals{ groupIndices };
			std::sort(globals.begin(), globals.end());
			globals.erase(std::unique(globals.begin(), globals.end()), globals.end());
			const size_t localCount{ globals.size() };
			std::vector<float> positions(localCount * 3);
			std::vector<float> attributes(localCount * attributeCount);
			std::vector<unsigned char> localLock(localCount, 0);
			for (size_t i = 0; i < localCount; ++i)
			{
				const uint32_t global{ globals[i] };
				const StaticMeshVertex& vertex{ mesh.vertices[global] };
				std::memcpy(&positions[i * 3], vertex.position, sizeof(float) * 3);
				float* const a{ &attributes[i * attributeCount] };
				size_t k{ 0 };
				a[k++] = vertex.normal[0];
				a[k++] = vertex.normal[1];
				a[k++] = vertex.normal[2];
				a[k++] = vertex.uv[0];
				a[k++] = vertex.uv[1];
				if (color)
				{
					for (const uint8_t channel : mesh.vertexAttributes[global].color0)
					{
						a[k++] = static_cast<float>(channel) / 255.0f;
					}
				}
				if (uv1)
				{
					a[k++] = mesh.vertexAttributes[global].uv1[0];
					a[k++] = mesh.vertexAttributes[global].uv1[1];
				}
				localLock[i] = global < lock.size() ? lock[global] : static_cast<unsigned char>(0);
			}
			const std::vector<float> originalPositions{ positions };
			const std::vector<float> originalAttributes{ attributes };
			std::vector<uint32_t> localIndices(groupIndices.size()); // meshoptimizer の unsigned int と同じ型(MSVC)
			for (size_t i = 0; i < groupIndices.size(); ++i)
			{
				localIndices[i] = static_cast<uint32_t>(std::lower_bound(globals.begin(), globals.end(), groupIndices[i]) - globals.begin());
			}
			const size_t resultCount{ meshopt_simplifyWithUpdate(localIndices.data(), localIndices.size(),
				positions.data(), localCount, 3 * sizeof(float), attributes.data(), attributeCount * sizeof(float),
				weights.data(), attributeCount, localLock.data(), targetIndexCount, maxError, flags, &result.error) };
			localIndices.resize(resultCount);

			// 局所頂点 → グローバル頂点(UINT32_MAX = まだ決めていない)。位置の代表は「局所配列の元の位置」を先に登録し、足した頂点はその後に
			// 足した順で登録する(同じ位置 = 同じ代表。決定的)。
			std::map<std::array<uint32_t, 3>, uint32_t> canonicalOfPosition{};
			const auto keyOf = [](const float* const p)
			{
				std::array<uint32_t, 3> key{};
				std::memcpy(key.data(), p, sizeof(float) * 3);
				return key;
			};
			for (size_t i = 0; i < localCount; ++i)
			{
				canonicalOfPosition.emplace(keyOf(&originalPositions[i * 3]), positionRemap[globals[i]]);
			}
			std::vector<uint32_t> globalOfLocal(localCount, UINT32_MAX);
			result.indices.resize(resultCount);
			for (size_t i = 0; i < resultCount; ++i)
			{
				const uint32_t local{ localIndices[i] };
				if (globalOfLocal[local] == UINT32_MAX)
				{
					const uint32_t source{ globals[local] };
					const float* const p{ &positions[static_cast<size_t>(local) * 3] };
					const float* const a{ &attributes[static_cast<size_t>(local) * attributeCount] };
					const bool locked{ (localLock[local] & meshopt_SimplifyVertex_Lock) != 0 };
					const bool unchanged{ std::memcmp(p, &originalPositions[static_cast<size_t>(local) * 3], sizeof(float) * 3) == 0
						&& std::memcmp(a, &originalAttributes[static_cast<size_t>(local) * attributeCount], sizeof(float) * attributeCount) == 0 };
					if (locked || unchanged)
					{
						globalOfLocal[local] = source;
					}
					else
					{
						StaticMeshVertex vertex{ mesh.vertices[source] };
						std::memcpy(vertex.position, p, sizeof(float) * 3);
						float nx{ a[0] }, ny{ a[1] }, nz{ a[2] };
						const float nl{ std::sqrt(nx * nx + ny * ny + nz * nz) };
						if (nl > 1.0e-6f && std::isfinite(nl))
						{
							nx /= nl;
							ny /= nl;
							nz /= nl;
							vertex.normal[0] = nx;
							vertex.normal[1] = ny;
							vertex.normal[2] = nz;
							const float dot{ vertex.tangent[0] * nx + vertex.tangent[1] * ny + vertex.tangent[2] * nz };
							const float tx{ vertex.tangent[0] - dot * nx }, ty{ vertex.tangent[1] - dot * ny }, tz{ vertex.tangent[2] - dot * nz };
							const float tl{ std::sqrt(tx * tx + ty * ty + tz * tz) };
							// 長さ 1e-3 未満(元の接線と新しい法線の角度が約 0.06° 未満)は桁落ちで直交にならない = 退化として扱う。
							if (tl > 1.0e-3f)
							{
								vertex.tangent[0] = tx / tl;
								vertex.tangent[1] = ty / tl;
								vertex.tangent[2] = tz / tl;
							}
							else
							{
								// 元の接線が新しい法線とほぼ平行(射影が退化)= 法線と最も揃わない軸を法線に直交化した決定的な接線にする
								// (古い接線を残すと法線と平行な接線になる)。w(符号)は元のまま。
								const bool useX{ std::fabs(nx) < 0.9f };
								const float ex{ useX ? 1.0f : 0.0f }, ey{ useX ? 0.0f : 1.0f };
								const float d{ ex * nx + ey * ny };
								const float ux{ ex - d * nx }, uy{ ey - d * ny }, uz{ -d * nz };
								const float ul{ std::sqrt(ux * ux + uy * uy + uz * uz) };
								vertex.tangent[0] = ux / ul;
								vertex.tangent[1] = uy / ul;
								vertex.tangent[2] = uz / ul;
							}
						}
						vertex.uv[0] = a[3];
						vertex.uv[1] = a[4];
						const uint32_t index{ static_cast<uint32_t>(mesh.vertices.size()) };
						mesh.vertices.push_back(vertex);
						if (!mesh.vertexAttributes.empty())
						{
							StaticMeshVertexAttributes added{ mesh.vertexAttributes[source] };
							size_t k{ kBaseSimplifyAttributeCount };
							if (color)
							{
								for (uint8_t& channel : added.color0)
								{
									channel = static_cast<uint8_t>(std::clamp(std::lround(a[k++] * 255.0f), 0l, 255l));
								}
							}
							if (uv1)
							{
								added.uv1[0] = a[k++];
								added.uv1[1] = a[k++];
							}
							mesh.vertexAttributes.push_back(added);
						}
						const auto [found, inserted]{ canonicalOfPosition.emplace(keyOf(vertex.position), index) };
						positionRemap.push_back(found->second);
						if (!openBorder.empty() && inserted)
						{
							// 新しい位置の代表 = この頂点。開いた縁の印は元の頂点(の代表)から引き継ぐ。
							const uint32_t sourceCanonical{ positionRemap[source] };
							openBorder.resize(mesh.vertices.size(), 0);
							openBorder[index] = sourceCanonical < openBorder.size() ? openBorder[sourceCanonical] : static_cast<unsigned char>(0);
						}
						globalOfLocal[local] = index;
						++result.appendedVertices;
						const uint32_t sourceBorderCanonical{ positionRemap[source] };
						if (sourceBorderCanonical < openBorder.size() && openBorder[sourceBorderCanonical] != 0)
						{
							const float* const from{ mesh.vertices[source].position };
							const float dx{ vertex.position[0] - from[0] }, dy{ vertex.position[1] - from[1] }, dz{ vertex.position[2] - from[2] };
							const float move{ std::sqrt(dx * dx + dy * dy + dz * dz) };
							if (move > 0.0f)
							{
								++result.openBorderMoved;
								result.openBorderMaxMove = std::max(result.openBorderMaxMove, move);
							}
						}
					}
				}
				result.indices[i] = globalOfLocal[local];
			}
			lock.resize(mesh.vertices.size(), 0);
			if (!openBorder.empty())
			{
				openBorder.resize(mesh.vertices.size(), 0);
			}
			return result;
		}

		// §52.2 C2-b(実験用・opt-in): 外から与えた粗いメッシュを DAG の 1 段として入れる(MeshletBuildOptions::levelOverrideFile)。
		// ファイル(little-endian): "A52K", uint32 level(= memberLevel + 1), uint32 lod0VertexCount, uint32 lod0IndexCount(対象のメッシュの指紋。
		// 合わなければ無視), uint32 groupCount, グループごとに uint32 memberCount, uint32 members[](子のメッシュレット番号・昇順),
		// uint32 newVertexCount, float[12] × newVertexCount(位置 3・法線 3・UV 2・接線 4), uint32 triangleCount, uint32 × 3 × triangleCount
		// (最上位 bit 0 = 既存の頂点番号、1 = このグループの新しい頂点の番号)。
		struct LevelOverrideGroup final
		{
			std::vector<float> vertices{};  // 12 float / 頂点
			std::vector<uint32_t> indices{};
		};
		struct LevelOverride final
		{
			uint32_t level{ 0 };
			std::map<std::vector<uint32_t>, LevelOverrideGroup> groups{};
			uint32_t applied{ 0 };
			uint32_t appendedVertices{ 0 };
		};

		[[nodiscard]] std::unique_ptr<LevelOverride> LoadLevelOverride(const std::string& path, const size_t lod0VertexCount, const size_t lod0IndexCount)
		{
			std::vector<std::byte> bytes{};
			{
				std::ifstream file{ std::filesystem::path{ path }, std::ios::binary };
				if (!file)
				{
					return nullptr;
				}
				file.seekg(0, std::ios::end);
				const std::streamoff size{ file.tellg() };
				file.seekg(0, std::ios::beg);
				bytes.resize(size > 0 ? static_cast<size_t>(size) : 0u);
				if (!bytes.empty() && !file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
				{
					return nullptr;
				}
			}
			size_t at{ 0 };
			const auto u32 = [&](uint32_t& out)
			{
				if (at + 4 > bytes.size())
				{
					return false;
				}
				std::memcpy(&out, bytes.data() + at, 4);
				at += 4;
				return true;
			};
			uint32_t magic{ 0 }, level{ 0 }, vertexCount{ 0 }, indexCount{ 0 }, groupCount{ 0 };
			if (!u32(magic) || magic != 0x4B323541u /* "A52K" */ || !u32(level) || !u32(vertexCount) || !u32(indexCount) || !u32(groupCount))
			{
				return nullptr;
			}
			if (vertexCount != lod0VertexCount || indexCount != lod0IndexCount)
			{
				return nullptr; // 別のメッシュ
			}
			auto out{ std::make_unique<LevelOverride>() };
			out->level = level;
			for (uint32_t g = 0; g < groupCount; ++g)
			{
				uint32_t memberCount{ 0 }, newVertexCount{ 0 }, triangleCount{ 0 };
				if (!u32(memberCount))
				{
					return nullptr;
				}
				std::vector<uint32_t> members(memberCount, 0u);
				for (uint32_t& m : members)
				{
					if (!u32(m))
					{
						return nullptr;
					}
				}
				std::sort(members.begin(), members.end());
				LevelOverrideGroup group{};
				if (!u32(newVertexCount) || at + static_cast<size_t>(newVertexCount) * 48 > bytes.size())
				{
					return nullptr;
				}
				group.vertices.resize(static_cast<size_t>(newVertexCount) * 12);
				std::memcpy(group.vertices.data(), bytes.data() + at, group.vertices.size() * sizeof(float));
				at += group.vertices.size() * sizeof(float);
				if (!u32(triangleCount) || at + static_cast<size_t>(triangleCount) * 12 > bytes.size())
				{
					return nullptr;
				}
				group.indices.resize(static_cast<size_t>(triangleCount) * 3);
				std::memcpy(group.indices.data(), bytes.data() + at, group.indices.size() * sizeof(uint32_t));
				at += group.indices.size() * sizeof(uint32_t);
				out->groups.emplace(std::move(members), std::move(group));
			}
			return out;
		}

		// このレベルのクラスタ群をグループへ分割し、DAG の 1 段を積む(currentLevel を次レベルへ差し替える)。
		// permanentLock は全段で固定する頂点の Lock(サブメッシュ境界 + テスト専用の pinnedVertexLock。全頂点サイズ or 空)。
		// positionRemap は UV シーム等の重複頂点を同一視する canonical index(呼び出し側がメッシュ毎に 1 回計算)。グルーピングの
		// 隣接判定と境界ロックの両方に使う: index ベースの隣接だと UV シームで複製された頂点が「共有なし」になり、
		// 連続サーフェスが DAG 上で分断される(Bevy 0.15/0.16 の教訓 = 位置のみでグルーピング)。
		// seamOfCanonical = 診断用の継ぎ目の印(位置の代表ごと。診断なしなら空)。
		void BuildDagLevel(RenderMeshData& mesh, std::vector<WorkCluster>& currentLevel, const uint32_t memberLevel,
			const std::vector<unsigned char>& permanentLock,
			std::vector<uint32_t>& positionRemap, std::vector<unsigned char>& openBorder,
			const std::vector<unsigned char>& seamOfCanonical,
			ExtendedSimplifyAttributes& extendedAttributes, MaterialSimplifyAttributes& materialAttributes,
			const size_t sourceVertexCount, const float simplifyMaxError,
			const MeshletBuildOptions& options, const WedgeResolveSettings* const wedgeResolve, const RefitSourceRaster* const refitShared, std::vector<uint32_t>& resolveOrigin,
			std::vector<unsigned char>& groupBorder, MeshletBuildLevelDiagnostics* const levelDiag, const bool sameMaterialSibling,
			const HoppeSimplifySettings& hoppeSettings, HoppeQuadricStore* const hoppeStore, const HoppeSimplifySettings* const hoppeSmallPartsCarry,
			const view_importance::Context* const viewImportance, std::vector<MeshletViewImportance>* const viewRecords, LevelOverride* const levelOverride,
			bool& outAnyProgress)
		{
			// levelOverride(null = 使わない)= §52.2 C2-b の段の差し替え(この段のグループの出力を外から与えた三角形にする)。
			// viewImportance(null = 使わない)= §45 の多方向レンダリングの文脈(資産の LOD0 の深度 + 法線。MeshletBuildOptions::viewImportance)。
			// viewRecords = グループごとの計測値の出力(dagGroups と同じ並び。viewImportance が非 null のとき)。
			// hoppeSmallPartsCarry(null = 使わない)= MeshletBuildOptions::hoppeCarrySmallPartsMeanTriangles の持ち越しの設定(§23)。
			// 非 null なら hoppeStore は持ち越しのグループだけに渡す(他のグループは hoppeSettings のまま store なし)。
			// wedgeResolve(null = 使わない)= 属性の取り直し(MeshletBuildOptions::attributeResolve。§18)の設定。集合体・QEM では呼び出し側が null にする。
			// resolveOrigin = 頂点ごとの「取り直す前の頂点」(取り直しで足した頂点 → 複製元、それ以外 → 自分。attributeResolveFeedback が false のとき、
			// 発行したクラスタの次の段への入力をこれで戻す)。足した頂点の分だけここで伸ばす。
			// groupBorder(入出力)= 位置の代表ごとの「前の段のグループ境界」の印(段 1 は空)。このレベルのグループ化の重みに使い、
			// このレベルの境界で置き換えて返す。levelDiag(null 可)= この段(= 発行するクラスタの段)の診断の行。null なら何も数えない。
			// sourceVertexCount = 簡約を始める前の頂点数(頂点を動かす簡約が足した頂点はこれより後ろ。下の meshopt_simplifyWithAttributes の注記)。
			outAnyProgress = false;
			// 頂点を動かす簡約(MeshletBuildOptions::vertexUpdateFromLevel。§16)をこの段で使うか(この段 = memberLevel + 1)。
			const bool vertexUpdate{ options.vertexUpdateFromLevel != 0 && memberLevel + 1 >= options.vertexUpdateFromLevel
				&& !options.aggregateGeometry && !options.quadricSimplify && options.simplifier == MeshletSimplifier::Meshopt };
			const ClusterizerSettings clusterizer{ ClusterizerOf(options, /*lod0*/ false) };
			// LOD0 の範囲を追うか(WorkCluster::lod0。属性の取り直し・§24 の段の誤差・§7 の E4 の定数)。呼び出し側の初期化(LOD0 の発行)と同じ条件。
			const bool trackLod0{ (kLodErrorFromLod0 || wedgeResolve != nullptr || options.positionFit || options.lodErrorSource == MeshletLodErrorSource::Lod0Sampled
				|| (options.coverageErrorTerm != MeshletCoverageErrorTerm::Off && options.coverageErrorFromLod0)) && !options.aggregateGeometry };
			if (levelDiag != nullptr)
			{
				levelDiag->inputClusters += currentLevel.size();
				if (trackLod0)
				{
					// 診断(§24): この段に入ったクラスタの LOD0 の範囲の和と重複(同じ列を共有するクラスタは 1 回。範囲が段ごとに LOD0 の分割なら
					// 和 = そのサブメッシュの LOD0 の三角形数・重複 0)。
					std::vector<const std::vector<uint32_t>*> lists{};
					std::vector<std::array<uint32_t, 3>> triangles{};
					for (const WorkCluster& cluster : currentLevel)
					{
						const std::vector<uint32_t>* const list{ cluster.lod0.get() };
						if (list == nullptr || std::find(lists.begin(), lists.end(), list) != lists.end())
						{
							continue;
						}
						lists.push_back(list);
						for (size_t t = 0; t + 2 < list->size(); t += 3)
						{
							triangles.push_back({ (*list)[t], (*list)[t + 1], (*list)[t + 2] });
						}
					}
					levelDiag->lod0RangeTriangles += triangles.size();
					std::sort(triangles.begin(), triangles.end());
					for (size_t t = 1; t < triangles.size(); ++t)
					{
						levelDiag->lod0RangeDuplicateTriangles += triangles[t] == triangles[t - 1] ? 1u : 0u;
					}
				}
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
			const uint32_t permissiveFlag{ options.simplifyPermissive ? static_cast<uint32_t>(meshopt_SimplifyPermissive) : 0u };
			const uint32_t simplifyFlags{ static_cast<uint32_t>(meshopt_SimplifyErrorAbsolute) | permissiveFlag | errorClampedFlag };
			// MeshletBuildOptions::simplifySparse(既定 true。MeshletCookQuality.md §25): 全頂点配列を渡すグループの簡約(下の 2 か所)だけに足す。
			const uint32_t sparseFlag{ options.simplifySparse ? static_cast<uint32_t>(meshopt_SimplifySparse) : 0u };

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
			if (options.groupSeamVertexWeight != 1)
			{
				// §114.6(opt-in): 継ぎ目の位置の頂点の重み(0 = 隣接に数えない。ClusterPartition の BuildClusterAdjacency が重み 0 の頂点を飛ばす)。
				if (vertexWeights.empty()) { vertexWeights.assign(mesh.vertices.size(), 1u); }
				for (size_t v = 0; v < vertexWeights.size() && v < seamOfCanonical.size(); ++v)
				{
					if (seamOfCanonical[v] != 0) { vertexWeights[v] = std::min<uint32_t>(options.groupSeamVertexWeight, kGroupLockedBorderWeightMax); }
				}
			}
			std::vector<unsigned int> partition(currentLevel.size());
			const ClusterPartitionInput partitionInput{
				.clusterIndices = clusterIndices.data(),
				.totalIndexCount = clusterIndices.size(),
				.clusterIndexCounts = clusterIndexCounts.data(),
				.clusterCount = currentLevel.size(),
				.vertexPositions = PositionsOf(mesh),
				.vertexCount = mesh.vertices.size(),
				.vertexPositionsStride = sizeof(StaticMeshVertex),
				.vertexWeights = vertexWeights.empty() ? nullptr : vertexWeights.data(),
				.minSharedVertices = options.groupMinSharedVertices,
				.targetPartitionSize = options.groupTargetClusters != 0 ? static_cast<size_t>(options.groupTargetClusters) : kGroupTargetClusters,
				.spatialMerge = options.groupSpatialMerge,
				.graphBackend = static_cast<GraphPartitionBackend>(options.graphPartitionBackend), // §100
				.graphKway = options.graphCutGroupingKway };
			// グループ化 = 貪欲な併合(既定)か、境界を最小にするグラフ分割(graphCutGrouping。§53)。
			size_t groupCount{ options.graphCutGrouping ? PartitionClustersGraphCut(partition.data(), partitionInput)
				: PartitionClustersWeighted(partition.data(), partitionInput) };
			// §69 の試作: クラスタ数が少ない段は全クラスタを 1 グループ(内部に縁が無い = メッシュの外周以外の頂点を動かせる)。既定 0 = しない。
			if (options.singleGroupBelowClusters != 0 && currentLevel.size() > 1 && currentLevel.size() <= options.singleGroupBelowClusters)
			{
				std::fill(partition.begin(), partition.end(), 0u);
				groupCount = 1;
			}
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
			if (options.freeGroupBorders)
			{
				// §69 の診断: グループの縁の固定を捨てる(groupBorder は重み・診断のために残す)。サブメッシュ境界などの permanentLock は残す。
				lock = permanentLock;
				lock.resize(mesh.vertices.size(), 0);
			}
			if (options.protectSeams)
			{
				// §95(opt-in): 継ぎ目の位置の頂点(複製の全部)に Protect。Permissive の簡約が継ぎ目をまたいで縮約しない。
				for (size_t v = 0; v < lock.size() && v < positionRemap.size(); ++v)
				{
					const uint32_t canonical{ positionRemap[v] };
					if (canonical < seamOfCanonical.size() && seamOfCanonical[canonical] != 0)
					{
						lock[v] |= static_cast<unsigned char>(meshopt_SimplifyVertex_Protect);
					}
				}
			}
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
			// §111(opt-in: MeshletBuildOptions::groupBudgetBalance = 印 GB<k>): 段の中で削減量を配分する(§108 の「6 グループをまとめるだけで段 1 の差 −11 pt」の、
			// グループの範囲を変えずに取る版)。各グループを meshopt で 1/2 まで試しに簡約して誤差を測り、段の中央値 median に対して 0.5 × (median / err)^k を目標の割合
			// (0.3〜0.75 に丸め)にし、段全体の目標(入力の 1/2)が変わらないように 1 回正規化する。試しの簡約は簡約器が Hoppe でも meshopt(安い代理)。
			std::vector<float> groupTargetRatio{};
			if (options.groupBudgetBalance > 0.0f && groupCount > 1 && !options.aggregateGeometry)
			{
				std::vector<float> trialError(groupCount, 0.0f);
				std::vector<size_t> groupSize(groupCount, 0);
				const SimplifyAttributeView trialAttributes{ SimplifyAttributesOf(mesh, extendedAttributes) };
				const std::vector<float>& trialWeights{ extendedAttributes.weights };
				const size_t trialVertexCount{ (options.vertexUpdateFromLevel != 0) ? sourceVertexCount : mesh.vertices.size() };
				for (uint32_t g = 0; g < groupCount; ++g)
				{
					std::vector<uint32_t> indices{};
					for (size_t c = 0; c < currentLevel.size(); ++c)
					{
						if (partition[c] == g) { indices.insert(indices.end(), currentLevel[c].indices.begin(), currentLevel[c].indices.end()); }
					}
					groupSize[g] = indices.size();
					if (indices.size() < 12 || std::any_of(indices.begin(), indices.end(), [&](const uint32_t v) { return v >= trialVertexCount; })) { continue; }
					std::vector<uint32_t> out(indices.size());
					float error{ 0.0f };
					const size_t target{ std::max<size_t>(3, static_cast<size_t>(static_cast<float>(indices.size()) * kSimplifyTargetRatio) / 3 * 3) };
					(void)meshopt_simplifyWithAttributes(out.data(), indices.data(), indices.size(), PositionsOf(mesh), trialVertexCount, sizeof(StaticMeshVertex),
						trialAttributes.data, trialAttributes.stride, trialWeights.data(), trialAttributes.count, lock.data(), target, FLT_MAX, simplifyFlags | sparseFlag, &error);
					trialError[g] = error;
				}
				std::vector<float> positive{};
				for (uint32_t g = 0; g < groupCount; ++g) { if (trialError[g] > 0.0f) { positive.push_back(trialError[g]); } }
				if (positive.size() >= 2)
				{
					std::sort(positive.begin(), positive.end());
					const double median{ positive[positive.size() / 2] };
					groupTargetRatio.assign(groupCount, kSimplifyTargetRatio);
					double wanted{ 0.0 }, total{ 0.0 };
					for (uint32_t g = 0; g < groupCount; ++g)
					{
						if (trialError[g] > 0.0f)
						{
							groupTargetRatio[g] = static_cast<float>(std::clamp(kSimplifyTargetRatio * std::pow(median / static_cast<double>(trialError[g]), static_cast<double>(options.groupBudgetBalance)), 0.3, 0.75));
						}
						wanted += kSimplifyTargetRatio * static_cast<double>(groupSize[g]);
						total += static_cast<double>(groupTargetRatio[g]) * groupSize[g];
					}
					const double scale{ total > 0.0 ? wanted / total : 1.0 };
					for (float& ratio : groupTargetRatio) { ratio = static_cast<float>(std::clamp(static_cast<double>(ratio) * scale, 0.3, 0.75)); }
					if (levelDiag != nullptr)
					{
						for (uint32_t g = 0; g < groupCount; ++g)
						{
							levelDiag->budgetGroupsLoosened += groupTargetRatio[g] > kSimplifyTargetRatio + 0.05f ? 1u : 0u;
							levelDiag->budgetGroupsTightened += groupTargetRatio[g] < kSimplifyTargetRatio - 0.05f ? 1u : 0u;
						}
					}
				}
			}
			// §117.9(opt-in: groupBudgetGlobal = 印 GQ): Hoppe の段の中の配分を、全グループ共通の費用のしきい値で決める。
			if (options.groupBudgetGlobal && options.simplifier == MeshletSimplifier::Hoppe && options.hoppeMaxLevel == 0 && groupCount > 1 && !options.aggregateGeometry)
			{
				constexpr float kMinRatio{ 0.25f };
				constexpr float kMaxRatio{ 0.8f };
				HoppeSimplifySettings trialSettings{ hoppeSettings };
				trialSettings.recordCostCurve = true;
				std::vector<std::vector<std::pair<uint32_t, double>>> curves(groupCount); // (縮約後の三角形数, それまでの費用の最大)
				std::vector<size_t> groupTriangles(groupCount, 0);
				std::vector<double> allCosts{};
				size_t totalTriangles{ 0 };
				for (uint32_t g = 0; g < groupCount; ++g)
				{
					std::vector<uint32_t> indices{};
					for (size_t c = 0; c < currentLevel.size(); ++c)
					{
						if (partition[c] == g) { indices.insert(indices.end(), currentLevel[c].indices.begin(), currentLevel[c].indices.end()); }
					}
					groupTriangles[g] = indices.size() / 3;
					totalTriangles += groupTriangles[g];
					if (indices.size() < 12)
					{
						continue;
					}
					// 試しの簡約: Hoppe は動かした頂点を末尾へ足すので、終わったら足した分を切り落として元へ戻す(結果は捨てる)。
					const size_t vertexCountBefore{ mesh.vertices.size() };
					const size_t attributeCountBefore{ mesh.vertexAttributes.size() };
					const size_t remapCountBefore{ positionRemap.size() };
					const size_t trialTarget{ std::max<size_t>(3, static_cast<size_t>(static_cast<float>(indices.size()) * kMinRatio) / 3 * 3) };
					HoppeSimplifyResult trial{ SimplifyHoppe(mesh, positionRemap, lock, indices, trialSettings, trialTarget, nullptr) };
					mesh.vertices.resize(vertexCountBefore);
					mesh.vertexAttributes.resize(attributeCountBefore);
					positionRemap.resize(remapCountBefore);
					double running{ 0.0 };
					curves[g].reserve(trial.costCurve.size());
					for (const auto& [triangles, cost] : trial.costCurve)
					{
						running = std::max(running, cost);
						curves[g].emplace_back(triangles, running);
						allCosts.push_back(running);
					}
				}
				if (!allCosts.empty() && totalTriangles > 0)
				{
					std::sort(allCosts.begin(), allCosts.end());
					// しきい値 limit までの縮約を行ったときの三角形数(グループ g)。曲線は費用の最大で単調。
					const auto trianglesAt = [&](const uint32_t g, const double limit) -> size_t
					{
						const auto& curve{ curves[g] };
						const auto it{ std::upper_bound(curve.begin(), curve.end(), limit,
							[](const double value, const std::pair<uint32_t, double>& entry) { return value < entry.second; }) };
						const size_t kept{ it == curve.begin() ? groupTriangles[g] : static_cast<size_t>(std::prev(it)->first) };
						const size_t lowest{ static_cast<size_t>(static_cast<float>(groupTriangles[g]) * kMinRatio) };
						const size_t highest{ static_cast<size_t>(static_cast<float>(groupTriangles[g]) * kMaxRatio) };
						return std::clamp(kept, lowest, std::max(lowest, highest));
					};
					const size_t wanted{ static_cast<size_t>(static_cast<float>(totalTriangles) * kSimplifyTargetRatio) };
					size_t low{ 0 };
					size_t high{ allCosts.size() - 1 };
					while (low < high) // 合計が wanted 以下になる最小のしきい値
					{
						const size_t mid{ (low + high) / 2 };
						size_t sum{ 0 };
						for (uint32_t g = 0; g < groupCount; ++g) { sum += trianglesAt(g, allCosts[mid]); }
						if (sum <= wanted) { high = mid; } else { low = mid + 1; }
					}
					groupTargetRatio.assign(groupCount, kSimplifyTargetRatio);
					for (uint32_t g = 0; g < groupCount; ++g)
					{
						if (groupTriangles[g] > 0 && !curves[g].empty())
						{
							groupTargetRatio[g] = static_cast<float>(trianglesAt(g, allCosts[low])) / static_cast<float>(groupTriangles[g]);
						}
						if (levelDiag != nullptr)
						{
							levelDiag->budgetGroupsLoosened += groupTargetRatio[g] > kSimplifyTargetRatio + 0.05f ? 1u : 0u;
							levelDiag->budgetGroupsTightened += groupTargetRatio[g] < kSimplifyTargetRatio - 0.05f ? 1u : 0u;
						}
					}
				}
			}
			for (uint32_t g = 0; g < groupCount; ++g)
			{
				// グループの三角形を連結 + 子の最大誤差 + 子メッシュレット index + 子球(グループ球用)。
				std::vector<uint32_t> groupIndices;
				std::vector<uint32_t> groupSlots; // 三角形ごとの materialSlot(groupIndices と同じ並び)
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
					groupSlots.insert(groupSlots.end(), currentLevel[c].triangleSlots.begin(), currentLevel[c].triangleSlots.end());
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
				const bool groupMultiMaterial{ !groupSlots.empty()
					&& std::any_of(groupSlots.begin(), groupSlots.end(), [&](const uint32_t slot) { return slot != groupSlots[0]; }) };
				if (levelDiag != nullptr)
				{
					levelDiag->groupsMultiMaterial += groupMultiMaterial ? 1u : 0u;
				}
				if (groupIndices.size() < 12) // 三角形 4 枚未満は簡約しない
				{
					carryMembers(CarryReason::TooSmall);
					continue;
				}

				std::vector<uint32_t> simplified;
				float absoluteError{ 0.0f };
				float hoppePartError{ 0.0f }; // simplifier = Hoppe が消した部品の誤差(§19)
				std::shared_ptr<const HoppeCarryDelta> hoppeCarry{}; // 二次形式の持ち越しの差分(HoppeQuadricUpdate::Carry。§21。結果を採ったら store へ)
				HoppeQuadricStore* groupStore{ nullptr }; // このグループの簡約に渡した持ち越しの入れ物(§23 の切り替えでは持ち越しのグループだけ)
				std::map<std::array<uint32_t, 3>, uint32_t> hoppeExactSlots{}; // simplifier = Hoppe の出力の三角形 → 入力の三角形の材質(§117.4)
				std::vector<std::pair<uint32_t, uint32_t>> hoppeAppendedOrigins{}; // simplifier = Hoppe が足した頂点 → ウェッジの元の入力頂点(材質の多数決用。§117.4)
				float hoppeShapeError{ 0.0f }; // simplifier = Hoppe の形の誤差(lodErrorSource = HoppeShape の段の誤差。sloppy を採ればその誤差との max。§20)
				StepErrorSource stepSource{ StepErrorSource::Simplify }; // 診断: stepError を決めた項
				GroupTermValues termValues{}; // 診断(groupTermDumpFile): 各項の値。式は変えない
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
							simplifyFlags | sparseFlag, &connectedError) };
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
					// §106(opt-in): 段 0 のグループだけ目標の割合を変える(LOD0 と従来の親の間の形状を段 1 にする)。他の段は従来どおり半分。
					const float targetRatio{ !groupTargetRatio.empty() ? groupTargetRatio[g] // §111 の配分
						: (memberLevel == 0 && options.firstLevelTargetRatio > 0.0f ? options.firstLevelTargetRatio : kSimplifyTargetRatio) };
					const size_t targetIndexCount{ std::max<size_t>(
						3, static_cast<size_t>(static_cast<float>(groupIndices.size()) * targetRatio) / 3 * 3) };
					// 属性の重み(MeshletBuildOptions の重み + 尺度不変の係数。両経路で同じ)。
					std::vector<float> weights{ extendedAttributes.weights };
					{
						const float scale{ AttributeWeightScaleOf(mesh, groupIndices, options.scaleInvariantWeights) };
						for (float& w : weights)
						{
							w *= scale;
						}
					}
					// §116.17(hoppeMaxLevel・印 HLV<n>): 段 n 以上のグループは meshoptimizer に戻す(段ごとの簡約器の混成)。0 = 全段 Hoppe。
					const bool useHoppe{ options.simplifier == MeshletSimplifier::Hoppe && (options.hoppeMaxLevel == 0 || memberLevel < options.hoppeMaxLevel) };
					float meshoptReferenceError{ 0.0f }; // §117(印 HEM): Hoppe の段と同じ入力を meshoptimizer に簡約させた返り値
					if (useHoppe && options.hoppeErrorFromMeshopt)
					{
						// Hoppe が頂点を足す前に測る(入力は groupIndices。前のグループが足した頂点にも属性の配列を伸ばす)。結果の index は捨てる。
						SyncExtendedSimplifyAttributes(mesh, extendedAttributes);
						const SimplifyAttributeView referenceAttributes{ SimplifyAttributesOf(mesh, extendedAttributes) };
						std::vector<uint32_t> reference(groupIndices.size(), 0);
						(void)meshopt_simplifyWithAttributes(
							reference.data(), groupIndices.data(), groupIndices.size(),
							PositionsOf(mesh), mesh.vertices.size(), sizeof(StaticMeshVertex),
							referenceAttributes.data, referenceAttributes.stride, weights.data(), referenceAttributes.count,
							lock.data(), targetIndexCount, simplifyMaxError,
							simplifyFlags | sparseFlag, &meshoptReferenceError);
					}
					if (useHoppe) // §19。集合体モードと sloppy の退避は meshoptimizer のまま
					{
						// 動いた頂点・属性を解き直した頂点は mesh.vertices の末尾へ足される(positionRemap も伸びる)。lock はこの後の prune が引くので伸ばす。
						// hoppeSettings = options.hoppe(§21 の重みの基準を入れた写し)。hoppeStore = 二次形式の持ち越し(null = 使わない)。
						const HoppeSimplifySettings* groupSettings{ &hoppeSettings };
						groupStore = hoppeStore;
						if (hoppeSmallPartsCarry != nullptr)
						{
							// §23: 連結成分の三角形数の平均が小さい(小さな部品の多い)グループだけ持ち越す。
							groupStore = nullptr;
							const size_t components{ SplitConnectedComponents(groupIndices, positionRemap).size() };
							if (components > 0 && static_cast<float>(groupIndices.size() / 3)
								<= options.hoppeCarrySmallPartsMeanTriangles * static_cast<float>(components))
							{
								groupSettings = hoppeSmallPartsCarry;
								groupStore = hoppeStore;
								if (levelDiag != nullptr)
								{
									++levelDiag->hoppeCarryGroups;
								}
							}
						}
						HoppeSimplifyResult hoppe{ SimplifyHoppe(mesh, positionRemap, lock, groupIndices, *groupSettings, targetIndexCount, groupStore) };
						if (options.hoppeTraceSink != nullptr)
						{
							// §115.2(診断): この段・このグループで traceBox に触れた縮約を受け皿へ。
							for (const HoppeCollapseTrace& trace : hoppe.traces)
							{
								MeshletBuildOptions::HoppeTraceEntry entry{};
								entry.level = memberLevel + 1u;
								entry.group = static_cast<uint32_t>(g);
								entry.inputTriangles = static_cast<uint32_t>(groupIndices.size() / 3);
								entry.targetTriangles = static_cast<uint32_t>(targetIndexCount / 3);
								entry.trace = trace;
								options.hoppeTraceSink->push_back(entry);
							}
						}
						hoppeAppendedOrigins = std::move(hoppe.appendedOrigins); // 足した順 = 頂点番号の昇順
						if (groupMultiMaterial && hoppe.sourceTriangles.size() == hoppe.indices.size() / 3)
						{
							// §117.4: 出力の三角形の材質 = 対応する入力の三角形の材質(頂点の多数決より先に引く)。
							for (size_t t = 0; t < hoppe.sourceTriangles.size(); ++t)
							{
								hoppeExactSlots[TriangleKeyOf(hoppe.indices[t * 3], hoppe.indices[t * 3 + 1], hoppe.indices[t * 3 + 2])]
									= groupSlots[hoppe.sourceTriangles[t]];
							}
						}
						hoppeCarry = std::move(hoppe.carry);
						simplified = std::move(hoppe.indices);
						absoluteError = hoppe.error;
						hoppePartError = hoppe.partRemovalError;
						hoppeShapeError = hoppe.shapeError;
						lock.resize(mesh.vertices.size(), 0);
						if (levelDiag != nullptr)
						{
							++levelDiag->groupsVertexUpdated;
							levelDiag->vertexUpdateAppendedVertices += hoppe.appendedVertices;
							levelDiag->vertexUpdateOpenBorderMoved += hoppe.movedBoundaryPositions;
							levelDiag->hoppeShapeErrorMax = std::max(levelDiag->hoppeShapeErrorMax, static_cast<double>(hoppe.shapeError));
							levelDiag->hoppeAttributeErrorMax = std::max(levelDiag->hoppeAttributeErrorMax, static_cast<double>(hoppe.attributeError));
							for (uint32_t r = 0; r < 4; ++r)
							{
								levelDiag->hoppeStalledEdges[r] += hoppe.stalledEdges[r];
							}
							levelDiag->hoppeNonManifoldLocked += hoppe.nonManifoldLockedPositions;
							levelDiag->hoppeRelaxedGroups += hoppe.relaxedTopology ? 1u : 0u;
							levelDiag->hoppeInputMeanEdgeSum += hoppe.inputMeanEdge;
							levelDiag->hoppeInputUvDensitySum += hoppe.inputUvDensity;
							levelDiag->hoppeUsedMeanEdgeSum += hoppe.usedMeanEdge;
							levelDiag->hoppeUsedUvDensitySum += hoppe.usedUvDensity;
						}
					}
					else if (options.quadricSimplify) // 同 §8。集合体モードと sloppy の退避は meshoptimizer のまま
					{
						// 動いた頂点は mesh.vertices の末尾へ足される(positionRemap も伸びる)。lock はこの後の prune が引くので伸ばす。
						QuadricSimplifyResult quadric{ SimplifyQuadric(mesh, positionRemap, lock, groupIndices, weights, targetIndexCount) };
						simplified = std::move(quadric.indices);
						absoluteError = quadric.error;
						lock.resize(mesh.vertices.size(), 0);
					}
					else if (vertexUpdate)
					{
						// 頂点を動かす段の法線の重み(MeshletBuildOptions::vertexUpdateNormalWeight)。尺度不変の係数は他の属性と同じ。
						const float scale{ AttributeWeightScaleOf(mesh, groupIndices, options.scaleInvariantWeights) };
						for (size_t k = 0; k < 3; ++k)
						{
							weights[k] = options.vertexUpdateNormalWeight * scale;
						}
						VertexUpdateResult updated{ SimplifyWithVertexUpdate(mesh, positionRemap, lock, openBorder, groupIndices, weights,
							targetIndexCount, simplifyMaxError, simplifyFlags) };
						simplified = std::move(updated.indices);
						absoluteError = updated.error;
						if (levelDiag != nullptr)
						{
							++levelDiag->groupsVertexUpdated;
							levelDiag->vertexUpdateAppendedVertices += updated.appendedVertices;
							levelDiag->vertexUpdateOpenBorderMoved += updated.openBorderMoved;
							levelDiag->vertexUpdateOpenBorderMaxMove = std::max(levelDiag->vertexUpdateOpenBorderMaxMove, static_cast<double>(updated.openBorderMaxMove));
						}
					}
					else
					{
						// 頂点を動かす簡約を使う設定では、それより前の段(と別のサブメッシュの前の段)は簡約前の頂点だけを渡す: 足した頂点は
						// この段の入力に現れず(LOD0 と前の段は元の頂点だけを参照する)、追加の属性の配列(extendedAttributes)も簡約前の頂点数ぶん
						// しかない。使わない設定では従来どおり全頂点(集合体の経路が足した頂点を含む)。
						// 属性の取り直し(§18)を使う設定では、取り直しで足した頂点が前の段の結果から入力に現れるので全頂点を渡し、追加の属性の配列も伸ばす。
						const size_t vertexCount{ (options.vertexUpdateFromLevel != 0 && wedgeResolve == nullptr) ? sourceVertexCount : mesh.vertices.size() };
						ZEN_ASSERT(std::all_of(groupIndices.begin(), groupIndices.end(), [&](const uint32_t v) { return v < vertexCount; }));
						if (wedgeResolve != nullptr || options.positionFit || options.simplifier == MeshletSimplifier::Hoppe)
						{
							// Hoppe の段が足した頂点(§116.17 の混成で meshopt に戻った段から見える)にも属性の配列を伸ばす。
							SyncExtendedSimplifyAttributes(mesh, extendedAttributes);
						}
						simplified.assign(groupIndices.size(), 0);
						SimplifyAttributeView attributes{ SimplifyAttributesOf(mesh, extendedAttributes) };
						// 2 材質以上のグループだけ材質の罰金を足す(1 材質のグループは今と同じ入力 = 同じ結果。MaterialSimplifyAttributes)。
						if (groupMultiMaterial && !materialAttributes.values.empty())
						{
							SyncMaterialSimplifyAttributes(mesh, extendedAttributes, positionRemap, materialAttributes);
							const float scale{ AttributeWeightScaleOf(mesh, groupIndices, options.scaleInvariantWeights) };
							weights.resize(materialAttributes.count, 0.0f);
							for (size_t k = materialAttributes.count - kMaterialAttributeCount; k < materialAttributes.count; ++k)
							{
								weights[k] = materialAttributes.weights[k] * scale;
							}
							attributes = SimplifyAttributeView{ materialAttributes.values.data(), materialAttributes.count * sizeof(float),
								weights.data(), materialAttributes.count };
						}
						const size_t resultCount{ meshopt_simplifyWithAttributes(
							simplified.data(), groupIndices.data(), groupIndices.size(),
							PositionsOf(mesh), vertexCount, sizeof(StaticMeshVertex),
							attributes.data, attributes.stride, weights.data(), attributes.count,
							lock.data(), targetIndexCount, simplifyMaxError,
							simplifyFlags | sparseFlag, &absoluteError) };
						simplified.resize(resultCount);
						if (!options.groupTermDumpFile.empty())
						{
							// 診断(groupTermDumpFile): 同じ入力を属性の重み 0 で簡約した返り値。結果は捨てる(簡約の結果も誤差も変えない)。
							std::vector<float> zeroWeights(attributes.count, 0.0f);
							std::vector<uint32_t> positionOnly(groupIndices.size(), 0);
							float positionOnlyError{ 0.0f };
							const size_t positionOnlyCount{ meshopt_simplifyWithAttributes(
								positionOnly.data(), groupIndices.data(), groupIndices.size(),
								PositionsOf(mesh), vertexCount, sizeof(StaticMeshVertex),
								attributes.data, attributes.stride, attributes.count != 0 ? zeroWeights.data() : nullptr, attributes.count,
								lock.data(), targetIndexCount, simplifyMaxError,
								simplifyFlags | sparseFlag, &positionOnlyError) };
							termValues.positionOnly = positionOnlyError;
							termValues.positionOnlyTriangles = static_cast<uint32_t>(positionOnlyCount / 3);
							// 法線だけ / 法線以外だけの重み(配列の並びは ExtendedSimplifyAttributes: 法線 3・UV0 2・[色 4]・[UV1 2]。材質の罰金つきは末尾 3 = 法線以外)。
							if (attributes.count >= 3 && weights.size() >= attributes.count)
							{
								std::vector<float> normalOnly(weights.begin(), weights.begin() + static_cast<std::ptrdiff_t>(attributes.count));
								std::vector<float> uvOnly{ normalOnly };
								std::fill(normalOnly.begin() + 3, normalOnly.end(), 0.0f);
								std::fill(uvOnly.begin(), uvOnly.begin() + 3, 0.0f);
								float error{ 0.0f };
								(void)meshopt_simplifyWithAttributes(positionOnly.data(), groupIndices.data(), groupIndices.size(), PositionsOf(mesh), vertexCount,
									sizeof(StaticMeshVertex), attributes.data, attributes.stride, normalOnly.data(), attributes.count, lock.data(), targetIndexCount,
									simplifyMaxError, simplifyFlags | sparseFlag, &error);
								termValues.positionNormal = error;
								(void)meshopt_simplifyWithAttributes(positionOnly.data(), groupIndices.data(), groupIndices.size(), PositionsOf(mesh), vertexCount,
									sizeof(StaticMeshVertex), attributes.data, attributes.stride, uvOnly.data(), attributes.count, lock.data(), targetIndexCount,
									simplifyMaxError, simplifyFlags | sparseFlag, &error);
								termValues.positionUv = error;
							}
						}
					}
					// 今回の段の誤差(Docs/Design/MeshletCookQuality.md §1・§3 と MeshletBoundaryPricing.md D2' の式):
					//   stepError = max(min(max(簡約の誤差, sloppy の誤差 × 2), 辺の長さの上限), 削除した部品の誤差, 不連続線のずれ)
					// 辺の長さの上限は面と属性の誤差だけに掛ける(消した部品の大きさと不連続線のずれは実際に測った距離 = 下限として残す)。
					// 不連続線のずれの項は MeshletBuildOptions::discontinuityBound で変わる: Full = そのまま / EdgeCapped = min(ずれ, 辺の長さの上限)/
					// Off = 入れない(測らない)。どれでも簡約の結果は同じ(誤差の値だけ)。
					// 診断用の途中の値(simplifyError / 三角形数)は式を変えない(足し込むだけ)。
					const float simplifyError{ absoluteError };
					termValues.simplify = simplifyError;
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
					// ウェッジごとの簡約(§19)が自分で消した部品の誤差も、部品の削除と同じく辺の長さの上限を掛けない下限にする。
					pruneError = std::max(pruneError, hoppePartError);
					termValues.prune = pruneError;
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
						termValues.sloppy = sloppyError;
						if (!sloppy.empty() && sloppy.size() < simplified.size())
						{
							simplified = std::move(sloppy);
							absoluteError = std::max(absoluteError, sloppyError);
							hoppeShapeError = std::max(hoppeShapeError, sloppyError);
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
					if (groupStore != nullptr && !sloppyAdopted && hoppeCarry != nullptr)
					{
						// §21: 簡約の結果を採った = 縮約で足した二次形式を次の段へ持ち越す(sloppy を採ったら簡約の結果は使わないので捨てる)。
						HoppeSimplifyResult committed{};
						committed.carry = hoppeCarry;
						groupStore->Commit(committed);
					}
					// 診断: max(簡約, sloppy) で sloppy が勝った = 簡約の返り値より大きい(std::max は a < b のとき b)。
					stepSource = sloppyAdopted && simplifyError < absoluteError ? StepErrorSource::Sloppy : StepErrorSource::Simplify;
					if (kLodErrorFromPositions || options.lodErrorSource == MeshletLodErrorSource::SampledShape)
					{
						// 位置の標本距離(属性を含まない。辺の上限は掛けない。消した部品の半径を下限にする)。
						absoluteError = MaxSampleDistance(mesh, groupIndices, simplified);
						stepSource = StepErrorSource::Other;
					}
					else if (options.lodErrorSource == MeshletLodErrorSource::StepSampled)
					{
						// §101: この段の入力と出力の両方向の標本誤差。標本点の誤差 = min_t max(距離, k × グループの平均辺長 × 法線の角度差)。
						// 辺の上限は掛けない(長さの基準がグループなので上限は別の意味になる)。部品の下限・不連続線のずれは下で掛かる。
						absoluteError = Lod0SampleError(mesh, groupIndices, simplified, std::max<size_t>(4096, simplified.size() / 3 * 8), 1.0f,
							options.lodErrorLod0NormalScale, GroupMeanEdgeOf(mesh, groupIndices));
						stepSource = StepErrorSource::Other;
					}
					else if (options.lodErrorSource == MeshletLodErrorSource::ShapeCapped)
					{
						// 簡約の返り値(位置 + 属性の二次誤差)を、実際の形のずれ(入力と出力の両方向の標本距離の最大)の k 倍で頭打ちにする
						// (MeshletCookQuality.md §17.4)。属性の項は面積で正規化されず、大きな三角形で法線の割れをまたぐと m 単位になるため。
						// 簡約の結果(縮約の順位)は変わらない。辺の上限もそのまま掛ける。累積(子の最大 + 段)は単調のまま。
						const float shape{ MaxSampleDistance(mesh, groupIndices, simplified) };
						const float cap{ shape * options.lodErrorShapeCapFactor };
						if (cap < absoluteError)
						{
							stepSource = StepErrorSource::Other;
							absoluteError = cap;
						}
						if (kSimplifyErrorEdgeLimit > 0.0f)
						{
							const float edgeLimit{ ErrorEdgeLimit(mesh, groupIndices) };
							termValues.edgeLimit = edgeLimit;
							if (edgeLimit < absoluteError)
							{
								stepSource = StepErrorSource::EdgeCapped;
							}
							absoluteError = std::min(absoluteError, edgeLimit);
						}
					}
					else if (kSimplifyErrorEdgeLimit > 0.0f)
					{
						if (options.lodErrorSource == MeshletLodErrorSource::HoppeShape && useHoppe)
						{
							// §20: 段の誤差を形の誤差だけにする(属性の項を外す)。辺の上限・部品の下限・sloppy の扱いは Simplify と同じ。
							absoluteError = hoppeShapeError;
							stepSource = StepErrorSource::Other;
						}
						if (options.hoppeErrorFromMeshopt && useHoppe)
						{
							// §117: 段の誤差を meshoptimizer の尺度へ(形の誤差を下回らせない)。辺の上限・部品の下限は Simplify と同じ。
							absoluteError = std::max(meshoptReferenceError, hoppeShapeError);
							stepSource = StepErrorSource::Other;
						}
						const float edgeLimit{ ErrorEdgeLimit(mesh, groupIndices) };
						termValues.edgeLimit = edgeLimit;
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
						termValues.discontinuity = discontinuityDeviation;
						if (absoluteError < discontinuityDeviation)
						{
							stepSource = StepErrorSource::Discontinuity;
						}
						absoluteError = std::max(absoluteError, discontinuityDeviation);
					}
				}

				// §52.2 C2-b(opt-in): この段の出力を外から与えた三角形に差し替える(誤差は下の Lod0Sampled で測る = 変種 E と併用)。
				if (levelOverride != nullptr && levelOverride->level == memberLevel + 1)
				{
					std::vector<uint32_t> key{ childMeshlets };
					std::sort(key.begin(), key.end());
					const auto found{ levelOverride->groups.find(key) };
					if (found != levelOverride->groups.end())
					{
						const LevelOverrideGroup& group{ found->second };
						const uint32_t base{ static_cast<uint32_t>(mesh.vertices.size()) };
						const uint32_t newCount{ static_cast<uint32_t>(group.vertices.size() / 12) };
						const uint32_t attributeSource{ groupIndices.empty() ? 0u : groupIndices[0] };
						for (uint32_t v = 0; v < newCount; ++v)
						{
							const float* const a{ group.vertices.data() + static_cast<size_t>(v) * 12 };
							StaticMeshVertex vertex{};
							std::memcpy(vertex.position, a, sizeof(vertex.position));
							std::memcpy(vertex.normal, a + 3, sizeof(vertex.normal));
							std::memcpy(vertex.uv, a + 6, sizeof(vertex.uv));
							std::memcpy(vertex.tangent, a + 8, sizeof(vertex.tangent));
							mesh.vertices.push_back(vertex);
							if (!mesh.vertexAttributes.empty())
							{
								mesh.vertexAttributes.push_back(mesh.vertexAttributes[attributeSource]);
							}
							positionRemap.push_back(base + v); // 新しい位置の代表 = 自分(境界の頂点は既存の番号で参照する)
							if (!openBorder.empty())
							{
								openBorder.push_back(0);
							}
						}
						if (!resolveOrigin.empty())
						{
							for (size_t v = resolveOrigin.size(); v < mesh.vertices.size(); ++v)
							{
								resolveOrigin.push_back(static_cast<uint32_t>(v));
							}
						}
						lock.resize(mesh.vertices.size(), 0);
						SyncExtendedSimplifyAttributes(mesh, extendedAttributes);
						simplified.clear();
						simplified.reserve(group.indices.size());
						for (const uint32_t index : group.indices)
						{
							simplified.push_back((index & 0x80000000u) != 0 ? base + (index & 0x7FFFFFFFu) : index);
						}
						levelOverride->applied += 1;
						levelOverride->appendedVertices += newCount;
						outAnyProgress = true;
					}
				}
				// このグループが覆う LOD0 の三角形(子の列の和。同じ列を共有する子は 1 回)。
				std::shared_ptr<std::vector<uint32_t>> groupLod0{};
				if (trackLod0)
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
				}
				if (kLodErrorFromLod0 && groupLod0 != nullptr)
				{
					// 出力と LOD0 の面の両方向の標本距離(消えた部品も LOD0 側の標本が遠くなるので含まれる)。LOD0 側は
					// 出力の三角形数の 8 倍(下限 4096 枚)まで間引く(全部見ると cook が 20 倍以上遅い)。
					absoluteError = MaxSampleDistance(mesh, *groupLod0, simplified, std::max<size_t>(4096, simplified.size() / 3 * 8));
					stepSource = StepErrorSource::Other;
				}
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

				// §102(opt-in): 位置の当てはめ。簡約の結果の固定されていない頂点を、このグループが覆う LOD0 の面へ最小二乗で寄せる(移動 ≤ 予算 × 段の誤差)。
				// 段の誤差・球はそのまま(位置が変わるのは誤差の範囲の中)。属性の取り直し(下)より前 = 取り直しは動かした後の面で行う。
				if (options.positionFit && groupLod0 != nullptr && !options.aggregateGeometry && absoluteError > 0.0f && simplified.size() < groupIndices.size())
				{
					std::vector<uint32_t> appendedFrom{};
					const size_t before{ mesh.vertices.size() };
					const PositionFitSettings fit{ .maxMove = options.positionFitBudget * absoluteError, .iterations = options.positionFitIterations };
					const PositionFitStats fitted{ FitVertexPositions(mesh, positionRemap, lock, openBorder, *groupLod0, simplified, fit, &appendedFrom) };
					for (size_t v = resolveOrigin.size(); v < before; ++v)
					{
						resolveOrigin.push_back(static_cast<uint32_t>(v));
					}
					for (const uint32_t from : appendedFrom)
					{
						resolveOrigin.push_back(resolveOrigin[from]);
					}
					lock.resize(mesh.vertices.size(), 0);
					if (!openBorder.empty())
					{
						openBorder.resize(mesh.vertices.size(), 0);
					}
					if (levelDiag != nullptr && fitted.positions != 0)
					{
						++levelDiag->positionFitGroups;
						levelDiag->positionFitMovedPositions += fitted.movedPositions;
						levelDiag->positionFitAppendedVertices += fitted.appendedVertices;
						levelDiag->positionFitMaxMove = std::max(levelDiag->positionFitMaxMove, static_cast<double>(fitted.maxMove));
						levelDiag->positionFitMoveSum += fitted.moveSum;
						levelDiag->positionFitErrorBefore += fitted.errorBefore;
						levelDiag->positionFitErrorAfter += fitted.errorAfter;
					}
				}

				// 属性の取り直し(§18): 簡約(と部品の削除・sloppy)の結果の角の法線・接線を、このグループが覆う LOD0 の面から取り直す。
				// 位置は変えないので、上の誤差(Lod0Sampled は下で取り直しの後に測る)・球はそのまま。Lock(グループ境界・サブメッシュ境界)の頂点は変えない(外周の連続を保つ)。
				if (wedgeResolve != nullptr && groupLod0 != nullptr)
				{
					std::vector<uint32_t> appendedFrom{};
					const size_t before{ mesh.vertices.size() };
					WedgeResolveStats resolved{};
					if (options.attributeResolve == MeshletAttributeResolve::Refit)
					{
						// §51: 共有の選び直しと再最適化(グループ単位。グループごとに描くときは格子をグループの大きさに合わせて半分に。
						// 共有ラスタ(refitShared)があれば出力だけを描き、対応の深度の許容差 = この段の誤差)。
						MeshletRefitSettings refit{ options.refit };
						if (refitShared == nullptr)
						{
							refit.resolution = std::max(16u, refit.resolution / 2);
						}
						const RefitStats r{ RefitWedgeNormals(mesh, positionRemap, lock, *groupLod0, simplified, refit, &appendedFrom, refitShared, maxChildError + absoluteError) };
						resolved.corners = r.corners;
						resolved.appendedVertices = r.appendedVertices;
						resolved.splitVertices = r.groups > r.inputVertices ? r.groups - r.inputVertices : 0u; // 共有の分割で増えた組
						if (levelDiag != nullptr)
						{
							levelDiag->attributeResolveMatchedExisting += r.matchedExisting;
							levelDiag->attributeResolveReusedExisting += r.reusedExisting;
						}
					}
					else
					{
						resolved = ResolveWedgeNormals(mesh, positionRemap, lock, *groupLod0, simplified, *wedgeResolve, &appendedFrom);
					}
					// 頂点を動かす簡約などが足した頂点の分(自分自身)を埋めてから、取り直しで足した頂点の複製元を積む。
					for (size_t v = resolveOrigin.size(); v < before; ++v)
					{
						resolveOrigin.push_back(static_cast<uint32_t>(v));
					}
					for (const uint32_t from : appendedFrom)
					{
						resolveOrigin.push_back(resolveOrigin[from]);
					}
					lock.resize(mesh.vertices.size(), 0);
					if (!openBorder.empty())
					{
						openBorder.resize(mesh.vertices.size(), 0); // 位置の代表は既存の頂点(足した頂点は代表にならない)
					}
					if (levelDiag != nullptr)
					{
						levelDiag->attributeResolveCorners += resolved.corners;
						levelDiag->attributeResolveUnmatchedCorners += resolved.unmatchedCorners;
						levelDiag->attributeResolveAppendedVertices += resolved.appendedVertices;
						levelDiag->attributeResolveSplitVertices += resolved.splitVertices;
					}
				}

				// §43(opt-in): 被覆(シルエット)の差の項。参照 = 置き換える子の三角形(既定)か、このグループが覆う LOD0 の範囲。
				// §1 の式の後に、下限(max)か加算で入れる。簡約の結果は変えない。集合体では使わない。
				if (options.coverageErrorTerm != MeshletCoverageErrorTerm::Off && !options.aggregateGeometry)
				{
					const std::vector<uint32_t>& reference{ (options.coverageErrorFromLod0 && groupLod0 != nullptr) ? *groupLod0 : groupIndices };
					const MeshletCoverageDeviation deviation{ CoverageDeviationOf(mesh, reference, simplified, options.coverageErrorResolution) };
					const float term{ options.coverageErrorScale
						* (options.coverageErrorTerm == MeshletCoverageErrorTerm::Hausdorff ? deviation.hausdorff : deviation.areaPerPerimeter) };
					if (options.coverageErrorAdd)
					{
						if (term > 0.0f)
						{
							stepSource = StepErrorSource::Coverage;
						}
						absoluteError += term;
					}
					else
					{
						if (absoluteError < term) // std::max が項を返す条件そのもの
						{
							stepSource = StepErrorSource::Coverage;
						}
						absoluteError = std::max(absoluteError, term);
					}
				}
				// §45(opt-in): cook 時の多方向レンダリングによる重要度。子の切り口 → 親の切り口の切り替えで変わる画素(資産の深度で隠れた分を除く)から
				// 長さ(輪郭の平均のずれ)を出し、Scale = 段の誤差との幾何平均 / Length = 置き換え。係数は [min, max] × 段の誤差に収める。Measure は測るだけ。
				MeshletViewImportance viewRecord{};
				if (viewImportance != nullptr)
				{
					viewRecord = viewImportance->Measure(mesh, groupIndices, simplified, maxChildError + absoluteError + viewImportance->PixelWorld());
					if (options.viewImportance == MeshletViewImportanceMode::Scale || options.viewImportance == MeshletViewImportanceMode::Length)
					{
						// Rank は段の誤差を変えず、build の最後に累積誤差の値の集合を配り直す(多重集合は同じ)。
						const float length{ options.viewImportanceScale * viewRecord.LengthError() };
						const float p{ std::clamp(options.viewImportanceExponent, 0.0f, 1.0f) };
						const float candidate{ options.viewImportance == MeshletViewImportanceMode::Length ? length
							: (absoluteError > 0.0f && length > 0.0f) ? std::exp((1.0f - p) * std::log(absoluteError) + p * std::log(length)) : 0.0f };
						absoluteError = std::clamp(candidate, options.viewImportanceMinFactor * absoluteError, options.viewImportanceMaxFactor * absoluteError);
					}
				}
				const bool lod0Sampled{ options.lodErrorSource == MeshletLodErrorSource::Lod0Sampled && groupLod0 != nullptr };
				if (lod0Sampled)
				{
					// §24: 出力と、このグループが覆う LOD0 の面(範囲は下で生成クラスタごとに分け直す = 担当の面だけ)との両方向の標本誤差。
					// 簡約の返り値・辺の上限・部品の下限・sloppy の ×2 は使わない(消えた部品は LOD0 側の標本が遠くなるので入る。分位 < 1 では
					// 小さな部品は分位の外に落ちうる)。LOD0 側の標本の間引きは E4 と同じ。属性の取り直し(上)の後に測る = 法線の項は描く法線で測る
					// (位置は取り直しで変わらない)。
					// §57: 法線の項の局所の長さ(グループで 1 つ)。GroupMeanEdge = この段の簡約の入力の平均辺長、GroupRadius = グループの境界球の半径。
					float normalLength{ -1.0f };
					if (options.lodErrorLod0NormalLength == MeshletLod0NormalLength::GroupRadius)
					{
						normalLength = groupBounds.radius;
					}
					else if (options.lodErrorLod0NormalLength == MeshletLod0NormalLength::GroupMeanEdge)
					{
						double edgeSum{ 0.0 };
						size_t edgeCount{ 0 };
						for (size_t i = 0; i + 2 < groupIndices.size(); i += 3)
						{
							for (uint32_t k = 0; k < 3; ++k)
							{
								const float* a{ mesh.vertices[groupIndices[i + k]].position };
								const float* b{ mesh.vertices[groupIndices[i + (k + 1) % 3]].position };
								edgeSum += std::sqrt(static_cast<double>((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2])));
								++edgeCount;
							}
						}
						normalLength = edgeCount != 0 ? static_cast<float>(edgeSum / static_cast<double>(edgeCount)) : 0.0f;
					}
					absoluteError = Lod0SampleError(mesh, *groupLod0, simplified, std::max<size_t>(4096, simplified.size() / 3 * 8),
						options.lodErrorLod0Quantile, options.lodErrorLod0NormalScale, normalLength);
					stepSource = StepErrorSource::Other;
				}
				// 誤差は単調増加を保証(子の最大 + 今回の簡約誤差)。runtime の cut(parent>child)の前提。
				// 集合体は max(子, 今回): 統合の重心移動は段ごとに独立で、加算すると段数分だけ過大になり
				// 葉 LOD が遠景でしか効かなくなる。max でも parent >= child(単調)は保たれる。
				// LOD0 からの距離(kLodErrorFromLod0 / Lod0Sampled)は累積ではないので max(子, 距離)で単調にする。
				const float groupErrorValue{ (options.aggregateGeometry || kGroupErrorMax || options.groupErrorMax || (kLodErrorFromLod0 && groupLod0 != nullptr)
					|| lod0Sampled)
					? std::max(maxChildError, absoluteError)
					: options.groupErrorMinWeight != 1.0f
						// §94(opt-in): 積み上げと max の中間 = max + a × min(a = 1 は従来の和)。
						? std::max(maxChildError, absoluteError) + std::max(options.groupErrorMinWeight, 0.0f) * std::min(maxChildError, absoluteError)
						: maxChildError + absoluteError };
				// §116.13(診断・opt-in): 段 forceLevelBelow 未満のグループの誤差を 0 にして、その段のクラスタを実行時に選ばせない(強制選択の手段)。
				const float groupError{ memberLevel < options.forceLevelBelow ? 0.0f : groupErrorValue };
				// 簡約結果に材質を付け(多数決)、再クラスタ化して発行(新クラスタの lodBounds = グループ球・lodError = groupError)。
				// クラスタは材質で分けない(材質をまたぐクラスタは範囲表を持つ。MeshletMultiMaterialClusters.md K3〜K6)。
				const std::vector<uint32_t> simplifiedSlots{ AssignSimplifiedTriangleSlots(groupIndices, groupSlots, simplified, positionRemap, resolveOrigin,
					hoppeAppendedOrigins, hoppeExactSlots.empty() ? nullptr : &hoppeExactSlots) };
				std::vector<WorkCluster> newClusters{ BuildAndEmit(mesh, simplified, simplifiedSlots,
					groupCenter, groupBounds.radius, groupError, clusterizer, levelDiag, sameMaterialSibling) };
				if (newClusters.empty())
				{
					carryMembers(CarryReason::EmptyEmit); // 簡約が退化してクラスタを生めなかった = 親を付けず次の段へ持ち越す
					continue;
				}
				if (wedgeResolve != nullptr && !options.attributeResolveFeedback)
				{
					// 次の段の簡約は取り直す前の頂点で行う(発行したクラスタ = 描く形は取り直した頂点のまま)。
					for (WorkCluster& cluster : newClusters)
					{
						for (uint32_t& vertex : cluster.indices)
						{
							vertex = vertex < resolveOrigin.size() ? resolveOrigin[vertex] : vertex;
						}
					}
				}
				if (groupLod0 != nullptr)
				{
					// 範囲を発行したクラスタへ分ける(次の段のグループの範囲 = メンバーの列の和 = その段の LOD0 の分割)。
					// §24: 以前は属性の取り直しのときだけ分け、他(§7 の E4)はグループの列を全クラスタで共有していた = 次の段で隣のグループの
					// クラスタと組むと共有の列ごと連結され、範囲が段ごとに膨らみ重複も入っていた。
					std::vector<const std::vector<uint32_t>*> targets{};
					targets.reserve(newClusters.size());
					for (const WorkCluster& cluster : newClusters)
					{
						targets.push_back(&cluster.indices);
					}
					std::vector<std::vector<uint32_t>> parts{ PartitionSourceTriangles(mesh, *groupLod0, targets) };
					for (size_t k = 0; k < newClusters.size(); ++k)
					{
						newClusters[k].lod0 = std::make_shared<const std::vector<uint32_t>>(std::move(parts[k]));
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
				if (!options.groupTermDumpFile.empty())
				{
					AppendGroupTermDump(options.groupTermDumpFile, mesh, groupIndices, simplified, mesh.dagGroups.back(), maxChildError, termValues, stepSource, absoluteError);
				}
				if (viewRecords != nullptr && viewImportance != nullptr)
				{
					viewRecords->push_back(viewRecord); // dagGroups と同じ並び
				}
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
		// §71 の診断: 一覧ファイルの行「<LOD0 の三角形> <minX> <minY> <minZ> <maxX> <maxY> <maxZ> <係数>」か「default <係数>」。
		// 三角形数が同じで箱が 1e-4(相対)以内の行の係数を返す。無ければ default(無ければ 1)。読めない行は飛ばす。cook のキャッシュの印には一覧の中身が入らない(パスだけ)ので、中身を変えたら別のパスにする。
		float LookupErrorScale(const std::string& path, const uint32_t triangles, const Vector3f& lo, const Vector3f& hi)
		{
			std::ifstream file{ std::filesystem::path{ std::u8string{ reinterpret_cast<const char8_t*>(path.c_str()) } } };
			float fallback{ 1.0f };
			std::string line{};
			const float box[6]{ lo.GetX(), lo.GetY(), lo.GetZ(), hi.GetX(), hi.GetY(), hi.GetZ() };
			while (std::getline(file, line))
			{
				std::istringstream fields{ line };
				std::string head{};
				if (!(fields >> head))
				{
					continue;
				}
				if (head == "default")
				{
					float value{ 1.0f };
					if (fields >> value)
					{
						fallback = value;
					}
					continue;
				}
				float values[7]{};
				bool ok{ true };
				for (float& value : values)
				{
					ok = ok && static_cast<bool>(fields >> value);
				}
				if (!ok || static_cast<uint32_t>(std::strtoul(head.c_str(), nullptr, 10)) != triangles)
				{
					continue;
				}
				bool same{ true };
				for (uint32_t i = 0; i < 6; ++i)
				{
					same = same && std::fabs(values[i] - box[i]) <= 1.0e-4f * std::max(1.0f, std::fabs(box[i]));
				}
				if (same)
				{
					return values[6];
				}
			}
			return fallback;
		}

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

			// クラスタの球とコーン、遮蔽の箱(球の格子へ外向きに丸めたローカル AABB。RenderPipeline.md §2-1-h)。
			std::vector<unsigned char> localTriangles{};
			std::vector<float> clusterPoints{};
			mesh.meshletBoxes.assign(mesh.meshlets.size(), kMeshletNoOcclusionBox);
			for (size_t meshletIndex = 0; meshletIndex < mesh.meshlets.size(); ++meshletIndex)
			{
				StaticMeshMeshlet& meshlet{ mesh.meshlets[meshletIndex] };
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
				clusterPoints.resize(static_cast<size_t>(vertexCount) * 3);
				for (uint32_t v = 0; v < vertexCount; ++v)
				{
					const float* const position{ &drawn[static_cast<size_t>(mesh.meshletVertices[meshlet.vertexOffset + v]) * 3] };
					clusterPoints[static_cast<size_t>(v) * 3 + 0] = position[0];
					clusterPoints[static_cast<size_t>(v) * 3 + 1] = position[1];
					clusterPoints[static_cast<size_t>(v) * 3 + 2] = position[2];
				}
				mesh.meshletBoxes[meshletIndex] = BuildMeshletOcclusionBox(meshlet.center, meshlet.radius,
					Span<const float>{ clusterPoints.data(), clusterPoints.size() });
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

	float MeshletLod0SampleError(const RenderMeshData& mesh, const std::vector<uint32_t>& lod0, const std::vector<uint32_t>& output,
		const size_t lod0MaxTriangles, const float quantile, const float normalScale)
	{
		return Lod0SampleError(mesh, lod0, output, lod0MaxTriangles, quantile, normalScale);
	}

	float MeshletLod0SampleErrorMaxForm(const RenderMeshData& mesh, const std::vector<uint32_t>& lod0, const std::vector<uint32_t>& output,
		const size_t lod0MaxTriangles, const float quantile, const float normalScale, const float normalLength)
	{
		return Lod0SampleError(mesh, lod0, output, lod0MaxTriangles, quantile, normalScale, std::max(normalLength, 0.0f));
	}

	MeshletCoverageDeviation MeshletCoverageDeviationOf(const RenderMeshData& mesh, const std::vector<uint32_t>& reference,
		const std::vector<uint32_t>& output, const uint32_t resolution)
	{
		return CoverageDeviationOf(mesh, reference, output, resolution);
	}

	MeshletViewImportance MeshletViewImportanceOf(const RenderMeshData& mesh, const std::vector<uint32_t>& occluders,
		const std::vector<uint32_t>& children, const std::vector<uint32_t>& output, const uint32_t directions, const uint32_t resolution, const float eps)
	{
		const view_importance::Context context{ mesh, occluders, directions, resolution };
		return context.Measure(mesh, children, output, eps);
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

	bool ApplyMeshletBuildVariantToken(MeshletBuildOptions& options, const std::string_view token)
	{
		// 印の後ろの数(任意)。無ければ fallback。数として読めなければ失敗。
		const auto numberAfter = [&](const size_t from, const float fallback, float& out)
		{
			if (token.size() <= from)
			{
				out = fallback;
				return true;
			}
			const std::string text{ token.substr(from) };
			char* end{ nullptr };
			out = std::strtof(text.c_str(), &end);
			return end != nullptr && *end == '\0' && std::isfinite(out);
		};
		if (token == "EC")
		{
			options.simplifyErrorClamped = true; // §95: meshopt_SimplifyErrorClamped(属性の誤差を位置の尺度へ抑える。公開の clusterlod.h の既定)
			return true;
		}
		if (token == "GM")
		{
			options.groupErrorMax = true; // §94: 段の誤差を max(子の最大, 段の誤差) で積む(§99 から既定。印は A/B の記録のために残す)
			return true;
		}
		if (token == "GS")
		{
			options.groupErrorMax = false; // §99: 2026-11-07 までの既定 = 子の最大 + 段の誤差(和で積む)。GM との A/B 用
			return true;
		}
		float value{ 0.0f };
		if (token.size() >= 2 && token.substr(0, 2) == "RN" && numberAfter(2, 0.0f, value) && value >= 0.0f && value < 180.0f)
		{
			// §98: 段 1 以上の法線を粗い面の面法線から作り直す(RN<硬い辺の角度>。0 = LOD0 の硬い辺の分布から決める §18)。
			options.attributeResolve = MeshletAttributeResolve::Geometric;
			options.attributeResolveWeldDegrees = value;
			return true;
		}
		if (token == "NC")
		{
			options.groupSpatialMerge = false; // §96: 離れた小さいグループの空間の併合を外す(隣り合うクラスタだけでグループ化)
			return true;
		}
		if (token == "SN")
		{
			options.softNormalsWithinCharts = true; // §96: UV の島の中の法線の割れを滑らかにして溶接する
			return true;
		}
		if (token == "PS")
		{
			options.protectSeams = true; // §95: 継ぎ目の頂点に meshopt_SimplifyVertex_Protect
			return true;
		}
		if (token == "H")
		{
			options.simplifier = MeshletSimplifier::Hoppe;
			return true;
		}
		if (token == "V3")
		{
			options.simplifier = MeshletSimplifier::Meshopt;
			return true;
		}
		if (token == "SD")
		{
			options.wholeMeshDag = false; // サブメッシュごとの DAG(MeshletMultiMaterialClusters.md の A/B の基準)
			return true;
		}
		if (token == "HE")
		{
			options.hoppe.optimalPlacement = false; // §103: Hoppe の配置を端点だけに(最適な位置へ動かさない。属性の解き直しはそのまま)
			return true;
		}
		if (token.size() >= 2 && (token.substr(0, 2) == "CV" || token.substr(0, 2) == "CA") && numberAfter(2, 1.0f, value) && value > 0.0f)
		{
			// §103.5: 被覆(シルエット)の差の項(§43)を段の誤差の下限に(max)。参照 = グループが覆う LOD0。CV<k> = Hausdorff × k、CA<k> = 面積 ÷ 周長 × k。
			options.coverageErrorTerm = token[1] == 'V' ? MeshletCoverageErrorTerm::Hausdorff : MeshletCoverageErrorTerm::AreaPerimeter;
			options.coverageErrorFromLod0 = true;
			options.coverageErrorAdd = false;
			options.coverageErrorScale = value;
			return true;
		}
		if (token == "HC" || token == "HM" || token == "HS")
		{
			// §103.6: Hoppe の二次形式の扱い(§21)。HC = 元の面(LOD0)の二次形式を段をまたいで持ち越す(Carry。重みも LOD0 から)、HM = 縮約ごとに今の面から作り直す
			// (Memoryless)、HS = 重みだけ LOD0 の平均辺長で固定(weightsFromSource)。
			options.hoppe.weightsFromSource = true;
			if (token[1] == 'C')
			{
				options.hoppe.quadricUpdate = HoppeQuadricUpdate::Carry;
			}
			else if (token[1] == 'M')
			{
				options.hoppe.quadricUpdate = HoppeQuadricUpdate::Memoryless;
			}
			return true;
		}
		if (token == "HV0")
		{
			options.hoppe.preserveVolume = false; // §103.7: 体積保存(Hoppe 1999 §6.2)を外す(既定 true)。memoryless との組み合わせの切り分け用
			return true;
		}
		if (token == "HN")
		{
			options.hoppe.normalizedPriority = true; // §103: 縮約の優先度を二次形式の値 ÷ 面積の和に(小さな三角形 = 細い部品が先に潰れるのを抑える)
			return true;
		}
		if (token == "HWD")
		{
			options.wholeMeshDagForHoppe = true; // MeshletCookQuality.md §55: Hoppe でも全体 DAG
			return true;
		}
		if (token == "F0")
		{
			options.attributeResolveFeedback = false;
			return true;
		}
		if (token == "L")
		{
			options.refit.linearSolve = true;
			return true;
		}
		if (token == "E")
		{
			options.lodErrorSource = MeshletLodErrorSource::Lod0Sampled; // §24 / §52.2(段の誤差 = LOD0 との両方向の標本誤差)
			return true;
		}
		if (token.size() > 1 && token[0] == 'K')
		{
			options.levelOverrideFile = std::string{ token.substr(1) }; // §52.2 C2-b: 段の差し替えのファイル
			return true;
		}
		if (token.size() > 2 && token.substr(0, 2) == "GA" && numberAfter(2, 0.5f, value) && value >= 0.0f && value <= 1.0f)
		{
			options.groupErrorMinWeight = value; // §94: グループ誤差 = max(子, 段) + a × min(子, 段)(1 = 和・0 = GM)。GM(既定)が優先するので外す
			options.groupErrorMax = false;
			return true;
		}
		if (token.size() > 2 && token.substr(0, 2) == "LD" && numberAfter(2, 0.25f, value) && value > 0.0f && value <= 4.0f)
		{
			options.levelErrorGrowth = value; // §105: 段 L のグループの誤差 × (1 + k)^(L + 1)(後処理。形は変えない)
			return true;
		}
		if (token.size() > 2 && token.substr(0, 2) == "FR" && numberAfter(2, 0.75f, value) && value > 0.5f && value < 1.0f)
		{
			options.firstLevelTargetRatio = value; // §106: 段 0 のグループだけ残す割合を r に(LOD0 と従来の親の間の形状)
			return true;
		}
		if (token.size() > 1 && token[0] == 'Q' && numberAfter(1, 1.0f, value) && value > 0.0f && value <= 1.0f)
		{
			options.lodErrorLod0Quantile = value; // §52.2 C2-b の診断: Lod0Sampled の分位(1 = 最大)
			return true;
		}
		if (token.size() > 1 && token[0] == 'G' && numberAfter(1, 0.0f, value) && value >= 1.0f && value <= 256.0f)
		{
			options.groupTargetClusters = static_cast<uint32_t>(value); // §52.5: グループの目標クラスタ数(0 = 既定 8。DagMatchCut の +G<n> と同じ)
			return true;
		}
		if (token.size() >= 2 && token.substr(0, 2) == "GC" && numberAfter(2, 1.0f, value) && value >= 0.25f && value <= 1.0f)
		{
			options.clusterPartitioning = MeshletClusterPartitioning::GraphCut; // §53: 初期クラスタ化をグラフ分割で(全段)。GC<x> = 充填の目標
			options.graphCutFillTarget = value;
			return true;
		}
		if (token == "GG")
		{
			options.graphCutGrouping = true; // §53: グループ化をグラフ分割で
			return true;
		}
		if (token == "GGM" || token == "GKM" || (token.size() >= 3 && token.substr(0, 3) == "GCM"))
		{
			// §100: METIS で分ける。GGM = グループ化を METIS の再帰二分割、GKM = グループ化を METIS の k-way、GCM<x> = 初期クラスタ化を METIS の再帰二分割
			// (x = 充填の目標。GC<x> と同じ)。METIS の無いビルドでは印を受け付けない(黙って自前に落とさない)。
			if (!IsMetisAvailable())
			{
				return false;
			}
			options.graphPartitionBackend = static_cast<uint8_t>(GraphPartitionBackend::Metis);
			if (token[1] == 'C')
			{
				if (!numberAfter(3, 1.0f, value) || value < 0.25f || value > 1.0f)
				{
					return false;
				}
				options.clusterPartitioning = MeshletClusterPartitioning::GraphCut;
				options.graphCutFillTarget = value;
				return true;
			}
			options.graphCutGrouping = true;
			options.graphCutGroupingKway = token[1] == 'K';
			return true;
		}
		if (token.size() > 2 && token.substr(0, 2) == "ES")
		{
			options.errorScaleFile = std::string{ token.substr(2) }; // §71 の診断: 資産ごとの誤差の係数の一覧
			return true;
		}
		if (token.size() > 2 && token.substr(0, 2) == "GT")
		{
			options.groupTermDumpFile = std::string{ token.substr(2) }; // §116.12 の診断: グループごとの段の誤差の項の内訳を追記
			return true;
		}
		if (token.size() > 2 && token.substr(0, 2) == "FL")
		{
			// §116.13 の診断: 段 n 未満のグループの誤差を 0(段 n の形から始める強制選択)。数でなければ知らない印。
			const std::string digits{ token.substr(2) };
			char* end{ nullptr };
			const uint64_t forcedLevel{ std::strtoull(digits.c_str(), &end, 10) };
			if (end == nullptr || *end != '\0' || forcedLevel == 0 || forcedLevel > 64)
			{
				return false;
			}
			options.forceLevelBelow = static_cast<uint32_t>(forcedLevel);
			return true;
		}
		if (token == "FB")
		{
			options.freeGroupBorders = true; // §69 の診断: グループの縁を固定しない(ひびが出てよい)
			return true;
		}
		if (token.size() > 2 && token.substr(0, 2) == "OG" && numberAfter(2, 0.0f, value) && value >= 2.0f && value <= 4096.0f)
		{
			options.singleGroupBelowClusters = static_cast<uint32_t>(value); // §69 の試作: クラスタ数がこれ以下の段は 1 グループ
			return true;
		}
		if (token.size() >= 3 && token.substr(0, 2) == "UN" && numberAfter(2, 0.5f, value) && value >= 0.0f)
		{
			options.vertexUpdateNormalWeight = value; // §16: 頂点を動かす段の法線の重み(UN<w>。U<段> と組み合わせる)
			return true;
		}
		if (token.size() >= 2 && token[0] == 'U' && token[1] != 'N' && numberAfter(1, 1.0f, value) && value >= 1.0f && value <= 64.0f)
		{
			options.vertexUpdateFromLevel = static_cast<uint32_t>(value); // §16 / §90: 頂点を動かす簡約(meshopt_simplifyWithUpdate)を段 U<n> から
			return true;
		}
		if (token.size() >= 2 && token.substr(0, 2) == "FA" && numberAfter(2, 1.0f, value) && value >= 0.0f)
		{
			options.clusterPartitioning = MeshletClusterPartitioning::FillAware; // §14.3 / §87: 充填を考える分割(全段)。FA<k> = 接続の重み(既定 1 = §14.5 の版)
			options.fillAwareConnectivityWeight = value;
			return true;
		}
		if (token == "W")
		{
			options.lod0WholeMesh = true; // MeshletMultiMaterialClusters.md 3b: LOD0 もメッシュ全体で 1 回のクラスタ化
			return true;
		}
		if (token.size() > 2 && (token.substr(0, 2) == "EN" || token.substr(0, 2) == "ER") && numberAfter(2, 1.0f, value) && value >= 0.0f)
		{
			// §57: E + 法線の項(大きい方の形)。EN<k> = 局所の長さ = グループの平均辺長、ER<k> = グループの境界球の半径。
			options.lodErrorSource = MeshletLodErrorSource::Lod0Sampled;
			options.lodErrorLod0NormalScale = value;
			options.lodErrorLod0NormalLength = token[1] == 'N' ? MeshletLod0NormalLength::GroupMeanEdge : MeshletLod0NormalLength::GroupRadius;
			return true;
		}
		if (token == "SS")
		{
			options.lodErrorSource = MeshletLodErrorSource::SampledShape; // §63 提案 2: 段の誤差 = 位置の標本距離(属性を含まない。§7 の E2)
			return true;
		}
		if (token == "AF")
		{
			options.attributeResolve = MeshletAttributeResolve::Fit; // §18 の範囲平均(法線・接線を LOD0 の面から取り直す)。§102 で PF と組む
			return true;
		}
		if (token.size() >= 2 && token.substr(0, 2) == "PF" && numberAfter(2, 1.0f, value) && value > 0.0f && value <= 8.0f)
		{
			// §102: 位置の当てはめ(簡約の後に頂点を LOD0 の面へ寄せる)。PF<k> = 移動の上限 = k × 段の誤差。
			options.positionFit = true;
			options.positionFitBudget = value;
			return true;
		}
		if (token.size() > 2 && token.substr(0, 2) == "SG" && numberAfter(2, 0.5f, value) && value >= 0.0f)
		{
			// §101: 段の誤差 = この段の両方向の標本誤差、法線の項 = k × グループの平均辺長 × 角度(max の形)。
			options.lodErrorSource = MeshletLodErrorSource::StepSampled;
			options.lodErrorLod0NormalScale = value;
			return true;
		}
		if (token.size() > 2 && token.substr(0, 2) == "SC" && numberAfter(2, 2.0f, value) && value > 0.0f)
		{
			options.lodErrorSource = MeshletLodErrorSource::ShapeCapped; // §63 提案 2: 簡約の誤差を「位置の標本距離 × k」で頭打ち(§17.5)
			options.lodErrorShapeCapFactor = value;
			return true;
		}
		if (token.size() > 2 && token.substr(0, 2) == "HA" && numberAfter(2, 1.0f, value) && value >= 0.0f)
		{
			options.hoppe.reportedAttributeScale = value; // §56: Hoppe の返す誤差の属性の項の係数(0 = 形の項だけ。§39 の A と同じ)
			return true;
		}
		// §109(Hoppe の縮約の値段の側の摘み。計測用): HNS<k> = 法線の属性の尺度(normalScale。既定 0.5)、HSW<k> = 継ぎ目の拘束の重み(seamWeight。既定 1)、
		// HND<deg> = 縮約で許す法線のずれの上限(maxNormalDeviationDegrees。既定 60)。N<w> は meshopt の重みで Hoppe には効かない。
		if (token.size() > 3 && token.substr(0, 3) == "HNS" && numberAfter(3, 0.5f, value) && value >= 0.0f)
		{
			options.hoppe.normalScale = value;
			return true;
		}
		if (token.size() > 3 && token.substr(0, 3) == "HSW" && numberAfter(3, 1.0f, value) && value >= 0.0f)
		{
			options.hoppe.seamWeight = value;
			return true;
		}
		if (token.size() > 3 && token.substr(0, 3) == "HND" && numberAfter(3, 60.0f, value) && value > 0.0f && value <= 180.0f)
		{
			options.hoppe.maxNormalDeviationDegrees = value;
			return true;
		}
		if (token.size() > 3 && token.substr(0, 3) == "HSA" && numberAfter(3, 45.0f, value) && value > 0.0f && value <= 180.0f)
		{
			options.hoppe.seamConstraintMinDegrees = value; // §110: 継ぎ目の拘束を二面角 ≥ value の辺だけに
			return true;
		}
		if (token == "HSU")
		{
			options.hoppe.seamConstraintUvOnly = true; // §110.5: 継ぎ目の拘束は UV / 色の不連続線だけ(法線だけの継ぎ目は HSA の門が無ければ拘束しない)
			return true;
		}
		if (token == "HNC")
		{
			options.hoppe.memorylessFaceCache = false; // §112: 面の二次形式のキャッシュを外す(時間の A/B 用。結果は同じ)
			return true;
		}
		if (token == "HLZ")
		{
			options.hoppe.memorylessLazyRequeue = true; // §112.2: memoryless で輪の候補を積み直さない(取り出し時の再評価に任せる)
			return true;
		}
		if (token == "HLR")
		{
			options.hoppe.memorylessRequeueRingEdges = true; // §112.4: 積み直しは kept の辺 + 輪の中の辺だけ(著者実装の affectpq = 2 と同じ)
			return true;
		}
		if (token.size() > 3 && token.substr(0, 3) == "GSW" && numberAfter(3, 1.0f, value) && value >= 0.0f && value <= 64.0f)
		{
			options.groupSeamVertexWeight = static_cast<uint32_t>(value); // §114.6: 継ぎ目の頂点のグループ化の重み(0 = 数えない)
			return true;
		}
		if (token.size() > 2 && token.substr(0, 2) == "GB" && numberAfter(2, 1.0f, value) && value > 0.0f && value <= 4.0f)
		{
			options.groupBudgetBalance = value; // §111: 段の中で削減量を配分(0.5 × (中央値 ÷ 試しの誤差)^k)
			return true;
		}
		if (token.size() > 2 && token.substr(0, 2) == "LK" && numberAfter(2, 1.0f, value) && value > 0.0f && value <= 1.0f)
		{
			options.lod0KeepRatio = value; // §114.7: LOD0 を元の一部だけにする(UE の keep_percent_triangles 相当の診断。§17.4 D)
			return true;
		}
		if (token.size() > 2 && token.substr(0, 2) == "MV" && numberAfter(2, 128.0f, value) && value >= 3.0f && value <= static_cast<float>(kMeshletMaxVerticesLimit))
		{
			options.maxClusterVertices = static_cast<uint32_t>(value); // §114.12: クラスタの頂点の上限(三角形の上限 128 は不変)
			return true;
		}
		if (token.size() > 2 && token.substr(0, 2) == "MT" && numberAfter(2, 128.0f, value) && value >= 4.0f && value <= static_cast<float>(kMeshletMaxTriangles))
		{
			options.maxClusterTriangles = static_cast<uint32_t>(value); // §114.12: クラスタの三角形の上限(Simplygon 100/200 の試し)
			return true;
		}
		if (token == "HSG")
		{
			options.hoppe.shrinkGuard = true; // §116.16: 局所の体積を減らす候補を捨てる(細い棒の被覆を保つ配置の規則)
			return true;
		}
		if (token == "HSN")
		{
			options.hoppe.shareNormals = true; // §116.19: 入力で同じ位置・同じ法線だったウェッジの法線を縮約後も 1 つの値として解く
			return true;
		}
		if (token == "HUL")
		{
			options.hoppe.lerpUvs = true; // §117.3: UV0 を解かず、縮約する辺の上で線形補間する(チャートの外へ出さない)
			return true;
		}
		if (token == "HNV")
		{
			options.hoppe.solveNormals = false; // §116.19: 法線を解き直さず、組のウェッジのうち位置に最も近いものの法線をそのまま使う(頂点法線の段の切り分け)
			return true;
		}
		if (token.size() > 3 && token.substr(0, 3) == "HHE" && numberAfter(3, 45.0f, value) && value > 0.0f && value <= 180.0f)
		{
			options.hoppe.hardEdgeDegrees = value; // §116.19: 出力で硬いエッジを作るしきい値(度)。既定 0 = 作らない
			return true;
		}
		if (token == "GQ")
		{
			options.groupBudgetGlobal = true; // §117.9: 段の中の配分を全グループ共通の費用のしきい値で(Hoppe の段だけ)
			return true;
		}
		if (token == "HWG")
		{
			// §117.6(診断): 属性の重みの尺度(平均辺長・UV 密度)を LOD0 で固定せず、グループの入力から決める(HM / HS の後ろに書く)。
			// 段が粗くなると三角形が大きくなる分、法線と UV の重みも大きくなる(meshoptimizer の経路の尺度不変の重みと同じ向き)。
			options.hoppe.weightsFromSource = false;
			return true;
		}
		if (token == "HNR")
		{
			// §117(診断): 位相の規則(リンク条件・非多様体の固定)で止まっても規則を外して続けない。目標に届かない分は呼び出し側(部品の削除・sloppy・持ち越し)に任せる。
			options.hoppe.relaxTopologyWhenStalled = false;
			return true;
		}
		if (token == "HEM")
		{
			options.hoppeErrorFromMeshopt = true; // §117: Hoppe の段の誤差を meshoptimizer の尺度へ
			return true;
		}
		if (token == "HVO")
		{
			options.hoppe.outwardPlacement = true; // §116.17: 外へ増やす側の配置(体積の不等式 + 端点を体積 0 へ外側に動かした候補)
			return true;
		}
		if (token.size() > 3 && token.substr(0, 3) == "HLV")
		{
			// §116.17: 段 n 未満だけ Hoppe・段 n 以上は meshoptimizer(混成)。数でなければ知らない印。
			const std::string digits{ token.substr(3) };
			char* end{ nullptr };
			const uint64_t hoppeLevels{ std::strtoull(digits.c_str(), &end, 10) };
			if (end == nullptr || *end != '\0' || hoppeLevels == 0 || hoppeLevels > 64)
			{
				return false;
			}
			options.hoppeMaxLevel = static_cast<uint32_t>(hoppeLevels);
			return true;
		}
		if (token == "HOL2")
		{
			options.hoppe.optimalAcrossLines = true;
			options.hoppe.optimalAcrossLinesOnlyBetweenLines = true; // §115.3: 線から線へ渡る辺だけ
			return true;
		}
		if (token == "HOL")
		{
			options.hoppe.optimalAcrossLines = true; // §115.3: 不連続線をまたぐ辺でも最適な位置を試す
			return true;
		}
		if (token == "NP")
		{
			options.simplifyPermissive = false; // §114.5: 継ぎ目をまたがない(meshoptimizer 既定の継ぎ目の扱い)
			return true;
		}
		if (token.size() > 2 && token.substr(0, 2) == "UW" && numberAfter(2, 0.25f, value) && value >= 0.0f)
		{
			options.uv0AttributeWeight = value; // §114.5: UV0 の属性の重みの掃引(印 UW<k>。U<n> は別の印)
			return true;
		}
		if (token.size() > 1 && token[0] == 'N' && numberAfter(1, 0.5f, value) && value >= 0.0f)
		{
			options.normalAttributeWeight = value; // 法線の属性の重みの掃引(MeshletMultiMaterialClusters.md §9.1)
			return true;
		}
		if (token.size() > 1 && token[0] == 'C' && numberAfter(1, 0.5f, value) && value >= 0.0f)
		{
			options.colorAttributeWeight = value; // 頂点カラーの属性の重みの掃引(MeshletMultiMaterialClusters.md §9.1)
			return true;
		}
		if (token.size() > 1 && token[0] == 'M' && numberAfter(1, 0.0f, value) && value >= 0.0f)
		{
			options.materialAttributeWeight = value; // MeshletMultiMaterialClusters.md §5: 全体 DAG の材質の罰金の重みの掃引
			return true;
		}
		if (token.size() > 1 && token[0] == 'R' && numberAfter(1, 1.0f, value))
		{
			options.attributeResolve = MeshletAttributeResolve::Refit;
			options.refit.budgetFactor = value;
			return true;
		}
		if (!token.empty() && token[0] == 'X' && numberAfter(1, options.refit.reuseDegrees, value))
		{
			options.refit.reuseExisting = true;
			options.refit.reuseDegrees = value;
			return true;
		}
		if (!token.empty() && token[0] == 'S' && numberAfter(1, 512.0f, value) && value >= 16.0f)
		{
			options.refit.sharedSourceRaster = true;
			options.refit.resolution = static_cast<uint32_t>(value);
			return true;
		}
		return false;
	}

	bool ApplyMeshletBuildVariant(MeshletBuildOptions& options, const std::string_view text)
	{
		size_t begin{ 0 };
		while (begin <= text.size())
		{
			const size_t end{ text.find('+', begin) };
			const std::string_view token{ text.substr(begin, (end == std::string_view::npos ? text.size() : end) - begin) };
			if (!token.empty() && !ApplyMeshletBuildVariantToken(options, token))
			{
				return false;
			}
			if (end == std::string_view::npos)
			{
				break;
			}
			begin = end + 1;
		}
		return true;
	}

	void BuildMeshlets(RenderMeshData& mesh, const MeshletBuildOptions& options)
	{
		mesh.meshlets.clear();
		mesh.meshletVertices.clear();
		mesh.meshletTriangles.clear();
		mesh.meshletLods.clear();
		mesh.meshletCullInfo.clear();
		mesh.meshletBoxes.clear();
		mesh.dagGroups.clear();
		mesh.meshletGroup.clear();
		mesh.meshletChildGroup.clear();
		if (mesh.vertices.empty() || mesh.indices.empty() || mesh.subMeshes.empty())
		{
			return;
		}
		// slot の上限(MeshletMultiMaterialClusters.md F1: 0xFF00.. は多材質の印)。黙って飽和させない: 超えたらメッシュレットを作らず理由を出す
		// (cook ホストは remap の時点で失敗にする = MeshCookHostApi.cpp RemapMaterialSlots)。
		for (const StaticMeshSubMesh& subMesh : mesh.subMeshes)
		{
			if (subMesh.materialSlot > kMeshletMaxMaterialSlot)
			{
				PlatformMisc::WriteToStdErr(u8"[BuildMeshlets] エラー: materialSlot が上限(0xFEFF)を超えるのでメッシュレットを作らない\n");
				return;
			}
		}
		// 集合体は簡約中に頂点(統合四角形)を足す = 並列の追加属性と数が合わなくなる。v1 は追加属性を持たない
		// (VertexColorUv1.md §1。呼び手 = cook ホストが捨てる前に警告を出す。ここは不変条件の守り)。
		if (options.aggregateGeometry)
		{
			mesh.vertexAttributes.clear();
			mesh.vertexAttributeFlags = 0;
		}
		// §96(opt-in): UV の島の中の法線の割れを滑らかにして溶接してから作る(LOD0 の見た目も変わる)。
		if (options.softNormalsWithinCharts && !options.aggregateGeometry)
		{
			(void)SoftenNormalsWithinCharts(mesh);
		}

		// 元の三角形の一部だけを残す(MeshletBuildOptions::lod0KeepRatio。MeshletCookQuality.md §17.5 の診断用 opt-in)。サブメッシュごとに
		// 通常の簡約と同じ属性・重みで目標の割合まで簡約し、その結果を LOD0 にする。サブメッシュ境界は固定(ひび割れなし)。
		if (options.lod0KeepRatio < 1.0f && options.lod0KeepRatio > 0.0f && !options.aggregateGeometry)
		{
			std::vector<uint32_t> keepRemap(mesh.vertices.size());
			meshopt_generatePositionRemap(keepRemap.data(), PositionsOf(mesh), mesh.vertices.size(), sizeof(StaticMeshVertex));
			std::vector<unsigned char> keepLock{ BuildCrossSubmeshLock(mesh, keepRemap) };
			keepLock.resize(mesh.vertices.size(), 0);
			const ExtendedSimplifyAttributes keepAttributes{ BuildExtendedSimplifyAttributes(mesh, options) };
			const SimplifyAttributeView view{ SimplifyAttributesOf(mesh, keepAttributes) };
			std::vector<uint32_t> keptIndices{};
			keptIndices.reserve(mesh.indices.size());
			for (StaticMeshSubMesh& subMesh : mesh.subMeshes)
			{
				const std::vector<uint32_t> source(mesh.indices.begin() + subMesh.firstIndex, mesh.indices.begin() + subMesh.firstIndex + subMesh.indexCount);
				std::vector<uint32_t> simplified(source.size());
				const size_t target{ std::max<size_t>(3, static_cast<size_t>(static_cast<float>(source.size()) * options.lod0KeepRatio) / 3 * 3) };
				float error{ 0.0f };
				const size_t count{ source.size() < 12 ? source.size() : meshopt_simplifyWithAttributes(simplified.data(), source.data(), source.size(),
					PositionsOf(mesh), mesh.vertices.size(), sizeof(StaticMeshVertex), view.data, view.stride, view.weights, view.count,
					keepLock.data(), target, FLT_MAX, static_cast<uint32_t>(meshopt_SimplifyErrorAbsolute | meshopt_SimplifyPermissive), &error) };
				if (source.size() < 12)
				{
					simplified = source;
				}
				simplified.resize(count);
				subMesh.firstIndex = static_cast<uint32_t>(keptIndices.size());
				subMesh.indexCount = static_cast<uint32_t>(simplified.size());
				keptIndices.insert(keptIndices.end(), simplified.begin(), simplified.end());
			}
			mesh.indices = std::move(keptIndices);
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

		// 属性の取り直し(§18)を使うか。集合体・QEM の経路では使わない(SkinnedMesh は BuildSkinnedMeshlets が Off にする)。
		// Refit(§51)は Hoppe の出力にも掛ける(Point / Fit は meshoptimizer だけ = §18 の条件のまま)。
		const bool resolveActive{ options.attributeResolve != MeshletAttributeResolve::Off && !options.aggregateGeometry && !options.quadricSimplify
			&& (options.simplifier == MeshletSimplifier::Meshopt || options.attributeResolve == MeshletAttributeResolve::Refit
				|| options.attributeResolve == MeshletAttributeResolve::Geometric) }; // §115.2: Geometric(RN)は Hoppe でも掛ける(粗い段の頂点法線の診断)
		// **Phase 1: 全サブメッシュの LOD0 を先頭に連結発行**(現ランタイムが meshletLods[0] で全描画する互換)。
		const ClusterizerSettings lod0Clusterizer{ ClusterizerOf(options, /*lod0*/ true) };
		std::vector<std::vector<WorkCluster>> submeshLevel0(subMeshCount);
		// 診断用: 同じ materialSlot の別サブメッシュがあるか(入力を統合できる分の未充填。§14)。診断なしなら数えない(全部 0)。
		std::vector<unsigned char> sameMaterialSibling(subMeshCount, 0);
		if (options.diagnostics != nullptr)
		{
			std::vector<uint32_t> slots(subMeshCount);
			for (size_t s = 0; s < subMeshCount; ++s)
			{
				slots[s] = mesh.subMeshes[s].materialSlot;
			}
			std::sort(slots.begin(), slots.end());
			for (size_t s = 0; s < subMeshCount; ++s)
			{
				const auto range{ std::equal_range(slots.begin(), slots.end(), mesh.subMeshes[s].materialSlot) };
				sameMaterialSibling[s] = range.second - range.first > 1 ? 1u : 0u;
			}
		}
		// 全体 DAG = 全サブメッシュの LOD0 クラスタを 1 つの段にして始める(Phase 2)。従来経路の条件は Phase 2 の注記。
		const bool wholeMeshDag{ options.wholeMeshDag && !options.aggregateGeometry && !options.quadricSimplify
			&& (options.simplifier == MeshletSimplifier::Meshopt || (options.simplifier == MeshletSimplifier::Hoppe && options.wholeMeshDagForHoppe))
			&& options.levelOverrideFile.empty() };
		// 3b(opt-in): LOD0 もメッシュ全体で 1 回のクラスタ化(材質をまたぐ LOD0 クラスタは範囲表を持つ)。結果は submeshLevel0[0] に置く。
		const bool lod0WholeMesh{ wholeMeshDag && options.lod0WholeMesh && subMeshCount > 1 };
		if (lod0WholeMesh)
		{
			std::vector<uint32_t> allIndices{};
			std::vector<uint32_t> allSlots{};
			allIndices.reserve(mesh.indices.size());
			allSlots.reserve(mesh.indices.size() / 3);
			for (size_t s = 0; s < subMeshCount; ++s)
			{
				allIndices.insert(allIndices.end(), submeshIndices[s].begin(), submeshIndices[s].end());
				allSlots.insert(allSlots.end(), submeshIndices[s].size() / 3, mesh.subMeshes[s].materialSlot);
			}
			submeshLevel0[0] = BuildAndEmit(mesh, allIndices, allSlots,
				nullptr, 0.0f, 0.0f, lod0Clusterizer, options.diagnostics != nullptr ? &options.diagnostics->Level(0) : nullptr, false);
		}
		for (size_t s = 0; s < subMeshCount; ++s)
		{
			if (!lod0WholeMesh)
			{
				const std::vector<uint32_t> lod0Slots(submeshIndices[s].size() / 3, mesh.subMeshes[s].materialSlot);
				submeshLevel0[s] = BuildAndEmit(mesh, submeshIndices[s], lod0Slots,
					nullptr, 0.0f, 0.0f, lod0Clusterizer, options.diagnostics != nullptr ? &options.diagnostics->Level(0) : nullptr,
					sameMaterialSibling[s] != 0);
			}
			if ((kLodErrorFromLod0 || resolveActive || options.positionFit || options.lodErrorSource == MeshletLodErrorSource::Lod0Sampled
				|| (options.coverageErrorTerm != MeshletCoverageErrorTerm::Off && options.coverageErrorFromLod0)) && !options.aggregateGeometry)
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

		// **Phase 2: DAG(グループ→簡約→再クラスタ)を積む**。cullInfo の親を backfill。
		// 既定 = メッシュ全体で 1 本(全サブメッシュの LOD0 クラスタを 1 つの段にして始める。サブメッシュ境界は固定しない = 粗い段のクラスタは
		// 材質をまたぎ範囲表を持つ。MeshletMultiMaterialClusters.md K1)。従来経路(サブメッシュごとの DAG + 境界の位置を全段 Lock)は
		// 集合体(材質を見ずに葉を統合する)・QEM / Hoppe(頂点を足す簡約)・段の差し替え(§52.2)の opt-in と wholeMeshDag = false だけ(K8)。
		const float simplifyMaxError{ FLT_MAX }; // 目標 index 数で制御(誤差上限なし。粗 LOD は runtime cut が使う)
		// 位置 remap はメッシュ不変(レベル/サブメッシュ毎の再計算は無駄)なのでここで 1 回。
		std::vector<unsigned int> positionRemap(mesh.vertices.size());
		meshopt_generatePositionRemap(positionRemap.data(),
			PositionsOf(mesh), mesh.vertices.size(), sizeof(StaticMeshVertex));
		// 全段で共通の頂点フラグ: (従来経路だけ)サブメッシュ境界の Lock + テスト専用の固定(pinnedVertexLock)。継ぎ目は固定しない(値段づけ =
		// MeshletBoundaryPricing.md D1 / D2 / D2')。
		std::vector<unsigned char> permanentLock{ wholeMeshDag ? std::vector<unsigned char>{} : BuildCrossSubmeshLock(mesh, positionRemap) };
		if (!options.pinnedVertexLock.empty())
		{
			permanentLock.resize(mesh.vertices.size(), 0);
			for (size_t v = 0; v < mesh.vertices.size() && v < options.pinnedVertexLock.size(); ++v)
			{
				permanentLock[v] |= static_cast<unsigned char>(options.pinnedVertexLock[v] & meshopt_SimplifyVertex_Lock);
			}
		}
		// 継ぎ目の印(D13-1 の診断 / protectSeams。どちらも無ければ数えない)。
		const std::vector<unsigned char> seamOfCanonical{ options.diagnostics != nullptr || options.protectSeams || options.groupSeamVertexWeight != 1 ? BuildSeamPositions(mesh, positionRemap)
			: std::vector<unsigned char>{} };
		ExtendedSimplifyAttributes extendedAttributes{ BuildExtendedSimplifyAttributes(mesh, options) };
		// 材質の罰金(全体 DAG で 2 材質以上のメッシュだけ。MaterialSimplifyAttributes)。
		MaterialSimplifyAttributes materialAttributes{ wholeMeshDag
			? BuildMaterialSimplifyAttributes(mesh, extendedAttributes, options.materialAttributeWeight) : MaterialSimplifyAttributes{} };
		// 属性の取り直しの設定。溶接の角度は指定が無ければ元のメッシュ(LOD0)の硬いエッジの角度から決める(§18)。
		WedgeResolveSettings wedgeResolve{};
		std::vector<uint32_t> resolveOrigin{}; // BuildDagLevel の注記
		// §52.2 C2-b: 段の差し替え(opt-in。指紋 = LOD0 の頂点数・index 数が合うメッシュだけ)。
		std::unique_ptr<LevelOverride> levelOverride{ options.levelOverrideFile.empty() ? nullptr
			: LoadLevelOverride(options.levelOverrideFile, mesh.vertices.size(), mesh.indices.size()) };
		if (resolveActive)
		{
			const float weldDegrees{ options.attributeResolveWeldDegrees > 0.0f ? options.attributeResolveWeldDegrees
				: EstimateWeldDegrees(mesh, mesh.indices, positionRemap) };
			wedgeResolve.fit = options.attributeResolve == MeshletAttributeResolve::Fit;
			wedgeResolve.geometric = options.attributeResolve == MeshletAttributeResolve::Geometric; // §98: 粗い面の面法線から(元の面を見ない)
			wedgeResolve.weldCos = std::cos(Math::DegreesToRadians(weldDegrees));
			if (options.diagnostics != nullptr)
			{
				options.diagnostics->attributeResolveWeldDegreesSum += static_cast<double>(weldDegrees);
				++options.diagnostics->attributeResolveMeshes;
			}
		}
#if MESHOPTIMIZER_VERSION < 1030
		if (options.simplifyErrorClamped)
		{
			// 黙って無視しない(MeshletBuildOptions::simplifyErrorClamped の契約)。1.2 には meshopt_SimplifyErrorClamped が無い。
			PlatformMisc::WriteToStdErr(u8"[BuildMeshlets] 警告: simplifyErrorClamped は meshoptimizer 1.3 以降が要る(このビルドは古い)ので付けずに簡約した\n");
		}
#endif
		// メッシュの開いた縁(sloppy 退避の外周の検査が比べない辺の印)。LOD0 から 1 回。
		// 頂点を動かす簡約の診断(開いた縁の頂点が動いた数)も使う(sloppy を切っていても診断ありなら作る。sloppy 以外は印を見ないので結果は変わらない)。
		std::vector<unsigned char> openBorder{ (options.sloppyFallback || (options.vertexUpdateFromLevel != 0 && options.diagnostics != nullptr))
			? BuildOpenBorderFlags(mesh, positionRemap)
			: std::vector<unsigned char>{} };
		// 簡約を始める前の頂点数(頂点を動かす簡約 = §16 が足した頂点はこれより後ろ。最後に使われない分を詰める)。
		const size_t sourceVertexCount{ mesh.vertices.size() };
		// §21 の診断(opt-in): 属性の重みを LOD0 全体から 1 回決めて全段・全グループで使う / 元の面の二次形式を段をまたいで持ち越す。
		HoppeSimplifySettings hoppeSettings{ options.hoppe };
		std::unique_ptr<HoppeQuadricStore> hoppeStore{};
		// §23 の opt-in: 小さな部品の多いグループだけ持ち越す設定(null = 使わない)。
		std::optional<HoppeSimplifySettings> hoppeSmallPartsCarry{};
		if (options.simplifier == MeshletSimplifier::Hoppe && !options.aggregateGeometry)
		{
			// 全体 DAG(wholeMeshDagForHoppe)では全段の固定が空 = 持ち越しの入れ物へは全頂点 0 の配列を渡す(添字で引くため)。
			const std::vector<unsigned char> storeLock{ permanentLock.empty() ? std::vector<unsigned char>(mesh.vertices.size(), 0) : permanentLock };
			const bool carry{ options.hoppe.quadricUpdate == HoppeQuadricUpdate::Carry };
			if ((options.hoppe.weightsFromSource || carry) && !hoppeSettings.reference.valid)
			{
				hoppeSettings.reference = ComputeHoppeWeightReference(mesh, positionRemap, mesh.indices);
			}
			if (carry)
			{
				hoppeStore = std::make_unique<HoppeQuadricStore>();
				hoppeStore->Initialize(mesh, positionRemap, storeLock, mesh.indices, hoppeSettings);
			}
			else if (options.hoppeCarrySmallPartsMeanTriangles > 0.0f)
			{
				hoppeSmallPartsCarry = options.hoppe;
				hoppeSmallPartsCarry->quadricUpdate = HoppeQuadricUpdate::Carry;
				if (!hoppeSmallPartsCarry->reference.valid)
				{
					hoppeSmallPartsCarry->reference = ComputeHoppeWeightReference(mesh, positionRemap, mesh.indices);
				}
				hoppeStore = std::make_unique<HoppeQuadricStore>();
				hoppeStore->Initialize(mesh, positionRemap, storeLock, mesh.indices, *hoppeSmallPartsCarry);
			}
			// §41 の opt-in: 返す誤差に資産ごとの係数を掛ける(LOD0 全体の面積の中央値 ÷ 平均 = r から決める。順位・配置は変えない)。
			if (options.hoppe.errorCalibration != HoppeErrorCalibration::None)
			{
				const double spread{ TriangleAreaSpreadOf(mesh, mesh.indices) };
				const auto apply = [&](HoppeSimplifySettings& settings)
				{
					if (options.hoppe.errorCalibration == HoppeErrorCalibration::SpreadTotal)
					{
						settings.reportedErrorScale *= static_cast<float>(std::sqrt(spread));
					}
					else
					{
						settings.reportedAttributeScale *= static_cast<float>(spread);
					}
				};
				apply(hoppeSettings);
				if (hoppeSmallPartsCarry.has_value())
				{
					apply(*hoppeSmallPartsCarry);
				}
				if (options.diagnostics != nullptr)
				{
					options.diagnostics->hoppeAreaSpread = spread;
				}
			}
		}
		const bool trackLod0{ (kLodErrorFromLod0 || resolveActive || options.positionFit || options.lodErrorSource == MeshletLodErrorSource::Lod0Sampled
			|| (options.coverageErrorTerm != MeshletCoverageErrorTerm::Off && options.coverageErrorFromLod0)) && !options.aggregateGeometry };
		// §45(opt-in): 多方向レンダリングの文脈 = 資産の LOD0(全サブメッシュ)の深度 + 法線を N 方向で 1 回作る。集合体では使わない。
		std::unique_ptr<const view_importance::Context> viewImportance{};
		std::vector<MeshletViewImportance> localViewRecords{};
		std::vector<MeshletViewImportance>* const viewRecords{ options.viewImportanceRecords != nullptr ? options.viewImportanceRecords : &localViewRecords };
		viewRecords->clear();
		if (options.viewImportance != MeshletViewImportanceMode::Off && !options.aggregateGeometry)
		{
			viewImportance = std::make_unique<const view_importance::Context>(mesh, mesh.indices, options.viewImportanceDirections, options.viewImportanceResolution);
		}
		// §51(opt-in): Refit の共有ラスタ = 資産の LOD0(全サブメッシュ)を固定方向で 1 回描く(グループごとの描き直しをしない)。
		std::unique_ptr<RefitSourceRaster> refitShared{};
		if (resolveActive && options.attributeResolve == MeshletAttributeResolve::Refit && options.refit.sharedSourceRaster && trackLod0)
		{
			refitShared = std::make_unique<RefitSourceRaster>();
			BuildRefitSourceRaster(mesh, mesh.indices, options.refit, *refitShared);
		}
		// 全体 DAG = 全サブメッシュの LOD0 クラスタを 1 本に連結して 1 回(従来経路 = サブメッシュごとに 1 回)。
		const size_t dagCount{ wholeMeshDag ? 1u : subMeshCount };
		for (size_t s = 0; s < dagCount; ++s)
		{
			std::vector<WorkCluster> currentLevel{};
			if (wholeMeshDag)
			{
				for (std::vector<WorkCluster>& level0 : submeshLevel0)
				{
					currentLevel.insert(currentLevel.end(), std::make_move_iterator(level0.begin()), std::make_move_iterator(level0.end()));
				}
			}
			else
			{
				currentLevel = std::move(submeshLevel0[s]);
			}
			// 診断(§24): この DAG の LOD0 の三角形数(段ごとの範囲の和と比べる)。
			uint64_t lod0Triangles{ 0 };
			for (const WorkCluster& cluster : currentLevel)
			{
				lod0Triangles += cluster.indices.size() / 3;
			}
			std::vector<unsigned char> groupBorder{}; // 前の段のグループ境界(§11 の重み)。段 1 は無し
			for (uint32_t level = 1; level < kMaxDagLevels; ++level)
			{
				if (currentLevel.size() <= 1)
				{
					break; // グループ化できない = 最粗(root)に到達
				}
				if (options.diagnostics != nullptr && trackLod0)
				{
					options.diagnostics->Level(level).lod0RangeExpectedTriangles += lod0Triangles;
				}
				bool anyProgress{ false };
				// 診断の行 = 発行するクラスタの段(level)。段の表は(従来経路では)サブメッシュをまたいで足す。
				BuildDagLevel(mesh, currentLevel, level - 1,
					permanentLock, positionRemap, openBorder, seamOfCanonical, extendedAttributes, materialAttributes, sourceVertexCount, simplifyMaxError, options,
					resolveActive ? &wedgeResolve : nullptr, refitShared.get(), resolveOrigin, groupBorder,
					options.diagnostics != nullptr ? &options.diagnostics->Level(level) : nullptr, !wholeMeshDag && sameMaterialSibling[s] != 0,
					hoppeSettings, hoppeStore.get(), hoppeSmallPartsCarry.has_value() ? &*hoppeSmallPartsCarry : nullptr, viewImportance.get(), viewRecords,
					levelOverride.get(), anyProgress);
				if (hoppeStore != nullptr)
				{
					hoppeStore->EndLevel(); // この段で採った差分を反映(段の中の読みは段の始めの値)
				}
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

		// 頂点を動かす簡約(§16)が足した頂点のうち、どのクラスタも参照しないもの(部品の削除・sloppy の採用・持ち越しで捨てた簡約の結果)を詰める。
		// 足した頂点は meshletVertices からしか参照されない(mesh.indices = LOD0 は元の頂点だけ)。
		// 属性の取り直し(§18)が足した頂点も同じ(足した頂点は meshletVertices からだけ参照される)。
		const bool vertexUpdateActive{ options.vertexUpdateFromLevel != 0 && !options.aggregateGeometry && !options.quadricSimplify
			&& options.simplifier == MeshletSimplifier::Meshopt };
		const bool hoppeActive{ options.simplifier == MeshletSimplifier::Hoppe && !options.aggregateGeometry };
		const bool positionFitActive{ options.positionFit && !options.aggregateGeometry };
		if (mesh.vertices.size() > sourceVertexCount && (vertexUpdateActive || resolveActive || hoppeActive || positionFitActive))
		{
			CompactAppendedVertices(mesh, sourceVertexCount);
		if (levelOverride != nullptr)
		{
			// §52.2 C2-b の診断(cook のログへ): 差し替えたグループ数と足した頂点数。
			char line[160]{};
			std::snprintf(line, sizeof(line), "[a52k] level %u: groups %zu applied %u appendedVertices %u vertices %zu", levelOverride->level,
				levelOverride->groups.size(), levelOverride->applied, levelOverride->appendedVertices, mesh.vertices.size());
			std::string text{ line };
			text += '\n';
			PlatformMisc::WriteToStdErr(reinterpret_cast<const char8_t*>(text.c_str()));
		}
			if (options.diagnostics != nullptr)
			{
				const uint64_t kept{ mesh.vertices.size() - sourceVertexCount };
				options.diagnostics->vertexUpdateKeptVertices += (vertexUpdateActive || hoppeActive) ? kept : 0u;
				options.diagnostics->attributeResolveKeptVertices += resolveActive ? kept : 0u;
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

		// §45(opt-in)Rank: cook の多方向レンダリングの費用の密度((diff8 + 4 diff32)÷ 減る三角形)の小さい順(子 → 親)で、見えるグループの間で
		// 累積誤差の値の集合を配り直す(§29.4 / §44 の「表」と同じ作り方)。見えないグループはそのまま。配った後、子 → 親で親 ≥ 子 × (1 + 1e-6) にそろえる。
		// 量子化(FinalizeMeshletBoundsForQuantization)と階層カリングの木より前に、カリング情報と dagGroups[].error を書き換える。
		if (viewImportance != nullptr && options.viewImportance == MeshletViewImportanceMode::Rank && viewRecords->size() == mesh.dagGroups.size())
		{
			const size_t groupCount{ mesh.dagGroups.size() };
			std::vector<double> key(groupCount, 0.0);
			std::vector<uint8_t> visible(groupCount, 0);
			std::vector<std::vector<uint32_t>> childGroups(groupCount), parentGroups(groupCount);
			for (size_t g = 0; g < groupCount; ++g)
			{
				const MeshletDagGroup& group{ mesh.dagGroups[g] };
				const MeshletViewImportance& record{ (*viewRecords)[g] };
				double memberTriangles{ 0.0 }, generatedTriangles{ 0.0 };
				for (const uint32_t member : group.members)
				{
					memberTriangles += static_cast<double>((mesh.meshlets[member].counts >> 8) & 0xFFu);
					const uint32_t child{ mesh.meshletChildGroup[member] };
					if (child != kNoMeshletDagGroup)
					{
						childGroups[g].push_back(child);
					}
				}
				for (const uint32_t generated : group.generated)
				{
					generatedTriangles += static_cast<double>((mesh.meshlets[generated].counts >> 8) & 0xFFu);
				}
				std::sort(childGroups[g].begin(), childGroups[g].end());
				childGroups[g].erase(std::unique(childGroups[g].begin(), childGroups[g].end()), childGroups[g].end());
				for (const uint32_t child : childGroups[g])
				{
					parentGroups[child].push_back(static_cast<uint32_t>(g));
				}
				const double saved{ memberTriangles - generatedTriangles };
				const double cost{ static_cast<double>(record.diff8Pixels) + 4.0 * static_cast<double>(record.diff32Pixels) };
				key[g] = saved > 0.0 ? cost / saved : (cost > 0.0 ? 1.0e300 : -1.0e300);
				visible[g] = record.visiblePixels > 0 ? 1u : 0u;
			}
			// 子が全部並んだグループのうち費用の密度が最小のものから順に(位相順 ∧ 密度順)。
			std::vector<uint32_t> remaining(groupCount);
			std::vector<std::pair<double, uint32_t>> heap{};
			for (size_t g = 0; g < groupCount; ++g)
			{
				remaining[g] = static_cast<uint32_t>(childGroups[g].size());
				if (remaining[g] == 0)
				{
					heap.emplace_back(key[g], static_cast<uint32_t>(g));
				}
			}
			const auto heapGreater = [](const std::pair<double, uint32_t>& a, const std::pair<double, uint32_t>& b) { return a > b; };
			std::make_heap(heap.begin(), heap.end(), heapGreater);
			std::vector<uint32_t> order{};
			order.reserve(groupCount);
			while (!heap.empty())
			{
				std::pop_heap(heap.begin(), heap.end(), heapGreater);
				const uint32_t g{ heap.back().second };
				heap.pop_back();
				order.push_back(g);
				for (const uint32_t parent : parentGroups[g])
				{
					if (--remaining[parent] == 0)
					{
						heap.emplace_back(key[parent], parent);
						std::push_heap(heap.begin(), heap.end(), heapGreater);
					}
				}
			}
			ZEN_ASSERT(order.size() == groupCount); // DAG(閉路なし)なので全グループが並ぶ
			std::vector<float> values{};
			std::vector<float> error(groupCount);
			for (size_t g = 0; g < groupCount; ++g)
			{
				error[g] = mesh.dagGroups[g].error;
				if (visible[g] != 0)
				{
					values.push_back(error[g]);
				}
			}
			std::sort(values.begin(), values.end());
			size_t next{ 0 };
			for (const uint32_t g : order)
			{
				if (visible[g] != 0)
				{
					error[g] = values[next++];
				}
			}
			for (const uint32_t g : order)
			{
				for (const uint32_t child : childGroups[g])
				{
					error[g] = std::max(error[g], error[child] * (1.0f + 1.0e-6f));
				}
			}
			for (size_t g = 0; g < groupCount; ++g)
			{
				MeshletDagGroup& group{ mesh.dagGroups[g] };
				group.error = error[g];
				for (const uint32_t member : group.members)
				{
					mesh.meshletCullInfo[member].parentError = error[g];
				}
				for (const uint32_t generated : group.generated)
				{
					mesh.meshletCullInfo[generated].lodError = error[g];
				}
			}
		}

		// §71 の診断(opt-in。MeshletBuildOptions::errorScaleFile): 資産のすべての段の誤差に資産ごとの係数を掛ける(実行時の T を資産ごとに変えるのと同じ)。
		// 資産は LOD0 の三角形数と境界の箱(この時点 = 元の箱)で見分ける。一覧に無ければ "default" 行の係数(無ければ 1)。
		if (!options.errorScaleFile.empty())
		{
			const float factor{ LookupErrorScale(options.errorScaleFile, static_cast<uint32_t>(mesh.indices.size() / 3), mesh.boundsMin, mesh.boundsMax) };
			if (factor != 1.0f)
			{
				for (MeshletCullInfo& info : mesh.meshletCullInfo)
				{
					info.lodError = info.lodError < FLT_MAX ? info.lodError * factor : info.lodError;
					info.parentError = info.parentError < FLT_MAX ? info.parentError * factor : info.parentError;
				}
				for (MeshletDagGroup& group : mesh.dagGroups)
				{
					group.error = group.error < FLT_MAX ? group.error * factor : group.error;
				}
			}
		}

		// §105(opt-in。MeshletBuildOptions::levelErrorGrowth = 印 LD<k>): 段 L のグループの誤差に (1 + k)^(L + 1) を掛ける(生成したクラスタの lodError と
		// members の parentError = 同じ値)。段ごとの値は上の単調化の後なので、子のグループ(段 L − 1)の誤差 ≤ このグループの誤差 × (1 + k) で親 ≥ 子は保たれる。
		// 根(parentError = FLT_MAX)は触らない。
		if (options.levelErrorGrowth > 0.0f && !options.aggregateGeometry)
		{
			for (MeshletDagGroup& group : mesh.dagGroups)
			{
				const float factor{ std::pow(1.0f + options.levelErrorGrowth, static_cast<float>(group.level + 1)) };
				if (group.error < FLT_MAX) { group.error *= factor; }
				for (const uint32_t member : group.members)
				{
					MeshletCullInfo& info{ mesh.meshletCullInfo[member] };
					if (info.parentError < FLT_MAX) { info.parentError *= factor; }
				}
				for (const uint32_t generated : group.generated)
				{
					MeshletCullInfo& info{ mesh.meshletCullInfo[generated] };
					if (info.lodError < FLT_MAX) { info.lodError *= factor; }
				}
			}
		}

		// 集合体モードは統合四角形の頂点を末尾に追加する(面積等価の正方形は元要素の外へ僅かにはみ出す)。
		// インスタンス球/AABB の外に出た頂点はカリングで消えるので、境界を全頂点で包み直す。
		// 併せて植生頂点ストリーム(風の要素重心/位相/種別)を全メッシュレットの連結成分から作る(M3)。
		// QEM 簡約も動かした頂点を末尾に足す(局所 AABB に閉じ込めるが float への丸めで僅かに外へ出うる)。頂点を動かす簡約(§16)も同じ
		// (meshoptimizer は近傍の外へ動く解を棄却するが、元の AABB の内側の保証は無い)。
		if (options.aggregateGeometry || options.quadricSimplify || mesh.vertices.size() > sourceVertexCount)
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

		// root = 親を持たない(parentError=∞)クラスタ。完全収束なら 1 本の木(従来経路 = 集合体・QEM などはサブメッシュ毎に 1 本)。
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
		into.vertexUpdateKeptVertices += from.vertexUpdateKeptVertices;
		into.attributeResolveKeptVertices += from.attributeResolveKeptVertices;
		into.attributeResolveWeldDegreesSum += from.attributeResolveWeldDegreesSum;
		into.attributeResolveMeshes += from.attributeResolveMeshes;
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
			b.groupsVertexUpdated += a.groupsVertexUpdated;
			b.vertexUpdateAppendedVertices += a.vertexUpdateAppendedVertices;
			b.vertexUpdateOpenBorderMoved += a.vertexUpdateOpenBorderMoved;
			b.vertexUpdateOpenBorderMaxMove = std::max(b.vertexUpdateOpenBorderMaxMove, a.vertexUpdateOpenBorderMaxMove);
			b.hoppeShapeErrorMax = std::max(b.hoppeShapeErrorMax, a.hoppeShapeErrorMax);
			b.hoppeAttributeErrorMax = std::max(b.hoppeAttributeErrorMax, a.hoppeAttributeErrorMax);
			for (uint32_t r = 0; r < 4; ++r)
			{
				b.hoppeStalledEdges[r] += a.hoppeStalledEdges[r];
			}
			b.hoppeNonManifoldLocked += a.hoppeNonManifoldLocked;
			b.hoppeRelaxedGroups += a.hoppeRelaxedGroups;
			b.hoppeCarryGroups += a.hoppeCarryGroups;
			b.lod0RangeTriangles += a.lod0RangeTriangles;
			b.lod0RangeDuplicateTriangles += a.lod0RangeDuplicateTriangles;
			b.lod0RangeExpectedTriangles += a.lod0RangeExpectedTriangles;
			b.hoppeInputMeanEdgeSum += a.hoppeInputMeanEdgeSum;
			b.hoppeInputUvDensitySum += a.hoppeInputUvDensitySum;
			b.hoppeUsedMeanEdgeSum += a.hoppeUsedMeanEdgeSum;
			b.hoppeUsedUvDensitySum += a.hoppeUsedUvDensitySum;
			b.positionFitGroups += a.positionFitGroups;
			b.positionFitMovedPositions += a.positionFitMovedPositions;
			b.positionFitAppendedVertices += a.positionFitAppendedVertices;
			b.positionFitMaxMove = std::max(b.positionFitMaxMove, a.positionFitMaxMove);
			b.positionFitMoveSum += a.positionFitMoveSum;
			b.positionFitErrorBefore += a.positionFitErrorBefore;
			b.positionFitErrorAfter += a.positionFitErrorAfter;
			b.attributeResolveCorners += a.attributeResolveCorners;
			b.attributeResolveUnmatchedCorners += a.attributeResolveUnmatchedCorners;
			b.attributeResolveAppendedVertices += a.attributeResolveAppendedVertices;
			b.attributeResolveSplitVertices += a.attributeResolveSplitVertices;
			b.attributeResolveMatchedExisting += a.attributeResolveMatchedExisting;
			b.attributeResolveReusedExisting += a.attributeResolveReusedExisting;
			b.uniquePositions += a.uniquePositions;
			b.lockedSubmeshBorder += a.lockedSubmeshBorder;
			b.lockedGroupBorder += a.lockedGroupBorder;
			b.seamPositions += a.seamPositions;
			b.stepErrorFromSimplify += a.stepErrorFromSimplify;
			b.stepErrorFromSloppy += a.stepErrorFromSloppy;
			b.stepErrorEdgeCapped += a.stepErrorEdgeCapped;
			b.stepErrorFromPrune += a.stepErrorFromPrune;
			b.budgetGroupsLoosened += a.budgetGroupsLoosened;
			b.budgetGroupsTightened += a.budgetGroupsTightened;
			b.stepErrorFromDiscontinuity += a.stepErrorFromDiscontinuity;
			b.stepErrorFromCoverage += a.stepErrorFromCoverage;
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
			b.groupsMultiMaterial += a.groupsMultiMaterial;
			b.clustersMultiMaterial += a.clustersMultiMaterial;
			b.emittedMaterialRanges += a.emittedMaterialRanges;
			for (uint32_t bin = 0; bin < MeshletBuildLevelDiagnostics::kEmitCallSizeBins; ++bin)
			{
				b.emitCallsBySize[bin] += a.emitCallsBySize[bin];
				b.clustersBySize[bin] += a.clustersBySize[bin];
				b.clustersLowerBoundBySize[bin] += a.clustersLowerBoundBySize[bin];
				b.clustersPartialBySize[bin] += a.clustersPartialBySize[bin];
			}
			b.unfilledSlots += a.unfilledSlots;
			b.unfilledSmallInput += a.unfilledSmallInput;
			b.unfilledSmallInputSameMaterial += a.unfilledSmallInputSameMaterial;
			b.unfilledVertexBound += a.unfilledVertexBound;
			b.unfilledSmallParts += a.unfilledSmallParts;
			b.unfilledRounding += a.unfilledRounding;
			b.unfilledCut += a.unfilledCut;
			b.clusterRadiusSum += a.clusterRadiusSum;
		}
	}

}
