#pragma once

#include <ZnUiCore/Signals/UiBindingScope.h>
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
		void MountChildren(UiRoot& root, UiBindingScope& scope) override;
		void UnmountChildren() override;

	private:
		static constexpr std::size_t kNotFound{ static_cast<std::size_t>(-1) };

		template<typename T, typename KeyFn, typename BuildFn>
		void SyncItems(const TArray<T>& items, const KeyFn& keyFn, const BuildFn& buildFn)
		{
			TArray<std::unique_ptr<UiWidget>> newChildren;
			TArray<std::unique_ptr<UiBindingScope>> newScopes;
			TArray<uint64_t> newKeys;
			newChildren.Reserve(items.Num());
			newScopes.Reserve(items.Num());
			newKeys.Reserve(items.Num());

			for (const T& item : items)
			{
				const uint64_t key{ static_cast<uint64_t>(keyFn(item)) };
				std::size_t found{ kNotFound };
				for (std::size_t i{ 0 }; i < _keys.Num(); ++i)
				{
					if (_children[i] != nullptr && _keys[i] == key)
					{
						found = i;
						break;
					}
				}

				if (found != kNotFound)
				{
					// 同一 key: ウィジェットもスコープもそのまま(identity 維持)。
					std::unique_ptr<UiWidget>& widget{ newChildren.Emplace(std::move(_children[found])) };
					std::unique_ptr<UiBindingScope>& scope{ newScopes.Emplace(std::move(_itemScopes[found])) };
					// 再マウント経路(UiShow の再表示等)では既存子もマウントし直す。
					if (IsMounted() && !widget->IsMounted())
					{
						widget->Mount(*GetRoot(), *scope);
					}
				}
				else
				{
					std::unique_ptr<UiWidget> widget{ buildFn(item) };
					std::unique_ptr<UiBindingScope> scope{ std::make_unique<UiBindingScope>() };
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

			// 消えた key: effect を先に殺してから unmount → 破棄。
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
			InvalidateLayout();
		}

		// _children(基底)より後に宣言 = 先に破棄される(effect が死んでからウィジェットが死ぬ)。
		TArray<std::unique_ptr<UiBindingScope>> _itemScopes;
		TArray<uint64_t> _keys;
	};
}
