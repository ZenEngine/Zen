#include <ZnMeshCook/HoppeSimplify.h>

#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Hal/PlatformInstant.h> // 計測(§112.5)。Windows の実装が min / max のマクロを持ち込むので下で外す(このファイルは std::max({ ... }) を使う)
#include <ZnCore/Math/MathUtility.h>
#if defined(max)
#undef max
#endif
#if defined(min)
#undef min
#endif
#include <ZnCore/Misc/ThirdPartyWarnings.h>

ZEN_THIRD_PARTY_INCLUDES_START
#include <meshoptimizer.h>
ZEN_THIRD_PARTY_INCLUDES_END

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <numbers>
#include <cstdint>
#include <iterator>
#include <memory>
#include <queue>
#include <tuple>
#include <utility>
#include <vector>

// 式の出典と記号(Docs/Design/MeshletCookQuality.md §19):
//   面 f(単位法線 n、平面 n·p + d = 0、面積 A)の二次形式は、位置 p と属性 s(生の値)について
//     Q_f(p, s) = A [ (n·p + d)² + Σ_j w_j² (g_j·p + d_j − s_j)² ]
//   g_j・d_j は属性 j の面内で線形な場(n·g_j = 0)。w_j は属性の重み(長さ / 属性 1 単位)。Hoppe 1999 §4 の Q を、属性を生の値で持ち重みを
//   後から掛ける形に書き直したもの(重み付きの値 s' = w s で同じ式になる)。ウェッジ(位置が同じで属性の違う頂点)ごとに、その角を持つ面の Q を足す。
//   位置を先に解く: 属性を消去した縮約形 K = Σ_g (C_g − Σ_j w_j² B_gj B_gjᵀ / α_g)(Hoppe & Marschner 2000 §3)。属性は位置を代入して
//   s_j = (Σ A (g_j·p + d_j)) / Σ A(= 面の線形な場を新しい位置で評価した値の面積加重平均)。
namespace zen::hoppe_simplify_detail
{
	// 属性の数の上限 = 法線 3 + UV0 2 + 色 4 + UV1 2。
	constexpr uint32_t kMaxAttributes{ 11 };
	// 位置の縮約形の固有値が最大 × これ未満の方向は解かない(中点に留める)。平らな所・筒の軸方向で面内を遠くへ滑る解を採らない(Hoppe 1999 §6.2 の
	// 「特異なら中点に固定して属性だけ解く」を方向ごとにしたもの)。
	constexpr double kSingularEigenRatio{ 1.0e-3 };
	// 縮約後の面積が前の 0.1% 未満(面積の 2 乗の比)なら退化として捨てる。
	constexpr double kDegenerateAreaRatioSq{ 1.0e-6 };
	// 最適な位置は、縮約に関わる三角形の AABB を |ab| × これだけ広げた箱の中に限る(体積を保つ解は凸な所で AABB の少し外へ出る)。
	constexpr double kNeighbourhoodMargin{ 0.5 };
	// 最適な位置が線分 ab から |ab| × これより離れたら採らない(過大な移動。端点・中点へ戻す)。
	constexpr double kMaxMoveEdgeRatio{ 0.5 };

	// リンク条件で潰せないときに部品ごと消してよい三角形数の上限(四面体 4 枚・三角柱 8 枚まで簡約された小さな閉じた部品)。
	constexpr size_t kMaxRemovableComponentTriangles{ 8 };

	// 縮約できない理由(HoppeSimplifyResult::stalledEdges の添字)。
	constexpr uint32_t kRejectLocked{ 0 };     // 両端が固定
	constexpr uint32_t kRejectLink{ 1 };       // リンク条件
	constexpr uint32_t kRejectLockedEdge{ 2 }; // 固定同士の辺を失う
	constexpr uint32_t kRejectPlacement{ 3 };  // 候補の位置がどれも裏返り / 法線の回転 / 開いた縁の規則で使えない

	enum class EdgeKind : uint8_t
	{
		Interior, // 2 枚で端点のウェッジの属性が同じ
		Open,     // 1 枚(開いた縁)
		Seam,     // 2 枚で端点のウェッジの属性が違う(UV の継ぎ目・硬いエッジ・色 / UV1 の境界)
		Complex,  // 3 枚以上
	};
	struct BoundaryCounts final
	{
		uint32_t open{ 0 };
		uint32_t seam{ 0 };
	};

	using Vec3 = std::array<double, 3>;
	using Mat3 = std::array<double, 9>;

	[[nodiscard]] double Dot3(const Vec3& a, const Vec3& b)
	{
		return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
	}
	[[nodiscard]] Vec3 Sub3(const Vec3& a, const Vec3& b)
	{
		return { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
	}
	[[nodiscard]] Vec3 Cross3(const Vec3& a, const Vec3& b)
	{
		return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
	}
	[[nodiscard]] Vec3 MulMat(const Mat3& m, const Vec3& v)
	{
		return { m[0] * v[0] + m[1] * v[1] + m[2] * v[2], m[3] * v[0] + m[4] * v[1] + m[5] * v[2], m[6] * v[0] + m[7] * v[1] + m[8] * v[2] };
	}

	/** 位置だけの二次形式 pᵀ a p + 2 bᵀ p + c(面の平面・縁の拘束の平面)。w = 面積の和。 */
	struct PlaneQuadric final
	{
		Mat3 a{};
		Vec3 b{};
		double c{ 0.0 };
		double w{ 0.0 };

		void AddPlane(const Vec3& normal, const double d, const double weight)
		{
			for (uint32_t i = 0; i < 3; ++i)
			{
				for (uint32_t j = 0; j < 3; ++j)
				{
					a[i * 3 + j] += normal[i] * normal[j] * weight;
				}
				b[i] += normal[i] * d * weight;
			}
			c += d * d * weight;
			w += weight;
		}
		void Add(const PlaneQuadric& other)
		{
			for (uint32_t i = 0; i < 9; ++i)
			{
				a[i] += other.a[i];
			}
			for (uint32_t i = 0; i < 3; ++i)
			{
				b[i] += other.b[i];
			}
			c += other.c;
			w += other.w;
		}
		void Subtract(const PlaneQuadric& other)
		{
			for (uint32_t i = 0; i < 9; ++i)
			{
				a[i] -= other.a[i];
			}
			for (uint32_t i = 0; i < 3; ++i)
			{
				b[i] -= other.b[i];
			}
			c -= other.c;
			w -= other.w;
		}
		[[nodiscard]] bool operator==(const PlaneQuadric& other) const
		{
			return a == other.a && b == other.b && c == other.c && w == other.w;
		}
		[[nodiscard]] double Evaluate(const Vec3& p) const
		{
			return Dot3(p, MulMat(a, p)) + 2.0 * Dot3(b, p) + c;
		}
	};

	/** ウェッジの二次形式(位置 3 + 属性 m。属性ブロックは α I)。C・b1・c0 は重みを掛けた値、B・b2 は生の値(重みは評価で掛ける)。 */
	struct WedgeQuadric final
	{
		Mat3 c{};
		Vec3 b1{};
		double c0{ 0.0 };
		double alpha{ 0.0 };
		std::array<Vec3, kMaxAttributes> bRaw{}; // −Σ A g_j
		std::array<double, kMaxAttributes> b2Raw{}; // −Σ A d_j

		void Add(const WedgeQuadric& other, const uint32_t m)
		{
			for (uint32_t i = 0; i < 9; ++i)
			{
				c[i] += other.c[i];
			}
			for (uint32_t i = 0; i < 3; ++i)
			{
				b1[i] += other.b1[i];
			}
			c0 += other.c0;
			alpha += other.alpha;
			for (uint32_t j = 0; j < m; ++j)
			{
				for (uint32_t i = 0; i < 3; ++i)
				{
					bRaw[j][i] += other.bRaw[j][i];
				}
				b2Raw[j] += other.b2Raw[j];
			}
		}
		void Subtract(const WedgeQuadric& other, const uint32_t m)
		{
			for (uint32_t i = 0; i < 9; ++i)
			{
				c[i] -= other.c[i];
			}
			for (uint32_t i = 0; i < 3; ++i)
			{
				b1[i] -= other.b1[i];
			}
			c0 -= other.c0;
			alpha -= other.alpha;
			for (uint32_t j = 0; j < m; ++j)
			{
				for (uint32_t i = 0; i < 3; ++i)
				{
					bRaw[j][i] -= other.bRaw[j][i];
				}
				b2Raw[j] -= other.b2Raw[j];
			}
		}
		[[nodiscard]] bool operator==(const WedgeQuadric& other) const
		{
			return c == other.c && b1 == other.b1 && c0 == other.c0 && alpha == other.alpha && bRaw == other.bRaw && b2Raw == other.b2Raw;
		}
	};

	/**
	* 持ち越し(HoppeQuadricUpdate::Carry。§21)の入れ物の中身。二次形式は store の中心(LOD0 の重心)からの相対座標で持ち、重みを掛けた値を含む
	* (重みは LOD0 全体で 1 回決めたものを全段で使う)。wedges は頂点の index、positions は位置の代表(positionRemap の値)で引く。
	*/
	struct CarryDelta final
	{
		std::vector<std::pair<uint32_t, WedgeQuadric>> wedges{};
		std::vector<std::tuple<uint32_t, PlaneQuadric, PlaneQuadric>> positions{}; // (代表, 形, 縁の拘束)
	};
	struct StoreData final
	{
		uint32_t m{ 0 };
		Vec3 center{};
		std::array<double, kMaxAttributes> weights{};
		std::array<double, kMaxAttributes> weights2{};
		std::vector<WedgeQuadric> wedges{};
		std::vector<unsigned char> wedgeValid{};
		std::vector<PlaneQuadric> shape{};
		std::vector<PlaneQuadric> constraint{};
		std::vector<unsigned char> positionValid{};
		CarryDelta pending{}; // この段で採った差分(EndLevel で反映。段の中の読みは段の始めの値)
	};

	struct Wedge final
	{
		uint32_t global{ 0 };
		uint32_t pos{ 0 };
		uint32_t remap{ 0 };
		bool locked{ false };
		bool modified{ false };
		std::array<double, kMaxAttributes> s{}; // 生の属性
		// 法線を共有するウェッジの印(HoppeSimplifySettings::shareNormals)。入力で同じ位置・同じ法線のウェッジは同じ値。
		uint32_t normalLabel{ 0 };
		WedgeQuadric q{};
	};

	struct Position final
	{
		Vec3 p{};
		Vec3 original{};
		uint32_t canonical{ 0 };
		bool locked{ false };
		bool protect{ false }; // meshopt_SimplifyVertex_Protect: 不連続線の上にあれば、その線に沿った辺でだけ端点へ潰れる(§97)
		bool nonManifoldLocked{ false }; // 3 枚以上が使う辺の端点として固定した(Lock ではない。止まったら外す)
		bool boundary{ false }; // 入力で開いた縁か不連続線の上(診断)
		bool alive{ true };
		uint32_t version{ 0 };
		std::vector<uint32_t> tris{};
		std::vector<uint32_t> wedges{};
		PlaneQuadric shape{};      // 面の平面(形の誤差)
		PlaneQuadric constraint{}; // 開いた縁・不連続線の拘束の平面(配置・優先度と、形の誤差の下限)
	};

	struct Triangle final
	{
		std::array<uint32_t, 3> w{};
		bool alive{ true };
	};

	struct Candidate final
	{
		double cost{ 0.0 };
		uint32_t a{ 0 };
		uint32_t b{ 0 };
		uint32_t versionA{ 0 };
		uint32_t versionB{ 0 };
		bool operator>(const Candidate& other) const
		{
			return std::tie(cost, a, b) > std::tie(other.cost, other.a, other.b);
		}
	};

	// 縮約の組のウェッジの一覧。ほとんどの組は数個なので kInline 個までは確保せずに持つ(候補の評価のたびの確保を避ける。
	// MeshletCookQuality.md §118.2)。並びは push_back の順(std::vector のときと同じ)。
	struct WedgeList final
	{
		static constexpr uint32_t kInline{ 8 };
		void push_back(const uint32_t w)
		{
			if (_count < kInline)
			{
				_local[_count] = w;
			}
			else
			{
				if (_count == kInline)
				{
					_overflow.assign(_local.begin(), _local.end());
				}
				_overflow.push_back(w);
			}
			++_count;
		}
		[[nodiscard]] const uint32_t* begin() const { return _count <= kInline ? _local.data() : _overflow.data(); }
		[[nodiscard]] const uint32_t* end() const { return begin() + _count; }
		[[nodiscard]] size_t size() const { return _count; }
		[[nodiscard]] uint32_t operator[](const size_t i) const { return begin()[i]; }

	private:
		uint32_t _count{ 0 };
		std::array<uint32_t, kInline> _local{};
		std::vector<uint32_t> _overflow{}; // kInline を超えたら全部ここ(連続した並びを保つ)
	};

	struct CollapsePlan final
	{
		struct Group final
		{
			WedgeList wedges{};
			std::array<double, kMaxAttributes> s{};
			bool fixed{ false };
			uint32_t fixedWedge{ 0 };
			bool unchanged{ false }; // 1 ウェッジで位置も動かない = 属性を解き直さない
			uint32_t normalLabel{ UINT32_MAX }; // 組のウェッジの法線の印の最小
		};
		Vec3 p{};
		std::vector<Group> groups{};
		double cost{ 0.0 };
		double shape2{ 0.0 };
		double attribute2{ 0.0 };
		double total2{ 0.0 };
		double removed2{ 0.0 }; // 消した部品・耳の三角形の半径の 2 乗(部品の誤差。辺の長さの上限を掛けない下限)
		bool valid{ false };
		std::vector<uint32_t> removeTriangles{}; // 空でなければ縮約ではなく、この三角形(小さな閉じた部品)を消す
	};

	/** 対称 3×3 の固有分解(巡回 Jacobi。決定的)。values[i] と vectors の列 i が対応する。 */
	void SymmetricEigen(const Mat3& input, Vec3& values, Mat3& vectors)
	{
		Mat3 a{ input };
		vectors = { 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0 };
		for (uint32_t sweep = 0; sweep < 32; ++sweep)
		{
			const double off{ a[1] * a[1] + a[2] * a[2] + a[5] * a[5] };
			const double diag{ a[0] * a[0] + a[4] * a[4] + a[8] * a[8] };
			// 収束の判定。1e-30(= 倍精度の ε² の近く)だと丸めの雑音で下がりきらず毎回 32 回まで回っていた(§112.5: 配置の時間の半分)。
			// 1e-24(非対角 ÷ 対角 の 2 乗 = 固有値の相対誤差 ~1e-12)で止める。
			if (!(off > 1.0e-24 * diag))
			{
				break;
			}
			for (uint32_t pq = 0; pq < 3; ++pq)
			{
				const uint32_t p{ pq == 2 ? 1u : 0u };
				const uint32_t q{ pq == 0 ? 1u : 2u };
				const double apq{ a[p * 3 + q] };
				if (apq == 0.0)
				{
					continue;
				}
				const double theta{ (a[q * 3 + q] - a[p * 3 + p]) / (2.0 * apq) };
				const double t{ (theta >= 0.0 ? 1.0 : -1.0) / (std::fabs(theta) + std::sqrt(theta * theta + 1.0)) };
				const double cs{ 1.0 / std::sqrt(t * t + 1.0) };
				const double sn{ t * cs };
				// a ← Jᵀ a J(行 p・q と列 p・q を回す)。
				for (uint32_t k = 0; k < 3; ++k)
				{
					const double akp{ a[k * 3 + p] }, akq{ a[k * 3 + q] };
					a[k * 3 + p] = cs * akp - sn * akq;
					a[k * 3 + q] = sn * akp + cs * akq;
				}
				for (uint32_t k = 0; k < 3; ++k)
				{
					const double apk{ a[p * 3 + k] }, aqk{ a[q * 3 + k] };
					a[p * 3 + k] = cs * apk - sn * aqk;
					a[q * 3 + k] = sn * apk + cs * aqk;
				}
				for (uint32_t k = 0; k < 3; ++k)
				{
					const double vkp{ vectors[k * 3 + p] }, vkq{ vectors[k * 3 + q] };
					vectors[k * 3 + p] = cs * vkp - sn * vkq;
					vectors[k * 3 + q] = sn * vkp + cs * vkq;
				}
			}
		}
		values = { a[0], a[4], a[8] };
	}

	class Simplifier final
	{
	public:
		Simplifier(RenderMeshData& mesh, std::vector<uint32_t>& positionRemap, const std::vector<unsigned char>& lock,
			const std::vector<uint32_t>& indices, const HoppeSimplifySettings& settings, const StoreData* const store = nullptr)
			: _mesh{ mesh }, _positionRemap{ positionRemap }, _settings{ settings }, _store{ store }
		{
			_hasColor = (_mesh.vertexAttributeFlags & kMeshVertexAttributeColor0) != 0;
			_hasUv1 = (_mesh.vertexAttributeFlags & kMeshVertexAttributeUv1) != 0;
			_m = 5 + (_hasColor ? 4u : 0u) + (_hasUv1 ? 2u : 0u);
			_maxNormalDeviationCos = std::cos(static_cast<double>(Math::DegreesToRadians(_settings.maxNormalDeviationDegrees)));
			BuildTopology(lock, indices);
			ComputeWeights();
			BuildQuadrics();
			if (_store != nullptr)
			{
				LoadFromStore();
			}
		}

		[[nodiscard]] HoppeWeightReference WeightReference() const
		{
			HoppeWeightReference reference{};
			reference.valid = true;
			reference.meanEdge = _meanEdge;
			reference.meanArea = _meanArea;
			reference.uvDensity = _uvDensity;
			reference.uv1Density = _uv1Density;
			return reference;
		}

		// LOD0 全体の二次形式を store へ書き出す(HoppeQuadricStore::Initialize)。
		void ExportToStore(StoreData& store) const
		{
			store.m = _m;
			store.center = _center;
			store.weights = _weights;
			store.weights2 = _weights2;
			const size_t vertexCount{ _mesh.vertices.size() };
			store.wedges.assign(vertexCount, WedgeQuadric{});
			store.wedgeValid.assign(vertexCount, 0);
			store.shape.assign(vertexCount, PlaneQuadric{});
			store.constraint.assign(vertexCount, PlaneQuadric{});
			store.positionValid.assign(vertexCount, 0);
			for (const Wedge& wedge : _wedges)
			{
				store.wedges[wedge.global] = wedge.q;
				store.wedgeValid[wedge.global] = 1;
			}
			for (const Position& position : _positions)
			{
				store.shape[position.canonical] = position.shape;
				store.constraint[position.canonical] = position.constraint;
				store.positionValid[position.canonical] = 1;
			}
		}

		[[nodiscard]] CarryDelta TakeCarry()
		{
			return std::move(_carry);
		}

		void Run(const size_t targetIndexCount)
		{
			_targetIndexCount = targetIndexCount;
			_linkCondition = _settings.linkCondition;
			SeedCandidates();
			RunQueue(targetIndexCount);
			// 位相の規則(リンク条件・辺多様体でない辺の端点の固定)で止まったら、規則を外して続ける(relaxTopologyWhenStalled)。
			if (_aliveTriangles * 3 > targetIndexCount && _settings.relaxTopologyWhenStalled && (_linkCondition || _nonManifoldLocked > 0))
			{
				_linkCondition = false;
				for (Position& position : _positions)
				{
					if (position.nonManifoldLocked)
					{
						position.locked = false;
						position.nonManifoldLocked = false;
					}
				}
				_relaxed = true;
				SeedCandidates();
				RunQueue(targetIndexCount);
			}
		}

		void SetRankingHook(const HoppeRankingHook* const hook)
		{
			_hook = hook;
		}

		void RunQueue(const size_t targetIndexCount)
		{
			const PlatformInstant total{ PlatformInstant::Now() };
			RunQueueBody(targetIndexCount);
			_profileTotal += total.ElapsedAsSeconds();
		}

		void RunQueueBody(const size_t targetIndexCount)
		{
			while (_aliveTriangles * 3 > targetIndexCount && !_heap.empty())
			{
				if (_hook != nullptr && _hook->candidates > 1 && _aliveTriangles * 3 <= _hook->startIndexCount)
				{
					if (!RankedStep())
					{
						break;
					}
					continue;
				}
				_profileHeapMax = std::max<uint64_t>(_profileHeapMax, _heap.size());
				const Candidate top{ _heap.top() };
				_heap.pop();
				++_profilePops;
				if (!_positions[top.a].alive || !_positions[top.b].alive
					|| _positions[top.a].version != top.versionA || _positions[top.b].version != top.versionB)
				{
					++_profileStalePops;
					continue;
				}
				CollapsePlan& plan{ _scratchResultPlan }; // §112.5: 使い回し(Collapse の後は使わない。作り直しの PushCandidate も同じ入れ物を使う)
				{
					const PlatformInstant start{ PlatformInstant::Now() };
					EvaluateCollapse(top.a, top.b, plan);
					_profileEvaluate += start.ElapsedAsSeconds();
					++_profileEvaluations;
				}
				if (!plan.valid)
				{
					continue;
				}
				// 積んだ後に近傍が変わって費用が上がった候補は、今の費用で積み直す(古い安い費用のまま潰すと、他の安い縮約より先に高い縮約をする)。
				if (plan.cost > top.cost * (1.0 + 1.0e-9) + 1.0e-300)
				{
					_heap.push(Candidate{ plan.cost, top.a, top.b, top.versionA, top.versionB });
					continue;
				}
				RecordTrace(top.a, top.b, plan);
				{
					const PlatformInstant start{ PlatformInstant::Now() };
					Collapse(top.a, top.b, plan);
					InvalidateBoundaryAround(_kept); // §112.6: 残る位置とその輪の縁の数を捨てる(積み直しの評価より前)
					_profileCollapse += start.ElapsedAsSeconds();
				}
				_maxShape2 = std::max(_maxShape2, plan.shape2);
				_maxAttribute2 = std::max(_maxAttribute2, plan.attribute2);
				_maxTotal2 = std::max(_maxTotal2, plan.total2);
				_maxRemoved2 = std::max(_maxRemoved2, plan.removed2);
				if (_settings.recordCostCurve)
				{
					_costCurve.emplace_back(static_cast<uint32_t>(_aliveTriangles), plan.cost);
				}
				const PlatformInstant requeueStart{ PlatformInstant::Now() };
				if (_settings.quadricUpdate == HoppeQuadricUpdate::Memoryless)
				{
					RecomputeAround(_kept); // 残る位置と隣の二次形式を今の面から作り直し、候補を積み直す
				}
				else
				{
					PushCandidatesOf(_kept);
				}
				_profileRecompute += requeueStart.ElapsedAsSeconds();
			}
		}

		// 順位フック(HoppeRankingHook)の 1 歩: キューから有効な候補を費用順に N 本取り出し、各候補を写しに適用した形の点数で選ぶ。
		// 先頭(最初の有効な候補)より前の候補は従来と同じ扱い(古い = 捨てる、費用が上がった = 積み直す)。先頭より後ろは**覗くだけ**で、
		// 有効か・費用が上がったかに関わらず取り出したままキューへ戻す(従来の経路はそれらを縮約の後に評価するので、ここで捨てると結果が変わる)。
		// evaluate が null か同点なら先頭を縮約する = 従来の順と同じ結果。false = 候補が尽きた。
		[[nodiscard]] bool RankedStep()
		{
			struct Pooled final
			{
				Candidate top{};
				CollapsePlan plan{};
			};
			std::vector<Pooled> pool{};
			std::vector<Candidate> peeked{};
			while (pool.size() < _hook->candidates && !_heap.empty())
			{
				const Candidate top{ _heap.top() };
				_heap.pop();
				if (!_positions[top.a].alive || !_positions[top.b].alive
					|| _positions[top.a].version != top.versionA || _positions[top.b].version != top.versionB)
				{
					continue; // 古い候補は従来どおり捨てる(版は戻らない)
				}
				CollapsePlan plan{};
				EvaluateCollapse(top.a, top.b, plan);
				const bool costRose{ plan.cost > top.cost * (1.0 + 1.0e-9) + 1.0e-300 };
				if (pool.empty())
				{
					if (!plan.valid)
					{
						continue;
					}
					if (costRose)
					{
						_heap.push(Candidate{ plan.cost, top.a, top.b, top.versionA, top.versionB });
						continue;
					}
					pool.push_back(Pooled{ top, std::move(plan) });
					continue;
				}
				peeked.push_back(top);
				if (plan.valid && !costRose)
				{
					pool.push_back(Pooled{ top, std::move(plan) });
				}
			}
			if (pool.empty())
			{
				return false;
			}
			size_t best{ 0 };
			if (_hook->evaluate != nullptr && pool.size() > 1)
			{
				double bestScore{ 0.0 };
				for (size_t i = 0; i < pool.size(); ++i)
				{
					// 写しに適用する(本体の二次形式・属性・隣接・キューは触らない)。
					Simplifier trial{ *this };
					trial.Collapse(pool[i].top.a, pool[i].top.b, pool[i].plan);
					HoppePreviewMesh preview{};
					trial.ExtractPreview(preview);
					const double score{ _hook->evaluate(_hook->context, preview) };
					if (_hook->outEvaluations != nullptr)
					{
						++*_hook->outEvaluations;
					}
					if (i == 0 || score < bestScore)
					{
						bestScore = score;
						best = i;
					}
				}
			}
			// 覗いた候補は取り出したままキューへ戻す(選んだものを除く)。先頭を選ばなかったときは先頭も戻す。
			const Candidate chosenTop{ pool[best].top };
			for (const Candidate& candidate : peeked)
			{
				if (!(candidate.a == chosenTop.a && candidate.b == chosenTop.b && candidate.versionA == chosenTop.versionA && candidate.versionB == chosenTop.versionB))
				{
					_heap.push(candidate);
				}
			}
			if (best != 0)
			{
				_heap.push(pool[0].top);
			}
			const Pooled& chosen{ pool[best] };
			Collapse(chosen.top.a, chosen.top.b, chosen.plan);
			InvalidateBoundaryAround(_kept); // §112.6
			_maxShape2 = std::max(_maxShape2, chosen.plan.shape2);
			_maxAttribute2 = std::max(_maxAttribute2, chosen.plan.attribute2);
			_maxTotal2 = std::max(_maxTotal2, chosen.plan.total2);
			_maxRemoved2 = std::max(_maxRemoved2, chosen.plan.removed2);
			if (_settings.quadricUpdate == HoppeQuadricUpdate::Memoryless)
			{
				RecomputeAround(_kept);
			}
			else
			{
				PushCandidatesOf(_kept);
			}
			return true;
		}

		// 途中の形(生きている三角形。頂点はウェッジごと。位置 = 今の位置、法線 = 解いた法線を正規化。硬いエッジの分割はしない)。本体は変えない。
		void ExtractPreview(HoppePreviewMesh& preview) const
		{
			std::vector<uint32_t> wedgeOutput(_wedges.size(), UINT32_MAX);
			preview.indices.reserve(_aliveTriangles * 3);
			for (const Triangle& tri : _triangles)
			{
				if (!tri.alive)
				{
					continue;
				}
				for (uint32_t k = 0; k < 3; ++k)
				{
					const uint32_t w{ Root(tri.w[k]) };
					if (wedgeOutput[w] == UINT32_MAX)
					{
						wedgeOutput[w] = static_cast<uint32_t>(preview.positions.size() / 3);
						const Vec3& p{ _positions[_wedgePos[w]].p };
						preview.positions.insert(preview.positions.end(), { static_cast<float>(p[0]), static_cast<float>(p[1]), static_cast<float>(p[2]) });
						const std::array<double, kMaxAttributes>& s{ _wedges[w].s };
						const double l{ std::sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]) };
						const double inv{ l > 0.0 ? 1.0 / l : 0.0 };
						preview.normals.insert(preview.normals.end(), { static_cast<float>(s[0] * inv), static_cast<float>(s[1] * inv), static_cast<float>(s[2] * inv) });
					}
					preview.indices.push_back(wedgeOutput[w]);
				}
			}
		}

