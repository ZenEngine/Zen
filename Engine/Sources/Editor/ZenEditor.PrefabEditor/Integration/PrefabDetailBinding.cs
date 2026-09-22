using System;
using System.Linq;
using ZenEditor.Core.Assets;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Prefab;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.PrefabEditor.Integration
{
    /// <summary>
    /// 詳細パネル 1 個に「Prefab の上書き」機能を後付けする(元の値 = テンプレート値・変更マーク = 上書きの記録・
    /// Reset = Revert to Prefab・記録変更時の表示更新)。
    ///
    /// <para>本体パネルにも Prefab エディタの窓ローカルなパネルにも**同じこの 1 本**を掛ける。
    /// どのドキュメントの話か/どのエンティティを表示中かはパネル自身(<see cref="DetailPanelViewModel.EditingDocument"/> /
    /// <see cref="DetailPanelViewModel.TargetEntities"/>)に聞くので、シーンサービスや選択サービスには依存しない。
    /// 以前は本体パネル + アクティブシーン固定で結線していたため、Prefab エディタの中のネスト Prefab は
    /// 上書きが記録も表示もされなかった。</para>
    ///
    /// <para>戻り値の Dispose で購読を外す。パネルを作り直す短命ホスト(Prefab エディタは選択のたびに作り直す)は
    /// 必ず Dispose すること — しないと <see cref="PrefabLevelExtension.OverridesChanged"/> に古いパネルが居残る。</para>
    /// </summary>
    public static class PrefabDetailBinding
    {
        public static IDisposable Attach(DetailPanelViewModel detail, PrefabLevelExtension prefabs)
        {
            detail.Baseline = (target, field) =>
                Link(detail, target) is var (document, link) ? prefabs.TemplateValue(document, link, field.Name) : null;
            detail.IsOverridden = (target, path) =>
                Link(detail, target) is var (document, link) ? prefabs.IsOverridden(document, link, path) : null;
            detail.Revert = (target, path, writeBack) =>
            {
                if (Link(detail, target) is var (document, link))
                {
                    prefabs.Revert(document, link, path, writeBack);
                }
                else
                {
                    writeBack();
                }
            };

            // 記録が変わったら変更マークを引き直す(値の再読込と同じ経路。行は作り直さない)。
            void OnOverridesChanged(EntityDocument document)
            {
                if (ReferenceEquals(document, detail.EditingDocument))
                {
                    detail.RefreshValues();
                }
            }
            prefabs.OverridesChanged += OnOverridesChanged;
            return new Detacher(() =>
            {
                prefabs.OverridesChanged -= OnOverridesChanged;
                detail.Baseline = null;
                detail.IsOverridden = null;
                detail.Revert = null;
            });
        }

        /// <summary>編集対象がテンプレート由来のコンポーネントなら、その所属ドキュメントと派生マーカ。</summary>
        private static (EntityDocument Document, PrefabLink Link)? Link(DetailPanelViewModel detail, IPropertyTarget target)
        {
            // 詳細パネルはコンポーネントの StructValue を DocumentTarget で直接編集している。
            // その StructValue を持つコンポーネントが「テンプレート由来」なら、テンプレート値が元の値。
            if (detail.EditingDocument is not { } document
                || target is not DocumentTarget documentTarget
                || detail.TargetEntities.FirstOrDefault() is not { } entity)
            {
                return null;
            }
            ComponentInstance? component = entity.Components
                .FirstOrDefault(c => ReferenceEquals(c.Values, documentTarget.Document));
            return component?.DerivedFrom is PrefabLink link ? (document, link) : null;
        }

        private sealed class Detacher : IDisposable
        {
            private Action? _dispose;

            public Detacher(Action dispose) => _dispose = dispose;

            public void Dispose()
            {
                _dispose?.Invoke();
                _dispose = null;
            }
        }
    }
}
