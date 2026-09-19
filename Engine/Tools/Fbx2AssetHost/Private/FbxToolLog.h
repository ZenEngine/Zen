#pragma once
#include <Fbx2AssetHost.h>

namespace zen
{
	/**
	* Fbx2AssetHost のログ出力。printf 互換の書式で 1 行を組み立て、スレッドローカルの受け口
	* (ZenImportFbx 等の呼び出し中だけ設定される)へ渡す。受け口が無ければ stdout(error は stderr にも)。
	* level: 0=info / 1=warn / 2=error。末尾の改行は不要(付いていれば取り除く)。
	*/
	void FbxLog(int level, const char* format, ...);

	/** 呼び出し中だけログ受け口を差し替える RAII(スレッドローカル。ネストは外側を復元)。 */
	class FbxLogScope final
	{
	public:
		FbxLogScope(ZenFbxLogFn fn, void* user) noexcept;
		~FbxLogScope() noexcept;
		FbxLogScope(const FbxLogScope&) = delete;
		FbxLogScope& operator=(const FbxLogScope&) = delete;

	private:
		ZenFbxLogFn m_previousFn;
		void* m_previousUser;
	};
}
