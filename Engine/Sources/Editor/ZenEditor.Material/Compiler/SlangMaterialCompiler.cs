using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text;
using ZenEditor.Core.Assets;
using ZenEditor.Material.Model;

namespace ZenEditor.Material.Compiler
{
    public enum DiagnosticSeverity { Error, Warning }

    /// <summary>コンパイル診断。<see cref="Node"/> が原因ノード(エディタでハイライトするため)。</summary>
    public sealed record MaterialDiagnostic(MaterialNode? Node, DiagnosticSeverity Severity, string Message);

    /// <summary>
    /// マテリアルパラメータ 1 つ(<c>GeneratedMaterialParams</c> 構造体の 1 フィールド)。
    /// <see cref="Value"/> は**ソースに焼かず**ランタイムがパラメータバッファへ書く現在値。
    /// 同じトポロジなら値が変わっても生成ソースは不変 = シェーダ permutation が増えない。
    /// </summary>
    public sealed record MaterialParameter(string Name, string Field, MaterialValueType Type, float Value);

    /// <summary>
    /// テクスチャバインディング 1 つ(<c>GeneratedMaterialParams</c> の <c>uint &lt;Field&gt;</c> = bindless SRV index)。
    /// <see cref="Texture"/> は参照アセット。ランタイム/cook が id → SrvIndex を解決してデータ側へ書く。
    /// </summary>
    public sealed record MaterialTextureBinding(string Name, string Field, AssetId Texture);

    public sealed class SlangCompileResult
    {
        public string Source { get; init; } = string.Empty;
        public string MaterialTypeName { get; init; } = "GeneratedMaterial";
        public string ParameterTypeName { get; init; } = "GeneratedMaterialParams";
        public IReadOnlyList<MaterialDiagnostic> Diagnostics { get; init; } = new List<MaterialDiagnostic>();

        /// <summary>このマテリアルが必要とするパラメータ(=データ側へ書く値)。空ならパラメータ無し。</summary>
        public IReadOnlyList<MaterialParameter> Parameters { get; init; } = new List<MaterialParameter>();

        /// <summary>このマテリアルが参照するテクスチャ(=データ側で bindless index へ解決)。空ならテクスチャ無し。</summary>
        public IReadOnlyList<MaterialTextureBinding> Textures { get; init; } = new List<MaterialTextureBinding>();

        /// <summary>生成ソースの行番号(1始まり)→ 由来ノード。外部コンパイラ(slangc)の診断をノードへ戻すのに使う。</summary>
        public IReadOnlyDictionary<int, MaterialNode> LineToNode { get; init; } =
            new Dictionary<int, MaterialNode>();

        public bool HasErrors => Diagnostics.Any(d => d.Severity == DiagnosticSeverity.Error);
    }

    /// <summary>
    /// グラフを型付き IR へ lower → 型チェック → Slang ソースを生成する。
    /// IR は DAG なので各 IR ノードを 1 度だけローカル変数へ展開する(構造的共有=文字列ハッシュ CSE 不要)。
    /// 算術最適化は Slang に任せる。各ローカルに由来ノードをコメントで残し、診断をノードへ戻せるようにする。
    /// </summary>
    public sealed class SlangMaterialCompiler : IMaterialLowering
    {
        private MaterialGraph _graph = null!;
        private readonly Dictionary<MaterialNode, MaterialExpr> _lowered = new();
        private readonly Dictionary<NodePin, MaterialExpr> _loweredOutputs = new();
        private readonly List<MaterialDiagnostic> _diagnostics = new();

        public SlangCompileResult Compile(MaterialGraph graph)
        {
            _graph = graph;
            _lowered.Clear();
            _loweredOutputs.Clear();
            _diagnostics.Clear();

            MaterialExpr baseColor = Coerce(LowerInput(graph.Output.BaseColor), MaterialValueType.Float3, graph.Output);
            MaterialExpr roughness = Coerce(LowerInput(graph.Output.Roughness), MaterialValueType.Float1, graph.Output);
            MaterialExpr metallic = Coerce(LowerInput(graph.Output.Metallic), MaterialValueType.Float1, graph.Output);
            MaterialExpr emissive = Coerce(LowerInput(graph.Output.Emissive), MaterialValueType.Float3, graph.Output);
            MaterialExpr alpha = Coerce(LowerInput(graph.Output.Alpha), MaterialValueType.Float1, graph.Output);
            // Normal は「接続時のみ」摂動を出す(未接続は頂点法線のまま。ピン既定値 0 を法線にしない)。
            MaterialExpr? normal = LowerConnectedInput(graph.Output.Normal);
            if (normal != null)
            {
                normal = Coerce(normal, MaterialValueType.Float3, graph.Output);
            }

            string source = Emit(baseColor, roughness, metallic, emissive, alpha, normal);
            return new SlangCompileResult
            {
                Source = source,
                MaterialTypeName = "GeneratedMaterial",
                ParameterTypeName = "GeneratedMaterialParams",
                Diagnostics = new List<MaterialDiagnostic>(_diagnostics),
                Parameters = new List<MaterialParameter>(_params),
                Textures = new List<MaterialTextureBinding>(_textures),
                LineToNode = new Dictionary<int, MaterialNode>(_lineToNode),
            };
        }

