using System.Linq;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Prefab;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.PrefabEditor.Integration
{
    /// <summary>
    /// 本体の詳細パネルに「元の値 = Prefab のテンプレート値」を供給する。
    ///
    /// これだけで、Prefab インスタンスを編集した行が**上書きとして目立ち**(変更マーク)、Reset が
    /// **"Revert to Prefab"** になる —— 詳細パネル基盤は Prefab を知らないまま(baseline provider の注入点だけ)。
    /// テンプレート由来でない(普通の)エンティティでは null を返し、従来どおりスキーマ既定が基準になる。
    /// </summary>
    public sealed class PrefabBaselineContribution : IModuleContribution
    {
        private readonly DetailPanelViewModel _detail;
        private readonly ISelectionService _selection;
        private readonly ISceneService _scene;
        private readonly PrefabLevelExtension _prefabs;

        public PrefabBaselineContribution(
            DetailPanelViewModel detail,
            ISelectionService selection,
            ISceneService scene,
            PrefabLevelExtension prefabs)
        {
            _detail = detail;
            _selection = selection;
            _scene = scene;
            _prefabs = prefabs;
        }

        public void Contribute() => _detail.Baseline = Resolve;

        private PropertyValue? Resolve(IPropertyTarget target, Property field)
        {
            // 詳細パネルはコンポーネントの StructValue を DocumentTarget で直接編集している。
            // その StructValue を持つコンポーネントが「テンプレート由来」なら、テンプレート値が元の値。
            if (_scene.ActiveDocument is not { } document
                || target is not DocumentTarget document_target
                || _selection.Selection.OfType<Entity>().FirstOrDefault() is not { } entity)
            {
                return null;
            }

            ComponentInstance? component = entity.Components
                .FirstOrDefault(c => ReferenceEquals(c.Values, document_target.Document));
            return component?.DerivedFrom is PrefabLink link
                ? _prefabs.TemplateValue(document, link, field.Name)
                : null;
        }
    }
}
