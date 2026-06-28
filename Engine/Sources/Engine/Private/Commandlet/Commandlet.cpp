#include <ZnEngine/Commandlet/Commandlet.h>

namespace zen
{
	// 基底のリフレクション。抽象型なので SetOps はデフォルト構築不可で何もしない(CanConstruct=false)。
	// CommandletHost が IsA(Commandlet) 判定の起点に使う。
	ZEN_BEGIN_REFLECT(Commandlet)
	ZEN_END_REFLECT(Commandlet)
}
