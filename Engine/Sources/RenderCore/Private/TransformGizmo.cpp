#include <ZnRenderCore/TransformGizmo.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnCore/Math/MathUtility.h>
#include <cmath>
#include <cstring>

namespace zen
{
	namespace
	{
		// ピック閾値(物理px の基準値)。ギズモは画面一定サイズなので px 閾値も一定になる。
		// 判定時に DPI 倍率を掛ける(見た目のサイズと当たり判定を同じ比率で保つ)。
		constexpr float kAxisPickPx{ 8.0f };
		constexpr float kCenterPickPx{ TransformGizmo::kCenterRadius * TransformGizmo::kScreenSizePx + 2.0f };
		constexpr float kMinFadeForPick{ 0.35f }; // フェードアウト中のハンドルは掴めない

		// 列優先 Matrix44f × (x,y,z,w) の手動乗算(結果 w も返す)。
		struct Homogeneous final
		{
			float x, y, z, w;
		};

		Homogeneous MultiplyPoint(const Matrix44f& matrix, float x, float y, float z, float w)
		{
			float m[16];
			std::memcpy(m, &matrix, sizeof(m));
			return Homogeneous{
				m[0] * x + m[4] * y + m[8] * z + m[12] * w,
				m[1] * x + m[5] * y + m[9] * z + m[13] * w,
				m[2] * x + m[6] * y + m[10] * z + m[14] * w,
				m[3] * x + m[7] * y + m[11] * z + m[15] * w,
			};
		}

		// world → viewport px。カメラ背後(w<=0)は false。
		bool WorldToScreen(const GizmoFrameView& view, const Vector3f& p, float& outX, float& outY)
		{
			const Homogeneous clip{ MultiplyPoint(view.viewProj, p.GetX(), p.GetY(), p.GetZ(), 1.0f) };
			if (clip.w <= 1.0e-6f)
			{
				return false;
			}
			const float invW{ 1.0f / clip.w };
			outX = (clip.x * invW * 0.5f + 0.5f) * view.viewportWidth;
			outY = (0.5f - clip.y * invW * 0.5f) * view.viewportHeight;
			return true;
		}

		// マウス px → ワールドレイ。reverse-Z の近平面(z=1)を逆投影する(Grid.slang と同じ NaN 回避)。
		// 透視: 原点 = カメラ位置・方向 = カメラ→近平面点。正射影: 原点 = 近平面点(画素ごとに異なる)・
		// 方向 = 視線(全画素で平行)。正射影でカメラ位置を原点にすると画面端ほどレイが斜めに走り、
		// ハンドルの当たりとドラッグ拘束が滑る。
		void PointerRay(const GizmoFrameView& view, float px, float py, Vector3f& outOrigin, Vector3f& outDir)
		{
			const float ndcX{ (px / view.viewportWidth) * 2.0f - 1.0f };
			const float ndcY{ 1.0f - (py / view.viewportHeight) * 2.0f };
			const Homogeneous nearH{ MultiplyPoint(view.invViewProj, ndcX, ndcY, 1.0f, 1.0f) };
			const float invW{ (std::abs(nearH.w) > 1.0e-12f) ? (1.0f / nearH.w) : 0.0f };
			const Vector3f nearWorld{ nearH.x * invW, nearH.y * invW, nearH.z * invW };
			if (view.orthographic)
			{
				// 正射影の near はカメラ背後へ大きく張り出している(RenderViewBuilder)ため、near 平面点を
				// そのまま原点にすると視軸方向の巨大な座標で fp32 が量子化される。視軸成分を落として
				// カメラ平面上の点を原点にする(平行レイなので交差結果は不変)。
				const Vector3f offset{ nearWorld - view.cameraPos };
				outOrigin = view.cameraPos + offset
					- view.cameraForward * Vector3f::Dot(offset, view.cameraForward);
				outDir = view.cameraForward;
				return;
			}
			outOrigin = view.cameraPos;
			const Vector3f dir{ nearWorld - view.cameraPos };
			const float length{ dir.Length() };
			outDir = (length > 1.0e-8f) ? dir * (1.0f / length) : view.cameraForward;
		}

