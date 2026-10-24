namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests / ScriptSchemaHierarchyTest)用: 抽象の中間基底を挟んだスクリプト型の schema。
/// 基底の record は作れない(constructible:false)・宣言したフィールドだけ、派生は自分のフィールド + 継承フィールドの
/// 既定値(inheritedDefaults: コンストラクタで上書きした BaseValue=5)を出す。
/// </summary>
public abstract class SchemaProbeBase : Component
{
    [ZnProperty] public float BaseValue = 1.0f;
    [ZnProperty] public string BaseName = "";
}

[Component]
public sealed class SchemaProbeDerived : SchemaProbeBase
{
    [ZnProperty] public int DerivedValue = 2;

    public SchemaProbeDerived() => BaseValue = 5.0f;
}
