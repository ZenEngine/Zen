using System;
using ZenEditor.DetailPanel;
using ZenEditor.Effect;
using ZenEditor.Effect.Editing;
using ZenEditor.Mathematics;

namespace ZenEditor.EffectEditor.Properties
{
    /// <summary>
    /// 共通の詳細パネルの部品で編集する値 1 つ(モジュールのパラメータの定数 / 乱数範囲、Effect の Input の既定値、参照の Input の定数)。
    /// VM は <see cref="Handle"/> と <see cref="Editors"/> を持つだけで、部品(Control)はビューの <c>EffectPropertyPresenter</c> が作る。
    /// </summary>
    public sealed class EffectValueField
    {
        public EffectValueField(IPropertyEditorRegistry editors, PropertyHandle handle, EffectValueType type, EffectValueDisplay display)
        {
            Editors = editors;
            Handle = handle;
            Type = type;
            Display = display;
        }

        public IPropertyEditorRegistry Editors { get; }

        public PropertyHandle Handle { get; }

        public EffectValueType Type { get; }

        public EffectValueDisplay Display { get; }

        /// <summary>Document が外から変わった(Undo / テキスト適用 / 別の欄)→ 部品が値を読み直す。</summary>
        public void Refresh() => Handle.NotifyExternalChanged();
    }

    /// <summary>
    /// <see cref="EffectValueField"/> の作り手(ドキュメント 1 つにつき 1 つ。部品のレジストリと Undo の橋渡しを持つ)。
    /// </summary>
    public sealed class EffectFieldFactory
    {
        private readonly EffectDocumentHistory _history;

        public EffectFieldFactory(IPropertyEditorRegistry editors, EffectDocument document)
        {
            Editors = editors;
            _history = new EffectDocumentHistory(document);
        }

        public IPropertyEditorRegistry Editors { get; }

        /// <summary>共通パネルの編集を Document の Undo へつなぐ橋渡し(右の詳細パネルも同じものを使う)。</summary>
        public ZenEditor.UndoRedo.IUndoRedo History => _history;

        /// <param name="read">現在の値(上書きが無ければ既定値)。</param>
        /// <param name="write">値を書く Document の操作(1 回 = Undo 1 件。ジェスチャ中はまとまる)。</param>
        public EffectValueField Create(string name, EffectValueType type, EffectValueDisplay display, Vector4 defaultValue,
            Func<Vector4> read, Action<Vector4> write)
        {
            var slot = new EffectValueSlot(read, write, type, display);
            var handle = new PropertyHandle(EffectPropertyModel.Types, EffectPropertyModel.Describe(name, type, display, defaultValue),
                new ZenEditor.Reflection.IValueSlot[] { slot }, _history);
            return new EffectValueField(Editors, handle, type, display);
        }
    }
}
