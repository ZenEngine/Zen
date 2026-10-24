using Avalonia.Controls;

namespace ZenEditor.DetailPanel
{
    /// <summary>
    /// プロパティ型 → エディタ Control の生成。UE の IPropertyTypeCustomization 相当の拡張 seam。
    /// struct/array は展開行で子を描くため null を返す。
    /// </summary>
    public interface IPropertyEditorRegistry
    {
        Control? Create(PropertyHandle handle);
    }
}
