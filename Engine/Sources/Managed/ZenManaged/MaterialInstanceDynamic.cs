using System.Numerics;

namespace ZenManaged;

/// <summary>
/// Dynamic Material Instance(Docs/Design/DynamicMaterialInstance.md)。cook 済みマテリアル(親)から実行時に作る個体で、
/// パラメータ(スカラ/ベクトル/テクスチャ)を**名前**で書き換えられる。シェーダ(PSO)は親と共有し、値の変更は次フレームの
/// 描画から効く。保存はされない(スクリプトが毎回作る)。
/// <code>
/// var mesh = Entity.GetComponent&lt;StaticMeshComponent&gt;()!;
/// if (mesh.TryCreateDynamicMaterialInstance(0, out MaterialInstanceDynamic? mid))   // slot 0 の材質を動的化して差す
/// {
///     mid.SetScalarParameterValue("Roughness", 0.2f);
///     mid.SetVectorParameterValue("Tint", new Color(1, 0, 0));
///     mid.SetTextureParameterValue("Albedo", myTexture);
/// }
/// </code>
/// 親が未ロードなら作れない(読み込みを要求するので後のフレームで再試行すれば通る)= Try*。親に無いパラメータの名前は引数の誤り(例外。
/// GameplayScriptingModel.md §7.3)。個体の実体は <see cref="Resource"/>(ResMaterial ハンドル)で、
/// <see cref="MeshComponent.SetMaterial(int, ResMaterial)"/> にそのまま渡せる。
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

    /// <summary>
    /// 親から動的インスタンスを作る。親が未ロードなら false(読み込みを要求済み)。親に動的インスタンスを渡すと、その値をコピーした
    /// 兄弟ができる(根は同じ cook 済み材質)。無効な親は例外。
    /// </summary>
    public static unsafe bool TryCreate(ResMaterial parent, [System.Diagnostics.CodeAnalysis.NotNullWhen(true)] out MaterialInstanceDynamic? instance)
    {
        Native.Require(Native.Api.MaterialDynamicCreate != null, "MaterialDynamicCreate");
        if (!parent.IsValid)
        {
            throw new ArgumentException("MaterialInstanceDynamic.TryCreate: 親が無効。", nameof(parent));
        }
        instance = null;
        ulong low = 0, high = 0;
        if (Native.Api.MaterialDynamicCreate(parent.Low, parent.High, &low, &high) != 1)
        {
            return false;
        }
        ResMaterial resource = new(low, high);
        // 親が動的インスタンスなら根の親を持つ(native が根で作る)。
        instance = new MaterialInstanceDynamic(resource, ResolveParent(resource) ?? parent);
        return true;
    }

    /// <summary>資産ハンドルが動的インスタンスならラッパーを返す(GetMaterial の戻りを扱う口)。動的インスタンスでなければ false。</summary>
    public static bool TryFromResource(ResMaterial resource, [System.Diagnostics.CodeAnalysis.NotNullWhen(true)] out MaterialInstanceDynamic? instance)
    {
        ResMaterial? parent = ResolveParent(resource);
        instance = parent.HasValue ? new MaterialInstanceDynamic(resource, parent.Value) : null;
        return instance != null;
    }

    private static unsafe ResMaterial? ResolveParent(ResMaterial resource)
    {
        Native.Require(Native.Api.MaterialDynamicGetParent != null, "MaterialDynamicGetParent");
        if (!resource.IsValid)
        {
            return null;
        }
        ulong low = 0, high = 0;
        return Native.Api.MaterialDynamicGetParent(resource.Low, resource.High, &low, &high) == 1 ? new ResMaterial(low, high) : null;
    }

    /// <summary>
    /// 親がその名前のパラメータ(スカラ・ベクトル・テクスチャのどれか)を持つか。持たないかもしれない引数を試す(取り込んだ材質に
    /// 不透明度があるか、など)ときはこれで確かめてから書く(持たない名前への読み書きは例外)。
    /// </summary>
    public unsafe bool HasParameter(string parameterName)
    {
        Native.Require(Native.Api.MaterialDynamicGetScalar != null && Native.Api.MaterialDynamicGetVector != null
            && Native.Api.MaterialDynamicGetTexture != null, "MaterialDynamicGet*");
        float scalar = 0.0f;
        float* rgba = stackalloc float[4];
        ulong low = 0, high = 0;
        fixed (byte* utf8 = MaterialCollectionInterop.Utf8(parameterName))
        {
            return Native.Api.MaterialDynamicGetScalar(Resource.Low, Resource.High, utf8, &scalar) == 1
                || Native.Api.MaterialDynamicGetVector(Resource.Low, Resource.High, utf8, rgba) == 1
                || Native.Api.MaterialDynamicGetTexture(Resource.Low, Resource.High, utf8, &low, &high) == 1;
        }
    }

    /// <summary>スカラパラメータを書く。</summary>
    public unsafe void SetScalarParameterValue(string parameterName, float value)
    {
        Native.Require(Native.Api.MaterialDynamicSetScalar != null, "MaterialDynamicSetScalar");
        fixed (byte* utf8 = MaterialCollectionInterop.Utf8(parameterName))
        {
            Check(Native.Api.MaterialDynamicSetScalar(Resource.Low, Resource.High, utf8, value), parameterName);
        }
    }

    /// <summary>ベクトル(色)パラメータを書く。使用成分だけ書かれる(RGB のパラメータに色を渡せば A は捨てられる)。</summary>
    public unsafe void SetVectorParameterValue(string parameterName, in Color value)
    {
        Native.Require(Native.Api.MaterialDynamicSetVector != null, "MaterialDynamicSetVector");
        fixed (byte* utf8 = MaterialCollectionInterop.Utf8(parameterName))
        {
            Check(Native.Api.MaterialDynamicSetVector(Resource.Low, Resource.High, utf8, value.R, value.G, value.B, value.A), parameterName);
        }
    }

    /// <summary>ベクトルパラメータを Vector4 で書く。</summary>
    public void SetVectorParameterValue(string parameterName, in Vector4 value) =>
        SetVectorParameterValue(parameterName, new Color(value.X, value.Y, value.Z, value.W));

    /// <summary>テクスチャパラメータを差し替える(無効なハンドル = 親のテクスチャへ戻す)。読み込みは native が要求する。</summary>
    public unsafe void SetTextureParameterValue(string parameterName, ResTexture value)
    {
        Native.Require(Native.Api.MaterialDynamicSetTexture != null, "MaterialDynamicSetTexture");
        fixed (byte* utf8 = MaterialCollectionInterop.Utf8(parameterName))
        {
            Check(Native.Api.MaterialDynamicSetTexture(Resource.Low, Resource.High, utf8, value.Low, value.High), parameterName);
        }
    }

    /// <summary>スカラの現在値。</summary>
    public unsafe float GetScalarParameterValue(string parameterName)
    {
        Native.Require(Native.Api.MaterialDynamicGetScalar != null, "MaterialDynamicGetScalar");
        float value = 0.0f;
        fixed (byte* utf8 = MaterialCollectionInterop.Utf8(parameterName))
        {
            CheckRead(Native.Api.MaterialDynamicGetScalar(Resource.Low, Resource.High, utf8, &value), parameterName);
        }
        return value;
    }

    /// <summary>ベクトル(色)の現在値。RGB のパラメータは A=1 で返る。</summary>
    public unsafe Color GetVectorParameterValue(string parameterName)
    {
        Native.Require(Native.Api.MaterialDynamicGetVector != null, "MaterialDynamicGetVector");
        float* rgba = stackalloc float[4];
        fixed (byte* utf8 = MaterialCollectionInterop.Utf8(parameterName))
        {
            CheckRead(Native.Api.MaterialDynamicGetVector(Resource.Low, Resource.High, utf8, rgba), parameterName);
        }
        return new Color(rgba[0], rgba[1], rgba[2], rgba[3]);
    }

    /// <summary>テクスチャパラメータの実効値(上書きがあればそれ、無ければ親のテクスチャ)。</summary>
    public unsafe ResTexture GetTextureParameterValue(string parameterName)
    {
        Native.Require(Native.Api.MaterialDynamicGetTexture != null, "MaterialDynamicGetTexture");
        ulong low = 0, high = 0;
        fixed (byte* utf8 = MaterialCollectionInterop.Utf8(parameterName))
        {
            CheckRead(Native.Api.MaterialDynamicGetTexture(Resource.Low, Resource.High, utf8, &low, &high), parameterName);
        }
        return new ResTexture(low, high);
    }

    /// <summary>全ての上書きを捨てて親の値へ戻す。</summary>
    public unsafe void ClearParameterValues()
    {
        Native.Require(Native.Api.MaterialDynamicClear != null, "MaterialDynamicClear");
        Check(Native.Api.MaterialDynamicClear(Resource.Low, Resource.High), null);
    }

    /// <summary>同じ親の別インスタンスの値(スカラ/ベクトル/テクスチャ上書き)を写す。親(グラフ構造)が違えば引数の誤り(例外)。</summary>
    public unsafe void CopyParameterOverrides(MaterialInstanceDynamic source)
    {
        Native.Require(Native.Api.MaterialDynamicCopy != null, "MaterialDynamicCopy");
        Check(Native.Api.MaterialDynamicCopy(Resource.Low, Resource.High, source.Resource.Low, source.Resource.High), null);
    }

    /// <summary>
    /// a と b の全パラメータを alpha(0 = a / 1 = b)で補間して自分へ書く。テクスチャは補間できないので alpha &lt; 0.5 なら a、
    /// 以上なら b。3 つとも同じ親であること(違えば引数の誤り = 例外)。
    /// </summary>
    public unsafe void InterpolateMaterialInstanceParams(MaterialInstanceDynamic a, MaterialInstanceDynamic b, float alpha)
    {
        Native.Require(Native.Api.MaterialDynamicInterpolate != null, "MaterialDynamicInterpolate");
        Check(Native.Api.MaterialDynamicInterpolate(Resource.Low, Resource.High, a.Resource.Low, a.Resource.High,
            b.Resource.Low, b.Resource.High, alpha), null);
    }

    // native の戻り: 1 = 成功 / 0 = 個体が無い / -1 = 名前が親に無い・親が違う。
    private void Check(int result, string? parameterName)
    {
        if (result == 1)
        {
            return;
        }
        if (result == 0)
        {
            throw new InvalidOperationException($"MaterialInstanceDynamic: 個体 {Resource.Low:x}-{Resource.High:x} が無い。");
        }
        throw parameterName != null
            ? new ArgumentException($"MaterialInstanceDynamic: 親に無いパラメータ '{parameterName}'。", nameof(parameterName))
            : new ArgumentException("MaterialInstanceDynamic: 親(グラフ構造)が違うインスタンス。");
    }

    // 読みの native は 1 = 成功 / それ以外 = 個体が無いか名前が無い(区別しない)。
    private void CheckRead(int result, string parameterName)
    {
        if (result != 1)
        {
            throw new ArgumentException($"MaterialInstanceDynamic: パラメータ '{parameterName}' を読めない(親に無い名前・個体が無い)。", nameof(parameterName));
        }
    }
}

