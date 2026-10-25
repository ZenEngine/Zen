#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/CameraState.h>

namespace zen
{
	/**
	* カメラ(純データ)。姿勢(位置/向き)は sibling TransformComponent から取る
	* (ライトが sibling Transform から位置を取るのと同規約)。
	*
	* play 時、アクティブなカメラエンティティの world transform + このレンズから CameraState を作って
	* viewport へ供給する(生成器は CameraDirector::SampleSource)。
	* - 透視(Perspective): 縦の視野角 _fieldOfView(度)。near/far は当面 CameraState の既定
	*   (near=0.1 / far=0=reverse-Z 無限遠)を使うのでここには持たない — 必要になったら足す。
	* - 正射影(Orthographic): 画面の縦に映る幅 _orthographicHeight(ワールド単位。横は画面の縦横比から決まる)と
	*   奥行きの範囲 [_orthographicNearPlane, _orthographicFarPlane](カメラ前方の距離)。正射影の深度は線形なので
	*   無限遠にできない=範囲を狭くするほど深度の分解能が上がる。near は負でもよい(カメラ平面の背後も映す)。
	*   透視前提の描画(空・SSAO・SSR・DOF 等)は積まない(CameraState の注意書き)。
	* 投影の種類が違うカメラの間はブレンドせずカットで切り替わる(Docs/Design/CameraModel.md §6-3)。
	*/
	ZNCLASS(RequireComponent = TransformComponent, AddComponentMenu = "Rendering/Camera")
	class ZNENGINE_API CameraComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] CameraProjection GetProjection() const noexcept { return _projection; }
		void SetProjection(CameraProjection projection) noexcept { _projection = projection; MarkChanged(); }
		// 垂直画角(度)。CameraState は fovY(ラジアン)なので生成器側で度→ラジアン変換する。
		[[nodiscard]] float GetFieldOfView() const noexcept { return _fieldOfView; }
		void SetFieldOfView(float degrees) noexcept { _fieldOfView = degrees; MarkChanged(); }
		/** 正射影で画面の縦に映る幅(ワールド単位。半分ではなく全体)。CameraState は半高なので生成器側で半分にする。 */
		[[nodiscard]] float GetOrthographicHeight() const noexcept { return _orthographicHeight; }
		void SetOrthographicHeight(float height) noexcept { _orthographicHeight = height; MarkChanged(); }
		/** 正射影の奥行きの範囲(カメラ前方の距離。near < far)。 */
		[[nodiscard]] float GetOrthographicNearPlane() const noexcept { return _orthographicNearPlane; }
		void SetOrthographicNearPlane(float distance) noexcept { _orthographicNearPlane = distance; MarkChanged(); }
		[[nodiscard]] float GetOrthographicFarPlane() const noexcept { return _orthographicFarPlane; }
		void SetOrthographicFarPlane(float distance) noexcept { _orthographicFarPlane = distance; MarkChanged(); }
		/** このカメラ Entity に付けたポストプロセス Effect(カメラ層)の効き(0..1)。カット頭のフェード等にキーを打つ。 */
		[[nodiscard]] float GetPostProcessWeight() const noexcept { return _postProcessWeight; }
		void SetPostProcessWeight(float weight) noexcept { _postProcessWeight = weight; MarkChanged(); }

	private:
		ZNPROPERTY()
		CameraProjection _projection{ CameraProjection::Perspective };
		ZNPROPERTY(Keyable)
		float _fieldOfView{ 60.0f };
		ZNPROPERTY(Keyable)
		float _orthographicHeight{ 10.0f };
		ZNPROPERTY()
		float _orthographicNearPlane{ 0.1f };
		ZNPROPERTY()
		float _orthographicFarPlane{ 1000.0f };
		ZNPROPERTY(Keyable)
		float _postProcessWeight{ 1.0f };
	};
}
