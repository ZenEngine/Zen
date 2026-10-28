namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests)用: オブジェクト参照プロパティ。C++ の <c>TComponentHandle&lt;T&gt;</c> /
/// <c>EntityHandle</c> に当たるものを、C# では**オブジェクトの参照**(<c>PointLightComponent</c> / <see cref="Entity"/>)で持つ。
/// 値は cooked / エディタ同期の id で届き、ネイティブ側が実行時ハンドルへ変換してから managed へ渡す。
/// 参照が解決できていれば、相手のライトの Intensity を 777 に、アンカーの Entity を非表示にする(C++ 側から観測)。
/// 参照を使う前の確認は <see cref="ComponentExtensions.IsAlive"/>(null と「消えた相手」を 1 回で確かめる)。
/// </summary>
/// <summary>参照と値を併せ持つ構造体(参照だけの結び直しが、隣の値を blob の値へ戻さないことの確認用)。</summary>
public struct ObjectRefProbeLink
{
    public ObjectRefPartnerScript? Partner;
    public int Weight;
}

[Component]
public sealed class ObjectRefProbeScript : Component
{
    [ZnProperty] public PointLightComponent? Target;
    [ZnProperty] public LightComponent? AnyLight; // 基底型の制約(派生の PointLight が入る)
    [ZnProperty] public Entity Anchor;
    [ZnProperty] public ObjectRefPartnerScript? Partner; // スクリプト型の参照(相手が後から取り付いても入る)
    [ZnProperty] public List<Entity> Others = [];
    [ZnProperty] public ObjectRefProbeLink Link;                       // 構造体の中の参照
    [ZnProperty] public List<ObjectRefPartnerScript?> Partners = [];   // 参照の List
    [ZnProperty] public int Counter;                                   // 参照でない値

    // ライフサイクルが始まった時点で、スクリプト型の参照が入っていたか。相手は cooked の並びで**後ろ**に居る =
    // 1 個ずつ取り付けて都度ライフサイクルを呼ぶ実装だと、ここでは null が見える(attach バッチ = 全個体を作り、値と参照を
    // 入れてからライフサイクル、で解消)。
    private bool _partnerWasReadyAtStart;

    public override void OnAddedToWorld() => _partnerWasReadyAtStart = Partner.IsAlive();

    [Update]
    internal void Update(in TickContext context)
    {
        if (Target.IsAlive())
        {
            Target.Intensity = 777.0f;
        }
        if (AnyLight.IsAlive())
        {
            AnyLight.Color = new Color(0.125f, 0.25f, 0.5f, 1.0f);
        }
        if (Partner.IsAlive())
        {
            Partner.MarkSeen();
        }
        if (Anchor.IsAlive) // 消えた Entity への操作は例外(GameplayScriptingModel.md §7.3)= 確かめてから書く
        {
            Anchor.Visible = false;
        }
        // 配列: 有効な参照の数を自分の transform.X に、Target の生死(IsAlive)を transform.Z に、
        // 値適用の意味論の照合結果(ApplyParityScore)を transform.Y に書く。
        int valid = 0;
        foreach (Entity other in Others)
        {
            if (other.IsValid)
            {
                valid++;
            }
        }
        if (Entity.GetLocalTransform(out _, out System.Numerics.Quaternion rotation, out System.Numerics.Vector3 scale))
        {
            scale.X = RebindParityScore(); // 参照だけの結び直しの照合結果(scale.X。全部通れば 255)
            scale.Y = IndividualScore();   // 同型複数 + 生成順の照合結果(scale.Y。全部通れば 7)
            Entity.SetLocalTransform(new System.Numerics.Vector3(valid, ApplyParityScore(), Target.IsAlive() ? 1.0f : 0.0f), rotation, scale);
        }
    }

    /// <summary>
    /// 値適用の 2 つの実装(生成コード / reflection フォールバック)が、参照について**同じ意味論**であることの照合。
    /// 上位 4 bit = reflection 版、下位 4 bit = 生成コード版。全部通れば 255。
    /// <list type="bullet">
    /// <item>bit0: 参照なし(0,0)が届いたら <c>null</c> を代入する(前の値を引きずらない)</item>
    /// <item>bit1: 相手の Entity に該当の型が無ければ <c>null</c> を代入する</item>
    /// <item>bit2: 生きている相手が届いたら入る</item>
    /// <item>bit3: 値の形が参照でない(変換できない)ときは、メンバを触らない</item>
    /// </list>
    /// 「変換した結果が null」と「変換できなかった」は別 —— 前者は代入し、後者は代入しない。
    /// </summary>
    private float ApplyParityScore()
    {
        if (!Target.IsAlive())
        {
            return 0.0f;
        }
        PointLightComponent live = Target;
        ComponentDescriptor? generated = null;
        foreach (ComponentDescriptor descriptor in Generated.ComponentRegistration.CreateDescriptors())
        {
            if (descriptor.TypeName == typeof(ObjectRefProbeScript).FullName)
            {
                generated = descriptor;
            }
        }
        if (generated == null)
        {
            return 0.0f;
        }
        int Score(ComponentDescriptor descriptor)
        {
            var holder = new ObjectRefProbeScript();
            int score = 0;
            void Apply(object? value) => descriptor.Apply(holder, new Dictionary<string, object?> { ["Target"] = value });

            holder.Target = live;
            Apply(new TaggedObjectRef(0, 0));
            score |= holder.Target == null ? 1 : 0;

            holder.Target = live;
            Apply(new TaggedObjectRef(Entity.Id, 0)); // 自分の Entity にライトは無い
            score |= holder.Target == null ? 2 : 0;

            holder.Target = null;
            Apply(new TaggedObjectRef(live.Entity.Id, 0));
            score |= holder.Target.IsAlive() ? 4 : 0;

            holder.Target = live;
            Apply(123L); // 参照ではない値
            score |= ReferenceEquals(holder.Target, live) ? 8 : 0;
            return score;
        }
        return Score(ReflectionScriptSupport.CreateDescriptor(typeof(ObjectRefProbeScript))) * 16 + Score(generated);
    }