/// <summary>
/// MeshComponent(StaticMesh/SkinnedMesh)の slot マテリアルの操作(生成ラッパーに足す)。
/// slot の上書きは C++ の MeshComponent の上書き表(保存対象)に入る。動的インスタンスは保存されないので、保存されたシーンでは
/// 上書き欄が解決できず既定材質で描かれる(スクリプトが起動時に作り直す契約)。個体が外れた後の操作は例外。
/// </summary>
public partial class MeshComponent
{
    /// <summary>slot の材質を差し替える(index は 0 始まり。上書き表は必要に応じて伸びる。上限 256)。</summary>
    public unsafe void SetMaterial(int elementIndex, ResMaterial material)
    {
        Native.Require(Native.Api.MeshSetMaterial != null, "MeshSetMaterial");
        RequireSlot(elementIndex);
        int result = Native.Api.MeshSetMaterial(Entity.Id, Serial, elementIndex, material.Low, material.High);
        if (result != 1)
        {
            throw Removed(nameof(SetMaterial));
        }
    }

    /// <summary>slot に動的インスタンスを差す。</summary>
    public void SetMaterial(int elementIndex, MaterialInstanceDynamic material) => SetMaterial(elementIndex, material.Resource);

    /// <summary>slot の現在の材質(上書きがあればそれ、無ければメッシュ資産の既定。どちらも無ければ無効ハンドル)。</summary>
    public unsafe ResMaterial GetMaterial(int elementIndex)
    {
        Native.Require(Native.Api.MeshGetMaterial != null, "MeshGetMaterial");
        RequireSlot(elementIndex);
        ulong low = 0, high = 0;
        int result = Native.Api.MeshGetMaterial(Entity.Id, Serial, elementIndex, &low, &high);
        if (result < 0)
        {
            throw Removed(nameof(GetMaterial));
        }
        return result == 1 ? new ResMaterial(low, high) : default;
    }