        // ===== lower(型チェック込み)=====

        public MaterialExpr LowerInput(NodePin inputPin)
        {
            MaterialConnection? connection = _graph.ConnectionTo(inputPin);
            if (connection == null)
            {
                return new ConstantExpr(inputPin.DefaultValue);
            }
            return LowerOutput(connection.From);
        }

        public MaterialExpr? LowerConnectedInput(NodePin inputPin)
        {
            MaterialConnection? connection = _graph.ConnectionTo(inputPin);
            return connection == null ? null : LowerOutput(connection.From);
        }

        // 出力ピン単位の lower。単一出力は基底式そのまま、複数出力はノードにピン→式を選ばせる
        // (TextureSample の RGB/A 分離等)。ピン単位でメモ化し、同じ出力を共有させる。
        public MaterialExpr LowerOutput(NodePin outputPin)
        {
            if (_loweredOutputs.TryGetValue(outputPin, out MaterialExpr? cached))
            {
                return cached;
            }
            MaterialExpr baseExpr = LowerNode(outputPin.Owner);
            MaterialExpr result = outputPin.Owner.Outputs.Count == 1
                ? baseExpr
                : outputPin.Owner.LowerOutput(outputPin, baseExpr);
            _loweredOutputs[outputPin] = result;
            return result;
        }

        public void Error(MaterialNode? node, string message) =>
            _diagnostics.Add(new MaterialDiagnostic(node, DiagnosticSeverity.Error, message));

        private MaterialExpr LowerNode(MaterialNode node)
        {
            if (_lowered.TryGetValue(node, out MaterialExpr? expr))
            {
                return expr; // DAG: 同一ノードは 1 度だけ lower(共有)
            }
            expr = node.Lower(this);
            _lowered[node] = expr;
            return expr;
        }

        // 必要なら出力先の型へブロードキャスト/変換。不可なら診断。
        private MaterialExpr Coerce(MaterialExpr expr, MaterialValueType target, MaterialNode? at)
        {
            if (expr.Type == target)
            {
                return expr;
            }
            if (MaterialTypeRules.CanBroadcast(expr.Type, target))
            {
                return new ConvertExpr(expr, target) { Source = expr.Source };
            }
            Error(at, $"型 {expr.Type} を {target} へ変換できません。");
            return new ConvertExpr(expr, target) { Source = expr.Source };
        }

        // ===== emit(IR DAG → Slang)=====

        private StringBuilder _body = new();
        private readonly Dictionary<MaterialExpr, string> _symbols = new();
        private readonly Dictionary<int, MaterialNode> _lineToNode = new();

        // パラメータ(=GeneratedMaterialParams のフィールド)。値はソースに焼かずここへ集める。
        private readonly List<MaterialParameter> _params = new();
        private readonly Dictionary<string, MaterialParameter> _paramByName = new();
        private readonly HashSet<string> _usedFields = new();

        // テクスチャバインディング(=GeneratedMaterialParams の uint フィールド)。同名は 1 フィールドへ集約。
        private readonly List<MaterialTextureBinding> _textures = new();
        private readonly Dictionary<string, MaterialTextureBinding> _textureByName = new();

        // body は header の行数が確定してから絶対行へ直す(struct のフィールド数で header 長が変わるため)。
        private readonly Dictionary<int, MaterialNode> _bodyLineToNode = new();
        private int _counter;
        private int _bodyLines;

