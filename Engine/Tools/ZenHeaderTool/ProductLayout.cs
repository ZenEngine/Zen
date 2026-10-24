namespace Zen.Tools.ZenHeaderTool;

/**
 * product struct(ZNSTRUCT(Product))のレイアウト計算(AssetSystemV2 §5)。
 *
 * - 既知型表(固定幅 POD+Guid+ProductStringRef/ProductSpan<T>+同モジュールの product struct)のみ許可。
 *   未知型は生成時エラー(制限文法の方針どおり静かに無視しない)。
 * - 自然アライメント(MSVC x64 と一致)。生成する static_assert(offsetof/sizeof)がコンパイラで検証する
 *   ため、ここがズレたらビルドが割れる(黙って壊れない)。
 * - kVersion = FNV-1a 32bit(完全名+各フィールドの name:type:offset+size)。レイアウトが変われば必ず変わり、
 *   C# ProductWriter と C++ ProductTraits の両方へ同じ値が出る(不一致 = View::Open 失敗 = 再 cook)。
 */
internal sealed class ProductFieldLayout
{
    public required string Name { get; init; }
    public required int FieldId { get; init; }
    public required string TypeText { get; init; }
    public required int Offset { get; init; }
    public required int Size { get; init; }
    public required int Align { get; init; }
    /** ProductSpan<T> の要素型(それ以外は null)。 */
    public string? SpanElementType { get; init; }
    /** 直埋めした同モジュールの product struct の型名(それ以外は null)。 */
    public string? EmbeddedProductType { get; init; }
}

internal sealed class ProductTypeLayout
{
    public required ReflectedType Type { get; init; }
    public required List<ProductFieldLayout> Fields { get; init; }
    public required int Size { get; init; }
    public required int Align { get; init; }
    public required uint Version { get; init; }

    /** root から届く可変長参照(span / 文字列)を持つか(直埋めした product struct の中も含む)。生成する検証関数の要否。 */
    public required bool HasReferences { get; init; }

    /** span を持つか(直埋めした product struct の中も含む)。span 要素はこれが false であること(1 段 tail)。 */
    public required bool HasSpans { get; init; }

    /**
     * 型識別キー = 完全修飾名の FNV-1a(レイアウト非依存。リネームしない限り不変)。
     * IPC のフレームルーティング等「どの型か」に使う — 互換性は Version が担う(識別と互換の分離)。
     * 1/2 は Hello/SceneSync の予約キー(EditorLinkMessages.h)。0 は未設定と紛れるため回避。
     */
    public required uint TypeKey { get; init; }
}

internal static class ProductLayout
{
    // 固定幅プリミティブ(サイズ, アライン)。可搬性のため固定幅型のみ(int/size_t 等は不許可)。
    private static readonly Dictionary<string, (int Size, int Align)> Primitives = new()
    {
        ["bool"] = (1, 1),
        ["uint8_t"] = (1, 1),
        ["int8_t"] = (1, 1),
        ["uint16_t"] = (2, 2),
        ["int16_t"] = (2, 2),
        ["uint32_t"] = (4, 4),
        ["int32_t"] = (4, 4),
        ["float"] = (4, 4),
        ["uint64_t"] = (8, 8),
        ["int64_t"] = (8, 8),
        ["double"] = (8, 8),
        ["Guid"] = (16, 8),            // zen::Guid(u64×2)
        ["ProductStringRef"] = (8, 4), // { offset u32, length u32 }
        // zen::Vector3f(f32×3)。**wire 公認 = レイアウト凍結の約束**(SIMD 化・成分順変更・アライン変更は
        // 不可。generated.cpp が sizeof/alignof を static_assert で固定する)。C# writer は x@0/y@4/z@8 決め打ち。
        ["Vector3f"] = (12, 4),
    };

