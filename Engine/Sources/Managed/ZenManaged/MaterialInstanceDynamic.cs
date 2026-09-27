using System.Numerics;

namespace ZenManaged;

/// <summary>
/// Dynamic Material Instance(Docs/Design/DynamicMaterialInstance.md)。cook 済みマテリアル(親)から実行時に作る個体で、
/// パラメータ(スカラ/ベクトル/テクスチャ)を**名前**で書き換えられる。シェーダ(PSO)は親と共有し、値の変更は次フレームの
/// 描画から効く。保存はされない(スクリプトが毎回作る)。API 面は UE の <c>UMaterialInstanceDynamic</c> と同じ名前:
/// <code>
/// var mesh = Entity.GetComponent&lt;StaticMeshComponent&gt;()!;
/// MaterialInstanceDynamic mid = mesh.CreateAndSetMaterialInstanceDynamic(0)!;   // slot 0 の材質を動的化して差す
/// mid.SetScalarParameterValue("Roughness", 0.2f);
/// mid.SetVectorParameterValue("Tint", new Color(1, 0, 0));
/// mid.SetTextureParameterValue("Albedo", myTexture);
/// </code>
/// 親が未ロードなら <see cref="Create"/> は null(読み込みを要求するので後のフレームで再試行すれば通る)。
/// 個体の実体は <see cref="Resource"/>(ResMaterial ハンドル)で、<see cref="MeshComponentMaterialExtensions.SetMaterial(MeshComponent, int, ResMaterial)"/>
/// にそのまま渡せる。
/// </summary>
public sealed class MaterialInstanceDynamic
{
    private MaterialInstanceDynamic(ResMaterial resource, ResMaterial parent)
    {
        Resource = resource;
        Parent = parent;
    }

    /// <summary>この個体のマテリアル資産ハンドル(SetMaterial に渡す実体。セッション内だけ有効な合成 id)。</summary>
    public ResMaterial Resource { get; }

    /// <summary>親(cook 済みマテリアル)。</summary>
    public ResMaterial Parent { get; }

    /// <summary>UE の GetBaseMaterial 相当 = 親(cook 済みマテリアル)。</summary>
    public ResMaterial GetBaseMaterial() => Parent;

    /// <summary>
    /// 親から動的インスタンスを作る(UE: <c>UMaterialInstanceDynamic::Create(Parent, Outer)</c>)。親が未ロード/無効なら null
    /// (未ロードは読み込みを要求済み)。親に動的インスタンスを渡すと、その値をコピーした兄弟ができる(根は同じ cook 済み材質)。
    /// </summary>
    public static unsafe MaterialInstanceDynamic? Create(ResMaterial parent)
    {
        if (!parent.IsValid || Native.Api.MaterialDynamicCreate == null)
        {
            return null;
        }
        ulong low = 0, high = 0;
        if (Native.Api.MaterialDynamicCreate(parent.Low, parent.High, &low, &high) != 1)
        {
            return null;
        }
        ResMaterial resource = new(low, high);
        // 親が動的インスタンスなら根の親を持つ(native が根で作る)。
        return new MaterialInstanceDynamic(resource, ResolveParent(resource) ?? parent);
    }

    /// <summary>既存の資産ハンドルが動的インスタンスならラッパーを返す(GetMaterial の戻りを扱う口)。違えば null。</summary>
    public static MaterialInstanceDynamic? FromResource(ResMaterial resource)
    {
        ResMaterial? parent = ResolveParent(resource);
        return parent.HasValue ? new MaterialInstanceDynamic(resource, parent.Value) : null;
    }

    private static unsafe ResMaterial? ResolveParent(ResMaterial resource)
    {
        if (!resource.IsValid || Native.Api.MaterialDynamicGetParent == null)
        {
            return null;
        }
        ulong low = 0, high = 0;
        return Native.Api.MaterialDynamicGetParent(resource.Low, resource.High, &low, &high) == 1 ? new ResMaterial(low, high) : null;
    }

    /// <summary>スカラパラメータを書く。未知の名前は false。</summary>
    public unsafe bool SetScalarParameterValue(string parameterName, float value)
    {
        if (Native.Api.MaterialDynamicSetScalar == null)
        {
            return false;
        }
        fixed (byte* utf8 = MaterialCollectionInterop.Utf8(parameterName))
        {
            return Native.Api.MaterialDynamicSetScalar(Resource.Low, Resource.High, utf8, value) == 1;
        }
    }

    /// <summary>ベクトル(色)パラメータを書く。使用成分だけ書かれる(RGB のパラメータに色を渡せば A は捨てられる)。未知の名前は false。</summary>
    public unsafe bool SetVectorParameterValue(string parameterName, in Color value)
    {
        if (Native.Api.MaterialDynamicSetVector == null)
        {
            return false;
        }
        fixed (byte* utf8 = MaterialCollectionInterop.Utf8(parameterName))
        {
            return Native.Api.MaterialDynamicSetVector(Resource.Low, Resource.High, utf8, value.R, value.G, value.B, value.A) == 1;
        }
    }

