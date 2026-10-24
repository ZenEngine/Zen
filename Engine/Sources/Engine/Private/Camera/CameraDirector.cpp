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
		outState = _fallback; // near/far/投影種別は fallback から引き継ぐ
		outState.position = transform.translation;
		outState.rotation = transform.rotation;
		outState.fovYRadians = Math::DegreesToRadians(camera->GetFieldOfView());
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
			if (_elapsedSeconds >= _spec.durationSeconds)
			{
				_blending = false; // 到着: 入側に厳密一致
			}
			else
			{
				const float alpha{ EvaluateCameraBlendCurve(_spec.curve, _elapsedSeconds / _spec.durationSeconds) };
				state = BlendCameraStates(_outgoingState, incoming, alpha);
			}
		}

		_frame.state = state;
		_frame.hasSource = hasSource;
		_frame.sourceEntity = hasSource ? _current : EntityHandle{};
		_frame.discontinuitySerial = _serial;
	}
}
