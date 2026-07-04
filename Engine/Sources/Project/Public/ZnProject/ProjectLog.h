#pragma once

#include <ZnCore/Logging/Log.h>

// プロジェクト(ゲーム)側が自由に使える予約ログカテゴリ。
// 必要に応じて名前を意味のあるものへ変更して使う(例: LogProject01 → LogGameplay)。
// 複数 .cpp から参照するカテゴリはここ(extern 宣言)+ ProjectLog.cpp(定義)で増やす。
// 1つの .cpp 内だけで使い捨てるなら、その .cpp で ZEN_DEFINE_LOG_CATEGORY_STATIC を使う。
namespace zen
{
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject01, Info, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject02, Info, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject03, Info, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject04, Info, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject05, Info, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject06, Info, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject07, Info, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject08, Info, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject09, Info, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject10, Info, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject11, Info, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject12, Info, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject13, Info, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject14, Info, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject15, Info, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject16, Info, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject17, Info, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject18, Info, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject19, Info, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject20, Info, All);
}
