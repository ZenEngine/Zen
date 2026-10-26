#pragma once
#include <ZnPhysics/PhysicsApi.h>
#include <ZnPhysics/PhysicsTypes.h>
#include <ZnCore/Containers/Span.h>
#include <memory>
#include <vector>

namespace zen
{
	/** PhysicsWorld の生成設定。 */
	struct PhysicsWorldDesc final
	{
		Vector3f gravity{ 0.0f, -9.81f, 0.0f }; // ワールド Y-up 前提
		uint32_t maxBodies{ 4096 };
		uint32_t maxBodyPairs{ 4096 };
		uint32_t maxContactConstraints{ 2048 };
	};

	/**
	* **スレッド自由に構築済み**の形状(Jolt Shape の不透明所有。Collision.md §3-3-a)。
	* `PhysicsWorld::CookShape` がワーカーで作り、ゲームスレッドの `PhysicsWorld::AdoptShape` が
	* ハンドルへ登録する。move-only。破棄すれば形状も解放(未登録のまま捨ててよい)。
	*/
	class ZNPHYSICS_API PhysicsCookedShape final
	{
	public:
		PhysicsCookedShape();
		~PhysicsCookedShape();
		PhysicsCookedShape(PhysicsCookedShape&&) noexcept;
		PhysicsCookedShape& operator=(PhysicsCookedShape&&) noexcept;
		PhysicsCookedShape(const PhysicsCookedShape&) = delete;
		PhysicsCookedShape& operator=(const PhysicsCookedShape&) = delete;

		/** 構築に成功しているか(失敗 = AdoptShape が無効 id を返す)。 */
		[[nodiscard]] bool IsValid() const noexcept;
		[[nodiscard]] PhysicsShapeType Type() const noexcept;

	private:
		friend class PhysicsWorld;
		struct Impl;
		std::unique_ptr<Impl> _impl;
	};

	/**
	* 物理シミュレーションワールド(Jolt PhysicsSystem のラッパ)。エンジン非依存・pimpl で
	* JPH 型を公開ヘッダに出さない。**ゲームスレッド専用**(Step 内部の並列化は将来 Jolt の
	* JobSystem を TaskSystem へ接続する。現状はシングルスレッド実行 = 決定的)。
	*
	* 固定タイムステップ(accumulator)は呼び出し側(WorldPhysicsAttachment)の責務。
	* Step には常に固定 dt を渡すこと(可変 dt はフレームレート依存の挙動になる)。
	*/
	class ZNPHYSICS_API PhysicsWorld final
	{
	public:
		explicit PhysicsWorld(const PhysicsWorldDesc& desc = {});
		~PhysicsWorld();

		PhysicsWorld(const PhysicsWorld&) = delete;
		PhysicsWorld& operator=(const PhysicsWorld&) = delete;

		/** 剛体を生成してワールドへ追加する(失敗 = 無効 id。maxBodies 超過等)。形状は desc.shape から毎回構築。 */
		[[nodiscard]] PhysicsBodyId CreateBody(const PhysicsBodyDesc& desc);