		// 2D の点と線分の距離。
		float DistancePointSegment2D(float px, float py, float ax, float ay, float bx, float by)
		{
			const float abx{ bx - ax };
			const float aby{ by - ay };
			const float lenSq{ abx * abx + aby * aby };
			float t{ 0.0f };
			if (lenSq > 1.0e-8f)
			{
				t = ((px - ax) * abx + (py - ay) * aby) / lenSq;
				t = (t < 0.0f) ? 0.0f : ((t > 1.0f) ? 1.0f : t);
			}
			const float cx{ ax + abx * t - px };
			const float cy{ ay + aby * t - py };
			return std::sqrt(cx * cx + cy * cy);
		}

		/**
		* 直線 L(t) = lineOrigin + lineDir*t 上で、レイ R(s) = rayOrigin + rayDir*s に最も近い t を求める。
		* |L(t) - R(s)|² の偏微分 = 0 から:
		*   t - b·s = d·u,  b·t - s = r·u  (b = d·r, u = rayOrigin - lineOrigin, d = lineDir, r = rayDir)
		*   → t = (d·u - b·(r·u)) / (1 - b²)
		* ほぼ平行(1-b² ≈ 0)は解けないので false。
		*/
		bool ClosestParamOnLineToRay(const Vector3f& lineOrigin, const Vector3f& lineDir,
			const Vector3f& rayOrigin, const Vector3f& rayDir, float& outT)
		{
			const float b{ Vector3f::Dot(lineDir, rayDir) };
			const float denom{ 1.0f - b * b };
			if (std::abs(denom) < 1.0e-5f)
			{
				return false;
			}
			const Vector3f u{ rayOrigin - lineOrigin };
			outT = (Vector3f::Dot(lineDir, u) - b * Vector3f::Dot(rayDir, u)) / denom;
			return true;
		}

		// レイと平面(point, normal)の交差。前方(t>0)のみ true。
		bool RayPlane(const Vector3f& rayOrigin, const Vector3f& rayDir,
			const Vector3f& planePoint, const Vector3f& planeNormal, Vector3f& outHit)
		{
			const float denom{ Vector3f::Dot(rayDir, planeNormal) };
			if (std::abs(denom) < 1.0e-6f)
			{
				return false;
			}
			const float t{ Vector3f::Dot(planePoint - rayOrigin, planeNormal) / denom };
			if (t <= 0.0f)
			{
				return false;
			}
			outHit = rayOrigin + rayDir * t;
			return true;
		}

		float Saturate(float v)
		{
			return (v < 0.0f) ? 0.0f : ((v > 1.0f) ? 1.0f : v);
		}

		// 軸まわり angle ラジアンの回転(q = { axis·sin(θ/2), cos(θ/2) })。axis は正規化済み前提。
		Quaternion QuaternionFromAxisAngle(const Vector3f& axis, float angle)
		{
			const float half{ angle * 0.5f };
			const float s{ std::sin(half) };
			return Quaternion{ axis.GetX() * s, axis.GetY() * s, axis.GetZ() * s, std::cos(half) };
		}
	}

	TransformGizmo& TransformGizmo::Get() noexcept
	{
		static TransformGizmo instance{};
		return instance;
	}

	bool TransformGizmo::ProjectToScreen(const GizmoFrameView& view, const Vector3f& world, float& outX, float& outY) noexcept
	{
		return WorldToScreen(view, world, outX, outY);
	}

	float TransformGizmo::WorldPerPixel(const GizmoFrameView& view, const Vector3f& world) noexcept
	{
		// Update の画面一定サイズと同じ換算(透視 = 2d / (projScaleY × 高さ)、正射影 = 距離を掛けない)。
		const float depthFactor{ view.orthographic ? 1.0f : (world - view.cameraPos).Length() };
		return (view.projScaleY > 1.0e-6f && depthFactor > 1.0e-6f && view.viewportHeight > 0.0f)
			? (2.0f * depthFactor / (view.projScaleY * view.viewportHeight)) : 0.0f;
	}

	bool TransformGizmo::BeginPress() noexcept
	{
		// Select モードはハンドルを一切掴ませない(Update が呼ばれず _hover が stale でも安全側)。
		if (!_visible || _mode == GizmoMode::Select || _hover == GizmoHandle::None)
		{
			return false;
		}
		_pressPending = true;
		return true;
	}

	void TransformGizmo::EndPress() noexcept
	{
		_pressPending = false;
		_dragging = false;
		_active = GizmoHandle::None;
	}

