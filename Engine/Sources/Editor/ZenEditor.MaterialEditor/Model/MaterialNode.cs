using System;
using System.Collections.Generic;
using ZenEditor.MaterialEditor.Compiler;

namespace ZenEditor.MaterialEditor.Model
{
    /// <summary>
    /// マテリアル式ノードの基底(純モデル・UI 非依存)。入出力ピンと、出力式を HLSL へ吐く <see cref="Emit"/> を持つ。
    /// 編集座標(<see cref="EditorX"/>/<see cref="EditorY"/>)はレイアウトとして保存対象。
    /// </summary>
    public abstract class MaterialNode
    {
        private readonly List<NodePin> _inputs = new();
        private readonly List<NodePin> _outputs = new();

        public string Id { get; init; } = Guid.NewGuid().ToString("N");

        public abstract string Title { get; }

        public double EditorX { get; set; }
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