        private string Emit(
            MaterialExpr baseColorRoot,
            MaterialExpr roughnessRoot,
            MaterialExpr metallicRoot,
            MaterialExpr emissiveRoot,
            MaterialExpr alphaRoot,
            MaterialExpr? normalRoot)
        {
            _body = new StringBuilder();
            _symbols.Clear();
            _lineToNode.Clear();
            _bodyLineToNode.Clear();
            _params.Clear();
            _paramByName.Clear();
            _textures.Clear();
            _textureByName.Clear();
            _usedFields.Clear();
            _counter = 0;
            _bodyLines = 0;

            // 先に本体を出す(ここで _params が確定する)。
            string baseColor = EmitExpr(baseColorRoot);
            string roughness = EmitExpr(roughnessRoot);
            string metallic = EmitExpr(metallicRoot);
            string emissive = EmitExpr(emissiveRoot);
            string alpha = EmitExpr(alphaRoot);
            string? normal = normalRoot != null ? EmitExpr(normalRoot) : null;

            bool hasFields = _params.Count > 0 || _textures.Count > 0;

            var header = new StringBuilder();
            header.AppendLine("// Auto-generated material (Slang)");
            header.AppendLine("import ZnShaders.Scene.ZenMaterial;");
            header.AppendLine();
            header.AppendLine("public struct GeneratedMaterialParams");
            header.AppendLine("{");
            if (hasFields)
            {
                // パラメータ値はシェーダに焼かずデータ側(このフィールド=パラメータバッファ)に置く。
                // 同じトポロジなら値が変わってもソースは不変 → permutation が増えない。
                foreach (MaterialParameter p in _params)
                {
                    header.AppendLine($"    public {p.Type.SlangType()} {p.Field};");
                }
                // テクスチャは bindless SRV index(uint)。ランタイムが解決値を書く。
                foreach (MaterialTextureBinding t in _textures)
                {
                    header.AppendLine($"    public uint {t.Field};");
                }
            }
            else
            {
                // Slang の実装差異を避けるため、空の parameter struct にはしない。
                header.AppendLine("    public uint _unused;");
            }
            header.AppendLine("};");
            header.AppendLine();
            header.AppendLine("public struct GeneratedMaterial : IMaterial");
            header.AppendLine("{");
            header.AppendLine("    typedef GeneratedMaterialParams ParameterType;");
            header.AppendLine();
            header.AppendLine("    public static const bool usesVertexStage = false;");
            header.AppendLine("    public static const bool usesAlphaTest = false;");
            header.AppendLine();
            header.AppendLine("    public MaterialSurface evalSurface(SurfaceContext ctx, GeneratedMaterialParams params)");
            header.AppendLine("    {");

            int headerLines = CountNewlines(header); // 本体直前までの行数

            var sb = new StringBuilder();
            sb.Append(header);
            sb.Append(_body);
            sb.AppendLine("    MaterialSurface surface;");
            sb.AppendLine($"    surface.baseColor = {baseColor};");
            // Normal 接続時はタンジェント空間法線([0,1]符号化)を微分 TBN でワールドへ(ZenMaterial.slang)。
            sb.AppendLine(normal != null
                ? $"    surface.normalWS = PerturbNormalFromMap(ctx, {normal});"
                : "    surface.normalWS = ctx.normalWS;");
            sb.AppendLine($"    surface.roughness = {roughness};");
            sb.AppendLine($"    surface.metallic = {metallic};");
            sb.AppendLine($"    surface.emissive = {emissive};");
            sb.AppendLine($"    surface.alpha = {alpha};");
            sb.AppendLine("    return surface;");
            sb.AppendLine("    }");
            sb.AppendLine("}");

            // body 相対行 → 絶対行へ(診断のノード逆引き用)。
            foreach (KeyValuePair<int, MaterialNode> kv in _bodyLineToNode)
            {
                _lineToNode[headerLines + kv.Key] = kv.Value;
            }
            return sb.ToString();
        }

