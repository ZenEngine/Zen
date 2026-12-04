#include <ZnEngine/Components/SplineComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldTransform.h>

#include <cstring>

namespace zen
{
	namespace
	{
		[[nodiscard]] Vector3f SafeDivide(const Vector3f& value, const Vector3f& scale) noexcept
		{
			// scale 成分が 0 の軸は割らない(ToLocalTransform と同じ退化の保険)。
			const auto divide{ [](const float v, const float s) { return (s > 1.0e-8f || s < -1.0e-8f) ? v / s : v; } };
			return Vector3f{ divide(value.GetX(), scale.GetX()), divide(value.GetY(), scale.GetY()),
				divide(value.GetZ(), scale.GetZ()) };
		}
	}

	SplineComponent::SplineComponent()
	{
		// 追加直後に見える・掴める形(+X へ 4m の直線)。エディタの新規作成値もこれ(SchemaDump が配列の既定を出す)。
		SplinePoint start{};
		SplinePoint end{};
		end.position = Vector3f{ 4.0f, 0.0f, 0.0f };
		_points.Add(start);
		_points.Add(end);
	}

	//------------------------------------------------------------------
	// 書き込み
	//------------------------------------------------------------------

	void SplineComponent::Invalidate()
	{
		_curveValid = false;
		MarkChanged();
	}

	void SplineComponent::SetPoints(const Span<const SplinePoint> points)
	{
		_points.Resize(points.size());
		for (size_t i{ 0 }; i < _points.Num(); ++i)
		{
			_points[i] = points[i];
		}
		Invalidate();
	}

	void SplineComponent::SetPoint(const uint32_t index, const SplinePoint& point)
	{
		if (index >= NumPoints())
		{
			return;
		}
		_points[index] = point;
		Invalidate();
	}

	void SplineComponent::AddPoint(const SplinePoint& point)
	{
		_points.Add(point);
		Invalidate();
	}

	void SplineComponent::InsertPoint(const uint32_t index, const SplinePoint& point)
	{
		if (index >= NumPoints())
		{
			_points.Add(point);
		}
		else
		{
			_points.Insert(index, point);
		}
		Invalidate();
	}

	void SplineComponent::RemovePoint(const uint32_t index)
	{
		if (index >= NumPoints())
		{
			return;
		}
		_points.RemoveAt(index);
		Invalidate();
	}

	void SplineComponent::ClearPoints()
	{
		_points.Resize(0);
		Invalidate();
	}

	void SplineComponent::SetPointPosition(const uint32_t index, const Vector3f& position, const SplineSpace space)
	{
		if (index >= NumPoints())
		{
			return;
		}
		_points[index].position = FromSpacePoint(position, space);
		Invalidate();
	}

	void SplineComponent::SetPointTangents(const uint32_t index, const Vector3f& arriveTangent,
		const Vector3f& leaveTangent, const SplineSpace space)
	{
		if (index >= NumPoints())
		{
			return;
		}
		SplinePoint& point{ _points[index] };
		if (point.type != SplinePointType::CurveBreak)
		{
			point.type = SplinePointType::Curve;
		}
		point.leaveTangent = FromSpaceVector(leaveTangent, space);
		point.arriveTangent = point.type == SplinePointType::Curve ? point.leaveTangent : FromSpaceVector(arriveTangent, space);
		Invalidate();
	}

	void SplineComponent::SetPointType(const uint32_t index, const SplinePointType type)
	{
		if (index >= NumPoints())
		{
			return;
		}
		// Auto → 手動へ切り替えたときに形が変わらないよう、今の(確定済みの)接線を書き写してから種類を変える。
		const SplineCurve& curve{ Curve() };
		SplinePoint& point{ _points[index] };
		if (index < curve.NumPoints())
		{
			point.arriveTangent = curve.GetArriveTangentAtPoint(index);
			point.leaveTangent = curve.GetLeaveTangentAtPoint(index);
		}
		point.type = type;
		Invalidate();
	}

	void SplineComponent::SetClosedLoop(const bool closedLoop)
	{
		_closedLoop = closedLoop;
		Invalidate();
	}

	//------------------------------------------------------------------
	// 評価
	//------------------------------------------------------------------

	uint64_t SplineComponent::HashPoints() const noexcept
	{
		// FNV-1a 64(値の中身だけ。SplinePoint の各成分を個別に食わせる = パディングを読まない)。
		uint64_t hash{ 14695981039346656037ull };
		const auto feed{ [&hash](const void* data, const size_t size)
		{
			const auto* bytes{ static_cast<const unsigned char*>(data) };
			for (size_t i{ 0 }; i < size; ++i)
			{
				hash ^= bytes[i];
				hash *= 1099511628211ull;
			}
		} };
		const auto feedVector{ [&feed](const Vector3f& v)
		{
			const float values[3]{ v.GetX(), v.GetY(), v.GetZ() };
			feed(values, sizeof(values));
		} };
		const uint32_t count{ static_cast<uint32_t>(_points.Num()) };
		feed(&count, sizeof(count));
		feed(&_closedLoop, sizeof(_closedLoop));
		for (const SplinePoint& point : _points)
		{
			feedVector(point.position);
			feedVector(point.arriveTangent);
			feedVector(point.leaveTangent);
			const auto type{ static_cast<uint8_t>(point.type) };
			feed(&type, sizeof(type));
		}
		return hash;
	}

