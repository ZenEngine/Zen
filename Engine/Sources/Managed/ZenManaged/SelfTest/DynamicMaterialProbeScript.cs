namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests)用: Dynamic Material Instance の C# 境界(interop v33。MaterialInstanceDynamic と
/// MeshComponent の SetMaterial/GetMaterial/GetNumMaterials/TryCreate*)を実 CoreCLR 経由で一巡する。
/// テスト側の契約: 親マテリアル(guid = (0xD1A1, 0x1)。パラメータ "Roughness"=0.5(Float1)/ "Tint"=(1,0,0)(Float3))を
/// ResourceManager にロード済みで、"mesh" という Entity に StaticMeshComponent(メッシュ資産なし)が付いている。
/// 本スクリプトは別エンティティ(reporter)に付け、結果ビットフラグを自分の X へ書く。期待値 255 =
///   1   TryCreateDynamicMaterialInstance(0, out, parent) が個体を返し、親が指定どおり
///   2   SetScalarParameterValue("Roughness", 0.25) → GetScalarParameterValue が 0.25
///   4   SetVectorParameterValue("Tint", (0.1,0.2,0.3,0.4)) → RGB が書かれ A は 1(Float3 の表)
///   8   GetMaterial(0) が差した個体・TryFromResource で復元でき・未知の名前は読みも書きも例外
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
        MaterialInstanceDynamic? mid = null;
        if (mesh != null && mesh.TryCreateDynamicMaterialInstance(0, out mid, parent))
        {
            if (mid.Parent.Low == parent.Low && mid.Parent.High == parent.High && mid.Resource.IsValid)
            {
                flags |= 1;
            }
            mid.SetScalarParameterValue("Roughness", 0.25f);
            if (Near(mid.GetScalarParameterValue("Roughness"), 0.25f))
            {
                flags |= 2;
            }
            mid.SetVectorParameterValue("Tint", new Color(0.1f, 0.2f, 0.3f, 0.4f));
            Color tint = mid.GetVectorParameterValue("Tint");
            if (Near(tint.R, 0.1f) && Near(tint.G, 0.2f) && Near(tint.B, 0.3f) && Near(tint.A, 1.0f))
            {
                flags |= 4;
            }
            // 8: slot に差した個体が読め・復元でき、親に無い名前は読みも書きも引数の誤り(例外)。
            ResMaterial slot = mesh.GetMaterial(0);
            if (slot.Low == mid.Resource.Low && slot.High == mid.Resource.High
                && MaterialInstanceDynamic.TryFromResource(slot, out MaterialInstanceDynamic? restored) && restored.Parent.Low == parent.Low
                && Throws(() => mid.GetScalarParameterValue("NoSuchParameter")) && Throws(() => mid.SetScalarParameterValue("NoSuchParameter", 1.0f)))
            {
                flags |= 8;
            }
            if (mesh.GetNumMaterials() == 1)
            {
                flags |= 16;
            }
            mid.ClearParameterValues();
            if (Near(mid.GetScalarParameterValue("Roughness"), 0.5f))
            {
                flags |= 32;
            }
            if (MaterialInstanceDynamic.TryCreate(parent, out MaterialInstanceDynamic? second))
            {
                second.SetScalarParameterValue("Roughness", 1.0f);
                mid.CopyParameterOverrides(second);
                if (Near(mid.GetScalarParameterValue("Roughness"), 1.0f))
                {
                    flags |= 64;
                }
            }
            if (MaterialInstanceDynamic.TryCreate(parent, out MaterialInstanceDynamic? fresh)
                && MaterialInstanceDynamic.TryCreate(parent, out MaterialInstanceDynamic? blend))
            {
                blend.InterpolateMaterialInstanceParams(mid, fresh, 0.5f);
                if (Near(blend.GetScalarParameterValue("Roughness"), 0.75f))
                {
                    flags |= 128;
                }
            }
        }

        if (Entity.GetLocalTransform(out _, out System.Numerics.Quaternion rotation, out System.Numerics.Vector3 scale))
        {
            Entity.SetLocalTransform(new System.Numerics.Vector3(flags, 0.0f, 0.0f), rotation, scale);
        }
    }

    private static bool Near(float actual, float expected) => System.MathF.Abs(actual - expected) <= 1e-4f;

    private static bool Throws(System.Action action)
    {
        try
        {
            action();
            return false;
        }
        catch (System.ArgumentException)
        {
            return true;
        }
    }
}
