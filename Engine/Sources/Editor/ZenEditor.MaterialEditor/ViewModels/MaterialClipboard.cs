using System;
using System.Collections.Generic;
using System.Reflection;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;
using ZenEditor.Reflection.Config;

namespace ZenEditor.MaterialEditor.ViewModels
{
    /// <summary>ノードの複製(編集対象プロパティ値 + 入力ピンの既定値 + 座標をコピー)。</summary>
    internal static class NodeCloner
    {
        public static MaterialNode Clone(MaterialNode src)
        {
            var clone = (MaterialNode)Activator.CreateInstance(src.GetType())!;

            // 編集対象(public 読み書き・[Browsable(false)] でない)プロパティをコピー。
            foreach (PropertyInfo p in ConfigReflector.ConfigProperties(src.GetType()))
            {
                p.SetValue(clone, p.GetValue(src));
            }
            // パラメータの同一性は複製しない — 複製されたノードは「同じパラメータの 2 個目の参照」では
            // なく別のパラメータなので、新しい Guid を発行する(ParameterId は [Browsable(false)] のため
            // 上のプロパティ複写では運ばれない。ここで明示的に採番する)。
            if (clone is IParameterNode parameter)
            {
                parameter.ParameterId = Guid.NewGuid();
            }
            for (int i = 0; i < src.Inputs.Count && i < clone.Inputs.Count; i++)
            {
                clone.Inputs[i].DefaultValue = src.Inputs[i].DefaultValue;
            }
            clone.EditorX = src.EditorX;
            clone.EditorY = src.EditorY;
            return clone;
        }
    }

    /// <summary>コピー対象のスナップショット(複製ノードと、その集合内の接続のインデックス)。</summary>
    public sealed class MaterialClipboardData
    {
        public List<MaterialNode> Nodes { get; } = new();
        public List<(int From, int FromOut, int To, int ToIn)> Connections { get; } = new();
    }

    /// <summary>セッション内で共有するノードのクリップボード(アプリ内・テキスト化しない)。</summary>
    public static class MaterialClipboard
    {
        public static MaterialClipboardData? Data { get; set; }
    }
}
