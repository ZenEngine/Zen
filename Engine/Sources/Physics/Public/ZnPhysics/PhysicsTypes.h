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

	/** レイキャスト結果(closest hit)。 */
	struct PhysicsRayHit final
	{
		PhysicsBodyId body{};
		Vector3f position{ 0.0f, 0.0f, 0.0f }; // ワールド空間のヒット位置
		Vector3f normal{ 0.0f, 1.0f, 0.0f };   // ヒット面のワールド法線
		float fraction{ 1.0f };                // origin→end 上のヒット位置(0..1)
	};
}
