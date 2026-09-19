#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/ResourceId.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnCore/Misc/Guid.h>
#include <cstdint>
#include <ZnCore/Functional/InplaceFunction.h>
#include <memory>
#include <vector>

namespace zen
{
	class ResourceManager;

	/** 行の状態(AssetSystemV2 RuntimeAPI §2。唯一の真実=レジストリ行が持つ)。 */
	enum class ResourceState : uint8_t
	{
		Unknown = 0,
		Queued,             // ローダキュー投入済み
		Loading,            // ローダスレッドが decode 中
		PayloadReady,       // 自分の decode/正本登録が完了
		ReadyWithHardDeps,  // 自分+Hard 閉包の全行が PayloadReady
		FailedSelf,         // 索引未登録/破損/型不一致(negative cache。RegisterAssetPath 再送で解除)
		FailedDependency,   // 自分は正常だが Hard 閉包に FailedSelf がいる
	};

	/** ロード完了の意味論(AssetSystemV2 RuntimeAPI §3)。 */
	enum class LoadPolicy : uint8_t
	{
		WithHardDependencies = 0, // 既定: Hard 閉包の Ready で完了(「使える」の意味論)
		SelfOnly,                 // 自分の decode で完了(prefetch・bulk 再取得の内部用)
	};

	/**
	* 非同期ロードの**リクエスト**ハンドル(`ResourceManager::Load` の戻り値)。
	* 参照(`TResourcePtr`)とは別物: これは「ロード操作」を待つ/監視するためのオブジェクトで、
	* バッチ(N 個の id)の全件が終端(policy を満たす or 失敗)した時点で complete になる。
	*
	* - **ゲームスレッド専用**(Wait/OnCompleted/破棄とも)。状態遷移はゲームスレッドの
	*   `PumpLoads`(EngineLoop が毎フレーム呼ぶ)で行われ、`Wait` はそれを自前でポンプする。
	* - 進捗は**直接要求件数ベース**(Hard 閉包の件数は数えない=UI 進捗として無意味)。
	* - ハンドル生存中はロード結果を**ピン**する(完了直後に誰も参照せず即死、を防ぐ)。
	*   結果の取得は完了後に `ResourceManager::TryGet<T>`(正本ヒット=同期コスト無し)。
	* - ハンドル破棄はロードを止めない(結果は正本として残る=プリロードの形)。
	*   **キャンセル API は無い**(取り消したい規模の問題は streaming 層の仕事)。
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

		/** 全件が終端(policy を満たす or 失敗)したか。 */
		[[nodiscard]] bool IsComplete() const noexcept { return _remaining == 0; }

		/** 1 件でも失敗があるか。complete 後に確定する。 */
		[[nodiscard]] bool HasFailures() const noexcept { return !_failures.empty(); }

		/** 直接要求件数(Hard 閉包は含めない)。 */
		[[nodiscard]] uint32_t TotalCount() const noexcept { return _totalCount; }
		[[nodiscard]] uint32_t FailedCount() const noexcept { return static_cast<uint32_t>(_failures.size()); }

		/** 失敗の内訳診断(id と終端状態)。 */
		template<class Fn>
		void ForEachFailure(Fn&& fn) const
		{
			for (const auto& [id, state] : _failures)
			{
				fn(id, state);
			}
		}

		/** 完了までブロックする(ゲームスレッド専用。状態遷移を自前でポンプする)。 */
		ZNENGINE_API void Wait();

		/**
		* 完了時に 1 回呼ばれるコールバックを設定する(ゲームスレッドで発火)。
		* 既に complete なら即時呼ぶ。設定は 1 つまで(上書き)。
		*/
		void OnCompleted(InplaceFunction<void()> callback)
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

		ResourceManager* _owner;                          // 非所有(Wait のポンプ先)
		LoadPolicy _policy{ LoadPolicy::WithHardDependencies };
		uint32_t _totalCount{ 0 };                        // 直接要求件数
		uint32_t _remaining{ 0 };                         // 未終端の件数(0 = complete)。遷移はゲームスレッドのみ
		std::vector<std::pair<ResourceId, ResourceState>> _failures{};
		std::vector<const Resource*> _pins{};             // 終端成功結果のピン(AddRef 済み。dtor で Release)
		InplaceFunction<void()> _callback{};              // 完了時に 1 回(ゲームスレッド。固定容量=heap 無し)
	};

	using ResourceLoadRequestPtr = std::shared_ptr<ResourceLoadRequest>;
}