	GizmoFrameView TransformGizmo::MakeFrameView(const RenderView& view)
	{
		GizmoFrameView frameView{};
		// 描画(ViewConstantsUnjittered)と同じ unjittered 行列でピック/ドラッグを解く(TAA 後のオーバーレイ)。
		frameView.viewProj = view.UnjitteredViewProj();
		frameView.invViewProj = view.UnjitteredViewProj().InverseFast();
		frameView.viewportWidth = static_cast<float>(view.OutputWidth());  // ヒット判定は出力解像度(マウス座標系)
		frameView.viewportHeight = static_cast<float>(view.OutputHeight());
		float m[16];
		const Matrix44f viewToWorld{ view.WorldToView().InverseFast() };
		std::memcpy(m, &viewToWorld, sizeof(m));
		frameView.cameraPos = Vector3f{ m[12], m[13], m[14] };
		// 視線 = viewToWorld の列 2(ビュー +Z のワールド表現)の反転(右手系)。
		frameView.cameraForward = Vector3f{ -m[8], -m[9], -m[10] }.NormalizedUnsafe();
		std::memcpy(m, &view.ViewToClip(), sizeof(m));
		frameView.projScaleY = m[5]; // 列優先の m[1][1] = cot(fovY/2)(正射影は 1/halfHeight)
		frameView.orthographic = m[11] == 0.0f; // w 行が -z と結合しない = 正射影(GridPass と同じ判定)
		return frameView;
	}

	void TransformGizmo::PublishDrawState() noexcept
	{
		_drawState.visible = _visible && _mode != GizmoMode::Select;
		_drawState.mode = _mode;
		_drawState.activeViewId = _activeViewId;
		_drawState.position = _position;
		_drawState.worldSize = _worldSize;
		for (uint32_t i{ 0 }; i < 3; ++i)
		{
			_drawState.axes[i] = _axes[i];
			_drawState.axisFade[i] = _axisFade[i];
			_drawState.planeFade[i] = _planeFade[i];
		}
		_drawState.hover = _hover;
		_drawState.active = ActiveHandle();
	}

	void TransformGizmo::Update(const GizmoFrameView& view)
	{
		if (!_visible || _mode == GizmoMode::Select || view.viewportWidth <= 0.0f || view.viewportHeight <= 0.0f)
		{
			_hover = GizmoHandle::None;
			_pressPending = false;
			return;
		}

		// ---- 画面一定サイズ: 高さ 1px が占めるワールド量。透視 = 距離 d で 2d / (projScaleY × viewportHeight)、
		// 正射影 = 2 / (projScaleY × viewportHeight)(projScaleY = 1/halfHeight。距離に依らない。距離を掛けると
		// カメラを平行移動=パンしただけでギズモが伸縮する)。 ----
		const float distance{ (_position - view.cameraPos).Length() };
		const float depthFactor{ view.orthographic ? 1.0f : distance };
		const float worldPerPixel{ (view.projScaleY > 1.0e-6f && depthFactor > 1.0e-6f)
			? (2.0f * depthFactor / (view.projScaleY * view.viewportHeight)) : 0.0f };
		_worldSize = kScreenSizePx * _dpiScale * worldPerPixel; // DPI 追従(高DPIで縮まない)
		if (_worldSize <= 0.0f)
		{
			_hover = GizmoHandle::None;
			_pressPending = false;
			return;
		}

		// ---- 実効軸(World=単位軸 / Local=ターゲット回転)とフェード。 ----
		// 視線とほぼ平行な軸(ドラッグ不能)・ほぼ edge-on の平面はフェードアウトして掴めなくする。
		// 正射影の視線は位置に依らず一定(cameraForward)。
		const Vector3f viewDir{ view.orthographic ? view.cameraForward
			: (distance > 1.0e-6f) ? (_position - view.cameraPos) * (1.0f / distance) : view.cameraForward };
		// スケールはローカル軸固定(非一様スケールはローカスペースでのみ意味を持つ)。
		const bool localAxes{ _space == GizmoSpace::Local || _mode == GizmoMode::Scale };
		for (uint32_t i{ 0 }; i < 3; ++i)
		{
			const Vector3f unit{ (i == 0) ? 1.0f : 0.0f, (i == 1) ? 1.0f : 0.0f, (i == 2) ? 1.0f : 0.0f };
			_axes[i] = localAxes ? _rotation.RotateVector(unit) : unit;
			const float parallel{ std::abs(Vector3f::Dot(_axes[i], viewDir)) };
			_axisFade[i] = Saturate((0.995f - parallel) / 0.025f);      // |dot|>0.97 で消え始める
			_planeFade[i] = Saturate((parallel - 0.08f) / 0.12f);       // 平面/リング(法線=軸)は edge-on で消す
		}

		if (!_pointerValid)
		{
			_hover = GizmoHandle::None;
			_pressPending = false;
			return;
		}
		Vector3f rayOrigin{}, rayDir{};
		PointerRay(view, _pointerX, _pointerY, rayOrigin, rayDir);

		if (_dragging)
		{
			ApplyDrag(view, rayOrigin, rayDir);
			return;
		}

		ResolveHover(view, rayOrigin, rayDir);

		if (_pressPending)
		{
			_pressPending = false;
			if (_hover != GizmoHandle::None)
			{
				BeginDrag(view, rayOrigin, rayDir);
			}
		}
	}