    /// <summary>ベクトルパラメータを Vector4 で書く。</summary>
    public bool SetVectorParameterValue(string parameterName, in Vector4 value) =>
        SetVectorParameterValue(parameterName, new Color(value.X, value.Y, value.Z, value.W));

    /// <summary>テクスチャパラメータを差し替える(無効なハンドル = 親のテクスチャへ戻す)。未知の名前は false。読み込みは native が要求する。</summary>
    public unsafe bool SetTextureParameterValue(string parameterName, ResTexture value)
    {
        if (Native.Api.MaterialDynamicSetTexture == null)
        {
            return false;
        }
        fixed (byte* utf8 = MaterialCollectionInterop.Utf8(parameterName))
        {
            return Native.Api.MaterialDynamicSetTexture(Resource.Low, Resource.High, utf8, value.Low, value.High) == 1;
        }
    }

    /// <summary>スカラの現在値(未知の名前は 0)。</summary>
    public float GetScalarParameterValue(string parameterName) => TryGetScalarParameterValue(parameterName, out float value) ? value : 0.0f;

    /// <summary>スカラの現在値を読む。未知の名前は false。</summary>
    public unsafe bool TryGetScalarParameterValue(string parameterName, out float value)
    {
        value = 0.0f;
        if (Native.Api.MaterialDynamicGetScalar == null)
        {
            return false;
        }
        float local = 0.0f;
        fixed (byte* utf8 = MaterialCollectionInterop.Utf8(parameterName))
        {
            if (Native.Api.MaterialDynamicGetScalar(Resource.Low, Resource.High, utf8, &local) != 1)
            {
                return false;
            }
        }
        value = local;
        return true;
    }

    /// <summary>ベクトル(色)の現在値(未知の名前は黒・A=0)。RGB のパラメータは A=1 で返る。</summary>
    public Color GetVectorParameterValue(string parameterName) =>
        TryGetVectorParameterValue(parameterName, out Color value) ? value : new Color(0.0f, 0.0f, 0.0f, 0.0f);

    /// <summary>ベクトル(色)の現在値を読む。未知の名前は false。</summary>
    public unsafe bool TryGetVectorParameterValue(string parameterName, out Color value)
    {
        value = new Color(0.0f, 0.0f, 0.0f, 0.0f);
        if (Native.Api.MaterialDynamicGetVector == null)
        {
            return false;
        }
        float* rgba = stackalloc float[4];
        fixed (byte* utf8 = MaterialCollectionInterop.Utf8(parameterName))
        {
            if (Native.Api.MaterialDynamicGetVector(Resource.Low, Resource.High, utf8, rgba) != 1)
            {
                return false;
            }
        }
        value = new Color(rgba[0], rgba[1], rgba[2], rgba[3]);
        return true;
    }

    /// <summary>テクスチャパラメータの実効値(上書きがあればそれ、無ければ親のテクスチャ。未知の名前は無効ハンドル)。</summary>
    public ResTexture GetTextureParameterValue(string parameterName) =>
        TryGetTextureParameterValue(parameterName, out ResTexture value) ? value : default;

    /// <summary>テクスチャパラメータの実効値を読む。未知の名前は false。</summary>
    public unsafe bool TryGetTextureParameterValue(string parameterName, out ResTexture value)
    {
        value = default;
        if (Native.Api.MaterialDynamicGetTexture == null)
        {
            return false;
        }
        ulong low = 0, high = 0;
        fixed (byte* utf8 = MaterialCollectionInterop.Utf8(parameterName))
        {
            if (Native.Api.MaterialDynamicGetTexture(Resource.Low, Resource.High, utf8, &low, &high) != 1)
            {
                return false;
            }
        }
        value = new ResTexture(low, high);
        return true;
    }

    /// <summary>全ての上書きを捨てて親の値へ戻す。</summary>
    public unsafe bool ClearParameterValues() =>
        Native.Api.MaterialDynamicClear != null && Native.Api.MaterialDynamicClear(Resource.Low, Resource.High) == 1;

    /// <summary>同じ親の別インスタンスの値(スカラ/ベクトル/テクスチャ上書き)を写す。親(グラフ構造)が違えば false。</summary>
    public unsafe bool CopyParameterOverrides(MaterialInstanceDynamic source) =>
        Native.Api.MaterialDynamicCopy != null
        && Native.Api.MaterialDynamicCopy(Resource.Low, Resource.High, source.Resource.Low, source.Resource.High) == 1;