	const SplineCurve& SplineComponent::Curve() const
	{
		// 古さの判定。reflection 経由の書き込み(エディタ同期・C#)は setter を通らないが MarkChanged は通る:
		//  - 変更マークの tick が組み立て時と違う → 書き換えられた。
		//  - tick が同じでも、組み立てたのがその tick のフレーム内なら、同じフレームのうちに後から書かれたかもしれない
		//    (MarkChanged は同一 tick の再マークで tick を動かさない)→ 中身のハッシュで確かめる。
		//  - 組み立てたのが最後のマークより後のフレームなら、以後の書き込みは必ず tick を動かす → そのまま使える。
		const World* world{ GetWorld() };
		const uint32_t changedTick{ GetChangedTick() };
		if (_curveValid && changedTick == _curveTick)
		{
			if (world != nullptr && _curveBuiltAtTick != changedTick)
			{
				return _curve;
			}
			if (HashPoints() == _curveHash)
			{
				_curveBuiltAtTick = world != nullptr ? world->CurrentChangeTick() : 0;
				return _curve;
			}
		}
		_curve.Build(Points(), _closedLoop);
		_curveValid = true;
		_curveTick = changedTick;
		_curveHash = HashPoints();
		_curveBuiltAtTick = world != nullptr ? world->CurrentChangeTick() : 0;
		return _curve;
	}

	bool SplineComponent::TryGetWorldTransform(Vector3f& outTranslation, Quaternion& outRotation, Vector3f& outScale) const
	{
		World* world{ GetWorld() };
		if (world == nullptr || GetOwner() == EntityHandle{})
		{
			return false;
		}
		const WorldTransform transform{ ComputeWorldTransform(*world, GetOwner()) };
		outTranslation = transform.translation;
		outRotation = transform.rotation;
		outScale = transform.scale;
		return true;
	}

	Vector3f SplineComponent::ToSpacePoint(const Vector3f& local, const SplineSpace space) const
	{
		Vector3f translation{};
		Quaternion rotation{ Quaternion::Identity };
		Vector3f scale{ 1.0f, 1.0f, 1.0f };
		if (space == SplineSpace::Local || !TryGetWorldTransform(translation, rotation, scale))
		{
			return local;
		}
		return translation + rotation.RotateVector(scale * local);
	}

	Vector3f SplineComponent::ToSpaceVector(const Vector3f& local, const SplineSpace space) const
	{
		Vector3f translation{};
		Quaternion rotation{ Quaternion::Identity };
		Vector3f scale{ 1.0f, 1.0f, 1.0f };
		if (space == SplineSpace::Local || !TryGetWorldTransform(translation, rotation, scale))
		{
			return local;
		}
		return rotation.RotateVector(scale * local);
	}

	Vector3f SplineComponent::FromSpacePoint(const Vector3f& value, const SplineSpace space) const
	{
		Vector3f translation{};
		Quaternion rotation{ Quaternion::Identity };
		Vector3f scale{ 1.0f, 1.0f, 1.0f };
		if (space == SplineSpace::Local || !TryGetWorldTransform(translation, rotation, scale))
		{
			return value;
		}
		return SafeDivide(rotation.Conjugated().RotateVector(value - translation), scale);
	}

	Vector3f SplineComponent::FromSpaceVector(const Vector3f& value, const SplineSpace space) const
	{
		Vector3f translation{};
		Quaternion rotation{ Quaternion::Identity };
		Vector3f scale{ 1.0f, 1.0f, 1.0f };
		if (space == SplineSpace::Local || !TryGetWorldTransform(translation, rotation, scale))
		{
			return value;
		}
		return SafeDivide(rotation.Conjugated().RotateVector(value), scale);
	}

	Vector3f SplineComponent::GetLocationAtKey(const float key, const SplineSpace space) const
	{
		return ToSpacePoint(Curve().GetPositionAtKey(key), space);
	}

	Vector3f SplineComponent::GetTangentAtKey(const float key, const SplineSpace space) const
	{
		return ToSpaceVector(Curve().GetTangentAtKey(key), space);
	}

	Vector3f SplineComponent::GetDirectionAtKey(const float key, const SplineSpace space) const
	{
		const SplineCurve& curve{ Curve() };
		Vector3f direction{ curve.GetTangentAtKey(key) };
		if (direction.LengthSquared() < 1.0e-12f)
		{
			// 接線が潰れている(Constant 区間・重なった点): 前後の位置の差で向きを拾う。
			constexpr float kProbe{ 1.0e-3f };
			direction = curve.GetPositionAtKey(key + kProbe) - curve.GetPositionAtKey(key - kProbe);
		}
		direction = ToSpaceVector(direction, space);
		const float length{ direction.Length() };
		return length > 1.0e-8f ? direction / length : Vector3f{ 0.0f, 0.0f, 1.0f };
	}

	Quaternion SplineComponent::GetRotationAtKey(const float key, const SplineSpace space, const Vector3f& up) const
	{
		return Quaternion::FromLookRotation(GetDirectionAtKey(key, space), up);
	}

	float SplineComponent::FindKeyClosestTo(const Vector3f& position, const SplineSpace space) const
	{
		return Curve().FindNearestKey(FromSpacePoint(position, space));
	}
}
