#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace zen
{
	class ResourceManager;

	/**
	* 非同期ロードの**リクエスト**ハンドル(`ResourceManager::RequestLoad` の戻り値)。
	* 参照(`TResourcePtr`)とは別物: これは「ロード操作」を待つ/監視するためのオブジェクトで、
	* バッチ(N 個の Guid)の全件が終端(適用 or 失敗)した時点で complete になる。
	*
	* - **ゲームスレッド専用**(Wait/OnCompleted/破棄とも)。完了適用はゲームスレッドの
	*   `DrainCompletedLoads`(EngineLoop が毎フレーム呼ぶ)で行われ、`Wait` はそれを自前でポンプする。
	* - ハンドル生存中はロード結果を**ピン**する(完了直後に誰も参照せず即死、を防ぐ)。
	*   結果の取得は完了後に `ResourceManager::LoadByGuid<T>`(正本ヒット=同期コスト無し)。
	* - ハンドル破棄はロードを止めない(結果は正本として残る=プリロードの形)。
	* - ResourceManager より先に破棄すること(pin 解放は zombie 経路で安全だが、Wait は不可)。
	*/
	class ResourceLoadRequest final
	{
	public:
		~ResourceLoadRequest()
		{
			for (const Resource* pinned : _pins)
			{
				pinned->Release();
			}
		}

		ResourceLoadRequest(const ResourceLoadRequest&) = delete;
		ResourceLoadRequest& operator=(const ResourceLoadRequest&) = delete;

		/** 全件が終端(適用 or 失敗)したか。 */
		[[nodiscard]] bool IsComplete() const noexcept { return _remaining.load(std::memory_order_acquire) == 0; }

		/** 1 件でも失敗(カタログ未登録/壊れ/型未対応)があるか。complete 後に確定する。 */
		[[nodiscard]] bool HasFailures() const noexcept { return _failures.load(std::memory_order_relaxed) != 0; }

		/** 完了までブロックする(ゲームスレッド専用。完了適用を自前でポンプする)。 */
		ZNENGINE_API void Wait();

		/**
		* 完了時に 1 回呼ばれるコールバックを設定する(ゲームスレッドで発火)。
		* 既に complete なら即時呼ぶ。設定は 1 つまで(上書き)。
		*/
		void OnCompleted(std::function<void()> callback)
		{
			if (IsComplete())
			{
				if (callback) { callback(); }
				return;
			}
			_callback = std::move(callback);
		}

	private:
		friend class ResourceManager;

		explicit ResourceLoadRequest(ResourceManager& owner) noexcept : _owner{ &owner } {}

		ResourceManager* _owner;                    // 非所有(Wait のポンプ先)
		std::atomic<uint32_t> _remaining{ 0 };      // 未終端の件数(0 = complete)
		std::atomic<uint32_t> _failures{ 0 };
		std::vector<const Resource*> _pins{};       // 適用済み結果のピン(AddRef 済み。dtor で Release)
		std::function<void()> _callback{};          // 完了時に 1 回(ゲームスレッド)
	};

	using ResourceLoadRequestPtr = std::shared_ptr<ResourceLoadRequest>;
}