		[[nodiscard]] HoppeSimplifyResult Emit()
		{
			HoppeSimplifyResult result{};
			// 目標に届かなかったときだけ、残った辺が縮約できない理由を数える(診断)。
			if (_aliveTriangles * 3 > _targetIndexCount)
			{
				std::vector<std::pair<uint32_t, uint32_t>> edges{};
				for (const Triangle& tri : _triangles)
				{
					if (!tri.alive)
					{
						continue;
					}
					for (uint32_t k = 0; k < 3; ++k)
					{
						const uint32_t a{ _wedgePos[Root(tri.w[k])] };
						const uint32_t b{ _wedgePos[Root(tri.w[(k + 1) % 3])] };
						edges.emplace_back(std::min(a, b), std::max(a, b));
					}
				}
				std::sort(edges.begin(), edges.end());
				edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
				for (const auto& [a, b] : edges)
				{
					CollapsePlan plan{};
					EvaluateCollapse(a, b, plan);
					if (!plan.valid)
					{
						++result.stalledEdges[_lastReject];
					}
				}
			}
			std::vector<uint32_t> canonicalOfPos(_positions.size(), UINT32_MAX);
			for (uint32_t p = 0; p < _positions.size(); ++p)
			{
				if (_positions[p].alive && _positions[p].p == _positions[p].original)
				{
					canonicalOfPos[p] = _positions[p].canonical;
				}
				else if (_positions[p].alive && _positions[p].boundary)
				{
					++result.movedBoundaryPositions;
				}
			}
			// 硬いエッジ: 出力のウェッジごとに、自分の角を持つ面の法線が解いた法線から離れていれば、面の向きでまとめ直す。
			// cornerVertex[t * 3 + k] = 角の出力頂点(UINT32_MAX = ウェッジの頂点を使う)。
			std::vector<uint32_t> cornerVertex(_triangles.size() * 3, UINT32_MAX);
			if (_settings.hardEdgeDegrees > 0.0f)
			{
				SplitHardEdges(cornerVertex, canonicalOfPos, result.hardEdgeSplits);
			}
			std::vector<uint32_t> wedgeOutput(_wedges.size(), UINT32_MAX);
			for (uint32_t t = 0; t < _triangles.size(); ++t)
			{
				const Triangle& tri{ _triangles[t] };
				if (!tri.alive)
				{
					continue;
				}
				result.sourceTriangles.push_back(_triangleInput[t]);
				for (uint32_t k = 0; k < 3; ++k)
				{
					if (cornerVertex[t * 3 + k] != UINT32_MAX)
					{
						result.indices.push_back(cornerVertex[t * 3 + k]);
						continue;
					}
					const uint32_t w{ Root(tri.w[k]) };
					if (wedgeOutput[w] == UINT32_MAX)
					{
						wedgeOutput[w] = _wedges[w].modified ? AppendVertex(w, nullptr, canonicalOfPos) : _wedges[w].global;
					}
					result.indices.push_back(wedgeOutput[w]);
				}
			}
			if (_store != nullptr)
			{
				// 持ち越しの差分: 出力の頂点(ウェッジ)ごとに、元の頂点のままなら store から読んだ値との差、足した頂点なら全体。位置も同じ
				// (位置の代表 = 出力の positionRemap の値)。グループ境界の頂点は各グループの差分が足される。
				for (uint32_t w = 0; w < _wedges.size(); ++w)
				{
					if (wedgeOutput[w] == UINT32_MAX)
					{
						continue;
					}
					WedgeQuadric delta{ _wedges[w].q };
					if (wedgeOutput[w] == _wedges[w].global && _wedgeFromStore[w] != 0)
					{
						if (delta == _initialWedge[w])
						{
							continue;
						}
						delta.Subtract(_initialWedge[w], _m);
					}
					_carry.wedges.emplace_back(wedgeOutput[w], delta);
				}
				for (uint32_t p = 0; p < _positions.size(); ++p)
				{
					const Position& position{ _positions[p] };
					if (!position.alive || canonicalOfPos[p] == UINT32_MAX)
					{
						continue;
					}
					PlaneQuadric shape{ position.shape };
					PlaneQuadric constraint{ position.constraint };
					if (canonicalOfPos[p] == position.canonical && _positionFromStore[p] != 0)
					{
						if (shape == _initialShape[p] && constraint == _initialConstraint[p])
						{
							continue;
						}
						shape.Subtract(_initialShape[p]);
						constraint.Subtract(_initialConstraint[p]);
					}
					_carry.positions.emplace_back(canonicalOfPos[p], shape, constraint);
				}
			}
			// §41: 資産ごとの係数(既定 1)。順位・配置には入れない。
			const double errorScale{ std::max(0.0, static_cast<double>(_settings.reportedErrorScale)) };
			result.shapeError = static_cast<float>(errorScale * std::sqrt(std::max(0.0, _maxShape2)));
			result.attributeError = static_cast<float>(errorScale * std::sqrt(std::max(0.0, _maxAttribute2)));
			result.error = static_cast<float>(errorScale * std::sqrt(std::max(0.0, _maxTotal2)));
			result.partRemovalError = static_cast<float>(errorScale * std::sqrt(std::max(0.0, _maxRemoved2)));
			result.appendedVertices = _appended;
			result.appendedOrigins = std::move(_appendedOrigins);
			result.costCurve = std::move(_costCurve);
			result.nonManifoldLockedPositions = _nonManifoldLocked;
			result.relaxedTopology = _relaxed;
			result.profileEvaluateSeconds = _profileEvaluate;
			result.profileRecomputeSeconds = _profileRecompute;
			result.profileCollapseSeconds = _profileCollapse;
			result.traces = _traces;
			result.profileTotalSeconds = _profileTotal;
			result.profileEvaluations = _profileEvaluations;
			result.profilePops = _profilePops;
			result.profileStalePops = _profileStalePops;
			result.profileHeapMaxSize = _profileHeapMax;
			for (uint32_t i = 0; i < 4; ++i) { result.profileEvaluatePhaseSeconds[i] = _profilePhase[i]; }
			result.inputMeanEdge = _meanEdge;
			result.inputUvDensity = _uvDensity;
			result.usedMeanEdge = _settings.normalScale > 0.0f ? _weights[0] / static_cast<double>(_settings.normalScale) : 0.0;
			result.usedUvDensity = _settings.uvScale > 0.0f ? _weights[3] / static_cast<double>(_settings.uvScale) : 0.0;
			return result;
		}

