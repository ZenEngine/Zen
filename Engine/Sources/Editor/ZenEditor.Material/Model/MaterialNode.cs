using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Linq;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Serialization;
using ZenEditor.Material.Compiler;

namespace ZenEditor.Material.Model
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
        // 直列化は [ZnProperty] オプトイン(ZTFS v2)— node は多相 List<MaterialNode> の実体として
        // そのまま wire に載る(派生は [ZnClass] + 値プロパティへ [ZnProperty] を付けるだけ)。
        [Browsable(false)]
        [ZnProperty]
        public string Id { get; init; } = Guid.NewGuid().ToString("N");

        public abstract string Title { get; }

        [Browsable(false)]
        [ZnProperty]
        public double EditorX { get; set; }

        [Browsable(false)]
        [ZnProperty]
        public double EditorY { get; set; }

        /// <summary>
        /// 入力ピン既定値の wire 用ビュー(位置指定)。ピンは ctor 生成のため get=射影 / set=位置写像。
        /// </summary>
        [Browsable(false)]
        [ZnProperty]
        public List<float> InputDefaults
        {
            get => _inputs.Select(p => p.DefaultValue).ToList();
            set
            {
                // 動的ピンのノード(Custom)は wire の適用順によって「defaults → ピン再構築」の順に
                // なり得るため、再構築後に ReapplyInputDefaults で引き直せるよう保持しておく。
                _savedInputDefaults = value;
                for (int i = 0; i < value.Count && i < _inputs.Count; i++)
                {
                    _inputs[i].DefaultValue = value[i];
                }
            }
        }

        private List<float>? _savedInputDefaults;

        /// <summary>直近に wire から適用された既定値をピンへ引き直す(動的ピンの再構築後に呼ぶ)。</summary>
        protected void ReapplyInputDefaults()
        {
            if (_savedInputDefaults == null)
            {
                return;
            }
            for (int i = 0; i < _savedInputDefaults.Count && i < _inputs.Count; i++)
            {
                _inputs[i].DefaultValue = _savedInputDefaults[i];
            }
        }

        /// <summary>末尾の入力ピンを外す(動的ピンの縮小用)。外れたピンへの既存接続の除去はグラフ/VM の責務。</summary>
        protected void RemoveInputsFrom(int index)
        {
            if (index >= 0 && index < _inputs.Count)
            {
                _inputs.RemoveRange(index, _inputs.Count - index);
            }
        }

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

        /// <summary>
        /// 複数出力ノードで、指定の出力ピンに対応する式を選ぶ。<paramref name="baseExpr"/> は
        /// <see cref="Lower"/> の結果(全出力で共有される基底式)。既定(単一出力)はそのまま返す。
        /// </summary>
        public virtual MaterialExpr LowerOutput(NodePin outputPin, MaterialExpr baseExpr) => baseExpr;

        /// <summary>
        /// この入力ピンが現在のノード設定で消費されるか。false のピンはエディタがグレーアウト表示する
        /// (接続自体は許す = 設定を戻せば配線が復活する)。既定は常に true。
        /// 出力ノードの BlendMode 依存ピン(Opacity Mask 等)が override する。
        /// 判定に使うプロパティは observable(SetProperty)であること — エディタは
        /// PropertyChanged で表示を追従させる。
        /// </summary>
        public virtual bool IsInputUsable(NodePin pin) => true;

        /// <summary>
        /// 使われない入力ピン(<see cref="IsInputUsable"/> が false)を、未接続なら**非表示**にするか。
        /// 既定 false = グレーアウトのみ(Static Switch のように「取られない側」も見えていてほしいノード)。
        /// 出力ノードのようにモード別ピンが多数並ぶノードが true にする。接続済みのピンは
        /// 配線の行き先が消えないよう、使われなくても表示(グレーアウト)のまま。
        /// </summary>
        public virtual bool HidesUnusableInputs => false;
    }
}