    /// <summary>
    /// a と b の全パラメータを alpha(0 = a / 1 = b)で補間して自分へ書く(UE: <c>K2_InterpolateMaterialInstanceParams</c>)。
    /// テクスチャは補間できないので alpha &lt; 0.5 なら a、以上なら b。3 つとも同じ親であること(違えば false)。
    /// </summary>
    public unsafe bool InterpolateMaterialInstanceParams(MaterialInstanceDynamic a, MaterialInstanceDynamic b, float alpha) =>
        Native.Api.MaterialDynamicInterpolate != null
        && Native.Api.MaterialDynamicInterpolate(Resource.Low, Resource.High, a.Resource.Low, a.Resource.High,
            b.Resource.Low, b.Resource.High, alpha) == 1;
}

/// <summary>
/// MeshComponent(StaticMesh/SkinnedMesh)の slot マテリアル操作。UE の <c>UPrimitiveComponent</c> と同じ名前:
/// SetMaterial / GetMaterial / GetNumMaterials / CreateDynamicMaterialInstance / CreateAndSetMaterialInstanceDynamic(FromMaterial)。
/// slot の上書きは C++ の MeshComponent の上書き表(保存対象)に入る。動的インスタンスは保存されないので、保存されたシーンでは
/// 上書き欄が解決できず既定材質で描かれる(スクリプトが起動時に作り直す契約)。
/// </summary>
public static class MeshComponentMaterialExtensions
{
    /// <summary>slot の材質を差し替える(index は 0 始まり。上書き表は必要に応じて伸びる)。MeshComponent が付いていなければ false。</summary>
    public static unsafe bool SetMaterial(this MeshComponent mesh, int elementIndex, ResMaterial material) =>
        Native.Api.MeshSetMaterial != null
        && Native.Api.MeshSetMaterial(mesh.Entity.Id, mesh.Serial, elementIndex, material.Low, material.High) == 1;

    /// <summary>slot に動的インスタンスを差す。</summary>
    public static bool SetMaterial(this MeshComponent mesh, int elementIndex, MaterialInstanceDynamic material) =>
        mesh.SetMaterial(elementIndex, material.Resource);

    /// <summary>slot の現在の材質(上書きがあればそれ、無ければメッシュ資産の既定。どちらも無ければ無効ハンドル)。</summary>
    public static unsafe ResMaterial GetMaterial(this MeshComponent mesh, int elementIndex)
    {
        if (Native.Api.MeshGetMaterial == null)
        {
            return default;
        }
        ulong low = 0, high = 0;
        return Native.Api.MeshGetMaterial(mesh.Entity.Id, mesh.Serial, elementIndex, &low, &high) == 1 ? new ResMaterial(low, high) : default;
    }

    /// <summary>slot 数(メッシュ資産の既定材質数と上書き表の長い方。メッシュ未ロードなら上書き表の長さ。MeshComponent 無しは 0)。</summary>
    public static unsafe int GetNumMaterials(this MeshComponent mesh)
    {
        if (Native.Api.MeshGetNumMaterials == null)
        {
            return 0;
        }
        int count = Native.Api.MeshGetNumMaterials(mesh.Entity.Id, mesh.Serial);
        return count < 0 ? 0 : count;
    }

    /// <summary>
    /// slot の材質を動的インスタンス化して差す(UE: <c>CreateDynamicMaterialInstance(ElementIndex, SourceMaterial)</c>)。
    /// sourceMaterial 省略 = slot の現在の材質が親。既に動的インスタンスが差さっていればそれを返す(UE と同じ)。
    /// 親が未ロード/無ければ null。
    /// </summary>
    public static MaterialInstanceDynamic? CreateDynamicMaterialInstance(this MeshComponent mesh, int elementIndex, ResMaterial? sourceMaterial = null)
    {
        ResMaterial current = mesh.GetMaterial(elementIndex);
        if (sourceMaterial is null && current.IsValid && MaterialInstanceDynamic.FromResource(current) is { } existing)
        {
            return existing;
        }
        ResMaterial parent = sourceMaterial ?? current;
        MaterialInstanceDynamic? instance = MaterialInstanceDynamic.Create(parent);
        if (instance is null || !mesh.SetMaterial(elementIndex, instance.Resource))
        {
            return null;
        }
        return instance;
    }

    /// <summary>slot の現在の材質を親にした動的インスタンスを作って差す(UE: <c>CreateAndSetMaterialInstanceDynamic</c>)。</summary>
    public static MaterialInstanceDynamic? CreateAndSetMaterialInstanceDynamic(this MeshComponent mesh, int elementIndex) =>
        mesh.CreateDynamicMaterialInstance(elementIndex);

    /// <summary>指定の親から動的インスタンスを作って slot に差す(UE: <c>CreateAndSetMaterialInstanceDynamicFromMaterial</c>)。</summary>
    public static MaterialInstanceDynamic? CreateAndSetMaterialInstanceDynamicFromMaterial(this MeshComponent mesh, int elementIndex, ResMaterial parent) =>
        mesh.CreateDynamicMaterialInstance(elementIndex, parent);
}
