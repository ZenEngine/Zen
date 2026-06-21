using System;
using System.Collections.Generic;
using System.ComponentModel;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.MaterialEditor.Compiler;

namespace ZenEditor.MaterialEditor.Model
{
    /// <summary>
    /// マテリアル式ノードの基底(observable な編集モデル・UI 非依存)。入出力ピンと、型付き IR へ落とす
    /// <see cref="Lower"/> を持つ。編集対象プロパティは <see cref="ObservableObject"/> 由来の通知を出すので、
    /// 詳細パネル・キャンバスの両ビューが同一モデルを単一の真実として観測できる(VM のミラー不要)。
    /// 編集座標(<see cref="EditorX"/>/<see cref="EditorY"/>)はレイアウトとして保存対象。
    /// </summary>
    public abstract class MaterialNode : ObservableObject
    {
        private readonly List<NodePin> _inputs = new();
        private readonly List<NodePin> _outputs = new();

        // 詳細パネルの編集対象は public 読み書きプロパティ(opt-out)。識別子と編集座標は除外する。
        [Browsable(false)]
        public string Id { get; init; } = Guid.NewGuid().ToString("N");

        public abstract string Title { get; }

        [Browsable(false)]
        public double EditorX { get; set; }

        [Browsable(false)]
        public double EditorY { get; set; }

        public IReadOnlyList<NodePin> Inputs => _inputs;
        public IReadOnlyList<NodePin> Outputs => _outputs;

        protected NodePin AddInput(string name, MaterialValueType type, float defaultValue = 0f)
        {
            var pin = new NodePin(this, name, PinDirection.Input, type, defaultValue);
            _inputs.Add(pin);
            return pin;
        }

        protected NodePin AddOutput(string name, MaterialValueType type)
        {
            var pin = new NodePin(this, name, PinDirection.Output, type);
            _outputs.Add(pin);
            return pin;
        }

        /// <summary>このノードを型付き IR(<see cref="MaterialExpr"/>)へ lower する。入力は <c>lowering.LowerInput(pin)</c> で解決。</summary>
        public abstract MaterialExpr Lower(IMaterialLowering lowering);
    }
}