	void TransformGizmo::ResolveHover(const GizmoFrameView& view, const Vector3f& rayOrigin, const Vector3f& rayDir)
	{
		_hover = GizmoHandle::None;

		// ---- 回転モード: 3 リング(法線=軸)のスクリーン距離でホバー判定。他ハンドルは無い。 ----
		if (_mode == GizmoMode::Rotate)
		{
			constexpr uint32_t kRingSamples{ 48 };
			float bestRingDistance{ kAxisPickPx * _dpiScale };
			for (uint32_t i{ 0 }; i < 3; ++i)
			{
				if (_planeFade[i] < kMinFadeForPick)
				{
					continue; // edge-on のリングはレイ交差が不安定なので掴めない
				}
				const Vector3f& basisU{ _axes[(i + 1) % 3] };
				const Vector3f& basisV{ _axes[(i + 2) % 3] };
				const float radius{ kRingRadius * _worldSize };
				float prevX{ 0.0f }, prevY{ 0.0f };
				bool prevValid{ false };
				for (uint32_t s{ 0 }; s <= kRingSamples; ++s)
				{
					const float t{ 2.0f * Math::Pi * static_cast<float>(s % kRingSamples) / kRingSamples };
					const Vector3f p{ _position + (basisU * std::cos(t) + basisV * std::sin(t)) * radius };
					float sx, sy;
					const bool valid{ WorldToScreen(view, p, sx, sy) };
					if (valid && prevValid)
					{
						const float d{ DistancePointSegment2D(_pointerX, _pointerY, prevX, prevY, sx, sy) };
						if (d < bestRingDistance)
						{
							bestRingDistance = d;
							_hover = static_cast<GizmoHandle>(static_cast<uint8_t>(GizmoHandle::AxisX) + i);
						}
					}
					prevX = sx;
					prevY = sy;
					prevValid = valid;
				}
			}
			return;
		}

		// 優先度: 軸(最も使う)→ 平面(領域ヒット)→ 中心。ギズモは画面一定サイズなので閾値は px 定数。
		// ---- 軸: 矢印線分のスクリーン距離(移動/スケール共通)。 ----
		float bestAxisDistance{ kAxisPickPx * _dpiScale };
		for (uint32_t i{ 0 }; i < 3; ++i)
		{
			if (_axisFade[i] < kMinFadeForPick)
			{
				continue;
			}
			float ax, ay, bx, by;
			if (!WorldToScreen(view, _position + _axes[i] * (kShaftStart * _worldSize), ax, ay)
				|| !WorldToScreen(view, _position + _axes[i] * (kHeadEnd * _worldSize), bx, by))
			{
				continue;
			}
			const float d{ DistancePointSegment2D(_pointerX, _pointerY, ax, ay, bx, by) };
			if (d < bestAxisDistance)
			{
				bestAxisDistance = d;
				_hover = static_cast<GizmoHandle>(static_cast<uint8_t>(GizmoHandle::AxisX) + i);
			}
		}
		if (_hover != GizmoHandle::None)
		{
			return;
		}

		// ---- スケールモード: 軸 + 中心(一様スケール)のみ。平面ハンドルは無い。 ----
		if (_mode == GizmoMode::Scale)
		{
			float cx, cy;
			if (WorldToScreen(view, _position, cx, cy))
			{
				const float dx{ _pointerX - cx };
				const float dy{ _pointerY - cy };
				if (std::sqrt(dx * dx + dy * dy) < kCenterPickPx * _dpiScale)
				{
					_hover = GizmoHandle::Screen; // Screen = 一様スケール
				}
			}
			return;
		}

		// ---- 平面クアッド: レイ交差してローカル 2 軸の範囲内か(手前のヒットを優先)。 ----
		float bestPlaneT{ 3.4e38f };
		for (uint32_t i{ 0 }; i < 3; ++i)
		{
			if (_planeFade[i] < kMinFadeForPick)
			{
				continue;
			}
			const Vector3f& normal{ _axes[i] };
			const Vector3f& axisU{ _axes[(i + 1) % 3] };
			const Vector3f& axisV{ _axes[(i + 2) % 3] };
			Vector3f hit{};
			if (!RayPlane(rayOrigin, rayDir, _position, normal, hit))
			{
				continue;
			}
			const Vector3f local{ hit - _position };
			const float u{ Vector3f::Dot(local, axisU) };
			const float v{ Vector3f::Dot(local, axisV) };
			const float qMin{ kPlaneMin * _worldSize };
			const float qMax{ kPlaneMax * _worldSize };
			if (u < qMin || u > qMax || v < qMin || v > qMax)
			{
				continue;
			}
			const float t{ (hit - rayOrigin).Length() };
			if (t < bestPlaneT)
			{
				bestPlaneT = t;
				_hover = static_cast<GizmoHandle>(static_cast<uint8_t>(GizmoHandle::PlaneYZ) + i);
			}
		}
		if (_hover != GizmoHandle::None)
		{
			return;
		}

		// ---- 中心ディスク(ビュー平面移動)。 ----
		float cx, cy;
		if (WorldToScreen(view, _position, cx, cy))
		{
			const float dx{ _pointerX - cx };
			const float dy{ _pointerY - cy };
			if (std::sqrt(dx * dx + dy * dy) < kCenterPickPx * _dpiScale)
			{
				_hover = GizmoHandle::Screen;
			}
		}
	}

