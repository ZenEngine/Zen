using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Linq;
using System.Text;
using ZenEditor.Core.Serialization;
using ZenEditor.Material.Compiler;

namespace ZenEditor.Material.Model.Nodes
{
    /// <summary>
    /// Slang コード直書きノード。<see cref="Code"/> が生成ソースの自由関数
    /// (<c>customN(&lt;宣言入力&gt;) { … }</c>)としてそのまま埋め込まれ、出力=関数の戻り値。
    /// 入力は <see cref="InputsSpec"/>(例: <c>"A, B:float3"</c>。型省略= float)で宣言し、
    /// ピンは**同一オブジェクトを in-place 更新**するので既存の接続はスペック編集後も生き残る
    /// (末尾から減らした分だけ接続が外れる)。コードはソースへ焼かれる = 編集すると SourceHash が
    /// 変わる(定数と同じ扱い)。コード内で使えるのは宣言した入力だけ(ctx やリソースへの直接
    /// アクセスは無し = 頂点/表面/マスクのどのスコープへ差しても成立する純関数)。
    /// 型検証は slangc(SlangValidator / cook)が行い、診断はこのノードへ逆引きされる。
    /// </summary>
    [ZnClass]
    public sealed class CustomNode : MaterialNode
    {
        public const string DefaultCode = "return 0.0;";

        private string _code = DefaultCode;
        private string _inputsSpec = "A";
        private MaterialValueType _outputType = MaterialValueType.Float1;
        private readonly NodePin _out;
        private readonly List<string> _specErrors = new();

        public CustomNode()
        {
            RebuildInputPins();
            _out = AddOutput("Out", _outputType);
        }

        public override string Title => "Custom";

        /// <summary>関数本体の Slang コード。<c>return</c> を含まない場合は式とみなし <c>return (code);</c> に包まれる。</summary>
        [ZnProperty]
        [DisplayName("Code")]
        public string Code
        {
            get => _code;
            set => SetProperty(ref _code, value);
        }

        /// <summary>
        /// 入力ピンの宣言(カンマ区切り <c>name</c> または <c>name:type</c>。type= float/float2/float3/float4)。
        /// 例: <c>"UV:float2, Strength"</c>。名前は Slang 識別子へ正規化される(不正文字は '_')。
        /// </summary>
        [ZnProperty]
        [DisplayName("Inputs")]
        public string InputsSpec
        {
            get => _inputsSpec;
            set
            {
                if (_inputsSpec == value)
                {
                    return;
                }
                _inputsSpec = value;
                RebuildInputPins();
                OnPropertyChanged(nameof(InputsSpec)); // VM がピン再同期(+グラフが孤児接続の除去)を行う
            }
        }

        /// <summary>出力(=関数戻り値)の型。</summary>
        [ZnProperty]
        [DisplayName("Output Type")]
        public MaterialValueType OutputType
        {
            get => _outputType;
            set
            {
                if (_outputType == value)
                {
                    return;
                }
                _outputType = value;
                _out.ValueType = value; // ピンは同一オブジェクトのまま型だけ更新(接続保持)
                OnPropertyChanged(nameof(OutputType));
            }
        }

        public override MaterialExpr Lower(IMaterialLowering l)
        {
            foreach (string error in _specErrors)
            {
                l.Error(this, $"Custom: {error}");
            }
            if (string.IsNullOrWhiteSpace(Code))
            {
                l.Error(this, "Custom: コードが空です。");
            }

            var names = new List<string>(Inputs.Count);
            var types = new List<MaterialValueType>(Inputs.Count);
            var args = new List<MaterialExpr>(Inputs.Count);
            foreach (NodePin pin in Inputs)
            {
                MaterialExpr expr = l.LowerInput(pin);
                if (!MaterialTypeRules.CanBroadcast(expr.Type, pin.ValueType))
                {
                    l.Error(this, $"Custom: 入力 '{pin.Name}' へ {expr.Type} は渡せません({pin.ValueType} 宣言)。");
                }
                names.Add(pin.Name);
                types.Add(pin.ValueType);
                args.Add(MaterialTypeRules.Broadcast(expr, pin.ValueType));
            }
            return new CustomExpr(Code, names, types, args, OutputType) { Source = this };
        }

        // ===== 入力スペックのパース/ピン再構築 =====

        private void RebuildInputPins()
        {
            _specErrors.Clear();
            List<(string Name, MaterialValueType Type)> entries = ParseSpec(_inputsSpec, _specErrors);

            // 同一 index のピンは in-place 更新(オブジェクト同一性を保つ = 既存の接続が生き残る)。
            int shared = Math.Min(entries.Count, Inputs.Count);
            for (int i = 0; i < shared; i++)
            {
                Inputs[i].Name = entries[i].Name;
                Inputs[i].ValueType = entries[i].Type;
            }
            for (int i = Inputs.Count; i < entries.Count; i++)
            {
                AddInput(entries[i].Name, entries[i].Type);
            }
            RemoveInputsFrom(entries.Count);
            ReapplyInputDefaults(); // wire 適用順(defaults → spec)への耐性
        }

        /// <summary>スペック文字列 → (識別子, 型) の列。名前は Slang 識別子へ正規化し、重複は連番で回避する。</summary>
        internal static List<(string Name, MaterialValueType Type)> ParseSpec(string spec, List<string> errors)
        {
            var result = new List<(string, MaterialValueType)>();
            var used = new HashSet<string>(StringComparer.Ordinal);
            foreach (string rawEntry in (spec ?? string.Empty).Split(','))
            {
                string entry = rawEntry.Trim();
                if (entry.Length == 0)
                {
                    continue;
                }
                string namePart = entry;
                MaterialValueType type = MaterialValueType.Float1;
                int colon = entry.IndexOf(':');
                if (colon >= 0)
                {
                    namePart = entry[..colon].Trim();
                    string typePart = entry[(colon + 1)..].Trim();
                    if (!TryParseType(typePart, out type))
                    {
                        errors.Add($"入力 '{namePart}' の型 '{typePart}' が不明です(float/float2/float3/float4)。");
                        type = MaterialValueType.Float1;
                    }
                }
                string name = SanitizeIdentifier(namePart);
                // 重複名は連番で一意化(関数引数名の衝突を防ぐ)。
                string unique = name;
                for (int i = 2; !used.Add(unique); i++)
                {
                    unique = $"{name}{i}";
                }
                result.Add((unique, type));
            }
            return result;
        }

        private static bool TryParseType(string text, out MaterialValueType type)
        {
            switch (text.ToLowerInvariant())
            {
                case "float" or "float1": type = MaterialValueType.Float1; return true;
                case "float2": type = MaterialValueType.Float2; return true;
                case "float3": type = MaterialValueType.Float3; return true;
                case "float4": type = MaterialValueType.Float4; return true;
                default: type = MaterialValueType.Float1; return false;
            }
        }

        /// <summary>Slang 識別子へ正規化(不正文字は '_'、先頭数字は '_' 前置、空は "In")。</summary>
        internal static string SanitizeIdentifier(string name)
        {
            if (string.IsNullOrWhiteSpace(name))
            {
                return "In";
            }
            var sb = new StringBuilder(name.Length + 1);
            foreach (char c in name.Trim())
            {
                sb.Append(char.IsAsciiLetterOrDigit(c) || c == '_' ? c : '_');
            }
            if (char.IsAsciiDigit(sb[0]))
            {
                sb.Insert(0, '_');
            }
            return sb.ToString();
        }
    }
}