	private:
		void BuildTopology(const std::vector<unsigned char>& lock, const std::vector<uint32_t>& indices)
		{
			// 位置は入力の重心からの相対で持つ(二次形式の定数項の桁落ちを避ける)。
			{
				double sum[3]{ 0.0, 0.0, 0.0 };
				for (const uint32_t v : indices)
				{
					for (uint32_t i = 0; i < 3; ++i)
					{
						sum[i] += _mesh.vertices[v].position[i];
					}
				}
				const double count{ static_cast<double>(std::max<size_t>(indices.size(), 1)) };
				_center = { sum[0] / count, sum[1] / count, sum[2] / count };
				if (_store != nullptr)
				{
					_center = _store->center; // 持ち越した二次形式と同じ座標系(LOD0 の重心からの相対)
				}
			}
			std::vector<uint32_t> wedgeOfGlobal{};
			std::vector<uint32_t> posOfCanonical{};
			const auto wedgeOf = [&](const uint32_t global) -> uint32_t
			{
				if (global >= wedgeOfGlobal.size())
				{
					wedgeOfGlobal.resize(global + 1, UINT32_MAX);
				}
				if (wedgeOfGlobal[global] != UINT32_MAX)
				{
					return wedgeOfGlobal[global];
				}
				const uint32_t canonical{ _positionRemap[global] };
				if (canonical >= posOfCanonical.size())
				{
					posOfCanonical.resize(canonical + 1, UINT32_MAX);
				}
				if (posOfCanonical[canonical] == UINT32_MAX)
				{
					posOfCanonical[canonical] = static_cast<uint32_t>(_positions.size());
					Position position{};
					const StaticMeshVertex& vertex{ _mesh.vertices[global] };
					position.p = { vertex.position[0] - _center[0], vertex.position[1] - _center[1], vertex.position[2] - _center[2] };
					position.original = position.p;
					position.canonical = canonical;
					_positions.push_back(std::move(position));
				}
				Wedge wedge{};
				wedge.global = global;
				wedge.pos = posOfCanonical[canonical];
				wedge.remap = static_cast<uint32_t>(_wedges.size());
				const unsigned char flags{ global < lock.size() ? lock[global] : static_cast<unsigned char>(0) };
				wedge.locked = (flags & meshopt_SimplifyVertex_Lock) != 0;
				LoadAttributes(global, wedge);
				_positions[wedge.pos].locked |= wedge.locked;
				_positions[wedge.pos].protect |= (flags & meshopt_SimplifyVertex_Protect) != 0;
				_positions[wedge.pos].wedges.push_back(wedge.remap);
				wedgeOfGlobal[global] = wedge.remap;
				_wedgePos.push_back(wedge.pos);
				_wedgeRemap.push_back(wedge.remap);
				_wedges.push_back(std::move(wedge));
				return wedgeOfGlobal[global];
			};
			for (size_t i = 0; i + 2 < indices.size(); i += 3)
			{
				Triangle tri{};
				for (uint32_t k = 0; k < 3; ++k)
				{
					tri.w[k] = wedgeOf(indices[i + k]);
				}
				const uint32_t p0{ _wedgePos[tri.w[0]] };
				const uint32_t p1{ _wedgePos[tri.w[1]] };
				const uint32_t p2{ _wedgePos[tri.w[2]] };
				if (p0 == p1 || p1 == p2 || p0 == p2)
				{
					continue; // 退化三角形は入力から落とす
				}
				const uint32_t t{ static_cast<uint32_t>(_triangles.size()) };
				_positions[p0].tris.push_back(t);
				_positions[p1].tris.push_back(t);
				_positions[p2].tris.push_back(t);
				_triangles.push_back(tri);
				_triangleInput.push_back(static_cast<uint32_t>(i / 3));
			}
			_aliveTriangles = _triangles.size();
			// 法線の印: 位置ごとに、法線が同じウェッジへ同じ印(最初のウェッジの番号)。
			for (const Position& position : _positions)
			{
				for (size_t i = 0; i < position.wedges.size(); ++i)
				{
					Wedge& wi{ _wedges[position.wedges[i]] };
					wi.normalLabel = position.wedges[i];
					for (size_t j = 0; j < i; ++j)
					{
						const Wedge& wj{ _wedges[position.wedges[j]] };
						if (wj.s[0] == wi.s[0] && wj.s[1] == wi.s[1] && wj.s[2] == wi.s[2])
						{
							wi.normalLabel = wj.normalLabel;
							break;
						}
					}
				}
			}
		}

		void LoadAttributes(const uint32_t global, Wedge& wedge) const
		{
			const StaticMeshVertex& vertex{ _mesh.vertices[global] };
			uint32_t k{ 0 };
			wedge.s[k++] = vertex.normal[0];
			wedge.s[k++] = vertex.normal[1];
			wedge.s[k++] = vertex.normal[2];
			wedge.s[k++] = vertex.uv[0];
			wedge.s[k++] = vertex.uv[1];
			const bool hasExtended{ global < _mesh.vertexAttributes.size() };
			if (_hasColor)
			{
				for (uint32_t c = 0; c < 4; ++c)
				{
					wedge.s[k++] = hasExtended ? static_cast<double>(_mesh.vertexAttributes[global].color0[c]) / 255.0 : 1.0;
				}
			}
			if (_hasUv1)
			{
				wedge.s[k++] = hasExtended ? _mesh.vertexAttributes[global].uv1[0] : 0.0;
				wedge.s[k++] = hasExtended ? _mesh.vertexAttributes[global].uv1[1] : 0.0;
			}
		}

		// 属性の重み(長さ / 属性 1 単位)を入力の局所の長さで決める(HoppeSimplifySettings の注記)。
		void ComputeWeights()
		{
			double edgeSum{ 0.0 };
			double areaSum{ 0.0 };
			double uvSum{ 0.0 }, uvEdge{ 0.0 };
			double uv1Sum{ 0.0 }, uv1Edge{ 0.0 };
			uint64_t edges{ 0 };
			const uint32_t uv1Offset{ 5u + (_hasColor ? 4u : 0u) };
			for (const Triangle& tri : _triangles)
			{
				{
					const Vec3 e1{ Sub3(_positions[_wedgePos[tri.w[1]]].p, _positions[_wedgePos[tri.w[0]]].p) };
					const Vec3 e2{ Sub3(_positions[_wedgePos[tri.w[2]]].p, _positions[_wedgePos[tri.w[0]]].p) };
					const Vec3 n{ Cross3(e1, e2) };
					areaSum += 0.5 * std::sqrt(Dot3(n, n));
				}
				for (uint32_t k = 0; k < 3; ++k)
				{
					const Wedge& w0{ _wedges[tri.w[k]] };
					const Wedge& w1{ _wedges[tri.w[(k + 1) % 3]] };
					const Vec3 d{ Sub3(_positions[w1.pos].p, _positions[w0.pos].p) };
					const double length{ std::sqrt(Dot3(d, d)) };
					edgeSum += length;
					++edges;
					const double du{ w1.s[3] - w0.s[3] }, dv{ w1.s[4] - w0.s[4] };
					const double uvLength{ std::sqrt(du * du + dv * dv) };
					if (uvLength > 0.0)
					{
						uvSum += uvLength;
						uvEdge += length;
					}
					if (_hasUv1)
					{
						const double du1{ w1.s[uv1Offset] - w0.s[uv1Offset] }, dv1{ w1.s[uv1Offset + 1] - w0.s[uv1Offset + 1] };
						const double uv1Length{ std::sqrt(du1 * du1 + dv1 * dv1) };
						if (uv1Length > 0.0)
						{
							uv1Sum += uv1Length;
							uv1Edge += length;
						}
					}
				}
			}
			double meanEdge{ edges > 0 ? edgeSum / static_cast<double>(edges) : 0.0 };
			double uvDensity{ uvSum > 0.0 ? uvEdge / uvSum : 0.0 };
			double uv1Density{ uv1Sum > 0.0 ? uv1Edge / uv1Sum : 0.0 };
			double meanArea{ _triangles.empty() ? 0.0 : areaSum / static_cast<double>(_triangles.size()) };
			_meanEdge = meanEdge;
			_meanArea = meanArea;
			_uvDensity = uvDensity;
			_uv1Density = uv1Density;
			// §21: 尺度を基準の値で決める(LOD0 全体から 1 回決めた値。全段・全グループで同じ重み)。
			if (_settings.reference.valid)
			{
				meanEdge = _settings.reference.meanEdge;
				meanArea = _settings.reference.meanArea;
				uvDensity = _settings.reference.uvDensity;
				uv1Density = _settings.reference.uv1Density;
			}
			// §40: 平均面積を A0 にそろえる縮尺 s = √(A0 ÷ 平均面積)。縮尺後の空間で一定の重み w は元の空間の w ÷ s と等価
			// (HoppeScaleNormalization の注記)。法線・色の「長さの尺度」を 1 ÷ s に置き換える。
			if (_settings.scaleNormalization == HoppeScaleNormalization::GroupMeanArea && _settings.groupMeanArea > 0.0f)
			{
				meanEdge = std::sqrt(std::max(0.0, meanArea) / static_cast<double>(_settings.groupMeanArea));
			}
			uint32_t k{ 0 };
			for (uint32_t i = 0; i < 3; ++i)
			{
				_weights[k++] = static_cast<double>(_settings.normalScale) * meanEdge;
			}
			for (uint32_t i = 0; i < 2; ++i)
			{
				_weights[k++] = static_cast<double>(_settings.uvScale) * uvDensity;
			}
			if (_hasColor)
			{
				for (uint32_t i = 0; i < 4; ++i)
				{
					_weights[k++] = static_cast<double>(_settings.colorScale) * meanEdge;
				}
			}
			if (_hasUv1)
			{
				for (uint32_t i = 0; i < 2; ++i)
				{
					_weights[k++] = static_cast<double>(_settings.uv1Scale) * uv1Density;
				}
			}
			for (uint32_t j = 0; j < _m; ++j)
			{
				_weights2[j] = _weights[j] * _weights[j];
			}
			if (_store != nullptr)
			{
				// 持ち越しの二次形式には重みが入っている = store の重みに合わせる。
				_weights = _store->weights;
				_weights2 = _store->weights2;
			}
		}

		// 入力の頂点・位置の二次形式を store の値で置き換える(無い頂点は今の面から作った値のまま)。差分を出すために読んだ値を覚える。
		void LoadFromStore()
		{
			ZEN_ASSERT(_store->m == _m);
			_initialWedge.resize(_wedges.size());
			_wedgeFromStore.assign(_wedges.size(), 0);
			for (uint32_t w = 0; w < _wedges.size(); ++w)
			{
				const uint32_t global{ _wedges[w].global };
				if (global < _store->wedgeValid.size() && _store->wedgeValid[global] != 0)
				{
					_wedges[w].q = _store->wedges[global];
					_wedgeFromStore[w] = 1;
				}
				_initialWedge[w] = _wedges[w].q;
			}
			_initialShape.resize(_positions.size());
			_initialConstraint.resize(_positions.size());
			_positionFromStore.assign(_positions.size(), 0);
			for (uint32_t p = 0; p < _positions.size(); ++p)
			{
				Position& position{ _positions[p] };
				if (position.canonical < _store->positionValid.size() && _store->positionValid[position.canonical] != 0)
				{
					position.shape = _store->shape[position.canonical];
					position.constraint = _store->constraint[position.canonical];
					_positionFromStore[p] = 1;
				}
				_initialShape[p] = position.shape;
				_initialConstraint[p] = position.constraint;
			}
		}

		// 面の二次形式(位置の平面と、ウェッジの位置 + 属性)。退化した面は false。w0〜w2 は今のウェッジ(属性は今の値)。
		[[nodiscard]] bool FaceQuadric(const uint32_t wi0, const uint32_t wi1, const uint32_t wi2, PlaneQuadric& plane, WedgeQuadric& q) const
		{
			const Vec3& p0{ _positions[_wedgePos[wi0]].p };
			const Vec3& p1{ _positions[_wedgePos[wi1]].p };
			const Vec3& p2{ _positions[_wedgePos[wi2]].p };
			const Vec3 e1{ Sub3(p1, p0) };
			const Vec3 e2{ Sub3(p2, p0) };
			Vec3 n{ Cross3(e1, e2) };
			const double doubleArea{ std::sqrt(Dot3(n, n)) };
			if (!(doubleArea > 0.0))
			{
				return false;
			}
			for (double& v : n)
			{
				v /= doubleArea;
			}
			const double area{ 0.5 * doubleArea };
			const double d{ -Dot3(n, p0) };
			plane = PlaneQuadric{};
			plane.AddPlane(n, d, area);
			// 属性の面内の勾配: [e1; e2; n] g = [s1 − s0; s2 − s0; 0]。行列式 = (e1 × e2)·n = 2A > 0。
			const Mat3 m{ e1[0], e1[1], e1[2], e2[0], e2[1], e2[2], n[0], n[1], n[2] };
			const double det{ doubleArea };
			const Mat3 inv{ (m[4] * m[8] - m[5] * m[7]) / det, (m[2] * m[7] - m[1] * m[8]) / det, (m[1] * m[5] - m[2] * m[4]) / det,
				(m[5] * m[6] - m[3] * m[8]) / det, (m[0] * m[8] - m[2] * m[6]) / det, (m[2] * m[3] - m[0] * m[5]) / det,
				(m[3] * m[7] - m[4] * m[6]) / det, (m[1] * m[6] - m[0] * m[7]) / det, (m[0] * m[4] - m[1] * m[3]) / det };
			const Wedge& w0{ _wedges[wi0] };
			const Wedge& w1{ _wedges[wi1] };
			const Wedge& w2{ _wedges[wi2] };
			q = WedgeQuadric{};
			for (uint32_t i = 0; i < 3; ++i)
			{
				for (uint32_t j = 0; j < 3; ++j)
				{
					q.c[i * 3 + j] = n[i] * n[j];
				}
				q.b1[i] = n[i] * d;
			}
			q.c0 = d * d;
			for (uint32_t j = 0; j < _m; ++j)
			{
				const Vec3 g{ MulMat(inv, Vec3{ w1.s[j] - w0.s[j], w2.s[j] - w0.s[j], 0.0 }) };
				const double dj{ w0.s[j] - Dot3(g, p0) };
				const double ww{ _weights2[j] };
				for (uint32_t a = 0; a < 3; ++a)
				{
					for (uint32_t b = 0; b < 3; ++b)
					{
						q.c[a * 3 + b] += ww * g[a] * g[b];
					}
					q.b1[a] += ww * g[a] * dj;
					q.bRaw[j][a] = -g[a] * area;
				}
				q.c0 += ww * dj * dj;
				q.b2Raw[j] = -dj * area;
			}
			for (double& v : q.c)
			{
				v *= area;
			}
			for (double& v : q.b1)
			{
				v *= area;
			}
			q.c0 *= area;
			q.alpha = area;
			return true;
		}

		// HoppeQuadricUpdate::Memoryless(Hoppe 1999 §6.1): 縮約の後、残る位置 kept とその隣の位置の二次形式(形・縁の拘束・ウェッジ)を
		// 今の面(位置と解いた属性)から作り直し、それらの位置の候補を積み直す。縮約の評価はウェッジの和 = a と b の周りの今の面の和
		// (両方に触れる面は 2 回数える。足し続ける方式と同じ数え方)。
		void RecomputeAround(const uint32_t kept)
		{
			// 作業用の配列は使い回す(縮約のたびの確保を避ける)。ring = kept とその隣(昇順・重複なし)。
			std::vector<uint32_t>& ring{ _scratchRing };
			std::vector<uint32_t>& tris{ _scratchRingTris };
			tris.clear();
			if (!_faceCache.empty())
			{
				// §112: kept に触れる面は縮約で位置か属性が変わったのでキャッシュを捨てる(輪の他の面は触れていないので前回の値のまま)。
				for (const uint32_t t : _positions[kept].tris)
				{
					_faceCache[t].state = 0;
				}
			}
			{
				const std::vector<uint32_t>& keptNeighbours{ NeighboursOf(kept) };
				ring.assign(keptNeighbours.begin(), keptNeighbours.end());
				ring.insert(std::lower_bound(ring.begin(), ring.end(), kept), kept);
			}
			const auto inRing = [&](const uint32_t pos) { return std::binary_search(ring.begin(), ring.end(), pos); };
			for (const uint32_t pos : ring)
			{
				Position& position{ _positions[pos] };
				position.shape = PlaneQuadric{};
				position.constraint = PlaneQuadric{};
				for (const uint32_t w : position.wedges)
				{
					if (_wedgeRemap[w] == w)
					{
						_wedges[w].q = WedgeQuadric{};
					}
				}
				for (const uint32_t t : position.tris)
				{
					if (_triangles[t].alive)
					{
						tris.push_back(t);
					}
				}
			}
			std::sort(tris.begin(), tris.end());
			tris.erase(std::unique(tris.begin(), tris.end()), tris.end());
			for (const uint32_t t : tris)
			{
				const Triangle& tri{ _triangles[t] };
				const uint32_t r0{ Root(tri.w[0]) }, r1{ Root(tri.w[1]) }, r2{ Root(tri.w[2]) };
				PlaneQuadric plane{};
				WedgeQuadric q{};
				if (!CachedFaceQuadric(t, r0, r1, r2, plane, q))
				{
					continue;
				}
				for (const uint32_t r : { r0, r1, r2 })
				{
					const uint32_t pos{ _wedgePos[r] };
					if (inRing(pos))
					{
						_positions[pos].shape.Add(plane);
						_wedges[r].q.Add(q, _m);
					}
				}
			}
			// 縁の拘束: 位置ごとに、今の開いた縁(1 枚)と不連続線(2 枚で端点のウェッジの属性が違う)の辺の平面を自分にだけ足す。
			for (const uint32_t pos : ring)
			{
				const std::vector<uint32_t>& neighbours{ NeighboursOf(pos) };
				for (const uint32_t other : neighbours)
				{
					std::array<uint32_t, 3> edgeTris{};
					uint32_t count{ 0 };
					for (const uint32_t t : _positions[pos].tris)
					{
						if (!_triangles[t].alive)
						{
							continue;
						}
						bool hasOther{ false };
						for (const uint32_t w : _triangles[t].w)
						{
							hasOther |= _wedgePos[Root(w)] == other;
						}
						if (hasOther)
						{
							if (count < 3)
							{
								edgeTris[count] = t;
							}
							++count;
						}
					}
					if (count == 1)
					{
						AddEdgeConstraintTo(pos, pos, other, edgeTris[0], static_cast<double>(_settings.boundaryWeight));
					}
					else if (count == 2)
					{
						const auto rootAt = [&](const uint32_t t, const uint32_t p)
						{
							for (const uint32_t w : _triangles[t].w)
							{
								const uint32_t r{ Root(w) };
								if (_wedgePos[r] == p)
								{
									return r;
								}
							}
							return UINT32_MAX;
						};
						if (SeamConstraintWanted(edgeTris[0], edgeTris[1], rootAt(edgeTris[0], pos), rootAt(edgeTris[1], pos), rootAt(edgeTris[0], other), rootAt(edgeTris[1], other)))
						{
							AddEdgeConstraintTo(pos, pos, other, edgeTris[0], static_cast<double>(_settings.seamWeight));
							AddEdgeConstraintTo(pos, pos, other, edgeTris[1], static_cast<double>(_settings.seamWeight));
						}
					}
				}
			}
			if (_settings.memorylessRequeueRingEdges)
			{
				// @thirdparty Begin - MeshProcessingLibrary
				// 再評価の範囲の規則は Mesh Processing Library(Hugues Hoppe / Microsoft、MIT。progs/MeshSimplify/MeshSimplify.cpp の affectpq = 2 =
				// 縮約後に費用を更新する辺 = 残る頂点の辺と、その周りの面の対辺)を基にした。コードは写していない(規則だけ)。
				// Copyright (c) Microsoft Corporation. MIT License(全文 = 同じフォルダの MeshProcessingLibrary.tps)。
				// §112.4(opt-in): 積み直すのは kept の辺と、kept 周りの面の対辺(輪の中の辺)だけ。輪の位置から外へ出る辺は取り出し時の再評価に任せる。
				++_positions[kept].version;
				PushCandidatesOf(kept);
				for (const uint32_t t : _positions[kept].tris)
				{
					if (!_triangles[t].alive) { continue; }
					uint32_t others[2]{ UINT32_MAX, UINT32_MAX };
					uint32_t count{ 0 };
					for (const uint32_t w : _triangles[t].w)
					{
						const uint32_t pos{ _wedgePos[Root(w)] };
						if (pos != kept && count < 2) { others[count++] = pos; }
					}
					if (count == 2 && others[0] != others[1]) { PushCandidate(std::min(others[0], others[1]), std::max(others[0], others[1])); }
				}
				return;
				// @thirdparty End - MeshProcessingLibrary
			}
			if (_settings.memorylessLazyRequeue)
			{
				// §112.2(opt-in): 輪の候補は積み直さない。輪の位置の二次形式は変わったが、ヒープの候補は取り出すときに今の二次形式で評価し直す
				// (費用が上がっていれば積み直す = 主ループの既存の規則)ので、順序の誤差(費用が下がった候補が遅れて出る)と引き換えに評価の回数を減らす。
				// kept は位相(隣)が変わったので従来どおり版を上げて積み直す。
				++_positions[kept].version;
				PushCandidatesOf(kept);
				return;
			}
			for (const uint32_t pos : ring)
			{
				++_positions[pos].version;
			}
			for (const uint32_t pos : ring)
			{
				PushCandidatesOf(pos);
			}
		}

