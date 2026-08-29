#pragma once

#include <ZnCore/AssertionMacros.h>
#include <ZnUiCore/Signals/UiLifetimeScope.h>
#include <ZnUiCore/Signals/UiState.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiStackPanel.h>

#include <cstdint>
#include <utility>

namespace zen::ui
{
	/**
	* リストの keyed 差分マウント境界(動的な構造変化の唯一の経路のひとつ)。
	*
	* ソース(UiState<TArray<T>>)の変更で SyncItems が走り、key の一致する子は
	* **再構築せずそのまま再利用**する(ポインタ=identity・アニメ/ジェスチャ状態が生き残る)。
	* 新規 key は build して自分の per-item スコープでマウント、消えた key はスコープ破棄
	* → unmount → 破棄。並びはソース順。レイアウトは UiStackPanel を継承(方向/Spacing/Grow)。
	*
	* 注意: buildFn の中で signal を読むと「リスト全体の再同期」に追跡される。
	* 項目内の動的な値は必ず Bind*(per-item effect)で書くこと。
	*/
	class ZNUICORE_API UiForEach final : public UiStackPanel
	{
	public:
		/** DSL用: ソースと key / build を束縛する(マウント時に sync effect 化される)。 */
		template<typename T, typename KeyFn, typename BuildFn>
		void BindSource(UiState<TArray<T>>& source, KeyFn keyFn, BuildFn buildFn)
		{
			AddBindingDeclaration(UiBindingDeclaration::CreateLambda(
				[this, &source, keyFn = std::move(keyFn), buildFn = std::move(buildFn)](
					UiBindingScope& scope, UiBindingScheduler& scheduler)
				{
					scope.AddEffect(scheduler, [this, &source, keyFn, buildFn]
					{
						SyncItems(source.Get(), keyFn, buildFn);
					});
				}));
		}

	protected:
		// 子のマウントは SyncItems が per-item スコープで行う(既定の再帰は二重マウントになる)。
		void MountChildren(UiRoot& root, UiMountScope& scope) override;
		void UnmountChildren() override;

	private:
		static constexpr std::size_t kNotFound{ static_cast<std::size_t>(-1) };

		template<typename T, typename KeyFn, typename BuildFn>
		void SyncItems(const TArray<T>& items, const KeyFn& keyFn, const BuildFn& buildFn)
		{
			TArray<std::unique_ptr<UiWidget>> newChildren;
			TArray<std::unique_ptr<UiMountScope>> newScopes;
			TArray<uint64_t> newKeys;
			newChildren.Reserve(items.Num());
			newScopes.Reserve(items.Num());
			newKeys.Reserve(items.Num());
			// 旧 key → スロット。線形 fast path(順序が保たれている典型ケース)+ ハッシュ表フォールバック。
			std::size_t cursor{ 0 };
			for (const T& item : items)
			{
				const uint64_t key{ static_cast<uint64_t>(keyFn(item)) };
				const std::size_t found{ FindOldSlot(key, cursor) };
				ZEN_ASSERT_MSG(!ContainsKey(newKeys, key), u8"UiForEach: 同じフレームに重複した key(identity が曖昧になる)");
				if (found != kNotFound)
				{
					// 同一 key: ウィジェットもスコープもそのまま(identity 維持)。
					std::unique_ptr<UiWidget>& widget{ newChildren.Emplace(std::move(_children[found])) };
					std::unique_ptr<UiMountScope>& scope{ newScopes.Emplace(std::move(_itemScopes[found])) };
					// 再マウント経路(UiShow の再表示等)では既存子もマウントし直す。
					if (IsMounted() && !widget->IsMounted())
					{
						widget->Mount(*GetRoot(), *scope);
					}
				}
				else
				{
					std::unique_ptr<UiWidget> widget{ buildFn(item) };
					std::unique_ptr<UiMountScope> scope{ std::make_unique<UiMountScope>() };
					SetParent(*widget, this);
					if (IsMounted())
					{
						widget->Mount(*GetRoot(), *scope);
					}
					newChildren.Add(std::move(widget));
					newScopes.Add(std::move(scope));
				}
				newKeys.Add(key);
			}
			// 消えた key: lifetime → effect を先に殺してから unmount → 破棄。
			for (std::size_t i{ 0 }; i < _children.Num(); ++i)
			{
				if (_children[i] != nullptr)
				{
					_itemScopes[i]->Reset();
					_children[i]->Unmount();
				}
			}
			_children = std::move(newChildren);
			_itemScopes = std::move(newScopes);
			_keys = std::move(newKeys);
			_keyIndex.Reset();
			InvalidateLayout();
		}

		/**
		* 旧 key の探索。cursor 位置の一致(順序維持=O(1))を先に見て、外れたときだけ
		* 旧 key のハッシュ索引(遅延構築・O(n) 一回)を引く。全体で O(n)。
		*/
		[[nodiscard]] std::size_t FindOldSlot(uint64_t key, std::size_t& cursor);
		[[nodiscard]] static bool ContainsKey(const TArray<uint64_t>& keys, uint64_t key) noexcept;

		// _children(基底)より後に宣言 = 先に破棄される(effect が死んでからウィジェットが死ぬ)。
		TArray<std::unique_ptr<UiMountScope>> _itemScopes;
		TArray<uint64_t> _keys;
		// 旧 key → スロットの索引(SyncItems 中だけ有効。順序が崩れたときに一度だけ構築)。
		struct KeyIndex final
		{
			TArray<uint64_t> keys;		// 開番地ハッシュ(空=UINT64_MAX センチネルは使わず slots<0 で空を表す)
			TArray<int64_t> slots;
			void Reset() noexcept { keys.Reset(); slots.Reset(); }
		};
		KeyIndex _keyIndex;
	};
}
