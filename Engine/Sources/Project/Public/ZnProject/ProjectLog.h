#pragma once

#include <ZnCore/Logging/Log.h>

// プロジェクト(ゲーム)側が自由に使える予約ログカテゴリ。
// 必要に応じて名前を意味のあるものへ変更して使う(例: LogProject01 → LogGameplay)。
// 複数 .cpp から参照するカテゴリはここ(extern 宣言)+ ProjectLog.cpp(定義)で増やす。
// 1つの .cpp 内だけで使い捨てるなら、その .cpp で ZEN_DEFINE_LOG_CATEGORY_STATIC を使う。
namespace zen
{
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject01, Log, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject02, Log, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject03, Log, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject04, Log, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject05, Log, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject06, Log, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject07, Log, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject08, Log, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject09, Log, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject10, Log, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject11, Log, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject12, Log, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject13, Log, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject14, Log, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject15, Log, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject16, Log, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject17, Log, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject18, Log, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject19, Log, All);
	ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogProject20, Log, All);
}
