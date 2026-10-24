using ZenEditor.Core.Modules;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Prefab;

namespace ZenEditor.PrefabEditor.Integration
{
    /// <summary>
    /// 本体の詳細パネルに「元の値 = Prefab のテンプレート値」を供給する。
    ///
    /// これだけで、Prefab インスタンスを編集した行が**上書きとして目立ち**(変更マーク)、Reset が
    /// **"Revert to Prefab"** になる —— 詳細パネル基盤は Prefab を知らないまま(注入点だけ)。
    /// 変更マークは値の比較ではなく**上書きの記録**(<see cref="PrefabLevelExtension.IsOverridden"/>)で決まる:
    /// 値をテンプレートと同じに戻しても、Revert するまで上書きは上書き。
    /// テンプレート由来でない(普通の)エンティティでは null を返し、従来どおりスキーマ既定との比較になる。
    /// 実体は <see cref="PrefabDetailBinding"/>(Prefab エディタの窓ローカルなパネルにも同じものが掛かる)。
    /// 本体パネルはアプリ寿命なので Dispose しない。
    /// </summary>
    public sealed class PrefabBaselineContribution : IModuleContribution
    {
        private readonly DetailPanelViewModel _detail;
        private readonly PrefabLevelExtension _prefabs;

        public PrefabBaselineContribution(DetailPanelViewModel detail, PrefabLevelExtension prefabs)
        {
            _detail = detail;
            _prefabs = prefabs;
        }

        public void Contribute() => PrefabDetailBinding.Attach(_detail, _prefabs);
    }
}