		// AddEdgeConstraint の、位置 target にだけ足す版(Memoryless の作り直し)。辺 (a, b) を含み三角形 t の面に垂直な平面。
		void AddEdgeConstraintTo(const uint32_t target, const uint32_t a, const uint32_t b, const uint32_t t, const double scale)
		{
			const Triangle& tri{ _triangles[t] };
			const Vec3 normal{ Cross3(Sub3(_positions[_wedgePos[Root(tri.w[1])]].p, _positions[_wedgePos[Root(tri.w[0])]].p),
				Sub3(_positions[_wedgePos[Root(tri.w[2])]].p, _positions[_wedgePos[Root(tri.w[0])]].p)) };
			const Vec3& pa{ _positions[a].p };
			const Vec3 edge{ Sub3(_positions[b].p, pa) };
			Vec3 plane{ Cross3(edge, normal) };
			const double length{ std::sqrt(Dot3(plane, plane)) };
			if (!(length > 0.0))
			{
				return;
			}
			for (double& v : plane)
			{
				v /= length;
			}
			const double weight{ scale * 0.5 * std::sqrt(Dot3(normal, normal)) };
			_positions[target].constraint.AddPlane(plane, -Dot3(plane, pa), weight);
		}

		// 面 t の二次形式(キャッシュ経由。Memoryless かつ設定が有効なときだけキャッシュを持つ)。false = 退化。
		[[nodiscard]] bool CachedFaceQuadric(const uint32_t t, const uint32_t r0, const uint32_t r1, const uint32_t r2, PlaneQuadric& plane, WedgeQuadric& q)
		{
			if (_faceCache.empty())
			{
				return FaceQuadric(r0, r1, r2, plane, q);
			}
			FaceCache& cache{ _faceCache[t] };
			if (cache.state == 0)
			{
				++_faceCacheMisses;
				cache.state = FaceQuadric(r0, r1, r2, cache.plane, cache.q) ? 1 : 2;
			}
			else
			{
				++_faceCacheHits;
			}
			if (cache.state == 2)
			{
				return false;
			}
			plane = cache.plane;
			q = cache.q;
			return true;
		}

		void BuildQuadrics()
		{
			if (_settings.quadricUpdate == HoppeQuadricUpdate::Memoryless && _settings.memorylessFaceCache)
			{
				_faceCache.assign(_triangles.size(), FaceCache{});
			}
			for (uint32_t t = 0; t < static_cast<uint32_t>(_triangles.size()); ++t)
			{
				const Triangle& tri{ _triangles[t] };
				PlaneQuadric plane{};
				WedgeQuadric q{};
				if (!CachedFaceQuadric(t, tri.w[0], tri.w[1], tri.w[2], plane, q))
				{
					continue;
				}
				for (const uint32_t w : tri.w)
				{
					_positions[_wedgePos[w]].shape.Add(plane);
				}
				for (const uint32_t w : tri.w)
				{
					_wedges[w].q.Add(q, _m);
				}
			}
			// 辺の分類: 1 枚 = 開いた縁、2 枚で端点のウェッジの属性が違う = 不連続線(UV の継ぎ目・硬いエッジ・色 / UV1 の境界)、3 枚以上 = 辺多様体でない
			// (端点を動かさない)。開いた縁と不連続線には、辺を含み面に垂直な平面の拘束を両端へ足す(面ごと)。
			struct EdgeUse final
			{
				uint32_t a, b, tri;
			};
			std::vector<EdgeUse> edges{};
			edges.reserve(_triangles.size() * 3);
			for (uint32_t t = 0; t < _triangles.size(); ++t)
			{
				const Triangle& tri{ _triangles[t] };
				for (uint32_t k = 0; k < 3; ++k)
				{
					const uint32_t a{ _wedgePos[tri.w[k]] };
					const uint32_t b{ _wedgePos[tri.w[(k + 1) % 3]] };
					edges.push_back(EdgeUse{ std::min(a, b), std::max(a, b), t });
				}
			}
			std::sort(edges.begin(), edges.end(), [](const EdgeUse& x, const EdgeUse& y)
			{
				return std::tie(x.a, x.b, x.tri) < std::tie(y.a, y.b, y.tri);
			});
			for (size_t i = 0; i < edges.size();)
			{
				size_t j{ i };
				while (j < edges.size() && edges[j].a == edges[i].a && edges[j].b == edges[i].b)
				{
					++j;
				}
				const uint32_t a{ edges[i].a }, b{ edges[i].b };
				if (j - i > 2)
				{
					// 3 枚以上が使う辺(辺多様体でない)。lockNonManifold なら端点を動かさない(診断に数える)。
					for (const uint32_t pos : { a, b })
					{
						if (!_positions[pos].locked && _settings.lockNonManifold)
						{
							_positions[pos].locked = true;
							_positions[pos].nonManifoldLocked = true;
							++_nonManifoldLocked;
						}
					}
				}
				else if (j - i == 1)
				{
					AddEdgeConstraint(a, b, edges[i].tri, static_cast<double>(_settings.boundaryWeight));
				}
				else
				{
					const uint32_t t0{ edges[i].tri }, t1{ edges[i + 1].tri };
					if (SeamConstraintWanted(t0, t1, WedgeAt(t0, a), WedgeAt(t1, a), WedgeAt(t0, b), WedgeAt(t1, b)))
					{
						AddEdgeConstraint(a, b, t0, static_cast<double>(_settings.seamWeight));
						AddEdgeConstraint(a, b, t1, static_cast<double>(_settings.seamWeight));
					}
				}
				i = j;
			}
		}

		[[nodiscard]] uint32_t WedgeAt(const uint32_t t, const uint32_t pos) const
		{
			for (const uint32_t w : _triangles[t].w)
			{
				if (_wedgePos[w] == pos)
				{
					return w;
				}
			}
			return UINT32_MAX;
		}

		[[nodiscard]] bool SameAttributes(const uint32_t x, const uint32_t y) const
		{
			if (x == y)
			{
				return true;
			}
			if (x == UINT32_MAX || y == UINT32_MAX)
			{
				return false;
			}
			for (uint32_t j = 0; j < _m; ++j)
			{
				if (_wedges[x].s[j] != _wedges[y].s[j])
				{
					return false;
				}
			}
			return true;
		}

		// 2 面の二面角(度。面の法線の間の角)。§110: 継ぎ目の拘束を「本当の硬い辺」(二面角が settings.seamConstraintMinDegrees 以上)に限るための判定。
		[[nodiscard]] double DihedralDegrees(const uint32_t t0, const uint32_t t1) const
		{
			const auto normalOf = [&](const uint32_t t)
			{
				const Triangle& tri{ _triangles[t] };
				return Cross3(Sub3(_positions[_wedgePos[tri.w[1]]].p, _positions[_wedgePos[tri.w[0]]].p),
					Sub3(_positions[_wedgePos[tri.w[2]]].p, _positions[_wedgePos[tri.w[0]]].p));
			};
			const Vec3 n0{ normalOf(t0) }, n1{ normalOf(t1) };
			const double l{ std::sqrt(Dot3(n0, n0) * Dot3(n1, n1)) };
			if (!(l > 0.0))
			{
				return 0.0;
			}
			const double c{ std::clamp(Dot3(n0, n1) / l, -1.0, 1.0) };
			return std::acos(c) * (180.0 / std::numbers::pi);
		}

		[[nodiscard]] bool SeamConstraintApplies(const uint32_t t0, const uint32_t t1) const
		{
			return _settings.seamConstraintMinDegrees <= 0.0f || DihedralDegrees(t0, t1) >= static_cast<double>(_settings.seamConstraintMinDegrees);
		}

		// 法線以外の属性(UV0 / 色 / UV1 = s[3..])が違うか(法線だけの継ぎ目と UV の継ぎ目を分ける。§110.5)。
		[[nodiscard]] bool DiffersInNonNormalAttributes(const uint32_t x, const uint32_t y) const
		{
			if (x == y) { return false; }
			if (x == UINT32_MAX || y == UINT32_MAX) { return true; }
			for (uint32_t j = 3; j < _m; ++j)
			{
				if (_wedges[x].s[j] != _wedges[y].s[j]) { return true; }
			}
			return false;
		}

		// 不連続線 (a, b)(面 t0 / t1、両端のウェッジ x0/x1・y0/y1)に継ぎ目の拘束を掛けるか。
		// - 属性が同じなら掛けない。UV / 色 / UV1 が違う(= テクスチャの継ぎ目)なら常に掛ける(外すと UV がずれて法線マップの画が変わる。§110.5 の壁)。
		// - 法線だけが違う(硬い辺)なら、seamConstraintUvOnly が true のときは二面角の門(seamConstraintMinDegrees > 0 のときだけ)を通る辺だけ、
		//   false のときは従来どおり(門があれば門を通る辺だけ)。
		[[nodiscard]] bool SeamConstraintWanted(const uint32_t t0, const uint32_t t1, const uint32_t x0, const uint32_t x1, const uint32_t y0, const uint32_t y1) const
		{
			const bool differs{ !SameAttributes(x0, x1) || !SameAttributes(y0, y1) };
			if (!differs) { return false; }
			const bool uvDiffers{ DiffersInNonNormalAttributes(x0, x1) || DiffersInNonNormalAttributes(y0, y1) };
			if (uvDiffers) { return true; }
			if (_settings.seamConstraintUvOnly && _settings.seamConstraintMinDegrees <= 0.0f) { return false; }
			return SeamConstraintApplies(t0, t1);
		}

		void AddEdgeConstraint(const uint32_t a, const uint32_t b, const uint32_t t, const double scale)
		{
			const Triangle& tri{ _triangles[t] };
			const Vec3 normal{ Cross3(Sub3(_positions[_wedgePos[tri.w[1]]].p, _positions[_wedgePos[tri.w[0]]].p),
				Sub3(_positions[_wedgePos[tri.w[2]]].p, _positions[_wedgePos[tri.w[0]]].p)) };
			const Vec3& pa{ _positions[a].p };
			const Vec3 edge{ Sub3(_positions[b].p, pa) };
			Vec3 plane{ Cross3(edge, normal) };
			const double length{ std::sqrt(Dot3(plane, plane)) };
			if (!(length > 0.0))
			{
				return;
			}
			for (double& v : plane)
			{
				v /= length;
			}
			const double weight{ scale * 0.5 * std::sqrt(Dot3(normal, normal)) };
			_positions[a].constraint.AddPlane(plane, -Dot3(plane, pa), weight);
			_positions[b].constraint.AddPlane(plane, -Dot3(plane, pa), weight);
			_positions[a].boundary = true;
			_positions[b].boundary = true;
		}

		[[nodiscard]] uint32_t Root(uint32_t w) const
		{
			while (_wedgeRemap[w] != w)
			{
				w = _wedgeRemap[w];
			}
			return w;
		}

		void SeedCandidates()
		{
			// 今の三角形の辺(縮約の後に呼んでもよいように、生きている三角形の角を Root で解決する)。
			std::vector<std::pair<uint32_t, uint32_t>> edges{};
			for (const Triangle& tri : _triangles)
			{
				if (!tri.alive)
				{
					continue;
				}
				for (uint32_t k = 0; k < 3; ++k)
				{
					const uint32_t a{ _wedgePos[Root(tri.w[k])] };
					const uint32_t b{ _wedgePos[Root(tri.w[(k + 1) % 3])] };
					if (a != b)
					{
						edges.emplace_back(std::min(a, b), std::max(a, b));
					}
				}
			}
			std::sort(edges.begin(), edges.end());
			edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
			for (const auto& [a, b] : edges)
			{
				PushCandidate(a, b);
			}
		}

		// 位置 pos と辺でつながる位置(今の生きている三角形で。昇順・重複なし)。位置ごとにキャッシュし、縮約で三角形が変わった位置
		// (kept とその輪・部品削除で触れた位置)だけ InvalidateBoundaryAround で捨てる(縁の数のキャッシュ §112.6 と同じ無効化)。
		// 返す参照は、その位置が無効にされるまで有効(他の位置を引いても動かない)。結果は毎回集め直したものと同じ。
		[[nodiscard]] const std::vector<uint32_t>& NeighboursOf(const uint32_t pos) const
		{
			if (_neighbourCacheValid.size() != _positions.size())
			{
				_neighbourCacheValid.assign(_positions.size(), 0);
				_neighbourCache.resize(_positions.size());
			}
			std::vector<uint32_t>& neighbours{ _neighbourCache[pos] };
			if (_neighbourCacheValid[pos])
			{
				return neighbours;
			}
			neighbours.clear();
			for (const uint32_t t : _positions[pos].tris)
			{
				if (!_triangles[t].alive)
				{
					continue;
				}
				for (const uint32_t w : _triangles[t].w)
				{
					const uint32_t other{ _wedgePos[Root(w)] };
					if (other != pos)
					{
						neighbours.push_back(other);
					}
				}
			}
			std::sort(neighbours.begin(), neighbours.end());
			neighbours.erase(std::unique(neighbours.begin(), neighbours.end()), neighbours.end());
			_neighbourCacheValid[pos] = 1;
			return neighbours;
		}

		void PushCandidatesOf(const uint32_t pos)
		{
			// 評価(PushCandidate)は pos の三角形を変えないので、回している間この参照は有効。
			const std::vector<uint32_t>& neighbours{ NeighboursOf(pos) };
			for (const uint32_t other : neighbours)
			{
				PushCandidate(std::min(pos, other), std::max(pos, other));
			}
		}

		void PushCandidate(const uint32_t a, const uint32_t b)
		{
			CollapsePlan& plan{ _scratchResultPlan }; // §112.5: 使い回し
			{
				const PlatformInstant start{ PlatformInstant::Now() };
				EvaluateCollapse(a, b, plan);
				_profileEvaluate += start.ElapsedAsSeconds();
				++_profileEvaluations;
			}
			if (!plan.valid)
			{
				return;
			}
			_heap.push(Candidate{ plan.cost, a, b, _positions[a].version, _positions[b].version });
		}

		// ウェッジの組: 消える三角形(a と b を持つ)に a 側と b 側の両方が乗っていれば 1 つにまとめる(Hoppe 1999 §5)。相手のないウェッジは単独。
		void BuildGroups(const uint32_t a, const uint32_t b, CollapsePlan& plan) const
		{
			std::vector<uint32_t>& members{ _scratchMembers }; // §112.5: 評価ごとの確保を避ける(使い回し)
			members.clear();
			for (const uint32_t pos : { a, b })
			{
				for (const uint32_t w : _positions[pos].wedges)
				{
					if (_wedgeRemap[w] == w)
					{
						members.push_back(w);
					}
				}
			}
			std::vector<uint32_t>& group{ _scratchGroup };
			group.assign(members.size(), 0);
			std::vector<unsigned char>& hasLocked{ _scratchHasLocked }; // 根ごと: その組に固定(Lock)のウェッジがあるか
			hasLocked.assign(members.size(), 0);
			for (uint32_t i = 0; i < members.size(); ++i)
			{
				group[i] = i;
				hasLocked[i] = _wedges[members[i]].locked ? 1 : 0;
			}
			const auto indexOf = [&](const uint32_t w) -> uint32_t
			{
				for (uint32_t i = 0; i < members.size(); ++i)
				{
					if (members[i] == w)
					{
						return i;
					}
				}
				return UINT32_MAX;
			};
			const auto find = [&](uint32_t i)
			{
				while (group[i] != i)
				{
					i = group[i];
				}
				return i;
			};
			for (const uint32_t t : _positions[a].tris)
			{
				const Triangle& tri{ _triangles[t] };
				if (!tri.alive)
				{
					continue;
				}
				uint32_t wa{ UINT32_MAX }, wb{ UINT32_MAX };
				for (const uint32_t raw : tri.w)
				{
					const uint32_t w{ Root(raw) };
					if (_wedgePos[w] == a)
					{
						wa = w;
					}
					else if (_wedgePos[w] == b)
					{
						wb = w;
					}
				}
				if (wa == UINT32_MAX || wb == UINT32_MAX)
				{
					continue;
				}
				const uint32_t ia{ indexOf(wa) }, ib{ indexOf(wb) };
				if (ia == UINT32_MAX || ib == UINT32_MAX)
				{
					continue;
				}
				const uint32_t ra{ find(ia) };
				const uint32_t rb{ find(ib) };
				// 固定(Lock)のウェッジ同士は 1 つにまとめない(§97): 固定の位置の属性の違う複製(継ぎ目の両側)を 1 つに束ねると、固定の頂点の
				// 属性が変わって(片方が出力から消えて)隣のグループと食い違う。自由なウェッジは先に出会った固定の組に付く。
				if (ra != rb && !(hasLocked[ra] != 0 && hasLocked[rb] != 0))
				{
					const uint32_t root{ std::min(ra, rb) }, child{ std::max(ra, rb) };
					group[child] = root;
					hasLocked[root] |= hasLocked[child];
				}
			}
			std::vector<uint32_t>& groupIndex{ _scratchGroupIndex };
			groupIndex.assign(members.size(), UINT32_MAX);
			for (uint32_t i = 0; i < members.size(); ++i)
			{
				const uint32_t r{ find(i) };
				if (groupIndex[r] == UINT32_MAX)
				{
					groupIndex[r] = static_cast<uint32_t>(plan.groups.size());
					plan.groups.emplace_back();
				}
				CollapsePlan::Group& g{ plan.groups[groupIndex[r]] };
				g.wedges.push_back(members[i]);
				g.normalLabel = std::min(g.normalLabel, _wedges[members[i]].normalLabel);
				if (_wedges[members[i]].locked && !g.fixed)
				{
					g.fixed = true;
					g.fixedWedge = members[i];
				}
			}
		}

