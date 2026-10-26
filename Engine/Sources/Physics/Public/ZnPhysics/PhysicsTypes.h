#pragma once
#include <ZnPhysics/PhysicsApi.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Quaternion.h>
#include <cstdint>

namespace zen
{
	/**
	* 剛体の安定ハンドル(Jolt BodyID の raw 値を不透明に運ぶ)。0 = 無効。
	* 生成した PhysicsWorld でのみ有効(ワールド間で持ち回らない)。
	*/
	struct PhysicsBodyId final
	{
		uint32_t value{ 0 };
		[[nodiscard]] bool IsValid() const noexcept { return value != 0; }
		[[nodiscard]] bool operator==(const PhysicsBodyId&) const noexcept = default;
	};

	/**
	* 共有形状の安定ハンドル(PhysicsWorld::CreateShape/AdoptShape)。0 = 無効。生成した PhysicsWorld でのみ有効。
	* 1 つの形状を複数ボディが共有する(Collision.md D6)。スケールはボディ側(CreateBody の scale)。
	*/
	struct PhysicsShapeId final
	{
		uint32_t value{ 0 };
		[[nodiscard]] bool IsValid() const noexcept { return value != 0; }
		[[nodiscard]] bool operator==(const PhysicsShapeId&) const noexcept = default;
	};

	/** 運動種別(Jolt EMotionType と1:1)。 */
	enum class PhysicsMotionType : uint8_t
	{
		Static = 0,   // 動かない(地形・建物)
		Kinematic,    // ゲーム側が transform を書く(プラットフォーム等。物理は押すだけ)
		Dynamic,      // シミュレーションが動かす
	};

	/** 衝突形状の種別。 */
	enum class PhysicsShapeType : uint8_t
	{
		Box = 0,
		Sphere,
		Capsule,
		ConvexHull, // 凸包(複数可=複合形状)。動的ボディ可
		Mesh,       // トライメッシュ。静的ボディ専用(Jolt 制約)
		HeightField, // ハイトフィールド(地形)。静的ボディ専用。末尾追記=既存値保存
	};

	/**
	* 衝突形状の記述。
	* - プリミティブ3種: 寸法はワールドスケール適用済みの値を渡す(形状はスケールを持たない)。
	* - ConvexHull/Mesh: 頂点データは**非所有ビュー**(CreateBody 中に Jolt 側へコピーされる。
	*   呼び出し後の保持は不要)。スケールは `scale` に渡す(内部で ScaledShape 適用)。
	*/
	struct PhysicsShapeDesc final
	{
		PhysicsShapeType type{ PhysicsShapeType::Box };
		Vector3f halfExtents{ 0.5f, 0.5f, 0.5f }; // Box: 半辺長
		float radius{ 0.5f };                     // Sphere/Capsule
		float halfHeight{ 0.5f };                 // Capsule: 円柱部の半分の高さ(全高 = 2*(halfHeight+radius))

		// ConvexHull: 全ハルを連結した点列 / Mesh: 頂点位置
		const Vector3f* points{ nullptr };
		uint32_t pointCount{ 0 };

		// Mesh のみ: 三角形リスト(3 の倍数・points への index)
		const uint32_t* indices{ nullptr };
		uint32_t indexCount{ 0 };

		// ConvexHull のみ: ハル i の点範囲 = points[hullOffsets[i] .. hullOffsets[i+1])(要素数 hullCount+1)。
		// nullptr = 点列全体で単一ハル。2 個以上は静的複合形状に詰める。
		const uint32_t* hullOffsets{ nullptr };
		uint32_t hullCount{ 0 };

		// ConvexHull/Mesh のみ: ワールドスケール(非均一可)。プリミティブは従来どおり寸法へ焼き込み。
		Vector3f scale{ 1.0f, 1.0f, 1.0f };

		// HeightField のみ(静的専用): 行優先 heightSampleCount² の高さ(m。**非所有ビュー**)。
		// サンプル (ix, iz) の位置 = heightOffset + (ix*heightScale.x, h*heightScale.y, iz*heightScale.z)。
		// 穴 = kHeightFieldNoCollision。Jolt 制約: (heightSampleCount-1) が blockSize(既定 2)の倍数
		// (257 → 256 = 2^8 で可)。heightMaterialIndices は (n-1)² の quad 別マテリアル index(任意)。
		const float* heightSamples{ nullptr };
		uint32_t heightSampleCount{ 0 };
		Vector3f heightOffset{ 0.0f, 0.0f, 0.0f };
		Vector3f heightScale{ 1.0f, 1.0f, 1.0f };
		const uint8_t* heightMaterialIndices{ nullptr };
	};

