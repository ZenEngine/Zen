namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests)用: Dynamic Material Instance の C# 境界(interop v33。MaterialInstanceDynamic と
/// MeshComponent の SetMaterial/GetMaterial/GetNumMaterials/Create*)を実 CoreCLR 経由で一巡する。
/// テスト側の契約: 親マテリアル(guid = (0xD1A1, 0x1)。パラメータ "Roughness"=0.5(Float1)/ "Tint"=(1,0,0)(Float3))を
/// ResourceManager にロード済みで、"mesh" という Entity に StaticMeshComponent(メッシュ資産なし)が付いている。
/// 本スクリプトは別エンティティ(reporter)に付け、結果ビットフラグを自分の X へ書く。期待値 255 =
///   1   CreateAndSetMaterialInstanceDynamicFromMaterial が個体を返し、親が指定どおり
///   2   SetScalarParameterValue("Roughness", 0.25) → GetScalarParameterValue が 0.25
///   4   SetVectorParameterValue("Tint", (0.1,0.2,0.3,0.4)) → RGB が書かれ A は 1(Float3 の表)
///   8   GetMaterial(0) が差した個体・FromResource で復元でき・未知の名前は false
///   16  GetNumMaterials() == 1(上書き表の長さ)
///   32  ClearParameterValues で親の値(0.5)へ戻る
///   64  CopyParameterOverrides で別個体の値(1.0)が写る
///   128 InterpolateMaterialInstanceParams(1.0 と 0.5 を 0.5)= 0.75
/// </summary>
[Component]
public sealed class DynamicMaterialProbeScript : Component
{
    private bool _done;

    [Update]
    internal void Update(in TickContext context)
    {
        if (_done)
        {
            return;
        }
        _done = true;

        int flags = 0;
        StaticMeshComponent? mesh = World.Find("mesh").GetComponent<StaticMeshComponent>();
        ResMaterial parent = new(0xD1A1, 0x1);
        MaterialInstanceDynamic? mid = mesh?.CreateAndSetMaterialInstanceDynamicFromMaterial(0, parent);
        if (mesh != null && mid != null)
        {
            if (mid.Parent.Low == parent.Low && mid.Parent.High == parent.High && mid.Resource.IsValid)
            {
                flags |= 1;
            }
            if (mid.SetScalarParameterValue("Roughness", 0.25f) && Near(mid.GetScalarParameterValue("Roughness"), 0.25f))
            {
                flags |= 2;
            }
            if (mid.SetVectorParameterValue("Tint", new Color(0.1f, 0.2f, 0.3f, 0.4f)))
            {
                Color tint = mid.GetVectorParameterValue("Tint");
                if (Near(tint.R, 0.1f) && Near(tint.G, 0.2f) && Near(tint.B, 0.3f) && Near(tint.A, 1.0f))
                {
                    flags |= 4;
                }
            }
            ResMaterial slot = mesh.GetMaterial(0);
            if (slot.Low == mid.Resource.Low && slot.High == mid.Resource.High
                && MaterialInstanceDynamic.FromResource(slot) is { } restored && restored.Parent.Low == parent.Low
                && !mid.TryGetScalarParameterValue("NoSuchParameter", out _) && !mid.SetScalarParameterValue("NoSuchParameter", 1.0f))
            {
                flags |= 8;
            }
            if (mesh.GetNumMaterials() == 1)
            {
                flags |= 16;
            }
            if (mid.ClearParameterValues() && Near(mid.GetScalarParameterValue("Roughness"), 0.5f))
            {
                flags |= 32;
            }
            MaterialInstanceDynamic? second = MaterialInstanceDynamic.Create(parent);
            if (second != null && second.SetScalarParameterValue("Roughness", 1.0f)
                && mid.CopyParameterOverrides(second) && Near(mid.GetScalarParameterValue("Roughness"), 1.0f))
            {
                flags |= 64;
            }
            MaterialInstanceDynamic? fresh = MaterialInstanceDynamic.Create(parent);
            MaterialInstanceDynamic? blend = MaterialInstanceDynamic.Create(parent);
            if (fresh != null && blend != null && blend.InterpolateMaterialInstanceParams(mid, fresh, 0.5f)
                && Near(blend.GetScalarParameterValue("Roughness"), 0.75f))
            {
                flags |= 128;
            }
        }

        if (Entity.GetLocalTransform(out _, out System.Numerics.Quaternion rotation, out System.Numerics.Vector3 scale))
        {
            Entity.SetLocalTransform(new System.Numerics.Vector3(flags, 0.0f, 0.0f), rotation, scale);
        }
    }

    private static bool Near(float actual, float expected) => System.MathF.Abs(actual - expected) <= 1e-4f;
}