		[[nodiscard]] bool FlipsTriangles(const uint32_t a, const uint32_t b, const Vec3& p) const
		{
			for (const uint32_t pos : { a, b })
			{
				for (const uint32_t t : _positions[pos].tris)
				{
					const Triangle& tri{ _triangles[t] };
					if (!tri.alive)
					{
						continue;
					}
					std::array<Vec3, 3> before{};
					std::array<Vec3, 3> after{};
					bool hasA{ false }, hasB{ false };
					for (uint32_t k = 0; k < 3; ++k)
					{
						const uint32_t q{ _wedgePos[Root(tri.w[k])] };
						before[k] = _positions[q].p;
						after[k] = (q == a || q == b) ? p : _positions[q].p;
						hasA |= q == a;
						hasB |= q == b;
					}
					if (hasA && hasB)
					{
						continue;
					}
					const Vec3 n0{ Cross3(Sub3(before[1], before[0]), Sub3(before[2], before[0])) };
					const Vec3 n1{ Cross3(Sub3(after[1], after[0]), Sub3(after[2], after[0])) };
					const double l0{ Dot3(n0, n0) };
					const double l1{ Dot3(n1, n1) };
					const double dot{ Dot3(n0, n1) };
					if (!(l1 > kDegenerateAreaRatioSq * l0) || dot <= 0.0 || dot <= _maxNormalDeviationCos * std::sqrt(l0 * l1))
					{
						return true;
					}
				}
			}
			return false;
		}

		// 消える三角形の第 3 頂点が他に三角形を持たない = 部品が消える縮約はしない(部品の削除は呼び出し側の prune)。
		[[nodiscard]] bool RemovesLastTriangle(const uint32_t a, const uint32_t b) const
		{
			for (const uint32_t t : _positions[a].tris)
			{
				const Triangle& tri{ _triangles[t] };
				if (!tri.alive)
				{
					continue;
				}
				uint32_t third{ UINT32_MAX };
				bool hasB{ false };
				for (const uint32_t w : tri.w)
				{
					const uint32_t pos{ _wedgePos[Root(w)] };
					if (pos == b)
					{
						hasB = true;
					}
					else if (pos != a)
					{
						third = pos;
					}
				}
				if (!hasB || third == UINT32_MAX)
				{
					continue;
				}
				bool keepsOne{ false };
				for (const uint32_t u : _positions[third].tris)
				{
					if (!_triangles[u].alive || u == t)
					{
						continue;
					}
					bool ua{ false }, ub{ false };
					for (const uint32_t w : _triangles[u].w)
					{
						const uint32_t pos{ _wedgePos[Root(w)] };
						ua |= pos == a;
						ub |= pos == b;
					}
					if (!(ua && ub))
					{
						keepsOne = true;
						break;
					}
				}
				if (!keepsOne)
				{
					return true;
				}
			}
			return false;
		}

		// 消える三角形の第 3 頂点のうち、固定(Lock)されていて縮約の後に三角形を 1 枚も持たなくなるものがあるか(部品を消すと固定の頂点が出力から消える)。
		[[nodiscard]] bool LosesLockedVertex(const uint32_t a, const uint32_t b) const
		{
			// 縮約の両端のどちらかが固定で、a と b の三角形が全部消える(残る位置が三角形を失う)とき。
			if (_positions[a].locked || _positions[b].locked)
			{
				bool keepsOne{ false };
				for (const uint32_t pos : { a, b })
				{
					for (const uint32_t t : _positions[pos].tris)
					{
						if (!_triangles[t].alive)
						{
							continue;
						}
						bool ua{ false }, ub{ false };
						for (const uint32_t w : _triangles[t].w)
						{
							const uint32_t q{ _wedgePos[Root(w)] };
							ua |= q == a;
							ub |= q == b;
						}
						keepsOne |= !(ua && ub);
					}
				}
				if (!keepsOne)
				{
					return true;
				}
			}
			for (const uint32_t t : _positions[a].tris)
			{
				const Triangle& tri{ _triangles[t] };
				if (!tri.alive)
				{
					continue;
				}
				uint32_t third{ UINT32_MAX };
				bool hasB{ false };
				for (const uint32_t w : tri.w)
				{
					const uint32_t pos{ _wedgePos[Root(w)] };
					if (pos == b)
					{
						hasB = true;
					}
					else if (pos != a)
					{
						third = pos;
					}
				}
				if (!hasB || third == UINT32_MAX || !_positions[third].locked)
				{
					continue;
				}
				bool keepsOne{ false };
				for (const uint32_t u : _positions[third].tris)
				{
					if (!_triangles[u].alive || u == t)
					{
						continue;
					}
					bool ua{ false }, ub{ false };
					for (const uint32_t w : _triangles[u].w)
					{
						const uint32_t pos{ _wedgePos[Root(w)] };
						ua |= pos == a;
						ub |= pos == b;
					}
					if (!(ua && ub))
					{
						keepsOne = true;
						break;
					}
				}
				if (!keepsOne)
				{
					return true;
				}
			}
			return false;
		}

		// 消える三角形が固定同士の辺を持ち、その辺を覆う三角形が残らない縮約はしない(グループの外周を失うとひび割れる)。
		[[nodiscard]] bool LosesLockedEdge(const uint32_t a, const uint32_t b) const
		{
			for (const uint32_t t : _positions[a].tris)
			{
				const Triangle& tri{ _triangles[t] };
				if (!tri.alive)
				{
					continue;
				}
				std::array<uint32_t, 3> q{};
				bool hasB{ false };
				for (uint32_t k = 0; k < 3; ++k)
				{
					q[k] = _wedgePos[Root(tri.w[k])];
					hasB |= q[k] == b;
				}
				if (!hasB)
				{
					continue;
				}
				for (uint32_t k = 0; k < 3; ++k)
				{
					const uint32_t e0{ q[k] }, e1{ q[(k + 1) % 3] };
					if (!_positions[e0].locked || !_positions[e1].locked)
					{
						continue;
					}
					const uint32_t third{ (e0 == a || e0 == b) ? e1 : e0 };
					bool covered{ false };
					for (const uint32_t pos : { a, b })
					{
						for (const uint32_t u : _positions[pos].tris)
						{
							const Triangle& other{ _triangles[u] };
							if (!other.alive || u == t)
							{
								continue;
							}
							bool ua{ false }, ub{ false }, uThird{ false };
							for (const uint32_t w : other.w)
							{
								const uint32_t p{ _wedgePos[Root(w)] };
								ua |= p == a;
								ub |= p == b;
								uThird |= p == third;
							}
							if (uThird && (ua || ub) && !(ua && ub))
							{
								covered = true;
								break;
							}
						}
						if (covered)
						{
							break;
						}
					}
					if (!covered)
					{
						return true;
					}
				}
			}
			return false;
		}

		// リンク条件(Dey ら 1999): a と b の共通の隣が消える三角形の第 3 頂点だけなら、縮約は位相を保つ。
		[[nodiscard]] bool ViolatesLinkCondition(const uint32_t a, const uint32_t b) const
		{
			// 共通の隣 = 隣の位置の一覧(NeighboursOf。位置ごとのキャッシュ)の積。a は a の隣に、b は b の隣に入らないので、積に a・b は現れない
			// (相手を除いてから積を取るのと同じ集合)。作業用の配列は使い回す(clear は容量を保つ)。
			std::vector<uint32_t>& thirds{ _scratchThirds };
			thirds.clear();
			for (const uint32_t t : _positions[a].tris)
			{
				const Triangle& tri{ _triangles[t] };
				if (!tri.alive)
				{
					continue;
				}
				std::array<uint32_t, 3> q{};
				bool hasB{ false };
				for (uint32_t k = 0; k < 3; ++k)
				{
					q[k] = _wedgePos[Root(tri.w[k])];
					hasB |= q[k] == b;
				}
				if (!hasB)
				{
					continue;
				}
				for (const uint32_t other : q)
				{
					if (other != a && other != b)
					{
						thirds.push_back(other);
					}
				}
			}
			std::sort(thirds.begin(), thirds.end());
			thirds.erase(std::unique(thirds.begin(), thirds.end()), thirds.end());
			const std::vector<uint32_t>& neighboursA{ NeighboursOf(a) };
			const std::vector<uint32_t>& neighboursB{ NeighboursOf(b) };
			std::vector<uint32_t>& common{ _scratchCommon };
			common.clear();
			std::set_intersection(neighboursA.begin(), neighboursA.end(), neighboursB.begin(), neighboursB.end(), std::back_inserter(common));
			return common != thirds;
		}

		// a を含む辺でつながった部品が kMaxRemovableComponentTriangles 枚以下で、固定の位置に触れなければ、部品ごと消す計画を作る。
		// 費用 = 面積 × 半径²(部品の消失 = 半径を形の誤差の下限にする。PruneFreeComponents と同じ考え方)。
		[[nodiscard]] bool PlanComponentRemoval(const uint32_t a, CollapsePlan& plan) const
		{
			std::vector<uint32_t> component{};
			std::vector<uint32_t> stack{};
			for (const uint32_t t : _positions[a].tris)
			{
				if (_triangles[t].alive)
				{
					stack.push_back(t);
					break;
				}
			}
			while (!stack.empty())
			{
				const uint32_t t{ stack.back() };
				stack.pop_back();
				if (std::find(component.begin(), component.end(), t) != component.end())
				{
					continue;
				}
				component.push_back(t);
				if (component.size() > kMaxRemovableComponentTriangles)
				{
					return false;
				}
				std::array<uint32_t, 3> q{};
				for (uint32_t k = 0; k < 3; ++k)
				{
					q[k] = _wedgePos[Root(_triangles[t].w[k])];
					if (_positions[q[k]].locked)
					{
						return false;
					}
				}
				for (uint32_t k = 0; k < 3; ++k)
				{
					const uint32_t e0{ q[k] }, e1{ q[(k + 1) % 3] };
					for (const uint32_t u : _positions[e0].tris)
					{
						if (!_triangles[u].alive || u == t)
						{
							continue;
						}
						bool has1{ false };
						for (const uint32_t w : _triangles[u].w)
						{
							has1 |= _wedgePos[Root(w)] == e1;
						}
						if (has1)
						{
							stack.push_back(u);
						}
					}
				}
			}
			if (component.empty())
			{
				return false;
			}
			// 部品は a の三角形のどれかから辺でつながる範囲。a の他の三角形が別の部品なら消さない(a を含む部品全体ではない)。
			for (const uint32_t t : _positions[a].tris)
			{
				if (_triangles[t].alive && std::find(component.begin(), component.end(), t) == component.end())
				{
					return false;
				}
			}
			std::vector<Vec3> points{};
			double area{ 0.0 };
			for (const uint32_t t : component)
			{
				std::array<Vec3, 3> v{};
				for (uint32_t k = 0; k < 3; ++k)
				{
					v[k] = _positions[_wedgePos[Root(_triangles[t].w[k])]].p;
				}
				const Vec3 n{ Cross3(Sub3(v[1], v[0]), Sub3(v[2], v[0])) };
				area += 0.5 * std::sqrt(Dot3(n, n));
				points.insert(points.end(), v.begin(), v.end());
			}
			Vec3 center{};
			for (const Vec3& p : points)
			{
				for (uint32_t i = 0; i < 3; ++i)
				{
					center[i] += p[i] / static_cast<double>(points.size());
				}
			}
			double radius2{ 0.0 };
			for (const Vec3& p : points)
			{
				const Vec3 d{ Sub3(p, center) };
				radius2 = std::max(radius2, Dot3(d, d));
			}
			std::sort(component.begin(), component.end());
			plan = CollapsePlan{};
			plan.removeTriangles = std::move(component);
			plan.p = _positions[a].p;
			plan.cost = area * radius2;
			if (_settings.normalizedPriority && area > 0.0)
			{
				plan.cost = radius2;
			}
			plan.shape2 = radius2;
			plan.total2 = radius2;
			plan.removed2 = radius2;
			plan.valid = true;
			return true;
		}

		// 縮約で消える三角形(a と b を持つ)の面積の和と、その頂点の重心からの最大距離の 2 乗。
		void RemovedTriangleExtent(const uint32_t a, const uint32_t b, double& outArea, double& outRadius2) const
		{
			std::vector<Vec3> points{};
			outArea = 0.0;
			for (const uint32_t t : _positions[a].tris)
			{
				const Triangle& tri{ _triangles[t] };
				if (!tri.alive)
				{
					continue;
				}
				std::array<Vec3, 3> v{};
				bool hasB{ false };
				for (uint32_t k = 0; k < 3; ++k)
				{
					const uint32_t q{ _wedgePos[Root(tri.w[k])] };
					v[k] = _positions[q].p;
					hasB |= q == b;
				}
				if (!hasB)
				{
					continue;
				}
				const Vec3 n{ Cross3(Sub3(v[1], v[0]), Sub3(v[2], v[0])) };
				outArea += 0.5 * std::sqrt(Dot3(n, n));
				points.insert(points.end(), v.begin(), v.end());
			}
			Vec3 center{};
			for (const Vec3& q : points)
			{
				for (uint32_t i = 0; i < 3; ++i)
				{
					center[i] += q[i] / static_cast<double>(points.size());
				}
			}
			outRadius2 = 0.0;
			for (const Vec3& q : points)
			{
				const Vec3 d{ Sub3(q, center) };
				outRadius2 = std::max(outRadius2, Dot3(d, d));
			}
		}

		// 法線の印が同じ組の法線を、組の面積(α)で重み付けた平均にそろえる(位置を固定したときの共有変数の最適解。固定の組があればその法線)。
		void ShareNormals(const std::vector<WedgeQuadric>& quadrics, CollapsePlan& trial) const
		{
			for (uint32_t g = 0; g < trial.groups.size(); ++g)
			{
				const uint32_t label{ trial.groups[g].normalLabel };
				bool first{ true };
				for (uint32_t h = 0; h < g; ++h)
				{
					first &= trial.groups[h].normalLabel != label;
				}
				if (!first)
				{
					continue;
				}
				Vec3 sum{};
				double weight{ 0.0 };
				const Vec3* fixedNormal{ nullptr };
				Vec3 fixedValue{};
				uint32_t members{ 0 };
				for (uint32_t h = g; h < trial.groups.size(); ++h)
				{
					const CollapsePlan::Group& group{ trial.groups[h] };
					if (group.normalLabel != label)
					{
						continue;
					}
					++members;
					if (group.fixed && fixedNormal == nullptr)
					{
						fixedValue = { group.s[0], group.s[1], group.s[2] };
						fixedNormal = &fixedValue;
					}
					for (uint32_t i = 0; i < 3; ++i)
					{
						sum[i] += quadrics[h].alpha * group.s[i];
					}
					weight += quadrics[h].alpha;
				}
				if (members < 2 || (fixedNormal == nullptr && !(weight > 0.0)))
				{
					continue;
				}
				const Vec3 shared{ fixedNormal != nullptr ? *fixedNormal : Vec3{ sum[0] / weight, sum[1] / weight, sum[2] / weight } };
				for (uint32_t h = g; h < trial.groups.size(); ++h)
				{
					CollapsePlan::Group& group{ trial.groups[h] };
					if (group.normalLabel != label || group.fixed)
					{
						continue;
					}
					if (group.s[0] != shared[0] || group.s[1] != shared[1] || group.s[2] != shared[2])
					{
						group.unchanged = false;
					}
					for (uint32_t i = 0; i < 3; ++i)
					{
						group.s[i] = shared[i];
					}
				}
			}
		}

		// 今の三角形での辺 (a, b) の種類。
		[[nodiscard]] EdgeKind ClassifyEdge(const uint32_t a, const uint32_t b) const
		{
			uint32_t count{ 0 };
			std::array<uint32_t, 2> tris{};
			for (const uint32_t t : _positions[a].tris)
			{
				if (!_triangles[t].alive)
				{
					continue;
				}
				bool hasB{ false };
				for (const uint32_t w : _triangles[t].w)
				{
					hasB |= _wedgePos[Root(w)] == b;
				}
				if (hasB)
				{
					if (count < 2)
					{
						tris[count] = t;
					}
					++count;
				}
			}
			if (count == 1)
			{
				return EdgeKind::Open;
			}
			if (count != 2)
			{
				return EdgeKind::Complex;
			}
			const auto rootAt = [&](const uint32_t t, const uint32_t pos)
			{
				for (const uint32_t w : _triangles[t].w)
				{
					const uint32_t r{ Root(w) };
					if (_wedgePos[r] == pos)
					{
						return r;
					}
				}
				return UINT32_MAX;
			};
			return (SameAttributes(rootAt(tris[0], a), rootAt(tris[1], a)) && SameAttributes(rootAt(tris[0], b), rootAt(tris[1], b)))
				? EdgeKind::Interior : EdgeKind::Seam;
		}

		// 位置 pos に触れる開いた縁・不連続線の辺の数(今の三角形で)。§112.6: 位置ごとにキャッシュし、縮約で変わった輪の位置だけ無効にする
		// (InvalidateBoundaryAround)。結果は計算し直したものと同じ。
		[[nodiscard]] BoundaryCounts CountBoundaryEdges(const uint32_t pos) const
		{
			if (_boundaryCacheValid.size() != _positions.size())
			{
				_boundaryCacheValid.assign(_positions.size(), 0);
				_boundaryCache.assign(_positions.size(), BoundaryCounts{});
			}
			if (_boundaryCacheValid[pos])
			{
				return _boundaryCache[pos];
			}
			const BoundaryCounts counts{ ComputeBoundaryEdges(pos) };
			_boundaryCache[pos] = counts;
			_boundaryCacheValid[pos] = 1;
			return counts;
		}

