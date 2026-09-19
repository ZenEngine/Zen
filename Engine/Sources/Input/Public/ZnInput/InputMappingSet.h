#pragma once

#include <ZnInput/InputApi.h>
#include <ZnInput/InputSettings.h>
#include <ZnInput/InputSystem.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Strings/String.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace zen::input
{
	/**
	* 名前/アセット id で積み降ろしできるマッピングコンテキストの集合(1 プレイヤー分)。
	* InputSystem はコンテキストをポインタで保持するため、ここが実体(InputMappingContext)を所有し、
	* 生存中はアドレスを動かさない(unique_ptr)。
	*
	* 供給元は 2 つ: (1) レベル/プレハブの PlayerInputComponent が参照する InputMappingContext アセット
	* (WorldInputAttachment が play 開始時に AddContext(既定=true) → 終了時に RemoveContext)、
	* (2) ゲームロジック(C# Input.SetContextActive)の名前/id 指定の切替。
	* ActivateDefaults/DeactivateAll は「ビューポートの所有者が実行側になった/外れた」タイミングで呼ばれる
	* (eject 中は全部降りる、possess で既定=(1)のものだけ戻る。C# が積んだものは戻らない)。
	* dtor で積んだコンテキストを全て InputSystem から外す(InputSystem より先に死ぬ前提)。
	*/
	class ZNINPUT_API InputMappingSet final
	{
	public:
		InputMappingSet() = default;
		~InputMappingSet();
		InputMappingSet(const InputMappingSet&) = delete;
		InputMappingSet& operator=(const InputMappingSet&) = delete;

		/** 供給先の InputSystem(参照はこの集合より長生きする前提)。 */
		void Bind(InputSystem& input) noexcept { _input = &input; }

		/**
		* コンテキストを 1 つ追加する(まだ積まない)。actions はそのコンテキストが使うアクション定義=
		* InputSystem へ登録する(既登録の同名は上書き=同じ定義なら無害。型が違えば警告相当だが最後勝ち)。
		* 同じ id(非ゼロ)/同じ名前の既存エントリは差し替える(積んでいたら一旦降ろす)。
		* activeByDefault=ActivateDefaults で積む対象か(play セッションの既定コンテキスト)。
		*/
		void AddContext(const InputContextDesc& context, Span<const InputActionDesc> actions, bool activeByDefault);

		/** id(非ゼロ)のコンテキストを降ろして取り除く。無ければ false。 */
		bool RemoveContext(const Guid& id);

		/** 名前のコンテキストを積む(true)/降ろす(false)。不明な名前は false を返す。冪等。 */
		bool SetContextActive(StringView name, bool active);
		/** id のコンテキストを積む/降ろす。不明な id は false。冪等。 */
		bool SetContextActive(const Guid& id, bool active);
		[[nodiscard]] bool IsContextActive(StringView name) const noexcept;
		[[nodiscard]] bool IsContextActive(const Guid& id) const noexcept;

		/** activeByDefault のコンテキストを全て積む(他は触らない)。 */
		void ActivateDefaults();
		/** 積んでいるコンテキストを全て降ろす。 */
		void DeactivateAll();
		/** 全コンテキストを降ろして取り除く。 */
		void Clear();

		[[nodiscard]] size_t ContextCount() const noexcept { return _entries.size(); }
		[[nodiscard]] size_t ActiveContextCount() const noexcept;

	private:
		struct Entry final
		{
			std::unique_ptr<InputMappingContext> context{};
			Guid id{};
			int32_t priority{ 0 };
			bool activeByDefault{ false };
			bool active{ false };
		};

		void SetEntryActive(Entry& entry, bool active);
		[[nodiscard]] Entry* FindEntry(StringView name) noexcept;
		[[nodiscard]] const Entry* FindEntry(StringView name) const noexcept;
		[[nodiscard]] Entry* FindEntry(const Guid& id) noexcept;
		[[nodiscard]] const Entry* FindEntry(const Guid& id) const noexcept;

		InputSystem* _input{ nullptr };
		std::vector<Entry> _entries{};
	};
}