		//--- 共有形状(Collision.md D6: 同じメッシュを 1 万個置いても Jolt 形状は 1 個)------------
		/**
		* 形状を**スケール適用前**で構築する(desc.scale は無視)。**スレッド自由**(Jolt の形状構築は
		* 純関数。ワールドの状態に触れない)= ワーカーで呼んでよい。失敗は IsValid()==false。
		*/
		[[nodiscard]] static PhysicsCookedShape CookShape(const PhysicsShapeDesc& desc);
		/** 構築済み形状をこのワールドのハンドルへ登録する(ゲームスレッド)。無効な cooked は無効 id。 */
		[[nodiscard]] PhysicsShapeId AdoptShape(PhysicsCookedShape&& cooked);
		/** CookShape + AdoptShape(同期)。 */
		[[nodiscard]] PhysicsShapeId CreateShape(const PhysicsShapeDesc& desc);
		/**
		* 形状ハンドルを解放する。既存ボディは Jolt の参照カウントで形状を保持し続ける(ボディ破棄で自然死)
		* = 解放順序に依存しない。無効 id は no-op。
		*/
		void DestroyShape(PhysicsShapeId shape);
		/**
		* 共有形状から剛体を生成する(desc.shape は無視)。scale が単位でなければ ScaledShape で包む
		* (共有 inner shape はそのまま = 共有が崩れない。非一様可)。Mesh/HeightField は Static 限定(従来どおり)。
		*/
		[[nodiscard]] PhysicsBodyId CreateBody(PhysicsShapeId shape, const Vector3f& scale, const PhysicsBodyDesc& desc);
		/**
		* 複合ボディ(Collision.md §3-5: 同エンティティの collider 群 = 1 ボディ)。部品 1 個で局所変換が恒等なら
		* 単体形状、それ以外は StaticCompoundShape。部品に Mesh/HeightField があれば Static 限定(従来どおり)。
		* desc.sensor が true なら Sensor + Query レイヤ(D12)。parts が空 / 全部品の構築失敗 = 無効 id。
		*/
		[[nodiscard]] PhysicsBodyId CreateBody(Span<const PhysicsCompoundPart> parts, const PhysicsBodyDesc& desc);
		/**
		* 同上 + 部品の対応表: outPartSources[ボディの部品番号] = parts の添字(形状が作れず抜けた部品があると番号がずれるので、
		* 部品番号から呼び手の部品(Collider)を引くときはこれを使う。Docs/Design/OverlapEvents.md §1.5 b)。
		*/
		[[nodiscard]] PhysicsBodyId CreateBody(Span<const PhysicsCompoundPart> parts, const PhysicsBodyDesc& desc,
			std::vector<uint32_t>& outPartSources);
		/** ボディの部品数(CreateBody(parts) で複合にしたボディはその部品数、それ以外は 1。無効 id = 0)。 */
		[[nodiscard]] uint32_t BodyPartCount(PhysicsBodyId body) const;
		/** 登録済み形状数(テスト/統計用)。 */
		[[nodiscard]] uint32_t ShapeCount() const noexcept;

		/** 剛体をワールドから外して破棄する(無効 id は no-op)。 */
		void DestroyBody(PhysicsBodyId body);

		//--- 世代切り替え用の一括操作(ResourceGenerationSwap.md §2.2: 準備 = 公開しない Body の作成 / 公開と除去は 1 つの境界で一括)---
		/**
		* 共有形状から剛体を作るが**ワールドへは追加しない**(当たらない・Step に乗らない = 準備)。PublishBodies で一括追加する。
		* 失敗(maxBodies 超過等)= 無効 id。採用しなかった場合は DestroyBodies(published=false)で破棄する。
		*/
		[[nodiscard]] PhysicsBodyId CreateBodyUnpublished(PhysicsShapeId shape, const Vector3f& scale, const PhysicsBodyDesc& desc);
		/** 未公開の剛体をまとめてワールドへ追加する(ブロードフェーズの更新は 1 回。無効 id は飛ばす)。 */
		void PublishBodies(Span<const PhysicsBodyId> bodies);
		/** 剛体をまとめて破棄する。published = ワールドに追加済み(先に一括で外す)。無効 id は飛ばす。 */
		void DestroyBodies(Span<const PhysicsBodyId> bodies, bool published);

		/** transform を直接設定する(テレポート/kinematic 追従。Dynamic に毎フレーム呼ばない)。 */
		void SetBodyTransform(PhysicsBodyId body, const Vector3f& position, const Quaternion& rotation);

		/** 現在の transform を読む(無効 id は false)。 */
		[[nodiscard]] bool GetBodyTransform(PhysicsBodyId body, Vector3f& outPosition, Quaternion& outRotation) const;

		/** アクティブ(非スリープ)か。Dynamic の書き戻しスキップ判定に使う。 */
		[[nodiscard]] bool IsBodyActive(PhysicsBodyId body) const;

		//--- 結線済みボディのその場更新(作り直さずに効かせる値。Docs/Design/ComponentBinding.md §4.4 の Live)---
		/** 摩擦係数を差し替える(次の接触から効く)。無効 id は false。 */
		bool SetBodyFriction(PhysicsBodyId body, float friction);
		/** 反発係数を差し替える。無効 id は false。 */
		bool SetBodyRestitution(PhysicsBodyId body, float restitution);
		/**
		* 質量(kg)を差し替える(慣性も同じ比で)。0 以下 = 形状の体積 × 既定密度に戻す(CreateBody と同じ規則)。
		* Dynamic 以外(Static / Kinematic は運動特性を持たない)と無効 id は false。
		*/
		bool SetBodyMass(PhysicsBodyId body, float massKg);
		/** 線速度と角速度を読む(無効 id・Static は false)。 */
		[[nodiscard]] bool GetBodyVelocity(PhysicsBodyId body, Vector3f& outLinear, Vector3f& outAngular) const;
		/** 線速度と角速度を書く(起こす)。作り直したボディへ速度を持ち越す用途。無効 id・Static は false。 */
		bool SetBodyVelocity(PhysicsBodyId body, const Vector3f& linear, const Vector3f& angular);

