#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>

namespace zen
{
	class World;

	/**
	* エンティティ階層を合成したワールド空間の TRS。合成規則(Unity 同等):
	*   world.scale       = parent.scale ⊙ local.scale(成分積)
	*   world.rotation    = parent.rotation * local.rotation
	*   world.translation = parent.translation + parent.rotation.RotateVector(parent.scale ⊙ local.translation)
	* shear は表現しない(非一様スケール+回転の入れ子は近似)。TransformComponent を持たない
	* エンティティは identity として素通しする。
	*/
	struct WorldTransform final
	{
		Vector3f translation{ 0.0f, 0.0f, 0.0f };
		Quaternion rotation{ Quaternion::Identity };
		Vector3f scale{ 1.0f, 1.0f, 1.0f };

		[[nodiscard]] Matrix44f ToMatrix() const
		{
			return Matrix44f::FromScaleRotationTranslation(scale, rotation, translation);
		}
	};

	/** 親チェーンを合成したワールド TRS を返す(無効 id は identity)。 */
	[[nodiscard]] ZNENGINE_API WorldTransform ComputeWorldTransform(World& world, EntityHandle id);

	/** parent(world)に local を合成する(ヘッダ記載の規則)。<see cref="ToLocalTransform"/> の逆操作。 */
	[[nodiscard]] ZNENGINE_API WorldTransform CombineTransforms(
		const WorldTransform& parent, const WorldTransform& local);

	/**
	* ワールド TRS を「parentWorld の子としてのローカル TRS」へ逆合成する(ギズモ書き戻し等)。
	* parentWorld の scale 成分が 0 の軸は除算せずワールド値をそのまま使う(退化の保険)。
	*/
	[[nodiscard]] ZNENGINE_API WorldTransform ToLocalTransform(
		const WorldTransform& parentWorld, const WorldTransform& world);
}
