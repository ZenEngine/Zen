// self-contained publish のための錨 exe(実行しない)。ランタイム一式+ZenManaged を束ねるのが役目で、
// 実際の起動は C++ ScriptHost が同梱 hostfxr 経由で行う。
Console.Error.WriteLine("ZenManagedBundle は直接実行しません(C++ ScriptHost が同梱ランタイムをブートします)");
return 1;