		// 縮約で三角形が変わった位置(kept とその輪)の縁の数のキャッシュを捨てる。
		void InvalidateBoundaryAround(const uint32_t pos)
		{
			// 縁の数と隣の位置(NeighboursOf)の 2 つのキャッシュを同じ範囲で捨てる。死んだ三角形も回す(消えた三角形の第 3 頂点は隣を失っている)。
			const bool boundary{ !_boundaryCacheValid.empty() };
			const bool neighbour{ !_neighbourCacheValid.empty() };
			if (!boundary && !neighbour)
			{
				return;
			}
			const auto invalidate = [&](const uint32_t q)
			{
				if (boundary)
				{
					_boundaryCacheValid[q] = 0;
				}
				if (neighbour)
				{
					_neighbourCacheValid[q] = 0;
				}
			};
			invalidate(pos);
			for (const uint32_t t : _positions[pos].tris)
			{
				for (const uint32_t w : _triangles[t].w)
				{
					invalidate(_wedgePos[Root(w)]);
				}
			}
		}

		[[nodiscard]] BoundaryCounts ComputeBoundaryEdges(const uint32_t pos) const
		{
			const std::vector<uint32_t>& neighbours{ NeighboursOf(pos) };
			BoundaryCounts counts{};
			for (const uint32_t other : neighbours)
			{
				const EdgeKind kind{ ClassifyEdge(pos, other) };
				counts.open += kind == EdgeKind::Open ? 1u : 0u;
				counts.seam += (kind == EdgeKind::Seam || kind == EdgeKind::Complex) ? 1u : 0u;
			}
			return counts;
		}

		// 組の二次形式の和(縮約の評価と併合で使う)。
		[[nodiscard]] WedgeQuadric GroupQuadric(const CollapsePlan::Group& g) const
		{
			WedgeQuadric sum{};
			for (const uint32_t w : g.wedges)
			{
				sum.Add(_wedges[w].q, _m);
			}
			return sum;
		}

		// 位置 p で組の属性を解く: s_j = −(b2_j + B_jᵀ p) / α(色は 0..1 に切る)。
		void SolveAttributes(const WedgeQuadric& q, const Vec3& p, CollapsePlan::Group& g) const
		{
			if (g.fixed)
			{
				g.s = _wedges[g.fixedWedge].s;
				return;
			}
			if (g.unchanged || !(q.alpha > 0.0))
			{
				g.s = _wedges[g.wedges[0]].s;
				return;
			}
			for (uint32_t j = 0; j < _m; ++j)
			{
				g.s[j] = -(q.b2Raw[j] + Dot3(q.bRaw[j], p)) / q.alpha;
			}
			if (!_settings.solveNormals)
			{
				// 法線は解き直さず、組のウェッジのうち位置 p に最も近いものの値(端点へ潰すときはその端点の法線)。
				uint32_t nearest{ g.wedges[0] };
				double best{ DBL_MAX };
				for (const uint32_t w : g.wedges)
				{
					const Vec3 d{ Sub3(_positions[_wedgePos[w]].p, p) };
					const double d2{ Dot3(d, d) };
					if (d2 < best)
					{
						best = d2;
						nearest = w;
					}
				}
				for (uint32_t j = 0; j < 3; ++j)
				{
					g.s[j] = _wedges[nearest].s[j];
				}
			}
			if (_settings.lerpUvs && _m >= 5)
			{
				// UV0(s[3..4])を、組のウェッジが乗る 2 つの位置の間で p の射影の係数で線形補間する(1 つの位置だけならその UV)。
				const uint32_t first{ g.wedges[0] };
				uint32_t second{ UINT32_MAX };
				for (const uint32_t w : g.wedges)
				{
					if (_wedgePos[w] != _wedgePos[first])
					{
						second = w;
						break;
					}
				}
				if (second == UINT32_MAX)
				{
					g.s[3] = _wedges[first].s[3];
					g.s[4] = _wedges[first].s[4];
				}
				else
				{
					const Vec3 pa{ _positions[_wedgePos[first]].p };
					const Vec3 ab{ Sub3(_positions[_wedgePos[second]].p, pa) };
					const double length2{ Dot3(ab, ab) };
					const double t{ length2 > 0.0 ? std::clamp(Dot3(Sub3(p, pa), ab) / length2, 0.0, 1.0) : 0.0 };
					g.s[3] = _wedges[first].s[3] + t * (_wedges[second].s[3] - _wedges[first].s[3]);
					g.s[4] = _wedges[first].s[4] + t * (_wedges[second].s[4] - _wedges[first].s[4]);
				}
			}
			if (_hasColor)
			{
				for (uint32_t j = 5; j < 9; ++j)
				{
					g.s[j] = std::clamp(g.s[j], 0.0, 1.0);
				}
			}
		}

		// 組の二次形式の値(位置 + 重み付き属性。面積で重み付けした生の値)。
		[[nodiscard]] double EvaluateGroup(const WedgeQuadric& q, const Vec3& p, const std::array<double, kMaxAttributes>& s) const
		{
			double value{ Dot3(p, MulMat(q.c, p)) + 2.0 * Dot3(q.b1, p) + q.c0 };
			for (uint32_t j = 0; j < _m; ++j)
			{
				value += _weights2[j] * (q.alpha * s[j] * s[j] + 2.0 * s[j] * Dot3(q.bRaw[j], p) + 2.0 * q.b2Raw[j] * s[j]);
			}
			return value;
		}

		// 位置の最適解: K p = −r を、固有値の小さい方向を捨てた擬似逆行列で中点 x0 のまわりに解き、体積の拘束 gᵀ p + d = 0 を足す。
		[[nodiscard]] Vec3 SolvePosition(const Mat3& k, const Vec3& r, const Vec3& x0, const bool volume, const Vec3& g, const double d) const
		{
			Vec3 values{};
			Mat3 vectors{};
			SymmetricEigen(k, values, vectors);
			const double maxValue{ std::max({ values[0], values[1], values[2] }) };
			if (!(maxValue > 0.0))
			{
				return x0;
			}
			const Vec3 kx0{ MulMat(k, x0) };
			const Vec3 rhs{ -r[0] - kx0[0], -r[1] - kx0[1], -r[2] - kx0[2] };
			Vec3 p{ x0 };
			Vec3 v{}; // K⁺ g
			Vec3 gNull{ g }; // g の、解いた方向に直交する成分
			for (uint32_t i = 0; i < 3; ++i)
			{
				if (!(values[i] > kSingularEigenRatio * maxValue))
				{
					continue;
				}
				const Vec3 u{ vectors[i], vectors[3 + i], vectors[6 + i] };
				const double ur{ Dot3(u, rhs) / values[i] };
				const double ug{ Dot3(u, g) };
				for (uint32_t c = 0; c < 3; ++c)
				{
					p[c] += u[c] * ur;
					v[c] += u[c] * ug / values[i];
					gNull[c] -= u[c] * ug;
				}
			}
			if (!volume)
			{
				return p;
			}
			const double violation{ Dot3(g, p) + d };
			const double gg{ Dot3(g, g) };
			const double nullSq{ Dot3(gNull, gNull) };
			if (nullSq > 1.0e-6 * gg)
			{
				// 拘束の方向に二次形式が効かない成分がある = その方向へ動かせば費用はほぼ変わらない。
				for (uint32_t c = 0; c < 3; ++c)
				{
					p[c] -= violation / nullSq * gNull[c];
				}
				return p;
			}
			const double gv{ Dot3(g, v) };
			if (gv > 0.0)
			{
				for (uint32_t c = 0; c < 3; ++c)
				{
					p[c] -= violation / gv * v[c];
				}
			}
			return p;
		}

		void EvaluateCollapse(const uint32_t a, const uint32_t b, CollapsePlan& plan) const
		{
			plan.groups.clear(); // 使い回しの入れ物の容量を保ったまま空にする(CollapsePlan{} の代入だと容量を捨てる)
			plan.removeTriangles.clear();
			plan.p = Vec3{};
			plan.cost = plan.shape2 = plan.attribute2 = plan.total2 = plan.removed2 = 0.0;
			plan.valid = false;
			const PlatformInstant phase0{ PlatformInstant::Now() }; // §112.5 の内訳(早期 return の分は数えない)
			const Position& pa{ _positions[a] };
			const Position& pb{ _positions[b] };
			if (pa.locked && pb.locked)
			{
				_lastReject = kRejectLocked;
				return;
			}
			if (_linkCondition && ViolatesLinkCondition(a, b))
			{
				// リンク条件で潰せない小さな閉じた部品(四面体まで簡約された箱など)は、部品ごと消す計画にする(allowPartRemoval)。
				// 部品 = 辺でつながった三角形。固定(Lock)の位置に触れる部品は消さない(隣のグループと共有する辺を失うとひび割れる)。
				if (_settings.allowPartRemoval && PlanComponentRemoval(a, plan))
				{
					return;
				}
				_lastReject = kRejectLink;
				return;
			}
			if (LosesLockedEdge(a, b))
			{
				_lastReject = kRejectLockedEdge;
				return;
			}
			_lastReject = kRejectPlacement;
			// 消える三角形の第 3 頂点が三角形を失う(= 小さな部品や耳の三角形が消える)縮約: allowPartRemoval なら、消える三角形の頂点の
			// 重心からの最大距離(半径)を形の誤差の下限にし、面積 × 半径² を費用に足す(小さな部品から順に、他の縮約と同じ列で消える)。
			double removedRadius2{ 0.0 };
			double removedArea{ 0.0 };
			if (LosesLockedVertex(a, b))
			{
				_lastReject = kRejectPlacement;
				return; // 固定の頂点(端点か消える三角形の第 3 頂点)が三角形を失って出力から消える
			}
			if (RemovesLastTriangle(a, b))
			{
				if (!_settings.allowPartRemoval)
				{
					return;
				}
				RemovedTriangleExtent(a, b, removedArea, removedRadius2);
			}
			_profilePhase[0] += phase0.ElapsedAsSeconds();
			const PlatformInstant phase1{ PlatformInstant::Now() };
			CollapsePlan& base{ _scratchBase }; // 使い回し(評価ごとの確保を避ける)。BuildGroups が組を積む前に、作りたての計画と同じ中身に戻す
			base.groups.clear();
			base.removeTriangles.clear();
			base.p = Vec3{};
			base.cost = base.shape2 = base.attribute2 = base.total2 = base.removed2 = 0.0;
			base.valid = false;
			BuildGroups(a, b, base);
			if (base.groups.empty())
			{
				return;
			}
			std::vector<WedgeQuadric>& quadrics{ _scratchQuadrics }; // §112.5: 使い回し(WedgeQuadric は大きいので確保が目立つ)
			quadrics.resize(base.groups.size());
			for (uint32_t g = 0; g < base.groups.size(); ++g)
			{
				quadrics[g] = GroupQuadric(base.groups[g]);
			}
			_profilePhase[1] += phase1.ElapsedAsSeconds();
			const PlatformInstant phase2{ PlatformInstant::Now() };
			// 端点の候補: 動けない側(Lock)・開いた縁の上で縁に沿わない側は動かさない(開いた縁は縁の辺に沿ってだけ潰す)。
			// 不連続線(継ぎ目・硬いエッジ)は端点の候補では固定しない(またいだ分は属性と拘束の二次形式の費用に入る)。
			const EdgeKind edgeKind{ ClassifyEdge(a, b) };
			const BoundaryCounts countA{ CountBoundaryEdges(a) };
			const BoundaryCounts countB{ CountBoundaryEdges(b) };
			// Protect(meshopt_SimplifyVertex_Protect。§97): 不連続線の上の位置は、その線に沿った辺(Seam)でだけ端点へ動く。開いた縁と重なる端は動かない。
			// 線の上でなければ効かない(meshoptimizer の Permissive + Protect と同じ: 継ぎ目をまたぐ縮約だけを頂点ごとに禁じる)。
			const bool aProtected{ pa.protect && countA.seam > 0 };
			const bool bProtected{ pb.protect && countB.seam > 0 };
			const bool aMayMove{ !pa.locked && (countA.open == 0 || edgeKind == EdgeKind::Open)
				&& (!aProtected || (edgeKind == EdgeKind::Seam && countA.open == 0)) };
			const bool bMayMove{ !pb.locked && (countB.open == 0 || edgeKind == EdgeKind::Open)
				&& (!bProtected || (edgeKind == EdgeKind::Seam && countB.open == 0)) };
			std::vector<Vec3>& candidates{ _scratchCandidates }; // §112.5: 使い回し
			candidates.clear();
			if (bMayMove)
			{
				candidates.push_back(pa.p); // b が a へ
			}
			if (aMayMove)
			{
				candidates.push_back(pb.p); // a が b へ
			}
			// 最適な位置の候補(HoppeSimplifySettings::optimalPlacement): 両端が動けて、開いた縁・不連続線の上の端点は「その線に沿った辺」で
			// しかも線の分岐(線の辺が 3 本以上)でないときだけ。満たさなければ端点の候補だけ。
			const auto lineEndpointOk = [&](const BoundaryCounts& count)
			{
				if (count.open == 0 && count.seam == 0)
				{
					return true;
				}
				const bool alongLine{ (count.open > 0 && edgeKind == EdgeKind::Open) || (count.open == 0 && edgeKind == EdgeKind::Seam) };
				return alongLine && count.open + count.seam <= 2;
			};
			const bool lineA{ lineEndpointOk(countA) };
			const bool lineB{ lineEndpointOk(countB) };
			_lastGate = (pa.locked ? 1u : 0u) | (pb.locked ? 2u : 0u) | (aProtected ? 4u : 0u) | (bProtected ? 8u : 0u) | (lineA ? 0u : 16u) | (lineB ? 0u : 32u)
				| (_settings.optimalPlacement ? 0u : 512u);
			_lastOptimalCost = -1.0;
			size_t optimalIndex{ SIZE_MAX };
			// §115.3: 線から線へ渡る辺(両端が不連続線の上・辺はどの線にも沿わない = 帯の幅方向)だけ最適解を許す版(HOL2)。
			const bool betweenLines{ countA.seam + countA.open > 0 && countB.seam + countB.open > 0 && edgeKind == EdgeKind::Interior };
			const bool acrossOk{ _settings.optimalAcrossLines && (!_settings.optimalAcrossLinesOnlyBetweenLines || betweenLines) };
			// 体積の拘束(Hoppe 1999 §6.2 / Lindstrom & Turk 1998): a・b に触れる三角形 f について Σ N_f·(p − v_f) = 0(N_f = 2A n)。
			// 最適解の拘束(preserveVolume)と、候補の縮む側の判定(shrinkGuard。§116.16)の両方で使うので、最適解を試さないときも数える。
			Vec3 volumeG{};
			double volumeD{ 0.0 };
			Vec3 boxMin{ DBL_MAX, DBL_MAX, DBL_MAX };
			Vec3 boxMax{ -DBL_MAX, -DBL_MAX, -DBL_MAX };
			for (const uint32_t pos : { a, b })
			{
				for (const uint32_t t : _positions[pos].tris)
				{
					const Triangle& tri{ _triangles[t] };
					if (!tri.alive)
					{
						continue;
					}
					std::array<Vec3, 3> v{};
					bool hasA{ false };
					for (uint32_t c = 0; c < 3; ++c)
					{
						const uint32_t q{ _wedgePos[Root(tri.w[c])] };
						v[c] = _positions[q].p;
						hasA |= q == a;
						for (uint32_t i = 0; i < 3; ++i)
						{
							boxMin[i] = std::min(boxMin[i], v[c][i]);
							boxMax[i] = std::max(boxMax[i], v[c][i]);
						}
					}
					if (pos == b && hasA)
					{
						continue; // a と b の両方に触れる三角形は 1 回だけ数える
					}
					const Vec3 n{ Cross3(Sub3(v[1], v[0]), Sub3(v[2], v[0])) };
					for (uint32_t i = 0; i < 3; ++i)
					{
						volumeG[i] += n[i];
					}
					volumeD -= Dot3(n, v[0]);
				}
			}
			// §116.17(outwardPlacement): 端点 a / b を Σ N_f の向きへ動かして局所の体積の変化を 0 にした位置を候補に足す(縮む端点だけ。端点の近くに留まりつつ
			// 断面の面積を保つ = UE の段 1 の「太らせる」側の動きの試し)。両端が動けて守られていない辺だけ。
			if (_settings.outwardPlacement && aMayMove && bMayMove && !aProtected && !bProtected)
			{
				const double gg{ Dot3(volumeG, volumeG) };
				const Vec3 abOut{ Sub3(pb.p, pa.p) };
				const double outwardTolerance{ std::sqrt(gg) * std::sqrt(Dot3(abOut, abOut)) * 1.0e-3 };
				if (gg > 0.0)
				{
					for (const Vec3& e : { pa.p, pb.p })
					{
						const double dv{ Dot3(volumeG, e) + volumeD };
						if (dv < -outwardTolerance)
						{
							candidates.push_back(Vec3{ e[0] - dv / gg * volumeG[0], e[1] - dv / gg * volumeG[1], e[2] - dv / gg * volumeG[2] });
							++_outwardCandidates;
						}
					}
				}
			}
			if (_settings.optimalPlacement && aMayMove && bMayMove && !aProtected && !bProtected && (acrossOk || (lineA && lineB)))
			{
				// 属性を消去した位置の縮約形 K と r(固定の組は属性を固定値で代入)+ 開いた縁・不連続線の拘束。
				Mat3 k{};
				Vec3 r{};
				for (uint32_t g = 0; g < base.groups.size(); ++g)
				{
					const WedgeQuadric& q{ quadrics[g] };
					for (uint32_t i = 0; i < 9; ++i)
					{
						k[i] += q.c[i];
					}
					for (uint32_t i = 0; i < 3; ++i)
					{
						r[i] += q.b1[i];
					}
					if (base.groups[g].fixed)
					{
						const std::array<double, kMaxAttributes>& s{ _wedges[base.groups[g].fixedWedge].s };
						for (uint32_t j = 0; j < _m; ++j)
						{
							for (uint32_t i = 0; i < 3; ++i)
							{
								r[i] += _weights2[j] * q.bRaw[j][i] * s[j];
							}
						}
					}
					else if (q.alpha > 0.0)
					{
						for (uint32_t j = 0; j < _m; ++j)
						{
							const double f{ _weights2[j] / q.alpha };
							for (uint32_t x = 0; x < 3; ++x)
							{
								for (uint32_t y = 0; y < 3; ++y)
								{
									k[x * 3 + y] -= f * q.bRaw[j][x] * q.bRaw[j][y];
								}
								r[x] -= f * q.bRaw[j][x] * q.b2Raw[j];
							}
						}
					}
				}
				for (const uint32_t pos : { a, b })
				{
					const PlaneQuadric& cq{ _positions[pos].constraint };
					for (uint32_t i = 0; i < 9; ++i)
					{
						k[i] += cq.a[i];
					}
					for (uint32_t i = 0; i < 3; ++i)
					{
						r[i] += cq.b[i];
					}
				}
				const Vec3 mid{ 0.5 * (pa.p[0] + pb.p[0]), 0.5 * (pa.p[1] + pb.p[1]), 0.5 * (pa.p[2] + pb.p[2]) };
				Vec3 optimal{ SolvePosition(k, r, mid, _settings.preserveVolume && !_settings.outwardPlacement, volumeG, volumeD) };
				// §116.17(outwardPlacement): 体積の拘束を不等式 Σ N_f·(p − v_f) ≥ 0 にする = 縮む解にだけ等式を掛け直す。
				if (_settings.outwardPlacement && _settings.preserveVolume && Dot3(volumeG, optimal) + volumeD < 0.0)
				{
					optimal = SolvePosition(k, r, mid, true, volumeG, volumeD);
				}
				const Vec3 ab{ Sub3(pb.p, pa.p) };
				const double margin{ kNeighbourhoodMargin * std::sqrt(Dot3(ab, ab)) };
				bool inside{ std::isfinite(optimal[0]) && std::isfinite(optimal[1]) && std::isfinite(optimal[2]) };
				for (uint32_t i = 0; i < 3 && inside; ++i)
				{
					inside = optimal[i] >= boxMin[i] - margin && optimal[i] <= boxMax[i] + margin;
				}
				// 過大な移動の拒否: 線分 ab から |ab| × kMaxMoveEdgeRatio より離れる解は採らない。
				if (inside)
				{
					const double abLength2{ Dot3(ab, ab) };
					const Vec3 ap{ Sub3(optimal, pa.p) };
					const double t{ abLength2 > 0.0 ? std::clamp(Dot3(ap, ab) / abLength2, 0.0, 1.0) : 0.0 };
					const Vec3 offset{ ap[0] - t * ab[0], ap[1] - t * ab[1], ap[2] - t * ab[2] };
					inside = Dot3(offset, offset) <= kMaxMoveEdgeRatio * kMaxMoveEdgeRatio * abLength2;
				}
				if (inside)
				{
					optimalIndex = candidates.size();
					candidates.push_back(optimal);
				}
				else
				{
					++_rejectedOptimal;
					_lastGate |= 64u;
				}
				candidates.push_back(mid);
			}
			_profilePhase[2] += phase2.ElapsedAsSeconds();
			const PlatformInstant phase3{ PlatformInstant::Now() };
			CollapsePlan& best{ _scratchBest }; // §112.5: 候補ごとの計画の複製を使い回す(代入は容量を保つ。best と trial は swap で入れ替える)
			bool haveBest{ false };
			// §116.16(shrinkGuard): 局所の符号つき体積の変化 Σ N_f·(p − v_f) = volumeG·p + volumeD が −許容 より小さい候補(縮む側)は、縮まない候補が
			// 1 つでもあれば捨てる。許容 = |Σ N_f| × |ab| × 1e-3。全部が縮むなら従来どおり費用で選ぶ(規則で縮約が止まらないようにする)。
			bool shrinkGuardActive{ false };
			double shrinkTolerance{ 0.0 };
			if (_settings.shrinkGuard)
			{
				const Vec3 abEdge{ Sub3(pb.p, pa.p) };
				shrinkTolerance = std::sqrt(Dot3(volumeG, volumeG)) * std::sqrt(Dot3(abEdge, abEdge)) * 1.0e-3;
				for (const Vec3& candidate : candidates)
				{
					shrinkGuardActive |= Dot3(volumeG, candidate) + volumeD >= -shrinkTolerance;
				}
			}
			for (size_t candidateIndex = 0; candidateIndex < candidates.size(); ++candidateIndex)
			{
				const Vec3& p{ candidates[candidateIndex] };
				if (shrinkGuardActive && Dot3(volumeG, p) + volumeD < -shrinkTolerance)
				{
					++_shrinkGuardRejected;
					continue;
				}
				if (FlipsTriangles(a, b, p))
				{
					if (candidateIndex == optimalIndex) { _lastGate |= 128u; }
					continue;
				}
				CollapsePlan& trial{ _scratchTrial };
				trial = base;
				trial.p = p;
				double total{ 0.0 };
				double weight{ 0.0 };
				for (uint32_t g = 0; g < trial.groups.size(); ++g)
				{
					CollapsePlan::Group& group{ trial.groups[g] };
					group.unchanged = !group.fixed && group.wedges.size() == 1 && _positions[_wedgePos[group.wedges[0]]].p == p;
					SolveAttributes(quadrics[g], p, group);
				}
				if (_settings.shareNormals)
				{
					ShareNormals(quadrics, trial);
				}
				for (uint32_t g = 0; g < trial.groups.size(); ++g)
				{
					total += EvaluateGroup(quadrics[g], p, trial.groups[g].s);
					weight += quadrics[g].alpha;
				}
				const double shape{ pa.shape.Evaluate(p) + pb.shape.Evaluate(p) };
				const double constraint{ pa.constraint.Evaluate(p) + pb.constraint.Evaluate(p) };
				trial.cost = std::max(0.0, total) + std::max(0.0, constraint) + removedArea * removedRadius2;
				if (_settings.normalizedPriority && weight > 0.0)
				{
					trial.cost /= weight; // 面積で割った距離の 2 乗(小さな三角形の大きなずれを先に潰さない)
				}
				if (!std::isfinite(trial.cost))
				{
					continue;
				}
				if (candidateIndex == optimalIndex) { _lastOptimalCost = trial.cost; }
				const double area{ weight > 0.0 ? weight : 1.0 };
				// 面内で縁・不連続線がずれても面の二次誤差は 0 になりうる。拘束も同じ面積で割り、形と合計の下限にする。
				// 拘束の重みを含む推定値(距離の上界ではない)。属性の項や面積の分母には足さない。
				// Unweighted(§38)= 拘束の重みの和で割る(縁・継ぎ目の平面からの距離の 2 乗の重み付き平均。重みの倍率を含まない)。
				const double constraintWeight{ pa.constraint.w + pb.constraint.w };
				const double constraint2{ _settings.constraintError == HoppeConstraintError::None ? 0.0
					: _settings.constraintError == HoppeConstraintError::Unweighted ? (constraintWeight > 0.0 ? std::max(0.0, constraint) / constraintWeight : 0.0)
					: std::max(0.0, constraint) / area };
				trial.shape2 = std::max({ std::max(0.0, shape) / area, constraint2, removedRadius2 });
				// §39: 返す誤差の属性の項だけを k 倍する(順位の cost は属性込みのまま)。k = 1 で従来と同じ式。
				const double reportedScale{ std::max(0.0, static_cast<double>(_settings.reportedAttributeScale)) };
				const double reportedTotal{ reportedScale == 1.0 ? total : shape + reportedScale * (total - shape) };
				trial.total2 = std::max(std::max(0.0, reportedTotal) / area, trial.shape2);
				trial.removed2 = removedRadius2;
				trial.attribute2 = std::max(0.0, total - shape) / area;
				if (!haveBest || trial.cost < best.cost)
				{
					std::swap(best, trial);
					haveBest = true;
				}
			}
			_profilePhase[3] += phase3.ElapsedAsSeconds();
			if (!haveBest)
			{
				return;
			}
			if (optimalIndex != SIZE_MAX && _lastOptimalCost >= 0.0 && best.cost < _lastOptimalCost) { _lastGate |= 256u; }
			plan = best; // 複製(plan が使い回しの入れ物なら容量を保つ)。best は次の評価でも使い回す
			plan.valid = true;
		}