	void TransformGizmo::BeginDrag(const GizmoFrameView& view, const Vector3f& rayOrigin, const Vector3f& rayDir)
	{
		_active = _hover;
		_dragStartPos = _position;

		switch (_active)
		{
		case GizmoHandle::AxisX:
		case GizmoHandle::AxisY:
		case GizmoHandle::AxisZ:
		{
			const uint32_t i{ static_cast<uint32_t>(_active) - static_cast<uint32_t>(GizmoHandle::AxisX) };
			_dragAxis = _axes[i];
			if (_mode == GizmoMode::Rotate)
			{
				// リング: 回転平面(法線=軸)との交点から開始ベクトルを取る。
				Vector3f hit{};
				if (!RayPlane(rayOrigin, rayDir, _position, _dragAxis, hit))
				{
					_active = GizmoHandle::None;
					return;
				}
				const Vector3f offset{ hit - _position };
				const float length{ offset.Length() };
				if (length < 1.0e-5f)
				{
					_active = GizmoHandle::None;
					return; // 中心ちょうど=方向が定まらない
				}
				_dragStartVector = offset * (1.0f / length);
				_dragStartRotation = _rotation;
				break;
			}
			// 移動/スケール: 軸ライン上の最近接パラメータ。
			if (!ClosestParamOnLineToRay(_position, _dragAxis, rayOrigin, rayDir, _dragStartParam))
			{
				_active = GizmoHandle::None;
				return; // 視線とほぼ平行(フェードで通常来ないが保険)
			}
			if (_mode == GizmoMode::Scale)
			{
				if (std::abs(_dragStartParam) < 1.0e-4f)
				{
					_active = GizmoHandle::None;
					return; // 中心ちょうど=倍率が定まらない(ハンドルは中心から離れているので通常来ない)
				}
				_dragStartScale = _scale;
			}
			break;
		}
		case GizmoHandle::PlaneYZ:
		case GizmoHandle::PlaneZX:
		case GizmoHandle::PlaneXY:
		{
			const uint32_t i{ static_cast<uint32_t>(_active) - static_cast<uint32_t>(GizmoHandle::PlaneYZ) };
			_dragPlaneNormal = _axes[i];
			if (!RayPlane(rayOrigin, rayDir, _position, _dragPlaneNormal, _dragStartHit))
			{
				_active = GizmoHandle::None;
				return;
			}
			break;
		}
		case GizmoHandle::Screen:
		{
			// ビュー平面拘束: ギズモ位置を通る、視線に垂直な平面(移動=平面移動 / スケール=一様スケール)。
			const Vector3f toGizmo{ _position - view.cameraPos };
			const float length{ toGizmo.Length() };
			_dragPlaneNormal = view.orthographic ? view.cameraForward
				: (length > 1.0e-6f) ? toGizmo * (1.0f / length) : view.cameraForward;
			if (!RayPlane(rayOrigin, rayDir, _position, _dragPlaneNormal, _dragStartHit))
			{
				_active = GizmoHandle::None;
				return;
			}
			if (_mode == GizmoMode::Scale)
			{
				_dragStartDistance = (_dragStartHit - _position).Length();
				if (_dragStartDistance < 1.0e-5f)
				{
					_active = GizmoHandle::None;
					return; // 中心ちょうど=倍率が定まらない
				}
				_dragStartScale = _scale;
			}
			break;
		}
		default:
			return;
		}
		_dragging = true;
	}

