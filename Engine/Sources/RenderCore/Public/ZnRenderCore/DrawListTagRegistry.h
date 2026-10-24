#pragma once
#include <ZnRenderCore/DrawList.h>
#include <ZnRenderCore/RenderCoreApi.h>
#include <ZnCore/Misc/StringId.h>
#include <cstddef>

namespace zen
{
	/**
	* draw list タグの registry(名前 StringId → DrawListTag = リスト index)。
	* 提出側 feature と消費側パスは**同じ名前を Acquire することで合流**する(AcquireTag は
	* 同名に必ず同じタグを返す)。エンジン標準タグ(DrawListTags)もここから払い出される。
	*
	* 解放 API は持たない: タグの寿命はプロセスと同じ(feature/パスの動的アンロードが存在しないため。
	* 参照カウントは必然が生まれるまで持たない)。容量は kDrawListTagCapacity 固定で、超過は
	* fail-loud(アサート)+無効タグを返す。
	*
	* スレッド規約: AcquireTag は初期化パス(static init / feature・パス ctor)からのみ=単一
	* スレッド前提。フレーム中は読み取り専用(RHI threading model と同じく防御 mutex は置かない)。
	*/
	class ZNRENDERCORE_API DrawListTagRegistry final
	{
	public:
		/** 名前に対応するタグを返す(未登録なら払い出す)。容量超過はアサート+無効タグ。 */
		[[nodiscard]] DrawListTag AcquireTag(StringId name);

		/** 登録済みの名前ならそのタグ、未登録なら無効タグ(払い出さない)。 */
		[[nodiscard]] DrawListTag FindTag(StringId name) const noexcept;

		/** タグの名前(診断/デバッグ表示用)。無効・未登録タグは StringId::None。 */
		[[nodiscard]] StringId GetTagName(DrawListTag tag) const noexcept;

		/** 払い出し済みタグ数。 */
		[[nodiscard]] size_t Count() const noexcept { return _count; }

	private:
		StringId _names[kDrawListTagCapacity]{};
		size_t _count{ 0 };
	};

	/** プロセス唯一の registry(エンジン標準タグ DrawListTags もここから払い出される)。 */
	[[nodiscard]] ZNRENDERCORE_API DrawListTagRegistry& GetDrawListTagRegistry();
}