		// §115.2(診断): 端点が traceBox の中にある縮約を記録する(適用の直前に呼ぶ = 位置は縮約前)。箱が無効(min > max)なら何もしない。
		void RecordTrace(const uint32_t a, const uint32_t b, const CollapsePlan& plan)
		{
			++_traceOrder;
			const float* lo{ _settings.traceBoxMin };
			const float* hi{ _settings.traceBoxMax };
			if (lo[0] > hi[0] || lo[1] > hi[1] || lo[2] > hi[2])
			{
				return;
			}
			const Vec3& pa{ _positions[a].p };
			const Vec3& pb{ _positions[b].p };
			const auto inside = [&](const Vec3& q) {
				const double x{ q[0] + _center[0] }, y{ q[1] + _center[1] }, z{ q[2] + _center[2] };
				return x >= lo[0] && x <= hi[0] && y >= lo[1] && y <= hi[1] && z >= lo[2] && z <= hi[2];
			};
			if (!inside(pa) && !inside(pb))
			{
				return;
			}
			HoppeCollapseTrace t{};
			t.order = _traceOrder;
			for (uint32_t k = 0; k < 3; ++k)
			{
				// 位置はグループの中心 _center からの相対なので、メッシュ空間へ戻して記録する(箱の判定も同じ)。
				t.a[k] = static_cast<float>(pa[k] + _center[k]);
				t.b[k] = static_cast<float>(pb[k] + _center[k]);
				t.p[k] = static_cast<float>(plan.p[k] + _center[k]);
			}
			t.cost = static_cast<float>(plan.cost);
			t.shape2 = static_cast<float>(plan.shape2);
			t.attribute2 = static_cast<float>(plan.attribute2);
			t.removed2 = static_cast<float>(plan.removed2);
			t.removal = plan.removeTriangles.empty() ? 0u : 1u;
			const auto same = [](const Vec3& x, const Vec3& y) { return std::abs(x[0] - y[0]) + std::abs(x[1] - y[1]) + std::abs(x[2] - y[2]) < 1.0e-9; };
			const Vec3 mid{ 0.5 * (pa[0] + pb[0]), 0.5 * (pa[1] + pb[1]), 0.5 * (pa[2] + pb[2]) };
			t.placement = same(plan.p, pa) ? 1u : same(plan.p, pb) ? 2u : same(plan.p, mid) ? 3u : 0u;
			t.wedgesA = static_cast<uint32_t>(_positions[a].wedges.size());
			t.wedgesB = static_cast<uint32_t>(_positions[b].wedges.size());
			t.optimalGate = _lastGate;
			t.optimalCost = static_cast<float>(_lastOptimalCost);
			_traces.push_back(t);
		}

		void Collapse(const uint32_t a, const uint32_t b, const CollapsePlan& plan)
		{
			if (!plan.removeTriangles.empty())
			{
				// 部品の全頂点(a・b だけでなく)の三角形の一覧を詰め、版を進めて古い候補を捨て、三角形を失った位置は死んだことにする(§97)。
				// 直す前は a・b 以外の頂点の候補が残り、三角形を 1 枚も持たない頂点同士の「縮約」が誤差(二次形式の値)を積んでいた。
				std::vector<uint32_t> touched{ a, b };
				for (const uint32_t t : plan.removeTriangles)
				{
					if (_triangles[t].alive)
					{
						for (const uint32_t w : _triangles[t].w)
						{
							touched.push_back(_wedgePos[Root(w)]);
						}
						_triangles[t].alive = false;
						--_aliveTriangles;
					}
				}
				std::sort(touched.begin(), touched.end());
				touched.erase(std::unique(touched.begin(), touched.end()), touched.end());
				for (const uint32_t pos : touched)
				{
					Position& position{ _positions[pos] };
					position.tris.erase(std::remove_if(position.tris.begin(), position.tris.end(),
						[&](const uint32_t t0) { return !_triangles[t0].alive; }), position.tris.end());
					++position.version;
					if (position.tris.empty())
					{
						position.alive = false;
					}
				}
				// 別の部品とも頂点を共有していて生き残った位置は、候補を積み直す(版を進めたので古い候補は捨てられる)。
				for (const uint32_t pos : touched) { InvalidateBoundaryAround(pos); } // §112.6: 消した三角形に触れた位置の縁の数を捨ててから積み直す
				for (const uint32_t pos : touched)
				{
					if (pos != a && _positions[pos].alive)
					{
						PushCandidatesOf(pos);
					}
				}
				_kept = a;
				return;
			}
			uint32_t kept{ b };
			if (_positions[a].locked)
			{
				kept = a;
			}
			else if (!_positions[b].locked && _positions[a].p == plan.p && _positions[b].p != plan.p)
			{
				kept = a;
			}
			const uint32_t other{ kept == b ? a : b };
			_kept = kept;
			for (const uint32_t t0 : _positions[other].tris)
			{
				Triangle& tri{ _triangles[t0] };
				if (!tri.alive)
				{
					continue;
				}
				bool hasA{ false }, hasB{ false };
				for (const uint32_t w : tri.w)
				{
					const uint32_t pos{ _wedgePos[Root(w)] };
					hasA |= pos == a;
					hasB |= pos == b;
				}
				if (hasA && hasB)
				{
					tri.alive = false;
					--_aliveTriangles;
					// 消える三角形の第 3 頂点は a・b を隣から失う。この三角形は下で kept の一覧から外れるので、後の InvalidateBoundaryAround(kept) は
					// 第 3 頂点が kept と他の三角形でつながっていないとき(耳の三角形)に届かない。隣の位置のキャッシュはここで捨てる。
					if (!_neighbourCacheValid.empty())
					{
						for (const uint32_t w : tri.w)
						{
							_neighbourCacheValid[_wedgePos[Root(w)]] = 0;
						}
					}
				}
			}
			for (const CollapsePlan::Group& g : plan.groups)
			{
				uint32_t rep{ g.fixed ? g.fixedWedge : g.wedges[0] };
				if (!g.fixed)
				{
					for (const uint32_t w : g.wedges)
					{
						if (_wedgePos[w] == kept)
						{
							rep = w;
							break;
						}
					}
				}
				WedgeQuadric sum{};
				for (const uint32_t w : g.wedges)
				{
					sum.Add(_wedges[w].q, _m);
				}
				Wedge& wedge{ _wedges[rep] };
				wedge.q = sum;
				wedge.normalLabel = g.normalLabel;
				if (!g.fixed && !g.unchanged)
				{
					bool changed{ false };
					for (uint32_t j = 0; j < _m; ++j)
					{
						changed |= wedge.s[j] != g.s[j];
						wedge.s[j] = g.s[j];
					}
					wedge.modified |= changed;
				}
				for (const uint32_t w : g.wedges)
				{
					if (w != rep)
					{
						_wedges[w].remap = rep;
						_wedgeRemap[w] = rep;
					}
				}
				if (wedge.pos != kept)
				{
					wedge.pos = kept;
					_wedgePos[rep] = kept;
					wedge.modified = true;
					_positions[kept].wedges.push_back(rep);
				}
			}
			Position& keptPos{ _positions[kept] };
			Position& otherPos{ _positions[other] };
			if (keptPos.p != plan.p)
			{
				keptPos.p = plan.p;
				for (const uint32_t w : keptPos.wedges)
				{
					if (_wedgeRemap[w] == w)
					{
						_wedges[w].modified = true;
					}
				}
			}
			keptPos.shape.Add(otherPos.shape);
			keptPos.constraint.Add(otherPos.constraint);
			keptPos.locked = keptPos.locked || otherPos.locked;
			keptPos.protect = keptPos.protect || otherPos.protect;
			keptPos.boundary = keptPos.boundary || otherPos.boundary;
			for (const uint32_t t0 : otherPos.tris)
			{
				if (_triangles[t0].alive)
				{
					keptPos.tris.push_back(t0);
				}
			}
			otherPos.alive = false;
			otherPos.tris.clear();
			otherPos.wedges.clear();
			++keptPos.version;
			keptPos.wedges.erase(std::remove_if(keptPos.wedges.begin(), keptPos.wedges.end(),
				[&](const uint32_t w) { return _wedgeRemap[w] != w; }), keptPos.wedges.end());
			keptPos.tris.erase(std::remove_if(keptPos.tris.begin(), keptPos.tris.end(),
				[&](const uint32_t t0) { return !_triangles[t0].alive; }), keptPos.tris.end());
			std::sort(keptPos.tris.begin(), keptPos.tris.end());
			keptPos.tris.erase(std::unique(keptPos.tris.begin(), keptPos.tris.end()), keptPos.tris.end());
		}