    /// <summary>slot 数(メッシュ資産の既定材質数と上書き表の長い方。メッシュ未ロードなら上書き表の長さ)。</summary>
    public unsafe int GetNumMaterials()
    {
        Native.Require(Native.Api.MeshGetNumMaterials != null, "MeshGetNumMaterials");
        int count = Native.Api.MeshGetNumMaterials(Entity.Id, Serial);
        return count >= 0 ? count : throw Removed(nameof(GetNumMaterials));
    }

    /// <summary>
    /// slot の材質を動的インスタンス化して差す。parent 省略 = slot の現在の材質が親で、既に動的インスタンスが差さっていればそれを返す。
    /// 親が未ロード・slot に材質が無いなら false。
    /// </summary>
    public unsafe bool TryCreateDynamicMaterialInstance(int elementIndex,
        [System.Diagnostics.CodeAnalysis.NotNullWhen(true)] out MaterialInstanceDynamic? instance, ResMaterial? parent = null)
    {
        Native.Require(Native.Api.MeshGetMaterial != null && Native.Api.MeshSetMaterial != null
            && Native.Api.MaterialDynamicCreate != null && Native.Api.MaterialDynamicGetParent != null, "MeshGetMaterial / MeshSetMaterial / MaterialDynamic*");
        if (parent is { IsValid: false })
        {
            throw new ArgumentException("MeshComponent.TryCreateDynamicMaterialInstance: 指定した親が無効(省略なら slot の今の材質が親)。", nameof(parent));
        }
        RequireSlot(elementIndex);
        ResMaterial current = GetMaterial(elementIndex);
        if (parent is null && MaterialInstanceDynamic.TryFromResource(current, out instance))
        {
            return true;
        }
        ResMaterial source = parent ?? current;
        if (!source.IsValid || !MaterialInstanceDynamic.TryCreate(source, out instance))
        {
            instance = null;
            return false;
        }
        SetMaterial(elementIndex, instance.Resource);
        return true;
    }

    // slot の範囲(native の上書き表の上限 256)。引数の誤りは相手の有無より先に判定する(GameplayScriptingModel.md §7.3)。
    private static void RequireSlot(int elementIndex)
    {
        if (elementIndex is < 0 or >= 256)
        {
            throw new ArgumentOutOfRangeException(nameof(elementIndex), elementIndex, "slot は 0..255。");
        }
    }

    private InvalidOperationException Removed(string operation) =>
        new($"MeshComponent.{operation}: {Entity} の MeshComponent が外れている。");
}