	void TransformGizmo::ApplyDrag(const GizmoFrameView& /*view*/, const Vector3f& rayOrigin, const Vector3f& rayDir)
	{
		switch (_active)
		{
		case GizmoHandle::AxisX:
		case GizmoHandle::AxisY:
		case GizmoHandle::AxisZ:
		{
			// 拘束は**開始時**の位置・軸で固定する(ドラッグ中に拘束が動くとカーソルから滑る)。
			if (_mode == GizmoMode::Rotate)
			{
				Vector3f hit{};
				if (RayPlane(rayOrigin, rayDir, _dragStartPos, _dragAxis, hit))
				{
					const Vector3f offset{ hit - _dragStartPos };
					const float length{ offset.Length() };
					if (length > 1.0e-5f)
					{
						const Vector3f current{ offset * (1.0f / length) };
						// 符号付き角度: atan2(sin, cos)。sin は外積の軸成分(リング法線=回転軸)。
						const float cosAngle{ Vector3f::Dot(_dragStartVector, current) };
						const float sinAngle{ Vector3f::Dot(Vector3f::Cross(_dragStartVector, current), _dragAxis) };
						const float angle{ std::atan2(sinAngle, cosAngle) };
						_rotation = QuaternionFromAxisAngle(_dragAxis, angle) * _dragStartRotation;
					}
				}
				break;
			}
			float t{ 0.0f };
			if (ClosestParamOnLineToRay(_dragStartPos, _dragAxis, rayOrigin, rayDir, t))
			{
				if (_mode == GizmoMode::Scale)
				{
					// 掴んだ点の軸パラメータ比 = 倍率。該当ローカル軸の成分だけ伸縮する。
					const float factor{ t / _dragStartParam };
					const uint32_t i{ static_cast<uint32_t>(_active) - static_cast<uint32_t>(GizmoHandle::AxisX) };
					float s[3]{ _dragStartScale.GetX(), _dragStartScale.GetY(), _dragStartScale.GetZ() };
					s[i] *= factor;
					_scale = Vector3f{ s[0], s[1], s[2] };
				}
				else
				{
					_position = _dragStartPos + _dragAxis * (t - _dragStartParam);
				}
			}
			break;
		}
		case GizmoHandle::PlaneYZ:
		case GizmoHandle::PlaneZX:
		case GizmoHandle::PlaneXY:
		case GizmoHandle::Screen:
		{
			Vector3f hit{};
			if (RayPlane(rayOrigin, rayDir, _dragStartPos, _dragPlaneNormal, hit))
			{
				if (_mode == GizmoMode::Scale && _active == GizmoHandle::Screen)
				{
					// 一様スケール: 中心からの距離比 = 倍率(全成分)。
					const float factor{ (hit - _dragStartPos).Length() / _dragStartDistance };
					_scale = _dragStartScale * factor;
				}
				else
				{
					_position = _dragStartPos + (hit - _dragStartHit);
				}
			}
			break;
		}
		default:
			break;
		}
	}
}
