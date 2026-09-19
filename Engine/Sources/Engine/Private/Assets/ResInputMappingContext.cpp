#include <ZnAsset/ProductBlob.h>
#include <ZnEngine/Assets/ResInputMappingContext.h>
#include <ZnEngine/Assets/Products/InputMappingContextProduct.h>
#include <ZnEngine/Engine.products.generated.h> // ProductTraits<InputMappingContextProduct>
#include <ZnCore/Logging/Log.h>
#include <optional>
#include <utility>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogInputAsset, Info, All);

		[[nodiscard]] StringView ToStringView(const std::u8string_view text) noexcept
		{
			return StringView{ text.data(), text.size() };
		}
	}

	bool ResInputMappingContext::LoadProduct(ResourceLoadContext& ctx)
	{
		// payload = ZPRB(InputMappingContextProduct)。version 不一致は Open 失敗 = 再 cook 対象(fail-loud)。
		const std::optional<ProductView<InputMappingContextProduct>> view{
			ProductView<InputMappingContextProduct>::Open(ctx.payload.Bytes()) };
		if (!view)
		{
			return false;
		}
		const InputMappingContextProduct& root{ view->Root() };
		Span<const InputProductAction> actions{};
		Span<const InputProductBinding> bindings{};
		Span<const InputProductModifier> modifiers{};
		Span<const InputProductTrigger> triggers{};
		std::u8string_view name{};
		if (!ResolveInto(*view, root.actions, actions) || !ResolveInto(*view, root.bindings, bindings)
			|| !ResolveInto(*view, root.modifiers, modifiers) || !ResolveInto(*view, root.triggers, triggers)
			|| !ResolveInto(*view, root.name, name))
		{
			return false;
		}

		input::InputSettings settings{};
		settings.actions.reserve(actions.size());
		for (const InputProductAction& action : actions)
		{
			std::u8string_view actionName{};
			if (!ResolveInto(*view, action.name, actionName) || actionName.empty())
			{
				return false;
			}
			settings.actions.push_back(input::InputActionDesc{
				.name = String{ ToStringView(actionName) },
				.valueType = static_cast<input::InputActionValueType>(action.valueType) });
		}

		input::InputContextDesc context{};
		context.name = String{ ToStringView(name) };
		context.id = SourceGuid();
		context.priority = root.priority;
		context.bindings.reserve(bindings.size());
		for (const InputProductBinding& binding : bindings)
		{
			std::u8string_view control{};
			if (!ResolveInto(*view, binding.control, control) || binding.action >= actions.size()
				|| static_cast<uint64_t>(binding.modifierStart) + binding.modifierCount > modifiers.size()
				|| static_cast<uint64_t>(binding.triggerStart) + binding.triggerCount > triggers.size())
			{
				return false;
			}
			input::InputBindingDesc desc{};
			desc.actionName = settings.actions[binding.action].name;
			if (!input::ParseControlId(ToStringView(control), desc.control))
			{
				// 文法の真実は C++(ParseControlId)。cook は文字列をそのまま焼くので、ここが唯一の検査点。
				ZEN_LOG(LogInputAsset, Error, u8"InputMappingContext '{Name}': 不明なコントロール '{Control}'",
					ToStringView(name), ToStringView(control));
				return false;
			}
			desc.valueScale = input::InputActionValue{ .x = binding.scaleX, .y = binding.scaleY, .z = binding.scaleZ };
			desc.consumeInput = binding.consume != 0;
			for (uint32_t m{ 0 }; m < binding.modifierCount; ++m)
			{
				const InputProductModifier& modifier{ modifiers[binding.modifierStart + m] };
				desc.modifiers.push_back(input::InputModifierDesc{
					.kind = static_cast<input::ModifierKind>(modifier.kind),
					.parameter0 = modifier.parameter0,
					.parameter1 = modifier.parameter1 });
			}
			for (uint32_t t{ 0 }; t < binding.triggerCount; ++t)
			{
				const InputProductTrigger& trigger{ triggers[binding.triggerStart + t] };
				desc.triggers.push_back(input::InputTriggerDesc{
					.kind = static_cast<input::TriggerKind>(trigger.kind),
					.actuationThreshold = trigger.actuationThreshold,
					.durationSeconds = trigger.durationSeconds });
			}
			context.bindings.push_back(std::move(desc));
		}
		settings.contexts.push_back(std::move(context));

		AdoptProduct(std::move(ctx.payload)); // 起こし済みなので保持は任意だが、寿命規約を他の Res と揃える
		_settings = std::move(settings);
		return true;
	}

	void ResInputMappingContext::SetSettings(input::InputSettings settings)
	{
		if (settings.contexts.empty())
		{
			settings.contexts.push_back(input::InputContextDesc{});
		}
		settings.contexts.resize(1);
		settings.contexts[0].id = SourceGuid();
		_settings = std::move(settings);
	}
}
