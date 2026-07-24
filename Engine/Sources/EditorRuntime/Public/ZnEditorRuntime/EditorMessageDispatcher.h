#pragma once
#include <ZnEditorRuntime/EditorRuntimeApi.h>
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Functional/InplaceFunction.h>

#include <cstdint>
#include <optional>
#include <unordered_map>

namespace zen
{
	/**
	* IPC メッセージの登録制ディスパッチャ(typeKey → ハンドラ)。gRPC のサービス登録と同じ形で、
	* **中央の switch を持たない** —— 受け手が自分の扱うメッセージ型だけを Register<T> する。
	*
	* Register<T> は ProductTraits<T> から typeKey とレイアウトバージョンを取り、blob の Open
	* (magic/version/サイズ検証)まで済ませてから型付き root をハンドラへ渡す。version 不一致や
	* 破損は Dispatch 側で破棄される(ハンドラは正しい入力だけを見る)。
	*
	* プラグイン/新モジュールは自分のヘッダに ZNSTRUCT(Product, ...) を宣言し、ここへ Register する
	* だけでよい(既存のどのファイルも編集しない)。単一スレッド前提(登録=初期化時 / 配送=ゲームスレッド)。
	*/
	class ZNEDITORRUNTIME_API EditorMessageDispatcher final
	{
	public:
		/** ハンドラ: 型付き root + blob view(span/string の Resolve に使う)。 */
		template<class T, class TFunc>
		void Register(TFunc&& handler)
		{
			_handlers.insert_or_assign(ProductTraits<T>::kTypeKey,
				Handler{ [handler = std::forward<TFunc>(handler)](const Span<const std::byte> payload)
				{
					const std::optional<ProductBlobView> view{
						ProductBlobView::Open<T>(payload, ProductTraits<T>::kVersion) };
					if (!view)
					{
						return false; // version 不一致 / 破損 = 破棄(呼び出し側がログする)
					}
					handler(view->Root<T>(), *view);
					return true;
				} });
		}

		/** 型 T の登録を外す(サブシステムの Deinitialize)。 */
		template<class T>
		void Unregister()
		{
			_handlers.erase(ProductTraits<T>::kTypeKey);
		}

		/** 登録済みハンドラへ配送する。戻り値: 未登録=false / ハンドラが破棄(不整合)=false。 */
		[[nodiscard]] bool Dispatch(uint32_t typeKey, Span<const std::byte> payload) const
		{
			const auto it{ _handlers.find(typeKey) };
			return it != _handlers.end() && it->second(payload);
		}

		/** その typeKey に受け手がいるか(未登録メッセージのログを「破損」と区別するため)。 */
		[[nodiscard]] bool HasHandler(const uint32_t typeKey) const
		{
			return _handlers.contains(typeKey);
		}

	private:
		// 捕捉はサブシステムの this(8B)が典型。既定容量 32B に収まる(std::function 不使用の規約)。
		using Handler = InplaceFunction<bool(Span<const std::byte>)>;

		std::unordered_map<uint32_t, Handler> _handlers{};
	};
}