		// 硬いエッジ(HoppeSimplifySettings::hardEdgeDegrees): ウェッジの角を持つ面を、面の法線の向きで貪欲にまとめる(三角形の順。決定的)。
		// 2 つ以上に分かれたら、まとまりごとに「その面の面積加重の法線」を持つ頂点を足す。固定(Lock)のウェッジは分けない。
		void SplitHardEdges(std::vector<uint32_t>& cornerVertex, std::vector<uint32_t>& canonicalOfPos, uint32_t& outSplits)
		{
			const double cosLimit{ std::cos(static_cast<double>(Math::DegreesToRadians(_settings.hardEdgeDegrees))) };
			std::vector<std::vector<std::pair<uint32_t, uint32_t>>> cornersOf(_wedges.size()); // (三角形, 角)
			for (uint32_t t = 0; t < _triangles.size(); ++t)
			{
				if (!_triangles[t].alive)
				{
					continue;
				}
				for (uint32_t k = 0; k < 3; ++k)
				{
					cornersOf[Root(_triangles[t].w[k])].emplace_back(t, k);
				}
			}
			for (uint32_t w = 0; w < _wedges.size(); ++w)
			{
				if (cornersOf[w].size() < 2 || _wedges[w].locked)
				{
					continue;
				}
				Vec3 solved{ _wedges[w].s[0], _wedges[w].s[1], _wedges[w].s[2] };
				const double solvedLength{ std::sqrt(Dot3(solved, solved)) };
				if (solvedLength > 1.0e-12)
				{
					for (double& v : solved)
					{
						v /= solvedLength;
					}
				}
				std::vector<Vec3> faceNormals{}; // 2A n
				bool deviates{ false };
				for (const auto& [t, k] : cornersOf[w])
				{
					const Triangle& tri{ _triangles[t] };
					const Vec3& p0{ _positions[_wedgePos[Root(tri.w[0])]].p };
					const Vec3& p1{ _positions[_wedgePos[Root(tri.w[1])]].p };
					const Vec3& p2{ _positions[_wedgePos[Root(tri.w[2])]].p };
					const Vec3 n{ Cross3(Sub3(p1, p0), Sub3(p2, p0)) };
					faceNormals.push_back(n);
					const double length{ std::sqrt(Dot3(n, n)) };
					if (length > 0.0 && Dot3(n, solved) < cosLimit * length)
					{
						deviates = true;
					}
				}
				if (!deviates)
				{
					continue;
				}
				std::vector<Vec3> clusterSum{};
				std::vector<uint32_t> clusterOf(faceNormals.size(), 0);
				for (uint32_t f = 0; f < faceNormals.size(); ++f)
				{
					const Vec3& n{ faceNormals[f] };
					const double length{ std::sqrt(Dot3(n, n)) };
					uint32_t chosen{ UINT32_MAX };
					for (uint32_t c = 0; c < clusterSum.size() && length > 0.0; ++c)
					{
						const double sumLength{ std::sqrt(Dot3(clusterSum[c], clusterSum[c])) };
						if (sumLength > 0.0 && Dot3(clusterSum[c], n) >= cosLimit * sumLength * length)
						{
							chosen = c;
							break;
						}
					}
					if (chosen == UINT32_MAX)
					{
						chosen = static_cast<uint32_t>(clusterSum.size());
						clusterSum.push_back(Vec3{});
					}
					for (uint32_t i = 0; i < 3; ++i)
					{
						clusterSum[chosen][i] += n[i];
					}
					clusterOf[f] = chosen;
				}
				if (clusterSum.size() < 2)
				{
					continue;
				}
				std::vector<uint32_t> clusterVertex(clusterSum.size(), UINT32_MAX);
				for (uint32_t f = 0; f < faceNormals.size(); ++f)
				{
					const uint32_t c{ clusterOf[f] };
					if (clusterVertex[c] == UINT32_MAX)
					{
						Vec3 normal{ clusterSum[c] };
						const double length{ std::sqrt(Dot3(normal, normal)) };
						if (length > 0.0)
						{
							for (double& v : normal)
							{
								v /= length;
							}
						}
						else
						{
							normal = solved;
						}
						clusterVertex[c] = AppendVertex(w, &normal, canonicalOfPos);
						++outSplits;
					}
					const auto& [t, k] { cornersOf[w][f] };
					cornerVertex[t * 3 + k] = clusterVertex[c];
				}
			}
		}

		// 出力の頂点を足す。normalOverride(null 可)= 硬いエッジで分けた角の法線。
		[[nodiscard]] uint32_t AppendVertex(const uint32_t w, const Vec3* const normalOverride, std::vector<uint32_t>& canonicalOfPos)
		{
			const Wedge& wedge{ _wedges[w] };
			StaticMeshVertex vertex{ _mesh.vertices[wedge.global] };
			const Position& position{ _positions[wedge.pos] };
			// 位置はウェッジの元の頂点ではなく、ウェッジが今いる位置のもの(端点へ移ったウェッジは相手の位置になる)。動いていない位置は
			// その位置の代表の頂点の座標をそのまま使う(ビット一致 = 隣のグループと同じ位置)。
			if (position.p != position.original)
			{
				for (uint32_t i = 0; i < 3; ++i)
				{
					vertex.position[i] = static_cast<float>(position.p[i] + _center[i]);
				}
			}
			else
			{
				for (uint32_t i = 0; i < 3; ++i)
				{
					vertex.position[i] = _mesh.vertices[position.canonical].position[i];
				}
			}
			Vec3 n{ wedge.s[0], wedge.s[1], wedge.s[2] };
			if (normalOverride != nullptr)
			{
				n = *normalOverride;
			}
			const double nl{ std::sqrt(Dot3(n, n)) };
			if (nl > 1.0e-12)
			{
				for (uint32_t i = 0; i < 3; ++i)
				{
					vertex.normal[i] = static_cast<float>(n[i] / nl);
				}
			}
			// 接線は新しい法線へ直交化(w = MikkTSpace の符号は元のまま)。退化したら法線と最も揃わない軸から作る。
			{
				const float nx{ vertex.normal[0] }, ny{ vertex.normal[1] }, nz{ vertex.normal[2] };
				float tx{ vertex.tangent[0] }, ty{ vertex.tangent[1] }, tz{ vertex.tangent[2] };
				float dot{ tx * nx + ty * ny + tz * nz };
				tx -= dot * nx;
				ty -= dot * ny;
				tz -= dot * nz;
				float tl{ std::sqrt(tx * tx + ty * ty + tz * tz) };
				if (!(tl > 1.0e-6f))
				{
					const float ax{ std::fabs(nx) }, ay{ std::fabs(ny) }, az{ std::fabs(nz) };
					tx = (ax <= ay && ax <= az) ? 1.0f : 0.0f;
					ty = (tx == 0.0f && ay <= az) ? 1.0f : 0.0f;
					tz = (tx == 0.0f && ty == 0.0f) ? 1.0f : 0.0f;
					dot = tx * nx + ty * ny + tz * nz;
					tx -= dot * nx;
					ty -= dot * ny;
					tz -= dot * nz;
					tl = std::sqrt(tx * tx + ty * ty + tz * tz);
				}
				if (tl > 1.0e-6f)
				{
					vertex.tangent[0] = tx / tl;
					vertex.tangent[1] = ty / tl;
					vertex.tangent[2] = tz / tl;
				}
			}
			vertex.uv[0] = static_cast<float>(wedge.s[3]);
			vertex.uv[1] = static_cast<float>(wedge.s[4]);
			const uint32_t index{ static_cast<uint32_t>(_mesh.vertices.size()) };
			_mesh.vertices.push_back(vertex);
			_appendedOrigins.emplace_back(index, wedge.global);
			if (!_mesh.vertexAttributes.empty())
			{
				StaticMeshVertexAttributes attributes{ wedge.global < _mesh.vertexAttributes.size()
					? _mesh.vertexAttributes[wedge.global] : StaticMeshVertexAttributes{} };
				uint32_t k{ 5 };
				if (_hasColor)
				{
					for (uint32_t c = 0; c < 4; ++c)
					{
						attributes.color0[c] = static_cast<uint8_t>(std::clamp(std::round(wedge.s[k++] * 255.0), 0.0, 255.0));
					}
				}
				if (_hasUv1)
				{
					attributes.uv1[0] = static_cast<float>(wedge.s[k++]);
					attributes.uv1[1] = static_cast<float>(wedge.s[k++]);
				}
				_mesh.vertexAttributes.push_back(attributes);
			}
			if (canonicalOfPos[wedge.pos] == UINT32_MAX)
			{
				canonicalOfPos[wedge.pos] = index;
			}
			_positionRemap.push_back(canonicalOfPos[wedge.pos]);
			++_appended;
			return index;
		}

		RenderMeshData& _mesh;
		std::vector<uint32_t>& _positionRemap;
		const HoppeSimplifySettings& _settings;
		bool _hasColor{ false };
		bool _hasUv1{ false };
		uint32_t _m{ 5 };
		std::array<double, kMaxAttributes> _weights{};
		std::array<double, kMaxAttributes> _weights2{};
		double _meanEdge{ 0.0 };
		double _meanArea{ 0.0 };
		Vec3 _center{};
		std::vector<Wedge> _wedges{};
		std::vector<Position> _positions{};
		std::vector<Triangle> _triangles{};
		// §112: 面ごとの二次形式のキャッシュ(HoppeQuadricUpdate::Memoryless の作り直しで、縮約に触れていない面は前回の値を使う。Hoppe 1999 §6.1 の
		// 「面の二次形式をキャッシュして更新する」)。state 0 = 未計算 / 1 = 有効 / 2 = 退化(面積 0)。kept に触れる面だけ縮約のたびに無効にする。
		struct FaceCache final
		{
			PlaneQuadric plane{};
			WedgeQuadric q{};
			uint8_t state{ 0 };
		};
		std::vector<FaceCache> _faceCache{};
		uint64_t _faceCacheHits{ 0 };
		uint64_t _faceCacheMisses{ 0 };
		// §112.5: 評価ごとの確保を避ける作業用の配列(EvaluateCollapse は const なので mutable。決定性に影響しない = 中身は毎回作り直す)。
		mutable std::vector<uint32_t> _scratchThirds{}, _scratchCommon{};
		std::vector<uint32_t> _scratchRing{}, _scratchRingTris{}; // RecomputeAround の作業用
		mutable CollapsePlan _scratchBase{}; // EvaluateCollapse の土台の計画
		// 位置ごとの隣の位置(NeighboursOf)。_neighbourCacheValid が空 = まだ 1 度も引いていない。
		mutable std::vector<std::vector<uint32_t>> _neighbourCache{};
		mutable std::vector<uint8_t> _neighbourCacheValid{};
		// ウェッジの pos / remap の写し(_wedges[w].pos / .remap と常に同じ値)。Wedge は二次形式を抱えて大きいので、位相の走査
		// (Root と位置の解決)はこの詰まった配列だけを読む。書く所は入力の組み立てと Collapse の 2 か所。
		std::vector<uint32_t> _wedgePos{}, _wedgeRemap{};
		mutable std::vector<uint32_t> _scratchMembers{}, _scratchGroup{}, _scratchGroupIndex{};
		mutable std::vector<unsigned char> _scratchHasLocked{};
		mutable std::vector<WedgeQuadric> _scratchQuadrics{};
		mutable std::vector<Vec3> _scratchCandidates{};
		mutable CollapsePlan _scratchBest{};
		mutable CollapsePlan _scratchTrial{};
		mutable double _profilePhase[4]{ 0.0, 0.0, 0.0, 0.0 }; // EvaluateCollapse の内訳(§112.5)
		// §112.6: 位置ごとの縁の数のキャッシュ(CountBoundaryEdges)。縮約で変わった輪だけ InvalidateBoundaryAround で捨てる。
		mutable std::vector<BoundaryCounts> _boundaryCache{};
		mutable std::vector<uint8_t> _boundaryCacheValid{};
		CollapsePlan _scratchResultPlan{}; // 主ループと PushCandidate が評価結果を受ける入れ物(容量を保つ)
		// §112.5 の計測(秒・回数)。
		double _profileEvaluate{ 0.0 };
		double _profileRecompute{ 0.0 };
		double _profileCollapse{ 0.0 };
		std::vector<HoppeCollapseTrace> _traces{}; // §115.2: traceBox の中の縮約
		uint32_t _traceOrder{ 0 };
		mutable uint32_t _lastGate{ 0 };          // §115.3: 直前の EvaluateCollapse の最適解の門
		mutable double _lastOptimalCost{ -1.0 };  // 同・最適解の候補の費用(評価できなければ −1)
		double _profileTotal{ 0.0 };
		uint64_t _profileEvaluations{ 0 };
		uint64_t _profilePops{ 0 };
		uint64_t _profileStalePops{ 0 };
		uint64_t _profileHeapMax{ 0 };
		size_t _aliveTriangles{ 0 };
		std::priority_queue<Candidate, std::vector<Candidate>, std::greater<Candidate>> _heap{};
		double _maxShape2{ 0.0 };
		double _maxAttribute2{ 0.0 };
		double _maxTotal2{ 0.0 };
		double _maxRemoved2{ 0.0 };
		uint32_t _kept{ 0 };
		uint32_t _appended{ 0 };
		std::vector<std::pair<uint32_t, uint32_t>> _appendedOrigins{}; // (足した頂点, ウェッジの元の入力頂点)
		std::vector<std::pair<uint32_t, double>> _costCurve{}; // recordCostCurve: (縮約後の三角形数, 費用)
		std::vector<uint32_t> _triangleInput{}; // _triangles と並列: 入力の三角形の番号(退化して落とした分を飛ばす)
		mutable uint64_t _rejectedOptimal{ 0 };
		mutable uint64_t _shrinkGuardRejected{ 0 }; // §116.16: shrinkGuard が捨てた候補の数(診断)
		mutable uint64_t _outwardCandidates{ 0 }; // §116.17: outwardPlacement が足した候補の数(診断)
		double _maxNormalDeviationCos{ 0.5 };
		size_t _targetIndexCount{ 0 };
		mutable uint32_t _lastReject{ 0 };
		uint32_t _nonManifoldLocked{ 0 };
		bool _linkCondition{ true };
		bool _relaxed{ false };
		double _uvDensity{ 0.0 };
		double _uv1Density{ 0.0 };
		// 持ち越し(HoppeQuadricUpdate::Carry)。
		const StoreData* _store{ nullptr };
		std::vector<WedgeQuadric> _initialWedge{};
		std::vector<unsigned char> _wedgeFromStore{};
		std::vector<PlaneQuadric> _initialShape{};
		std::vector<PlaneQuadric> _initialConstraint{};
		std::vector<unsigned char> _positionFromStore{};
		CarryDelta _carry{};
		const HoppeRankingHook* _hook{ nullptr }; // 計測用の順位フック(null = 従来)
	};
}

namespace zen
{
	struct HoppeCarryDelta final
	{
		hoppe_simplify_detail::CarryDelta delta{};
	};

	struct HoppeQuadricStore::Impl final
	{
		hoppe_simplify_detail::StoreData data{};
	};

	HoppeQuadricStore::HoppeQuadricStore() : _impl{ std::make_unique<Impl>() }
	{
	}

	HoppeQuadricStore::~HoppeQuadricStore() = default;

	void HoppeQuadricStore::Initialize(RenderMeshData& mesh, std::vector<uint32_t>& positionRemap, const std::vector<unsigned char>& lock,
		const std::vector<uint32_t>& indices, const HoppeSimplifySettings& settings)
	{
		const hoppe_simplify_detail::Simplifier simplifier{ mesh, positionRemap, lock, indices, settings };
		_impl->data = hoppe_simplify_detail::StoreData{};
		simplifier.ExportToStore(_impl->data);
	}

	void HoppeQuadricStore::Commit(const HoppeSimplifyResult& result)
	{
		if (result.carry == nullptr)
		{
			return;
		}
		hoppe_simplify_detail::CarryDelta& pending{ _impl->data.pending };
		pending.wedges.insert(pending.wedges.end(), result.carry->delta.wedges.begin(), result.carry->delta.wedges.end());
		pending.positions.insert(pending.positions.end(), result.carry->delta.positions.begin(), result.carry->delta.positions.end());
	}

	void HoppeQuadricStore::EndLevel()
	{
		hoppe_simplify_detail::StoreData& data{ _impl->data };
		for (const auto& [key, delta] : data.pending.wedges)
		{
			if (key >= data.wedges.size())
			{
				data.wedges.resize(static_cast<size_t>(key) + 1u);
				data.wedgeValid.resize(static_cast<size_t>(key) + 1u, 0);
			}
			if (data.wedgeValid[key] == 0)
			{
				data.wedges[key] = hoppe_simplify_detail::WedgeQuadric{};
				data.wedgeValid[key] = 1;
			}
			data.wedges[key].Add(delta, data.m);
		}
		for (const auto& [key, shape, constraint] : data.pending.positions)
		{
			if (key >= data.shape.size())
			{
				data.shape.resize(static_cast<size_t>(key) + 1u);
				data.constraint.resize(static_cast<size_t>(key) + 1u);
				data.positionValid.resize(static_cast<size_t>(key) + 1u, 0);
			}
			if (data.positionValid[key] == 0)
			{
				data.shape[key] = hoppe_simplify_detail::PlaneQuadric{};
				data.constraint[key] = hoppe_simplify_detail::PlaneQuadric{};
				data.positionValid[key] = 1;
			}
			data.shape[key].Add(shape);
			data.constraint[key].Add(constraint);
		}
		data.pending = hoppe_simplify_detail::CarryDelta{};
	}

	double HoppeQuadricStore::AreaSum(const std::vector<uint32_t>& indices) const
	{
		std::vector<uint32_t> unique{ indices };
		std::sort(unique.begin(), unique.end());
		unique.erase(std::unique(unique.begin(), unique.end()), unique.end());
		const hoppe_simplify_detail::StoreData& data{ _impl->data };
		double sum{ 0.0 };
		for (const uint32_t v : unique)
		{
			if (v < data.wedgeValid.size() && data.wedgeValid[v] != 0)
			{
				sum += data.wedges[v].alpha;
			}
		}
		return sum / 3.0;
	}

	HoppeWeightReference ComputeHoppeWeightReference(RenderMeshData& mesh, std::vector<uint32_t>& positionRemap, const std::vector<uint32_t>& indices)
	{
		const std::vector<unsigned char> noLock{};
		const HoppeSimplifySettings settings{};
		const hoppe_simplify_detail::Simplifier simplifier{ mesh, positionRemap, noLock, indices, settings };
		return simplifier.WeightReference();
	}
}

namespace zen
{
	HoppeSimplifyResult SimplifyHoppe(RenderMeshData& mesh, std::vector<uint32_t>& positionRemap, const std::vector<unsigned char>& lock,
		const std::vector<uint32_t>& indices, const HoppeSimplifySettings& settings, const size_t targetIndexCount, const HoppeQuadricStore* const store,
		const HoppeRankingHook* const hook)
	{
		const hoppe_simplify_detail::StoreData* const data{ store != nullptr ? &store->GetImpl()->data : nullptr };
		hoppe_simplify_detail::Simplifier simplifier{ mesh, positionRemap, lock, indices, settings, data };
		simplifier.SetRankingHook(hook);
		simplifier.Run(targetIndexCount);
		HoppeSimplifyResult result{ simplifier.Emit() };
		if (data != nullptr)
		{
			auto carry{ std::make_shared<HoppeCarryDelta>() };
			carry->delta = simplifier.TakeCarry();
			result.carry = std::move(carry);
		}
		return result;
	}
}
