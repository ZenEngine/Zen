#pragma once

namespace zen
{
	/**
	* モジュールの起動/終了フック。
	*
	* モジュールDLL対応の土台。各モジュールは IModule を実装したクラスを1つ持ち、
	* ZEN_IMPLEMENT_MODULE で ModuleManager に紐づける。
	* - StartupModule: ModuleManager::LoadModule 時に1回呼ばれる(登録・初期化)。
	* - ShutdownModule: UnloadModule / UnloadAll 時に呼ばれる(逆順の片付け)。
	* モノリシックでも DLL でも同じインターフェースで扱える。
	*/
	class IModule
	{
	public:
		virtual ~IModule() = default;

		virtual void StartupModule() {}
		virtual void ShutdownModule() {}
	};

	/**
	* 起動/終了フックを持たないモジュール用の既定実装。
	* 全モジュール(および全バイナリ)は ZEN_IMPLEMENT_MODULE / ZEN_IMPLEMENT_APPLICATION を 1 回置く規約で、
	* 独自の IModule が要らないモジュールはこれを渡す: ZEN_IMPLEMENT_MODULE(zen::DefaultModuleImpl, Core)
	*/
	class DefaultModuleImpl final : public IModule
	{
	};
}