	/** HeightField の「衝突なし」サンプル値(Jolt HeightFieldShapeConstants::cNoCollisionValue と同値 = FLT_MAX)。 */
	inline constexpr float kHeightFieldNoCollision{ 3.402823466e+38F };

	//--- 衝突チャネル(Docs/Design/CollisionChannels.md)。 ---
	// ボディは「自分の種別 = 1 チャネル」と「32 チャネルそれぞれへの応答(Ignore/Overlap/Block)」を持つ。
	// 2 体の関係は双方の応答の弱い方(Ignore < Overlap < Block)で決まる: 両方 Block = 押し返す /
	// どちらかが Ignore = 対を作らない / それ以外 = 触れるが押し返さない(Overlap。接触は検出される)。
	// チャネル番号の意味付け(名前・既定応答・プリセット)はプロジェクト設定側で、この層は番号しか見ない。
	inline constexpr uint32_t kPhysicsCollisionChannelCount{ 32 };

	enum class PhysicsCollisionResponse : uint8_t
	{
		Ignore = 0,  // 対を作らない(レイにも当たらない)
		Overlap = 1, // 検出はするが押し返さない
		Block = 2,   // 押し返す(レイに当たる)
	};

	/** ボディの衝突プロファイル(種別チャネル + 32 チャネル × 2bit の応答表)。既定 = チャネル 0・全 Block。 */
	struct PhysicsCollisionProfile final
	{
		static constexpr uint64_t kAllIgnore{ 0x0000000000000000ull };
		static constexpr uint64_t kAllOverlap{ 0x5555555555555555ull };
		static constexpr uint64_t kAllBlock{ 0xAAAAAAAAAAAAAAAAull };

		uint8_t objectChannel{ 0 };
		uint64_t responses{ kAllBlock }; // チャネル c の応答 = bits [2c, 2c+1](3 は Block として読む)

		[[nodiscard]] PhysicsCollisionResponse GetResponse(uint32_t channel) const noexcept
		{
			if (channel >= kPhysicsCollisionChannelCount)
			{
				return PhysicsCollisionResponse::Block;
			}
			const uint64_t bits{ (responses >> (channel * 2u)) & 3ull };
			return bits >= 2ull ? PhysicsCollisionResponse::Block : static_cast<PhysicsCollisionResponse>(bits);
		}

		void SetResponse(uint32_t channel, PhysicsCollisionResponse response) noexcept
		{
			if (channel >= kPhysicsCollisionChannelCount)
			{
				return;
			}
			const uint32_t shift{ channel * 2u };
			responses = (responses & ~(3ull << shift)) | (static_cast<uint64_t>(response) << shift);
		}

		[[nodiscard]] bool operator==(const PhysicsCollisionProfile&) const noexcept = default;
	};

	/** 2 体の関係(双方の応答の弱い方)。 */
	[[nodiscard]] inline PhysicsCollisionResponse CombineCollisionResponses(
		const PhysicsCollisionProfile& a, const PhysicsCollisionProfile& b) noexcept
	{
		const PhysicsCollisionResponse ab{ a.GetResponse(b.objectChannel) };
		const PhysicsCollisionResponse ba{ b.GetResponse(a.objectChannel) };
		return ab < ba ? ab : ba;
	}

	/**
	* クエリ(レイ/スイープ)側のチャネルフィルタ。
	*  - traceChannel ≥ 0: クエリ自身をそのチャネルの物として扱い、相手の応答が Block のボディだけに当たる(UE の ByChannel)。
	*  - objectTypeMask: 相手の種別チャネルのビットが立っているボディだけを対象にする(UE の ByObjectType)。
	* 両方を指定すると AND。既定(traceChannel = -1・mask 全立て)= 全ボディに当たる(従来どおり)。
	*/
	struct PhysicsQueryChannelFilter final
	{
		int32_t traceChannel{ -1 };
		uint32_t objectTypeMask{ 0xFFFFFFFFu };
	};

	[[nodiscard]] inline bool PhysicsProfileAcceptsQuery(const PhysicsCollisionProfile& profile,
		const PhysicsQueryChannelFilter& filter) noexcept
	{
		if (profile.objectChannel < kPhysicsCollisionChannelCount
			&& (filter.objectTypeMask & (1u << profile.objectChannel)) == 0u)
		{
			return false;
		}
		return filter.traceChannel < 0
			|| profile.GetResponse(static_cast<uint32_t>(filter.traceChannel)) == PhysicsCollisionResponse::Block;
	}

