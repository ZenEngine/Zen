#include <ZnEngine/Camera/CameraDirector.h>
#include <ZnEngine/Components/CameraComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnCore/Math/MathUtility.h> // Math::DegreesToRadians(正典)
#include <cmath>

namespace zen
{
	namespace
	{
		[[nodiscard]] bool IsValidHandle(const EntityHandle handle) noexcept { return handle.raw != 0; }
	}

	CameraDirector::CameraDirector() = default;

	void CameraDirector::SetFallback(const CameraState& fallback)
	{
		_fallback = fallback;
		if (!_frame.hasSource && !_blending)
		{
			// source が無い間は fallback がそのまま出力(possess 時点の編集視点を即座に映す)。
			_frame.state = fallback;
		}
	}

	void CameraDirector::SetTarget(const EntityHandle entity, const CameraTransitionSpec& spec)
	{
		_target = entity;
		_pendingSpec = spec;
		_pendingCommand = true;
	}

	void CameraDirector::ClearTarget(const CameraTransitionSpec& spec)
	{
		_target = EntityHandle{};
		_pendingSpec = spec;
		_pendingCommand = true;
	}

	void CameraDirector::SetOverride(const EntityHandle entity, const CameraTransitionSpec& spec)
	{
		_override = entity;
		_pendingSpec = spec;
		_pendingCommand = true;
	}

	void CameraDirector::ClearOverride(const CameraTransitionSpec& spec)
	{
		_override = EntityHandle{};
		_pendingSpec = spec;
		_pendingCommand = true;
	}

	void CameraDirector::Cut()
	{
		_blending = false;
		++_serial;
	}

	bool CameraDirector::SampleSource(World& world, const EntityHandle entity, CameraState& outState) const
	{
		if (!IsValidHandle(entity))
		{
			return false;
		}
		Entity* const found{ world.GetEntity(entity) };
		if (found == nullptr)
		{
			return false;
		}
		const CameraComponent* const camera{ found->FindComponentByType<CameraComponent>() };
		if (camera == nullptr)
		{
			return false;
		}
		const WorldTransform transform{ ComputeWorldTransform(world, entity) };
		outState = _fallback; // 透視の near/far は fallback から引き継ぐ
		outState.position = transform.translation;
		outState.rotation = transform.rotation;
		outState.fovYRadians = Math::DegreesToRadians(camera->GetFieldOfView());
		// 投影の種類はカメラが決める(fallback が正射影 = エディタの従ビューから Play しても、透視のカメラは透視で映す)。
		outState.projection = camera->GetProjection();
		if (outState.projection == CameraProjection::Orthographic)
		{
			// 全体の高さ → 半高。奥行きは有限の範囲(farPlane>0 = BuildRenderView が [near, far] で作る)。
			outState.orthoHalfHeight = camera->GetOrthographicHeight() * 0.5f;
			outState.nearPlane = camera->GetOrthographicNearPlane();
			outState.farPlane = camera->GetOrthographicFarPlane();
		}
		outState.sourceEntityRaw = static_cast<uint64_t>(entity); // ポストプロセスのカメラ層の紐づけ
		return true;
	}

	EntityHandle CameraDirector::ResolveWinner(World& world) const
	{
		CameraState probe{};
		if (SampleSource(world, _override, probe))
		{
			return _override;
		}
		if (SampleSource(world, _target, probe))
		{
			return _target;
		}
		// 自動: 最初の CameraComponent の owner(ターゲット未指定のレベルがそのまま映る)。「最初」= 型索引の追加順
		// (まだ生きている中で最も早く追加されたもの。Docs/Design/WorldTypeIndex.md §4.5)。Entity 数には依存しない。
		const CameraComponent* const first{ world.ComponentsOf<CameraComponent>().First() };
		return first != nullptr ? first->GetOwner() : EntityHandle{};
	}