    /// <summary>
    /// 参照だけの結び直し(<see cref="ComponentDescriptor.Rebind"/>)の 2 つの実装(生成コード / reflection)の照合。
    /// 上位 4 bit = reflection 版、下位 4 bit = 生成コード版。全部通れば 255。
    /// <list type="bullet">
    /// <item>bit0: 空いているトップレベルの参照スロットが入る。参照でない値(Counter)は blob の値へ戻らない</item>
    /// <item>bit1: 構造体の中の参照が入る。同じ構造体の値(Weight)は blob の値へ戻らない</item>
    /// <item>bit2: List の中の、相手を指す位置だけが入る(参照なしの位置は null のまま)</item>
    /// <item>bit3: 別の Entity を指す参照(Target)・生きた相手を持つスロット(AnyLight)・要素数が変わった List は触らない</item>
    /// </list>
    /// </summary>
    private float RebindParityScore()
    {
        if (!Target.IsAlive() || !Partner.IsAlive())
        {
            return 0.0f;
        }
        PointLightComponent light = Target;
        ObjectRefPartnerScript partner = Partner;
        ComponentDescriptor? generated = null;
        foreach (ComponentDescriptor descriptor in Generated.ComponentRegistration.CreateDescriptors())
        {
            if (descriptor.TypeName == typeof(ObjectRefProbeScript).FullName)
            {
                generated = descriptor;
            }
        }
        if (generated?.Rebind == null)
        {
            return 0.0f;
        }
        // 個体(serial)まで入った参照 = 同じ Entity に同型が 2 個あっても、指している方(2 個目)へ引き直される。
        var toPartner = new TaggedObjectRef(partner.Entity.Id, partner.Handle.Serial);
        var toLight = new TaggedObjectRef(light.Entity.Id, 0);
        Dictionary<string, object?> Bag() => new()
        {
            ["Partner"] = toPartner,
            ["Counter"] = 1L,
            ["Link"] = new Dictionary<string, object?> { ["Partner"] = toPartner, ["Weight"] = 1L },
            ["Partners"] = new List<object?> { toPartner, new TaggedObjectRef(0, 0) },
            ["Target"] = toLight,
            ["AnyLight"] = toPartner, // blob は相手の Entity を指すが、スロットは生きたライトを持っている
        };
        int Score(ComponentDescriptor descriptor)
        {
            int score = 0;
            var holder = new ObjectRefProbeScript
            {
                Counter = 7,
                Link = new ObjectRefProbeLink { Partner = null, Weight = 7 },
                Partners = [null, null],
                Target = null,
                AnyLight = light,
            };
            descriptor.Rebind!(holder, Bag(), partner.Entity.Id);
            score |= ReferenceEquals(holder.Partner, partner) && holder.Counter == 7 ? 1 : 0;
            score |= ReferenceEquals(holder.Link.Partner, partner) && holder.Link.Weight == 7 ? 2 : 0;
            score |= holder.Partners.Count == 2 && ReferenceEquals(holder.Partners[0], partner) && holder.Partners[1] == null ? 4 : 0;

            bool untouched = holder.Target == null && ReferenceEquals(holder.AnyLight, light);
            var reshaped = new ObjectRefProbeScript { Partners = [null] }; // 実行中に要素数が変わった List
            descriptor.Rebind!(reshaped, Bag(), partner.Entity.Id);
            untouched &= reshaped.Partners.Count == 1 && reshaped.Partners[0] == null;
            score |= untouched ? 8 : 0;
            return score;
        }
        return Score(ReflectionScriptSupport.CreateDescriptor(typeof(ObjectRefProbeScript))) * 16 + Score(generated);
    }

    /// <summary>
    /// 同じ Entity に同じスクリプト型が 2 個付いている相手(partner)に対する照合。全部通れば 7。
    /// <list type="bullet">
    /// <item>bit0: 相手の Entity から同型が 2 個とも個体として取れる(<see cref="Entity.EnumerateComponents"/>)</item>
    /// <item>bit1: 参照(<see cref="Partner"/>)は **2 個目**を指している(型で引くと 1 個目になる)</item>
    /// <item>bit2: ライフサイクル開始時点(<see cref="OnAddedToWorld"/>)で参照が入っていた</item>
    /// </list>
    /// </summary>
    private float IndividualScore()
    {
        if (!Partner.IsAlive())
        {
            return 0.0f;
        }
        ObjectRefPartnerScript[] partners = Partner.Entity.EnumerateComponents().OfType<ObjectRefPartnerScript>().ToArray();
        int score = partners.Length == 2 && partners[0].Handle != partners[1].Handle ? 1 : 0;
        score |= partners.Length == 2 && ReferenceEquals(Partner, partners[1]) ? 2 : 0;
        score |= _partnerWasReadyAtStart ? 4 : 0;
        return score;
    }
}
