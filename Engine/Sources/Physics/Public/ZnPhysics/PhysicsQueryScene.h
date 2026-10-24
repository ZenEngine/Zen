#pragma once
#include <ZnPhysics/PhysicsApi.h>
#include <ZnPhysics/PhysicsTypes.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>

#include <cstdint>
#include <memory>

namespace zen
{
	class PhysicsWorld;

	/** クエリシーンの形状インスタンス識別子(0 = 無効)。 */
	struct PhysicsQueryInstanceId final
	{
		uint32_t value{ 0 };
		[[nodiscard]] bool IsValid() const noexcept { return value != 0; }
		[[nodiscard]] bool operator==(const PhysicsQueryInstanceId&) const noexcept = default;
	};

	/** インスタンスの所属レイヤ(ビットマスク)。フィルタは AND で判定する。意味付けは呼び出し側(結線層)が決める。 */
	inline constexpr uint32_t kPhysicsQueryLayerAll{ 0xFFFFFFFFu };

	/**
	* クエリのフィルタ。layerMask に含まれるレイヤのインスタンスだけを対象にし、excludeUserIds は無条件に除外する。
	* channels = 衝突チャネル(CollisionChannels.md。既定 = 全インスタンス)。
	*/
	struct PhysicsQueryFilter final
	{
		uint32_t layerMask{ kPhysicsQueryLayerAll };
		Span<const uint64_t> excludeUserIds{};
		PhysicsQueryChannelFilter channels{};
	};

	/** レイ/スイープの最近傍ヒット。 */
	struct PhysicsQueryHit final
	{
		PhysicsQueryInstanceId instance{};
		uint64_t userId{ 0 };
		Vector3f position{ 0.0f, 0.0f, 0.0f }; // ワールド空間の接触点
		Vector3f normal{ 0.0f, 1.0f, 0.0f };   // 当たった面のワールド法線(単位)
		float fraction{ 1.0f };               // 移動量に対する割合 [0,1]。位置 = start + fraction * direction * maxDistance
		uint8_t objectChannel{ 0 };           // 当たったインスタンスの種別チャネル
	};

	/**
	* **ボディを持たない**空間クエリシーン(レイ/スイープ)。Collision.md D7 の「編集中はボディを作らない」を
	* 保ったまま、床スナップ・配置・静的レイキャストに答えるための層。
	*
	* 設計:
	*  - シミュレーション(PhysicsSystem/ソルバー/島)から独立。持つのは「形状 × ワールド姿勢 × AABB」だけ。
	*  - 形状は <see cref="PhysicsWorld"/> の共有形状登録簿(PhysicsShapeId。Collision.md D6)を参照する。
	*    インスタンスは形状の参照を保持するので、登録簿から DestroyShape されても生き続ける。
	*  - 交差は Jolt の形状単位クエリ(TransformedShape)で行い、ボディ生成・ブロードフェーズ登録を経ない。
	*  - 広域判定は 4 分木(子 4 つの AABB を SoA で持ち、Jolt の RayAABox4 / AABox4VsBox で 4 箱同時に判定。
	*    Jolt の StaticCompoundShape/QuadTree と同じ構成)。Add は次のクエリで組み直し(遅延)、SetTransform は
	*    葉と祖先を広げる refit(広げた回数が生存数を超えたら組み直し)、Remove は葉の無効化だけ。
	*    Jolt の木クラスをそのまま被せない理由: QuadTree はボディ前提、StaticCompoundShape は SubShapeID 32bit を
	*    地形セクタ(17bit)+インスタンス数で使い切る。
	*
	* スレッド: 単一スレッド前提(Add/Set/Remove と Cast を並行させない)。
	*/
	class ZNPHYSICS_API PhysicsQueryScene final
	{
	public:
		/** shapeStore = PhysicsShapeId を解決する形状登録簿(ボディは作らない。形状ストアとしてだけ使う)。 */
		explicit PhysicsQueryScene(PhysicsWorld& shapeStore);
		~PhysicsQueryScene();
		PhysicsQueryScene(const PhysicsQueryScene&) = delete;
		PhysicsQueryScene& operator=(const PhysicsQueryScene&) = delete;

		/**
		* 形状インスタンスを追加する。scale はワールドスケール(形状はスケール適用前で共有)。
		* userId = 呼び出し側の識別子(エンティティ id など。ヒット結果とフィルタで使う)。
		* 未知の shape なら無効 id。
		*/
		[[nodiscard]] PhysicsQueryInstanceId Add(PhysicsShapeId shape, const Vector3f& position,
			const Quaternion& rotation, const Vector3f& scale, uint64_t userId, uint32_t layers = 1u,
			const PhysicsCollisionProfile& profile = {});
		/** 姿勢を更新する(AABB 再計算)。未知の id は false。 */
		bool SetTransform(PhysicsQueryInstanceId id, const Vector3f& position, const Quaternion& rotation,
			const Vector3f& scale);
		/** レイヤを更新する。未知の id は false。 */
		bool SetLayers(PhysicsQueryInstanceId id, uint32_t layers);
		/** 衝突プロファイルを更新する。未知の id は false。 */
		bool SetProfile(PhysicsQueryInstanceId id, const PhysicsCollisionProfile& profile);
		void Remove(PhysicsQueryInstanceId id);
		void Clear();
		[[nodiscard]] uint32_t InstanceCount() const noexcept;

		/**
		* レイキャスト(最近傍)。direction は単位ベクトル、maxDistance はメートル。
		* 形状は「面」として扱う: 三角形/凸とも裏面は無視し、凸の内側から始まるレイも fraction 0 で捕まらない
		* (壁にめり込んだ点から落としても壁ではなく床に当たる=床スナップ/配置向けの意味論)。
		*/
		[[nodiscard]] bool CastRay(const Vector3f& origin, const Vector3f& direction, float maxDistance,
			const PhysicsQueryFilter& filter, PhysicsQueryHit& outHit) const;

		/**
		* 箱のスイープ(最近傍)。halfExtents の箱を position/rotation に置き、direction(単位)へ maxDistance 動かす。
		* 開始時点で既に重なっている相手は fraction 0 で返る(呼び出し側で除外するか開始位置をずらす)。
		*/
		[[nodiscard]] bool CastBox(const Vector3f& halfExtents, const Vector3f& position, const Quaternion& rotation,
			const Vector3f& direction, float maxDistance, const PhysicsQueryFilter& filter,
			PhysicsQueryHit& outHit) const;

	private:
		struct Impl;
		std::unique_ptr<Impl> _impl;
	};
}