	void CameraDirector::BeginTransition(World& world, const EntityHandle winner, const CameraTransitionSpec& spec)
	{
		if (spec.IsCut())
		{
			_blending = false;
			++_serial;
		}
		else if (_blending)
		{
			// 割込み: 現在の合成値から新 source へ再遷移(RebaseFromComposite)。時計は巻き戻さない。
			_outgoing = EntityHandle{};
			_outgoingState = _frame.state;
			_elapsedSeconds = 0.0f;
			_spec = spec;
		}
		else
		{
			// 通常: 出側は Live(旧 source があれば動き続ける)。無ければ直前の出力を凍結。
			CameraState live{};
			_outgoing = SampleSource(world, _current, live) ? _current : EntityHandle{};
			_outgoingState = _frame.state;
			_elapsedSeconds = 0.0f;
			_spec = spec;
			_blending = true;
		}
		_current = winner;
	}

	void CameraDirector::Advance(World& world, const float deltaSeconds)
	{
		const float dt{ std::isfinite(deltaSeconds) && deltaSeconds > 0.0f ? deltaSeconds : 0.0f };
		bool projectionCut{ false }; // ブレンド中に出側と入側の投影が食い違い、その場でカットした

		const EntityHandle winner{ ResolveWinner(world) };
		if (!(winner == _current))
		{
			// winner の変化がコマンド由来ならその spec、source 消失など暗黙の変化なら Cut。
			// 最初の source 出現も Cut(fallback → カメラは飛ぶ=履歴を切る)。
			const CameraTransitionSpec spec{ _pendingCommand && _everResolved ? _pendingSpec : CameraTransitionSpec::Cut() };
			BeginTransition(world, winner, spec);
		}
		_pendingCommand = false; // 変わらなければ捨てる(同じ source の再指定は再遷移しない)
		_everResolved = true;

		// 入側の評価時刻の値(source が無ければ fallback)。
		CameraState incoming{};
		const bool hasSource{ SampleSource(world, _current, incoming) };
		if (!hasSource)
		{
			incoming = _fallback;
		}

		CameraState state{ incoming };
		if (_blending)
		{
			_elapsedSeconds += dt;
			// 出側: Live なら今の値へ更新、消えたらその時点の値で凍結して継続。
			if (IsValidHandle(_outgoing))
			{
				CameraState live{};
				if (SampleSource(world, _outgoing, live))
				{
					_outgoingState = live;
				}
				else
				{
					_outgoing = EntityHandle{};
				}
			}
			if (_outgoingState.projection != incoming.projection)
			{
				// 投影の種類をまたぐ補間は標準 profile の対応外(CameraModel.md §6-3)= その場でカットに切り替える。
				_blending = false;
				projectionCut = true;
			}
			else if (_elapsedSeconds >= _spec.durationSeconds)
			{
				_blending = false; // 到着: 入側に厳密一致
			}
			else
			{
				const float alpha{ EvaluateCameraBlendCurve(_spec.curve, _elapsedSeconds / _spec.durationSeconds) };
				state = BlendCameraStates(_outgoingState, incoming, alpha);
			}
		}

		// 投影の種類が変わったフレーム・投影の食い違いでブレンドをカットしたフレームは不連続
		// (深度・速度の意味が変わる / 視点が飛ぶ = テンポラル履歴を切る)。前回の出力から既に進んでいれば
		// (winner の変化の Cut・明示の Cut())二重に進めない = 消費側から見て 1 フレームの不連続は 1 つ。
		const bool projectionChanged{ _hasOutput && state.projection != _frame.state.projection };
		if ((projectionChanged || projectionCut) && _serial == _frame.discontinuitySerial)
		{
			++_serial;
		}
		_hasOutput = true;

		_frame.state = state;
		_frame.hasSource = hasSource;
		_frame.sourceEntity = hasSource ? _current : EntityHandle{};
		_frame.discontinuitySerial = _serial;
	}
}