        private string EmitExpr(MaterialExpr expr)
        {
            if (_symbols.TryGetValue(expr, out string? symbol))
            {
                return symbol; // 共有ノードは記号を再利用
            }

            // 定数・パラメータ・UV はインライン(let を作らない)。パラメータはデータ参照に化ける。
            switch (expr)
            {
                case ConstantExpr c:
                    return Literal(c.Value);
                case ParamExpr p:
                    return $"params.{ResolveParam(p)}";
                case TexCoordExpr:
                    return "ctx.uv0";
            }

            string code = expr switch
            {
                BinaryExpr b => $"{EmitExpr(b.Left)} {OpString(b.Op)} {EmitExpr(b.Right)}",
                CallExpr call => $"{call.Function}({string.Join(", ", call.Args.Select(EmitExpr))})",
                ConvertExpr cv => ConvertCode(EmitExpr(cv.Operand), cv.Operand.Type, cv.Type),
                // UV 未接続(= 素の ctx.uv0)は解析的勾配版(SampleGrad)へ。VisBuffer リゾルブでも三角形境界で
                // ミップ選択が破綻しない。グラフで加工した UV は従来の暗黙微分版(ラスタでは正確・リゾルブでは
                // 近似 = ノード微分か SampleLevel 強制が要る既知の残課題。REAC 2025 Capcom スライド 35 の tier 分け)。
                TextureSampleExpr tex => tex.Uv is TexCoordExpr
                    ? $"sampleBindless2D(ctx, params.{ResolveTexture(tex)})"
                    : $"sampleBindless2D(params.{ResolveTexture(tex)}, {EmitExpr(tex.Uv)})",
                SwizzleExpr sw => $"{EmitExpr(sw.Operand)}.{sw.Mask}",
                _ => "0.0",
            };

            symbol = $"n{_counter++}";
            string tag = expr.Source != null ? $"  // {expr.Source.Title}" : string.Empty;
            _body.AppendLine($"    {expr.Type.SlangType()} {symbol} = {code};{tag}");
            _symbols[expr] = symbol;

            // この let の body 相対行 → 由来ノード(後で絶対行へ直す)。
            _bodyLines++;
            if (expr.Source != null)
            {
                _bodyLineToNode[_bodyLines] = expr.Source;
            }
            return symbol;
        }

        // 同名パラメータは 1 フィールドへ集約(名前=ユーザーから見た同一性)。フィールド名は一意化する。
        private string ResolveParam(ParamExpr p)
        {
            if (_paramByName.TryGetValue(p.Name, out MaterialParameter? existing))
            {
                return existing.Field;
            }
            string field = MakeUniqueField(p.Name);
            var param = new MaterialParameter(p.Name, field, p.Type, p.Value);
            _paramByName[p.Name] = param;
            _params.Add(param);
            _usedFields.Add(field);
            return field;
        }

        // 同名テクスチャは 1 フィールドへ集約。フィールド名はパラメータと衝突しないよう一意化する。
        private string ResolveTexture(TextureSampleExpr t)
        {
            if (_textureByName.TryGetValue(t.Name, out MaterialTextureBinding? existing))
            {
                return existing.Field;
            }
            string field = MakeUniqueField(t.Name);
            var binding = new MaterialTextureBinding(t.Name, field, t.Texture);
            _textureByName[t.Name] = binding;
            _textures.Add(binding);
            _usedFields.Add(field);
            return field;
        }

        private string MakeUniqueField(string name)
        {
            string baseName = NormalizeIdentifier(name);
            string field = baseName;
            int suffix = 2;
            while (_usedFields.Contains(field))
            {
                field = $"{baseName}_{suffix++}";
            }
            return field;
        }

        // 任意のパラメータ名 → 有効な Slang 識別子(ASCII 英数字のみ、先頭は非数字)。
        private static string NormalizeIdentifier(string name)
        {
            var sb = new StringBuilder(name.Length);
            foreach (char c in name)
            {
                bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
                sb.Append(ok ? c : '_');
            }
            string s = sb.ToString().Trim('_');
            if (s.Length == 0)
            {
                s = "param";
            }
            if (s[0] >= '0' && s[0] <= '9')
            {
                s = "_" + s;
            }
            return s;
        }

        private static int CountNewlines(StringBuilder sb)
        {
            string s = sb.ToString();
            int count = 0;
            foreach (char c in s)
            {
                if (c == '\n') { count++; }
            }
            return count;
        }

        private static string Literal(float value) => value.ToString("0.0###", CultureInfo.InvariantCulture);

        private static string OpString(BinaryOp op) => op switch
        {
            BinaryOp.Add => "+",
            BinaryOp.Subtract => "-",
            BinaryOp.Multiply => "*",
            BinaryOp.Divide => "/",
            _ => "+",
        };

        private static string ConvertCode(string operand, MaterialValueType from, MaterialValueType to) =>
            from == to ? operand : $"{to.SlangType()}({operand})"; // スカラ → ベクタのブロードキャスト等
    }
}
