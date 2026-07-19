using System.Runtime.InteropServices;
using System.Text;

namespace ZenManaged;

// C++ 側 Scripting/Private/ScriptHost.cpp の ScriptNativeApi / ScriptManagedApi と
// **レイアウト完全一致**(順序・型を変えたら両方直し、InteropVersion を上げること)。文字列は UTF-8
// null 終端。呼び出しは全てゲームスレッド(呼び出し規約は両側とも既定=x64 の唯一の規約)。
internal static class ScriptInterop
{
    // 表の形(メンバの追加/削除/並び替え/型変更)を変えたら必ずインクリメント。両側の不一致は
    // Boot で検出して安全に失敗する(ズレたまま関数ポインタを呼ぶと即クラッシュ級のため)。
    public const int Version = 3; // v3: アセット API(LoadAsset/GetAssetState)追加
}

/// <summary>毎フレーム native から一括で渡されるフレーム文脈(時間+入力スナップショット)。C++ 側と一致。</summary>
[StructLayout(LayoutKind.Sequential)]
internal unsafe struct FrameContext
{
    public float DeltaSeconds;
    public float TotalSeconds;
    public ulong FrameNumber;
    public float MouseX;
    public float MouseY;
    public float WheelDelta;
    public uint MouseButtons; // bit = MouseButton の値
    public fixed byte Keys[32]; // 256bit キー状態(index = ZKey の値)
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct NativeApiTable
{
    public int InteropVersion; // ScriptInterop.Version(C++ kScriptInteropVersion と一致必須)
    public delegate* unmanaged<int, byte*, void> Log; // level: 0=Info 1=Warning 2=Error
    public delegate* unmanaged<ulong, float*, float*, float*, int> GetLocalTransform; // pos[3], rot[4](xyzw), scale[3]
    public delegate* unmanaged<ulong, float*, float*, float*, int> SetLocalTransform;
    // World 操作。destroy/component 削除は WorldObserver 経由で binding/スクリプトが自動追従する。
    public delegate* unmanaged<byte*, ulong> CreateEntity;
    public delegate* unmanaged<ulong, void> DestroyEntity;
    public delegate* unmanaged<ulong, ulong, int> SetParent;
    public delegate* unmanaged<byte*, ulong> FindEntityByName;
    public delegate* unmanaged<ulong, byte*, int> AddScriptComponent;
    public delegate* unmanaged<ulong, byte*, int> RemoveScriptComponent;
    public delegate* unmanaged<ulong, byte*, int> AddComponentByTypeName;
    // アセット(AssetSystemV2 N3e)。guid は AssetRef の Low/High。
    public delegate* unmanaged<ulong, ulong, void> LoadAsset;    // 非同期ロード依頼(冪等)
    public delegate* unmanaged<ulong, ulong, int> GetAssetState; // AssetState(C++ ResourceState と一致)
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct ManagedApiTable
{
    public int InteropVersion;
    public delegate* unmanaged<FrameContext*, void> Update;
    public delegate* unmanaged<float, void> LateUpdate; // TickGroup::PreRender(描画発行直前)
    public delegate* unmanaged<ulong, byte*, byte*, int, void> OnScriptAttached; // (entity, typeName, ztbsFields, len)
    public delegate* unmanaged<ulong, byte*, void> OnScriptDetached;
    public delegate* unmanaged<ulong, void> OnEntityDestroyed;
    public delegate* unmanaged<byte*, int> IsScriptType;
    public delegate* unmanaged<byte*, int> LoadGameAssembly;
    public delegate* unmanaged<byte*, int> WriteSchemaJson;
    public delegate* unmanaged<int, void> SetPlayMode; // 0=edit(OnUpdate 停止) 1=play。遷移で OnEnable/OnDisable
    public delegate* unmanaged<void> Shutdown;
}

/// <summary>native 関数表の保持と、managed から使いやすい形のラッパ。</summary>
internal static unsafe class Native
{
    internal static NativeApiTable Api;

    public static void Log(int level, string message)
    {
        int byteCount = Encoding.UTF8.GetByteCount(message);
        Span<byte> buffer = byteCount <= 512 ? stackalloc byte[byteCount + 1] : new byte[byteCount + 1];
        Encoding.UTF8.GetBytes(message, buffer);
        buffer[byteCount] = 0;
        fixed (byte* p = buffer)
        {
            Api.Log(level, p);
        }
    }

    public static void LogInfo(string message) => Log(0, message);
    public static void LogWarning(string message) => Log(1, message);
    public static void LogError(string message) => Log(2, message);

    internal static string FromUtf8(byte* utf8)
        => utf8 == null ? string.Empty : Marshal.PtrToStringUTF8((nint)utf8) ?? string.Empty;

    /// <summary>UTF-8 null 終端の一時バッファで native を呼ぶヘルパ(低頻度 API 用)。</summary>
    internal static TResult WithUtf8<TResult>(string text, Func<nint, TResult> call)
    {
        int byteCount = Encoding.UTF8.GetByteCount(text);
        Span<byte> buffer = byteCount <= 512 ? stackalloc byte[byteCount + 1] : new byte[byteCount + 1];
        Encoding.UTF8.GetBytes(text, buffer);
        buffer[byteCount] = 0;
        fixed (byte* p = buffer)
        {
            return call((nint)p);
        }
    }
}
