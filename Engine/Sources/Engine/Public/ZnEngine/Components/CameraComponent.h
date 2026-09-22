#pragma once
#include <ZnEngine/Entity/EntityComponent.h>

namespace zen
{
	/**
	* カメラ(純データ)。姿勢(位置/向き)は sibling TransformComponent から取る
	* (ライトが sibling Transform から位置を取るのと同規約)。
	*
	* play 時、アクティブなカメラエンティティの world transform + この FOV から CameraState を作って
	* viewport へ供給する(生成器は engine 側)。near/far は当面 CameraState の既定
	* (near=0.1 / far=0=reverse-Z 無限遠)を使うのでここには持たない — 必要になったら足す。
	*/
	ZNCLASS(RequireComponent = TransformComponent, AddComponentMenu = "Rendering/Camera")
	class ZNENGINE_API CameraComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		// 垂直画角(度)。CameraState は fovY(ラジアン)なので生成器側で度→ラジアン変換する。
		[[nodiscard]] float GetFieldOfView() const noexcept { return _fieldOfView; }
		void SetFieldOfView(float degrees) noexcept { _fieldOfView = degrees; MarkChanged(); }
		/** このカメラ Entity に付けたポストプロセス Effect(カメラ層)の効き(0..1)。カット頭のフェード等にキーを打つ。 */
		[[nodiscard]] float GetPostProcessWeight() const noexcept { return _postProcessWeight; }
		void SetPostProcessWeight(float weight) noexcept { _postProcessWeight = weight; MarkChanged(); }

	private:
		ZNPROPERTY(Keyable)
		float _fieldOfView{ 60.0f };
		ZNPROPERTY(Keyable)
		float _postProcessWeight{ 1.0f };
	};
}
