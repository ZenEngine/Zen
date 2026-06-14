#pragma once

namespace zen
{
	/**
	* モジュールの起動/終了フック(UEの IModuleInterface 相当)。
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
}
