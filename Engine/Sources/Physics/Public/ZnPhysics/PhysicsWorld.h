#pragma once
#include <ZnPhysics/PhysicsApi.h>
#include <ZnPhysics/PhysicsTypes.h>
#include <memory>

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

		/** 剛体を生成してワールドへ追加する(失敗 = 無効 id。maxBodies 超過等)。 */
		[[nodiscard]] PhysicsBodyId CreateBody(const PhysicsBodyDesc& desc);

		/** 剛体をワールドから外して破棄する(無効 id は no-op)。 */
		void DestroyBody(PhysicsBodyId body);

		/** transform を直接設定する(テレポート/kinematic 追従。Dynamic に毎フレーム呼ばない)。 */
		void SetBodyTransform(PhysicsBodyId body, const Vector3f& position, const Quaternion& rotation);

		/** 現在の transform を読む(無効 id は false)。 */
		[[nodiscard]] bool GetBodyTransform(PhysicsBodyId body, Vector3f& outPosition, Quaternion& outRotation) const;

		/** アクティブ(非スリープ)か。Dynamic の書き戻しスキップ判定に使う。 */
		[[nodiscard]] bool IsBodyActive(PhysicsBodyId body) const;

		/** 1 固定ステップ進める。collisionSteps は Jolt の内部サブステップ(既定 1)。 */
		void Step(float fixedDeltaSeconds, int collisionSteps = 1);

		/** closest-hit レイキャスト。ヒットなし = false。 */
		[[nodiscard]] bool CastRay(const Vector3f& origin, const Vector3f& direction, float maxDistance,
			PhysicsRayHit& outHit) const;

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
