#pragma once
#include "EntityComponent.h"
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Quaternion.h>

namespace zen
{
	/**
	* Transform コンポーネント(ローカル transform を持つ。<b>コンポーネント階層は持たない</b>)。
	* transform の親子は Entity(GameObject)階層で表す(Unity 流)。1 エンティティ内のコンポーネントはフラット。
	*/
	ZNCLASS(DisallowMultiple, AddComponentMenu = "Transform") // Entity の位置は 1 つ(2 個あるとどちらが階層合成の対象か決まらない)
	class ZNENGINE_API TransformComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:

		void SetLocalTransform(const Vector3f& translation, const Quaternion& rotation, const Vector3f& scale)
		{
			_translation = translation;
			_rotation = rotation;
			_scale = scale;
			MarkChanged(); // 描画反映は binder の PreRender flush(子孫への伝播は SyncEntity の再帰が担保)
		}

		/** local transform は子孫の world transform を変える = サブツリーを再導出させる。 */
		[[nodiscard]] ChangePropagation GetChangePropagation() const noexcept override
		{
			return ChangePropagation::Subtree;
		}

		/** この component の変更は姿勢だけ(消費者は値の差し替えでなく姿勢の更新で済ませられる。ComponentBinding.md R2)。 */
		[[nodiscard]] ChangeKind DefaultChangeKind() const noexcept override
		{
			return ChangeKind::Transform;
		}

		const Vector3f& GetLocalTranslation() const noexcept { return _translation; }
		const Quaternion& GetLocalRotation() const noexcept { return _rotation; }
		const Vector3f& GetLocalScale() const noexcept { return _scale; }

	private:
		ZNPROPERTY(Keyable)
		Vector3f _translation{};

		// 既定は単位クォータニオン(x=y=z=0, w=1)。ゼロ初期化 {} だと (0,0,0,0) となり回転が退化する。
		ZNPROPERTY(Keyable)
		Quaternion _rotation{ 0.0f, 0.0f, 0.0f, 1.0f };

		// 既定は等倍スケール。ゼロ初期化 {} だと (0,0,0) となりメッシュが1点に潰れて不可視になる。
		ZNPROPERTY(Keyable)
		Vector3f _scale{ 1.0f, 1.0f, 1.0f };
	};
}
