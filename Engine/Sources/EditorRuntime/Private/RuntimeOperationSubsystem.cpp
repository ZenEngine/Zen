#include <ZnEditorRuntime/RuntimeOperationSubsystem.h>

#include <ZnEditorRuntime/EditorLinkMessages.h>
#include <ZnEditorRuntime/EditorLinkSubsystem.h>
#include <ZnEditorRuntime/EditorMessageDispatcher.h>
#include <ZnEditorRuntime/EditorRuntime.products.generated.h>

#include <ZnCore/Logging/Log.h>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRuntimeOperation, Info, All);

	RuntimeOperationSubsystem::RuntimeOperationSubsystem(EditorEngine& editor)
		: EditorSubsystem{ editor }
	{
	}

	RuntimeOperationSubsystem::~RuntimeOperationSubsystem() = default;

	void RuntimeOperationSubsystem::DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const
	{
		builder.Required<EditorLinkSubsystem>();
	}

	void RuntimeOperationSubsystem::Initialize(EditorSubsystemCollection& collection)
	{
		_link = &collection.GetRequired<EditorLinkSubsystem>();
		_link->Messages().Register<RuntimeOperationMsg>(
			[this](const RuntimeOperationMsg& msg, const ProductView<RuntimeOperationMsg>& view)
			{
				const std::u8string_view name{ view.ResolveOr(msg.name) };
				const std::u8string_view params{ view.ResolveOr(msg.paramsJson) };
				const auto it{ _handlers.find(std::u8string{ name }) };
				if (it == _handlers.end())
				{
					std::u8string error{ u8"unknown runtime operation: " };
					error += name;
					Reply(msg.requestId, false, {}, error);
					return;
				}
				it->second(msg.requestId, params);
			});
	}

	void RuntimeOperationSubsystem::Deinitialize()
	{
		if (_link != nullptr)
		{
			_link->Messages().Unregister<RuntimeOperationMsg>();
		}
		_handlers.clear();
		_link = nullptr;
	}

	void RuntimeOperationSubsystem::Register(const std::u8string_view name, Handler handler)
	{
		_handlers.insert_or_assign(std::u8string{ name }, std::move(handler));
	}

	bool RuntimeOperationSubsystem::Has(const std::u8string_view name) const
	{
		return _handlers.contains(std::u8string{ name });
	}

	void RuntimeOperationSubsystem::Reply(
		const uint64_t requestId, const bool ok, const std::u8string_view resultJson, const std::u8string_view error)
	{
		if (_link == nullptr)
		{
			return;
		}
		if (!ok)
		{
			const std::u8string errorText{ error };
			ZEN_LOG(LogRuntimeOperation, Warning, u8"[op] request {Id} failed: {Error}", requestId, errorText.c_str());
		}
		_link->Send<RuntimeOperationResultMsg>([&](ProductBlobBuilder<RuntimeOperationResultMsg>& builder)
			{
				builder.Root().requestId = requestId;
				builder.Root().ok = ok ? 1 : 0;
				builder.Root().resultJson = builder.AppendString(resultJson.empty() ? std::u8string_view{ u8"{}" } : resultJson);
				builder.Root().error = builder.AppendString(error);
			});
	}
}