    /** モジュール内の product 型のレイアウトを依存順に解決する(ネスト型は先に確定させる)。 */
    public static Dictionary<string, ProductTypeLayout> ComputeAll(List<ReflectedType> types)
    {
        var products = types.Where(t => t.IsProduct).ToList();
        var byName = products.ToDictionary(t => t.Name, t => t);
        var layouts = new Dictionary<string, ProductTypeLayout>();
        var resolving = new HashSet<string>();

        foreach (ReflectedType type in products)
        {
            Resolve(type);
        }
        return layouts;

        ProductTypeLayout Resolve(ReflectedType type)
        {
            if (layouts.TryGetValue(type.Name, out ProductTypeLayout? existing))
            {
                return existing;
            }
            if (!resolving.Add(type.Name))
            {
                throw new ParseException(type.HeaderPath, 0, $"product struct '{type.Name}' がネストで循環しています");
            }

            var fields = new List<ProductFieldLayout>();
            int cursor = 0;
            int maxAlign = 1;
            foreach (ReflectedProperty property in type.Properties)
            {
                (int size, int align, string? spanElement, string? embedded) = SizeOf(type, property);
                cursor = AlignUp(cursor, align);
                fields.Add(new ProductFieldLayout
                {
                    Name = property.Name,
                    FieldId = property.FieldId!.Value,
                    TypeText = property.TypeText,
                    Offset = cursor,
                    Size = size,
                    Align = align,
                    SpanElementType = spanElement,
                    EmbeddedProductType = embedded,
                });
                cursor += size;
                maxAlign = Math.Max(maxAlign, align);
            }
            if (fields.Count == 0)
            {
                throw new ParseException(type.HeaderPath, 0, $"product struct '{type.Name}' にフィールドがありません");
            }
            int totalSize = AlignUp(cursor, maxAlign);

            var layout = new ProductTypeLayout
            {
                Type = type,
                Fields = fields,
                Size = totalSize,
                Align = maxAlign,
                Version = ComputeVersion(type, fields, totalSize, element => layouts[element].Version),
                TypeKey = ComputeTypeKey(type),
                HasReferences = fields.Any(f => f.SpanElementType != null || f.TypeText == "ProductStringRef"
                    || (f.EmbeddedProductType != null && layouts[f.EmbeddedProductType].HasReferences)),
                HasSpans = fields.Any(f => f.SpanElementType != null
                    || (f.EmbeddedProductType != null && layouts[f.EmbeddedProductType].HasSpans)),
            };
            layouts[type.Name] = layout;
            resolving.Remove(type.Name);
            return layout;
        }

        (int Size, int Align, string? SpanElement, string? Embedded) SizeOf(ReflectedType owner, ReflectedProperty property)
        {
            string typeText = property.TypeText;
            if (Primitives.TryGetValue(typeText, out (int Size, int Align) primitive))
            {
                return (primitive.Size, primitive.Align, null, null);
            }
            if (typeText.StartsWith("ProductSpan<", StringComparison.Ordinal) && typeText.EndsWith(">", StringComparison.Ordinal))
            {
                string element = typeText["ProductSpan<".Length..^1];
                // 要素は同モジュールの product struct か固定幅 POD。ネスト span を持つ要素は非対応
                // (1 段 tail の維持)。要素内 ProductStringRef は可 — offset は blob 先頭基準なので
                // 解決は root の string と同じ(C# Writer 生成は未対応=CsWriter root からの使用は
                // ProductWriterEmitter 側で拒否。C++ 書き・C# 読みの IPC メッセージが使う)。
                if (byName.TryGetValue(element, out ReflectedType? elementType))
                {
                    ProductTypeLayout elementLayout = Resolve(elementType);
                    // 直埋めした product struct の中の span も数える(直下のフィールドだけを見ると、埋め込みで 1 段 tail を迂回できる)。
                    if (elementLayout.HasSpans)
                    {
                        throw new ParseException(owner.HeaderPath, 0,
                            $"'{owner.Name}.{property.Name}': span 要素 '{element}' にネスト span は持てません(1 段 tail のみ)");
                    }
                }
                else if (!Primitives.ContainsKey(element))
                {
                    throw new ParseException(owner.HeaderPath, 0,
                        $"'{owner.Name}.{property.Name}': span 要素型 '{element}' が未知です(固定幅 POD か同モジュールの product struct のみ)");
                }
                return (8, 4, element, null);
            }
            if (byName.ContainsKey(typeText))
            {
                ProductTypeLayout nested = Resolve(byName[typeText]);
                return (nested.Size, nested.Align, null, typeText);
            }
            throw new ParseException(owner.HeaderPath, 0,
                $"'{owner.Name}.{property.Name}': product フィールド型 '{typeText}' が未知です(固定幅 POD / Guid / ProductStringRef / ProductSpan<T> / 同モジュール product struct)");
        }
    }

    private static int AlignUp(int value, int align) => (value + align - 1) / align * align;

    private static uint ComputeTypeKey(ReflectedType type)
    {
        string fullName = string.Join("::", type.NamespaceStack.Append(type.Name));
        uint hash = Fnv1a(fullName);
        if (hash <= 2u)
        {
            // 0=未設定 / 1=Hello / 2=SceneSync の予約キーと衝突した場合(天文学的確率)は生成時エラー
            // =リネームで回避してもらう(黙って別値に化けさせない。単一真実は名前)。
            throw new ParseException(type.HeaderPath, 0,
                $"product '{fullName}' の typeKey({hash})が予約値と衝突しました。型名を変更してください");
        }
        return hash;
    }

    private static uint Fnv1a(string text)
    {
        uint hash = 2166136261u;
        foreach (byte b in System.Text.Encoding.UTF8.GetBytes(text))
        {
            hash = (hash ^ b) * 16777619u;
        }
        return hash;
    }

    private static uint ComputeVersion(ReflectedType type, List<ProductFieldLayout> fields, int size, Func<string, uint> elementVersion)
    {
        string fullName = string.Join("::", type.NamespaceStack.Append(type.Name));
        var text = new System.Text.StringBuilder(fullName);
        foreach (ProductFieldLayout field in fields)
        {
            text.Append('|').Append(field.FieldId).Append(':').Append(field.Name)
                .Append(':').Append(field.TypeText).Append(':').Append(field.Offset);
            // ProductSpan<T> は要素レイアウトのハッシュも畳む: root の version だけを照合する View::Open が、
            // ネスト record(例: TerrainNodeRecord)のフィールド追加を検出できるようにする(旧 blob を
            // 新しい要素 stride で読んで黙って壊れない)。要素が product struct でない(固定幅 POD)場合は型名で足りる。
            if (field.SpanElementType != null && Primitives.ContainsKey(field.SpanElementType) == false)
            {
                text.Append(":elem=").Append(elementVersion(field.SpanElementType).ToString("X8"));
            }
            // 直埋めした product struct も同じ理由で畳む: 親のサイズ・offset が変わらない変更(同じ大きさのフィールドの
            // 並べ替え等)でも、旧 blob を新しい意味で読まない。
            if (field.EmbeddedProductType != null)
            {
                text.Append(":embed=").Append(elementVersion(field.EmbeddedProductType).ToString("X8"));
            }
        }
        text.Append("|size:").Append(size);

        // FNV-1a 32bit(決定的・両言語で同値を再現しない=この値をそのまま両方へ焼く)。
        uint hash = Fnv1a(text.ToString());
        return hash == 0 ? 1u : hash; // 0 は「未設定」と紛れるため避ける
    }
}
