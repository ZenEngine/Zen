#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Spline/SplineCurve.h>
#include <ZnEngine/Spline/SplinePoint.h>
#include <ZnCore/Containers/Array.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>

#include <cstdint>

namespace zen
{
	/** 座標の空間。Local = 所有エンティティのローカル(点の保存空間)/ World = 階層を合成したワールド。 */
	enum class SplineSpace : uint8_t
	{
		Local,
		World,
	};

	/**
	* 空間上の曲線(Docs/Design/Spline.md)。道・レール・ケーブル・カメラの軌道・巡回路などの**形だけ**を持ち、
	* 何を沿わせるかは使う側(スクリプト/他のコンポーネント)が決める。
	*
	* - 保存するのは制御点(`_points`、ローカル空間)と閉じるかどうか(`_closedLoop`)だけ。評価用の曲線
	*   (Auto の接線・弧長表)は読むときに組み立てて持っておく(<see cref="Curve"/>)。
	* - 位置・接線・距離の問い合わせはすべて `SplineSpace` を取る(既定 Local)。World はエンティティの
	*   ワールド TRS を毎回合成する(World 未所属なら Local と同じ)。
	* - 書き込みは C++ の setter / reflection(エディタ同期・C#)のどちらでもよい。どちらも MarkChanged を通るので、
	*   評価用の曲線は「変更マークの tick + 点列の中身」で古さを判定して組み直す(setter は即座に捨てる)。
	*
	* エディタでは選択中にビューポートで点と接線のハンドルを掴んで動かせる(EditorRuntime の編集 visualizer = SplineEditVisualizer。枠組みは ComponentEditVisualizer.h)。
	*/
	ZNCLASS(RequireComponent = TransformComponent, AddComponentMenu = "Misc/Spline")
	class ZNENGINE_API SplineComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		SplineComponent();

		//--- 制御点(ローカル空間)
		[[nodiscard]] uint32_t NumPoints() const noexcept { return static_cast<uint32_t>(_points.Num()); }
		[[nodiscard]] Span<const SplinePoint> Points() const noexcept
		{
			return Span<const SplinePoint>{ _points.GetData(), _points.Num() };
		}
		[[nodiscard]] const SplinePoint& Point(uint32_t index) const noexcept { return _points[index]; }
		void SetPoints(Span<const SplinePoint> points);
		/** 範囲外は無視。 */
		void SetPoint(uint32_t index, const SplinePoint& point);
		void AddPoint(const SplinePoint& point);
		/** index 位置へ挿入(index >= NumPoints は末尾)。 */
		void InsertPoint(uint32_t index, const SplinePoint& point);
		/** 範囲外は無視。 */
		void RemovePoint(uint32_t index);
		void ClearPoints();

		/** 点 index の位置を書き換える(接線と種類はそのまま。space = World はワールド座標で渡す)。 */
		void SetPointPosition(uint32_t index, const Vector3f& position, SplineSpace space = SplineSpace::Local);
		/**
		* 点 index の接線を書き換える。種類が Auto / Linear / Constant なら Curve(入 = 出)にする。
		* Curve は出の接線を両方に使うので arrive は leave と同じ向き・長さにそろえる。入と出を別にしたいときは
		* 先に種類を CurveBreak にしておくこと。
		*/
		void SetPointTangents(uint32_t index, const Vector3f& arriveTangent, const Vector3f& leaveTangent,
			SplineSpace space = SplineSpace::Local);
		void SetPointType(uint32_t index, SplinePointType type);

		[[nodiscard]] bool IsClosedLoop() const noexcept { return _closedLoop; }
		void SetClosedLoop(bool closedLoop);

		//--- 評価(key = 点の番号 + 区間内の t。範囲外はクランプ)
		/** 入力キーの上限(開いた曲線 = 点の数 - 1 / 閉じた曲線 = 点の数)。 */
		[[nodiscard]] float MaxInputKey() const { return Curve().GetMaxInputKey(); }
		[[nodiscard]] float GetLength() const { return Curve().GetLength(); }

