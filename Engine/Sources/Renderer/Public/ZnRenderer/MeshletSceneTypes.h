#pragma once
// MeshletScene の公開型(Private の MeshletScene.h を include できない feature/結線層向け)。
#include <cstdint>

namespace zen
{
	/** GPU 直書きのスロット範囲(MeshletScene::AcquireGpuInstanceRange)。Foliage.md M7 第 2 版。 */
	struct GpuInstanceRange final
	{
		uint32_t baseSlot{ 0xFFFFFFFFu };
		uint32_t count{ 0 };
		uint32_t slotTableOffset{ 0 };
		uint32_t reservationPerInstance{ 0 };
		[[nodiscard]] bool IsValid() const noexcept { return baseSlot != 0xFFFFFFFFu && count > 0; }
	};

	/**
	* 範囲の全レコードに共通する欄(メッシュ由来 + スロットテーブル + ピッキング + フラグ)。生成 compute は
	* これを定数で受け、行列・maxScale だけをセルごとに決めて 128B レコードを書く(MeshletInstanceGpu と同じ配置)。
	*/
	struct GpuInstanceRangeTemplate final
	{
		float boundsCenterRadius[4]{ 0.0f, 0.0f, 0.0f, 0.0f };
		uint32_t cullInfoOffsetBytes{ 0 };
		uint32_t totalMeshletCount{ 0 };
		uint32_t vertexBufferSrv{ 0 };
		uint32_t meshletBufferSrv{ 0 };
		uint32_t lodCount{ 0 };
		uint32_t baseFlags{ 0 };   // bit4 hasMasked / bit5 foliageWind(+bit2 moved)
		uint32_t lodsOffsetBytes{ 0 };
		uint32_t verticesOffsetBytes{ 0 };
		uint32_t trianglesOffsetBytes{ 0 };
		uint32_t slotTableOffset{ 0 };
		uint32_t pickingId{ 0 };
	};
}
