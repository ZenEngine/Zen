#include <ZnEditorRuntime/ViewportCaptureSubsystem.h>

#include <ZnEditorRuntime/EditorLinkMessages.h>
#include <ZnEditorRuntime/EditorLinkSubsystem.h>
#include <ZnEditorRuntime/EditorMessageDispatcher.h>
#include <ZnEditorRuntime/EditorRuntime.products.generated.h>
#include <ZnEditorRuntime/SceneViewportSubsystem.h>
#include <ZnEditorRuntime/PreviewSessionSubsystem.h> // アセットプレビュー窓(source = 1)の viewport 解決

#include <ZnCore/Logging/Log.h>
#include <ZnEngine/IViewportClient.h>
#include <ZnEngine/ViewportContext.h>
#include <ZnUi/UiApplication.h>
#include <ZnUi/UiRenderer.h>

// PNG エンコーダは Ui モジュール(別 DLL)にも実装があるが export されていないので、この翻訳単位に静的実装を持つ。
// stb 内部の sprintf(C4996)と未使用 static 関数(C4505)は警告=エラーに当たるため、サードパーティに限り抑制する。
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#pragma warning(push)
#pragma warning(disable : 4996 4505)
#include <stb_image_write.h>
#pragma warning(pop)

#include <algorithm>
#include <vector>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogViewportCapture, Info, All);

	namespace
	{
		// BGRA8(rowPitch 詰め)→ RGB8 を、幅/高さの上限に収まる整数縮小率でボックスフィルタしながら詰める。
		// 縮小率は ceil(max(w/maxW, h/maxH))(整数)。元が上限以下なら 1(=スウィズルのみ)。
		void ToRgbDownscaled(const ViewportCaptureResult& capture, const uint32_t maxWidth,
			const uint32_t maxHeight, std::vector<uint8_t>& outRgb, uint32_t& outWidth, uint32_t& outHeight)
		{
			uint32_t factor{ 1 };
			while (capture.width / factor > maxWidth || capture.height / factor > maxHeight)
			{
				++factor;
			}
			outWidth = (std::max)(1u, capture.width / factor);
			outHeight = (std::max)(1u, capture.height / factor);
			outRgb.resize(static_cast<size_t>(outWidth) * outHeight * 3u);
			const uint32_t samples{ factor * factor };
			for (uint32_t y = 0; y < outHeight; ++y)
			{
				for (uint32_t x = 0; x < outWidth; ++x)
				{
					uint32_t r{ 0 };
					uint32_t g{ 0 };
					uint32_t b{ 0 };
					for (uint32_t sy = 0; sy < factor; ++sy)
					{
						const auto* row{ reinterpret_cast<const uint8_t*>(
							capture.pixels.data() + static_cast<size_t>(y * factor + sy) * capture.rowPitchInBytes) };
						for (uint32_t sx = 0; sx < factor; ++sx)
						{
							const uint8_t* px{ row + static_cast<size_t>(x * factor + sx) * 4u };
							b += px[0];
							g += px[1];
							r += px[2];
						}
					}
					uint8_t* dst{ outRgb.data() + (static_cast<size_t>(y) * outWidth + x) * 3u };
					dst[0] = static_cast<uint8_t>(r / samples);
					dst[1] = static_cast<uint8_t>(g / samples);
					dst[2] = static_cast<uint8_t>(b / samples);
				}
			}
		}

		void AppendPng(void* context, void* data, const int size)
		{
			auto* out{ static_cast<std::vector<uint8_t>*>(context) };
			const auto* bytes{ static_cast<const uint8_t*>(data) };
			out->insert(out->end(), bytes, bytes + size);
		}
	}

	ViewportCaptureSubsystem::ViewportCaptureSubsystem(EditorEngine& editor, IViewportClient& mainViewport,
		ViewportContextRegistry& viewports, TickScheduler& tickScheduler)
		: EditorSubsystem{ editor }
		, _mainViewport{ mainViewport }
		, _viewports{ viewports }
		, _tickScheduler{ tickScheduler }
	{
	}

	ViewportCaptureSubsystem::~ViewportCaptureSubsystem() = default;

	void ViewportCaptureSubsystem::DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const
	{
		builder.Required<EditorLinkSubsystem>();
		builder.Required<SceneViewportSubsystem>(); // ペイン(sessionId≠0)の viewport 解決
	}

	void ViewportCaptureSubsystem::Initialize(EditorSubsystemCollection& collection)
	{
		_link = &collection.GetRequired<EditorLinkSubsystem>();
		_panes = &collection.GetRequired<SceneViewportSubsystem>();
		_link->Messages().Register<CaptureViewportMsg>(
			[this](const CaptureViewportMsg& msg, const ProductView<CaptureViewportMsg>&)
			{
				Request request{};
				request.requestId = msg.requestId;
				request.sessionId = msg.sessionId;
				request.source = msg.source;
				request.maxWidth = std::clamp<uint32_t>(msg.maxWidth, 64u, 1920u);
				request.maxHeight = std::clamp<uint32_t>(msg.maxHeight, 64u, 1080u);
				if (_queue.size() >= kMaxQueued)
				{
					Fail(request, u8"capture queue is full");
					return;
				}
				ZEN_LOG(LogViewportCapture, Info, u8"viewport capture requested (request={Id}, max={W}x{H})",
					request.requestId, request.maxWidth, request.maxHeight);
				_queue.push_back(request);
			});

		_updateTick.BindLambda([this](const TickInfo&) { Update(); });
		_updateTick.SetGroup(TickGroup::PreRender);
		_updateTick.SetDebugName(u8"ViewportCapture.Update");
		_tickScheduler.Register(_updateTick);
	}

	void ViewportCaptureSubsystem::Deinitialize()
	{
		if (_link != nullptr)
		{
			_link->Messages().Unregister<CaptureViewportMsg>();
		}
		_tickScheduler.Unregister(_updateTick);
		_queue.clear();
		_phase = Phase::Idle;
		_link = nullptr;
	}

	void ViewportCaptureSubsystem::Fail(const Request& request, const char8_t* reason)
	{
		ZEN_LOG(LogViewportCapture, Warning, u8"viewport capture failed (request={Id}): {Reason}", request.requestId, reason);
		if (_link != nullptr)
		{
			_link->Send<ViewportCaptureReadyMsg>([&](ProductBlobBuilder<ViewportCaptureReadyMsg>& builder)
				{
					builder.Root().requestId = request.requestId;
					builder.Root().ok = 0;
					builder.Root().error = builder.AppendString(std::u8string_view{ reason });
				});
		}
	}

	void ViewportCaptureSubsystem::Update()
	{
		UiRenderer* renderer{ UiApplication::GetInstance()->GetRenderer() };
		if (renderer == nullptr)
		{
			return;
		}
		++_framesInPhase;

		if (_phase == Phase::Idle)
		{
			if (_queue.empty())
			{
				return;
			}
			_current = _queue.front();
			_queue.pop_front();
			PreviewSessionSubsystem* const previews{ PreviewSessionSubsystem::GetActive() };
			const ViewportId viewport{ _current.source == 1
				? (previews != nullptr ? previews->FindViewport(_current.sessionId) : ViewportId::invalid())
				: _current.sessionId == 0
					? _mainViewport.Viewport()
					: _panes->FindViewport(_current.sessionId) };
			if (viewport == ViewportId::invalid())
			{
				Fail(_current, _current.source == 1
					? u8"asset preview session is not open"
					: _current.sessionId == 0
						? u8"main viewport is not created yet"
						: u8"scene pane is not open (enable the viewport split, or check `zen viewport list`)");
				return;
			}
			ViewportContext* const context{ _viewports.get(viewport) };
			if (context == nullptr)
			{
				Fail(_current, u8"viewport is closed");
				return;
			}
			_currentViewport = viewport;
			// 前の撮影(タイムアウト・取り消し)の結果がこの viewport に残っていれば捨てる(前の画像を今回の結果として受け取らない)。
			for (ViewportCaptureResult stale{}; context->TryTakeCapture(stale);)
			{
			}
			context->RequestCapture(); // 要求は viewport に置く。次の Extract が CaptureRequestFramePacket へ移す
			ZEN_LOG(LogViewportCapture, Info, u8"viewport capture armed (request={Id}, viewport={Vp})",
				_current.requestId, static_cast<uint64_t>(viewport.raw));
			_phase = Phase::CaptureWait;
			_framesInPhase = 0;
			return;
		}

		ViewportCaptureResult capture{};
		ViewportContext* const captureContext{ _viewports.get(_currentViewport) };
		if (captureContext == nullptr || !captureContext->TryTakeCapture(capture))
		{
			if (_framesInPhase > kCaptureTimeoutFrames)
			{
				Fail(_current, u8"capture timed out");
				_phase = Phase::Idle;
			}
			return;
		}
		_phase = Phase::Idle;

		std::vector<uint8_t> rgb{};
		uint32_t width{ 0 };
		uint32_t height{ 0 };
		ToRgbDownscaled(capture, _current.maxWidth, _current.maxHeight, rgb, width, height);

		std::vector<uint8_t> png{};
		png.reserve(static_cast<size_t>(width) * height);
		const int ok{ stbi_write_png_to_func(&AppendPng, &png, static_cast<int>(width), static_cast<int>(height), 3,
			rgb.data(), static_cast<int>(width * 3u)) };
		if (ok == 0 || png.empty())
		{
			Fail(_current, u8"png encode failed");
			return;
		}
		if (png.size() > kMaxPngBytes)
		{
			Fail(_current, u8"png exceeds 8 MiB");
			return;
		}

		_link->Send<ViewportCaptureReadyMsg>([&](ProductBlobBuilder<ViewportCaptureReadyMsg>& builder)
			{
				builder.Root().requestId = _current.requestId;
				builder.Root().ok = 1;
				builder.Root().width = width;
				builder.Root().height = height;
				builder.Root().png = builder.Append(Span<const uint8_t>{ png.data(), png.size() });
				builder.Root().error = builder.AppendString(std::u8string_view{});
			});
		ZEN_LOG(LogViewportCapture, Info, u8"viewport capture sent (request={Id}, {W}x{H}, {Bytes} bytes)",
			_current.requestId, width, height, static_cast<int64_t>(png.size()));
	}
}
