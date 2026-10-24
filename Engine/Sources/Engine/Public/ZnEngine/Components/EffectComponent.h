#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResEffect.h> // TResourcePtr<ResEffect> は kTypeId/基底に完全型が要る
#include <ZnCore/Containers/Span.h>
#include <cstdint>
#include <cstring>
#include <vector>

namespace zen
{
	/** ゲームから渡した値の種類(bits の読み方)。資産の Input の型への変換は描画側(EffectRenderBinder)が 1 か所で行う。 */
	enum class EffectInputKind : uint8_t
	{
		Float = 0, // bits = float ×4
		Int = 1,   // bits[0] = int32
		Uint = 2,  // bits[0] = uint32
		Bool = 3,  // bits[0] = 0 / 1
	};

	/**
	* ゲームから上書きした Input 1 つ(名前のハッシュ + 種類 + 値のビット列)。整数は float を通さずビットのまま持つ
	* (float 経由だと 2^24 を超える整数が丸まる)。
	*/
	struct EffectInputValue final
	{
		uint32_t nameHash{ 0 };
		EffectInputKind kind{ EffectInputKind::Float };
		uint32_t bits[4]{ 0u, 0u, 0u, 0u };

		[[nodiscard]] float AsFloat(uint32_t i) const noexcept
		{
			float f{ 0.0f };
			std::memcpy(&f, &bits[i], sizeof(f));
			return f;
		}
	};

	/**
	* エフェクト(GPU パーティクル)コンポーネント(Docs/Design/EffectSystem.md §7)。
	* アセット参照と再生の既定値だけを持つ。シミュレーションと描画は Renderer の EffectFeature、
	* 結線は RenderIntegration の EffectRenderBinder。Effect の原点 = sibling TransformComponent。
	*/
	ZNCLASS(RequireComponent = TransformComponent, AddComponentMenu = "Rendering/Effect")
	class ZNENGINE_API EffectComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] const TResourcePtr<ResEffect>& GetEffect() const noexcept { return _effect; }
		[[nodiscard]] int32_t GetSeed() const noexcept { return _seed; }
		[[nodiscard]] bool GetPlaying() const noexcept { return _playing; }

		void SetEffect(const TResourcePtr<ResEffect>& effect) { _effect = effect; MarkChanged(); }
		void SetSeed(int32_t seed) noexcept { _seed = seed; MarkChanged(); }
		void SetPlaying(bool playing) noexcept { _playing = playing; MarkChanged(); }

		/**
		* Input を上書きする(ゲーム → Effect の唯一の口。EffectSystem.md §7)。**実行時だけの値**で保存しない。
		* 名前は Effect 資産の Inputs の名前(ハッシュ = ResEffect::InputNameHash)。資産に無い名前は描画側で無視される。
		* 型は資産側の Input の型に合わせて解釈する(float〜float4 は成分、int / uint / bool は value[0])。
		*/
		void SetInput(uint32_t nameHash, float x, float y = 0.0f, float z = 0.0f, float w = 0.0f)
		{
			const float values[4]{ x, y, z, w };
			uint32_t bits[4]{};
			std::memcpy(bits, values, sizeof(bits));
			SetInputBits(nameHash, EffectInputKind::Float, bits);
		}

		void SetInputInt(uint32_t nameHash, int32_t value)
		{
			const uint32_t bits[4]{ static_cast<uint32_t>(value), 0u, 0u, 0u };
			SetInputBits(nameHash, EffectInputKind::Int, bits);
		}

		void SetInputUint(uint32_t nameHash, uint32_t value)
		{
			const uint32_t bits[4]{ value, 0u, 0u, 0u };
			SetInputBits(nameHash, EffectInputKind::Uint, bits);
		}

		void SetInputBool(uint32_t nameHash, bool value)
		{
			const uint32_t bits[4]{ value ? 1u : 0u, 0u, 0u, 0u };
			SetInputBits(nameHash, EffectInputKind::Bool, bits);
		}

		/** 種類とビット列で上書きする(スクリプト境界の口。値の解釈は kind)。 */
		void SetInputBits(uint32_t nameHash, EffectInputKind kind, const uint32_t (&bits)[4])
		{
			for (EffectInputValue& input : _inputs)
			{
				if (input.nameHash == nameHash)
				{
					input.kind = kind;
					std::memcpy(input.bits, bits, sizeof(input.bits));
					++_inputVersion;
					MarkChanged();
					return;
				}
			}
			EffectInputValue added{};
			added.nameHash = nameHash;
			added.kind = kind;
			std::memcpy(added.bits, bits, sizeof(added.bits));
			_inputs.push_back(added);
			++_inputVersion;
			MarkChanged();
		}

		[[nodiscard]] Span<const EffectInputValue> GetInputs() const noexcept
		{
			return Span<const EffectInputValue>{ _inputs.data(), _inputs.size() };
		}

		/** Input の上書きが変わるたびに増える(描画側が「変わったときだけ」反映するため)。 */
		[[nodiscard]] uint32_t GetInputVersion() const noexcept { return _inputVersion; }

	private:
		// 再生するエフェクト(Zen.Effect)。
		ZNPROPERTY()
		TResourcePtr<ResEffect> _effect{};

		// 乱数の seed(同じ seed・同じ入力なら同じ粒の並びになる)。0 = エンティティごとに自動。
		ZNPROPERTY()
		int32_t _seed{ 0 };

		// false で新しい粒を生まない(生きている粒は寿命まで残る)。
		ZNPROPERTY()
		bool _playing{ true };

		// 実行時だけの Input の上書き(ZNPROPERTY ではない = 保存しない・スクリプトの生成ラッパにも出ない)。
		std::vector<EffectInputValue> _inputs{};
		uint32_t _inputVersion{ 0 };
	};
}