	/** ボディ単位の追加の絞り込み(結線層が Entity の表示状態・除外集合で決める口)。Accept = 候補にする。 */
	class IPhysicsBodyPredicate
	{
	public:
		virtual ~IPhysicsBodyPredicate() = default;
		[[nodiscard]] virtual bool Accept(PhysicsBodyId body) const = 0;
	};

	/**
	* レイ / スイープの問い合わせの条件(PhysicsWorld::CastRay / CastBox)。
	*  - channels : チャネルフィルタ(CollisionChannels.md)
	*  - bodies   : ボディの述語(null = 全部)。結線層が Entity の表示 / 非表示・除外する Entity をここで判定する
	*  - surfaces : 形状を**面**として扱う(三角形 / 凸とも裏面を無視し、凸を中身の詰まった体として扱わない = 壁にめり込んだ点から
	*               落としても壁で止まらず床に当たる。床スナップ / 配置 / 川の障害物向け)。false = Jolt の既定(凸は solid。
	*               開始点が中なら fraction 0 で当たる。ゲームプレイのレイ)
	*/
	struct PhysicsQueryDesc final
	{
		PhysicsQueryChannelFilter channels{};
		const IPhysicsBodyPredicate* bodies{ nullptr };
		bool surfaces{ false };
	};

	/** 剛体の生成記述。 */
	struct PhysicsBodyDesc final
	{
		PhysicsShapeDesc shape{};
		PhysicsMotionType motionType{ PhysicsMotionType::Static };
		Vector3f position{ 0.0f, 0.0f, 0.0f };
		Quaternion rotation{ 0.0f, 0.0f, 0.0f, 1.0f };
		float friction{ 0.5f };
		float restitution{ 0.0f };
		/** Dynamic のみ使用(kg)。0 以下 = 形状体積×既定密度(Jolt 既定=1000kg/m³)に任せる。 */
		float massKg{ 0.0f };
		/** 生成直後にスリープさせない(Dynamic 既定 true = 即シミュレーション対象)。 */
		bool activate{ true };
		/**
		* クエリ専用ボディ(Collision.md D12): Jolt の Sensor(接触応答なし・検出/通知あり)+ Query レイヤ
		* (Static/他の Query とは対を作らない。Moving とだけ検出)。押し返さないので床/壁には使わない。
		*/
		bool sensor{ false };
		/** 衝突プロファイル(種別チャネル + 応答表。Docs/Design/CollisionChannels.md)。既定 = チャネル 0・全 Block。 */
		PhysicsCollisionProfile profile{};
	};

	/**
	* 複合ボディの 1 部品(PhysicsWorld::CreateBody(Span<PhysicsCompoundPart>))。
	* shape が有効なら共有形状(スケールはここで掛かる)、無効なら primitive(寸法焼き込み済み)を都度構築する。
	* localPosition/localRotation はボディ原点基準(同エンティティの collider は今のところ全て原点)。
	*/
	struct PhysicsCompoundPart final
	{
		PhysicsShapeId shape{};
		PhysicsShapeDesc primitive{};
		Vector3f scale{ 1.0f, 1.0f, 1.0f };
		Vector3f localPosition{ 0.0f, 0.0f, 0.0f };
		Quaternion localRotation{ 0.0f, 0.0f, 0.0f, 1.0f };
	};

	/**
	* 重なりの問い合わせ(PhysicsWorld::CollideBodyPart)のヒット 1 件。相手のボディと、その複合ボディの部品番号
	* (CreateBody(parts) の部品の順。複合でなければ 0)。同じ (body, partIndex) は 1 件に集約される。
	*/
	struct PhysicsOverlapHit final
	{
		PhysicsBodyId body{};
		uint32_t partIndex{ 0 };
		[[nodiscard]] bool operator==(const PhysicsOverlapHit&) const noexcept = default;
	};

	/** レイキャスト結果(closest hit)。 */
	struct PhysicsRayHit final
	{
		PhysicsBodyId body{};
		Vector3f position{ 0.0f, 0.0f, 0.0f }; // ワールド空間のヒット位置
		Vector3f normal{ 0.0f, 1.0f, 0.0f };   // ヒット面のワールド法線
		float fraction{ 1.0f };                // origin→end 上のヒット位置(0..1)
		uint8_t objectChannel{ 0 };            // 当たったボディの種別チャネル
	};
}