		/** 1 固定ステップ進める。collisionSteps は Jolt の内部サブステップ(既定 1)。 */
		void Step(float fixedDeltaSeconds, int collisionSteps = 1);

		/** closest-hit レイキャスト(全ボディ対象)。ヒットなし = false。 */
		[[nodiscard]] bool CastRay(const Vector3f& origin, const Vector3f& direction, float maxDistance,
			PhysicsRayHit& outHit) const;
		/** チャネルフィルタ付き closest-hit レイキャスト(Docs/Design/CollisionChannels.md)。 */
		[[nodiscard]] bool CastRay(const Vector3f& origin, const Vector3f& direction, float maxDistance,
			const PhysicsQueryChannelFilter& filter, PhysicsRayHit& outHit) const;

		/**
		* 球のスイープ(最近傍)。origin に半径 radius の球を置き、direction(単位)へ maxDistance 動かす。
		* 開始時点で既に重なっている相手は fraction 0 で返る。フィルタはレイと同じ(CollisionChannels.md)。
		* カメラの引き寄せ(SpringArm の probe)や足元判定など「太さのあるレイ」向け。
		*/
		[[nodiscard]] bool CastSphere(const Vector3f& origin, float radius, const Vector3f& direction, float maxDistance,
			const PhysicsQueryChannelFilter& filter, PhysicsRayHit& outHit) const;

		/**
		* 条件付き closest-hit レイキャスト(PhysicsQueryDesc = チャネル + ボディの述語 + 面の意味論)。編集中の床スナップ・配置・
		* 川の障害物など「編集中も立っている静的ボディ」への問い合わせはこちら(Collision.md §3-8)。
		*/
		[[nodiscard]] bool CastRay(const Vector3f& origin, const Vector3f& direction, float maxDistance,
			const PhysicsQueryDesc& query, PhysicsRayHit& outHit) const;
		/**
		* 箱のスイープ(最近傍)。halfExtents の箱を position / rotation に置き、direction(単位)へ maxDistance 動かす。
		* 開始時点で既に重なっている相手は fraction 0 で返る。条件はレイと同じ(surfaces はスイープには効かない)。
		*/
		[[nodiscard]] bool CastBox(const Vector3f& halfExtents, const Vector3f& position, const Quaternion& rotation,
			const Vector3f& direction, float maxDistance, const PhysicsQueryDesc& query, PhysicsRayHit& outHit) const;

		/**
		* 重なりの問い合わせ(Docs/Design/OverlapEvents.md §1.5 b): ボディ body の部品 partIndex の形を、そのボディの**今の**姿勢に
		* 置いて、重なる全ボディ(自分を除く。Static / Moving / Query の全クラス。運動クラスの対の規則は見ない)を out へ追記する。
		* ボディを増やさず「形 + 確定姿勢」で問い合わせる。相手は部品番号つき(同じ (body, part) は 1 件)。
		* 関係(衝突プロファイル)の判定は呼び手。戻り = 追記した件数(無効 id / 部品が無い = 0)。
		*/
		uint32_t CollideBodyPart(PhysicsBodyId body, uint32_t partIndex, std::vector<PhysicsOverlapHit>& out) const;

		/** ボディの衝突プロファイルを差し替える(対の再評価は次の Step)。無効 id は false。 */
		bool SetBodyCollisionProfile(PhysicsBodyId body, const PhysicsCollisionProfile& profile);
		/** ボディの衝突プロファイルを読む(無効 id は false)。 */
		[[nodiscard]] bool GetBodyCollisionProfile(PhysicsBodyId body, PhysicsCollisionProfile& outProfile) const;

		/** 重力(PhysicsCharacter の落下積分などが参照する)。 */
		[[nodiscard]] Vector3f Gravity() const noexcept;

		/** 生成済みボディ数(テスト/統計用)。 */
		[[nodiscard]] uint32_t BodyCount() const noexcept;

	private:
		friend class PhysicsCharacter; // 内部 PhysicsSystem を共有する(モジュール Private 内のみ)

		struct Impl;
		std::unique_ptr<Impl> _impl;
	};
}