		[[nodiscard]] Vector3f GetLocationAtKey(float key, SplineSpace space = SplineSpace::Local) const;
		/** 接線 dP/dkey(長さ付き)。向きだけ欲しいときは GetDirectionAtKey。 */
		[[nodiscard]] Vector3f GetTangentAtKey(float key, SplineSpace space = SplineSpace::Local) const;
		/** 進行方向(正規化。退化時は前後の区間から拾い、それも無ければ +Z)。 */
		[[nodiscard]] Vector3f GetDirectionAtKey(float key, SplineSpace space = SplineSpace::Local) const;
		/** 進行方向を +Z、up(既定 +Y)を +Y に寄せた回転。 */
		[[nodiscard]] Quaternion GetRotationAtKey(float key, SplineSpace space = SplineSpace::Local,
			const Vector3f& up = Vector3f{ 0.0f, 1.0f, 0.0f }) const;

		[[nodiscard]] float GetKeyAtDistance(float distance) const { return Curve().GetKeyAtDistance(distance); }
		[[nodiscard]] float GetDistanceAtKey(float key) const { return Curve().GetDistanceAtKey(key); }
		[[nodiscard]] float GetDistanceAtPoint(uint32_t index) const { return Curve().GetDistanceAtPoint(index); }

		[[nodiscard]] Vector3f GetLocationAtDistance(float distance, SplineSpace space = SplineSpace::Local) const
		{
			return GetLocationAtKey(GetKeyAtDistance(distance), space);
		}
		[[nodiscard]] Vector3f GetDirectionAtDistance(float distance, SplineSpace space = SplineSpace::Local) const
		{
			return GetDirectionAtKey(GetKeyAtDistance(distance), space);
		}
		[[nodiscard]] Quaternion GetRotationAtDistance(float distance, SplineSpace space = SplineSpace::Local,
			const Vector3f& up = Vector3f{ 0.0f, 1.0f, 0.0f }) const
		{
			return GetRotationAtKey(GetKeyAtDistance(distance), space, up);
		}

		/** 曲線上で position に最も近いキー(position は space の座標)。 */
		[[nodiscard]] float FindKeyClosestTo(const Vector3f& position, SplineSpace space = SplineSpace::Local) const;

		/**
		* 評価用の曲線(接線確定 + 弧長表。ローカル空間)。点列が変わっていれば組み直してから返す。
		* 返した参照は次に点列を書き換えるまで有効。
		*/
		[[nodiscard]] const SplineCurve& Curve() const;

	private:
		[[nodiscard]] bool TryGetWorldTransform(Vector3f& outTranslation, Quaternion& outRotation, Vector3f& outScale) const;
		[[nodiscard]] Vector3f ToSpacePoint(const Vector3f& local, SplineSpace space) const;
		[[nodiscard]] Vector3f ToSpaceVector(const Vector3f& local, SplineSpace space) const;
		[[nodiscard]] Vector3f FromSpacePoint(const Vector3f& value, SplineSpace space) const;
		[[nodiscard]] Vector3f FromSpaceVector(const Vector3f& value, SplineSpace space) const;
		void Invalidate();
		[[nodiscard]] uint64_t HashPoints() const noexcept;

		/** 制御点(所有エンティティのローカル空間)。 */
		ZNPROPERTY()
		TArray<SplinePoint> _points{};
		/** 最後の点から最初の点へ戻る区間を足す。 */
		ZNPROPERTY()
		bool _closedLoop{ false };

		// 評価用の曲線のキャッシュ(保存しない)。古さの判定は Curve() を参照。
		mutable SplineCurve _curve{};
		mutable bool _curveValid{ false };
		mutable uint32_t _curveTick{ 0 };  // 組み立てたときの変更マーク tick
		mutable uint64_t _curveHash{ 0 };  // 組み立てたときの点列の中身
		mutable uint32_t _curveBuiltAtTick{ 0 }; // 組み立て(または中身の確認)をしたときの World の tick
	};
}
