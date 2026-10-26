#pragma once
#include <ZnPhysics/PhysicsApi.h>
#include <ZnPhysics/PhysicsTypes.h>
#include <ZnCore/Containers/Span.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace zen
{
	class PhysicsWorld;

	/** キャラクターの接地状態(Jolt EGroundState と 1:1)。 */
	enum class PhysicsGroundState : uint8_t
	{
		OnGround = 0,   // 歩ける地面の上(ジャンプ可の判定に使う)
		OnSteepGround,  // maxSlope を超える急斜面の上(支えにならない=滑る)
		NotSupported,   // 接触はあるが支えられていない(壁ずり等)
		InAir,          // 空中
	};

	/** キャラクターの生成記述。カプセルは Y 軸沿い・position は**カプセル中心**。 */
	struct PhysicsCharacterDesc final
	{
		float radius{ 0.3f };
		float halfHeight{ 0.6f };        // 円柱部の半分の高さ(全高 = 2*(halfHeight+radius))
		float maxSlopeDegrees{ 50.0f };  // これ以下の斜面は「地面」(歩ける)
		float massKg{ 70.0f };           // Dynamic 剛体を押すときの見かけ質量
		float maxPushForceN{ 500.0f };   // Dynamic 剛体を押せる最大力
		Vector3f position{ 0.0f, 0.0f, 0.0f };
		/** 衝突プロファイル(CollisionChannels.md)。相手との関係が Block のボディだけを壁/床として解く。既定 = チャネル 0・全 Block。 */
		PhysicsCollisionProfile profile{};
	};

	/**
	* キャラクターコントローラ(Jolt CharacterVirtual のラッパ)。剛体ではなく、カプセルの
	* collide & slide を自前で解く仮想キャラクター: 壁沿いスライド・階段の昇り(walk stairs)・
	* 接地吸着(stick to floor)・斜面判定・Dynamic 剛体の押し合いを含む。
	*
	* **設計境界(Docs/Design/CharacterPhysics.md)**: 本クラスは衝突を解く層(ソルバ)だけ。移動モード・入力の解釈・
	* ネットワーク予測・アニメーション連携を同じ層へ積むと、互いの都合が絡んで直せない巨大な塊になる。
	* この層に以下を足してはならない:
	*  - 移動モードのステートマシン(歩く/泳ぐ/壁走り等)→ ゲームプレイ層(C#)
	*  - 入力の解釈・カメラ相対変換 → ゲームプレイ層
	*  - ネットワーク予測/巻き戻し → 将来の外付け層(本クラスの Update は
	*    state × velocity → state の決定的純関数を維持すること = 予測可能性の担保)
	*  - アニメーション連携 → アニメ側が「希望速度」を入力として渡す一方向のみ(本クラスは
	*    アニメの存在を知らない)
	* 拡張は継承ではなく、利用側の合成で行う(本クラスは final)。
	*
	* 契約: 生成元の PhysicsWorld より先に破棄すること(world 内部を参照する)。ゲームスレッド専用。
	* Update は固定 dt(PhysicsWorld::Step と同じ値)で毎ステップ呼ぶ。
	*/
	class ZNPHYSICS_API PhysicsCharacter final
	{
	public:
		PhysicsCharacter(PhysicsWorld& world, const PhysicsCharacterDesc& desc);
		~PhysicsCharacter();

		PhysicsCharacter(const PhysicsCharacter&) = delete;
		PhysicsCharacter& operator=(const PhysicsCharacter&) = delete;

		/**
		* このステップで使う速度を設定する(ワールド空間 m/s)。重力の積分・接地時の垂直速度の
		* 扱いは呼び出し側の責務(Update は与えられた速度で collide & slide するだけ)。
		*/
		void SetLinearVelocity(const Vector3f& velocity);

		/** 現在速度(Update 後はソルバが補正した実効速度。落下速度の継続などに使う)。 */
		[[nodiscard]] Vector3f GetLinearVelocity() const;

		/** 1 固定ステップ進める(collide & slide + 階段 + 接地吸着)。重力は world の値を使う。 */
		void Update(float fixedDeltaSeconds);

		[[nodiscard]] Vector3f GetPosition() const; // カプセル中心
		void SetPosition(const Vector3f& position); // テレポート

		[[nodiscard]] PhysicsGroundState GetGroundState() const;

		/** 接地面のワールド法線(InAir では上向きを返す)。 */
		[[nodiscard]] Vector3f GetGroundNormal() const;
		/** 接地している相手の速度(動く足場。静止・空中は 0)。前の Update の時点の値。 */
		[[nodiscard]] Vector3f GetGroundVelocity() const;

		/**
		* 状態の保存と復元(決定的な再実行の口。Docs/Design/CharacterPhysics.md §3)。保存するのはこのキャラクターだけ
		* (位置・速度・接地と接触の状態)。物理の世界(足場・押した剛体)は含まない = 世界の巻き戻しではない。
		* 復元は同じ設定で作ったキャラクターへだけ行う。読めなければ false(状態は変えない)。
		*/
		[[nodiscard]] std::vector<uint8_t> SaveState() const;
		bool RestoreState(Span<const uint8_t> bytes);

		/**
		* このキャラクターのカプセル(今の位置)が、ボディ body の部品 partIndex の形(そのボディの今の姿勢)と重なっているか
		* (Docs/Design/OverlapEvents.md: 仮想キャラクターは物理の世界のボディではないので、受け手の側から当てる)。
		* 関係(衝突プロファイル)の判定は呼び手。無効 id / 部品が無い = false。
		*/
		[[nodiscard]] bool OverlapsBodyPart(PhysicsBodyId body, uint32_t partIndex) const;

	private:
		struct Impl;
		std::unique_ptr<Impl> _impl;
	};
}
