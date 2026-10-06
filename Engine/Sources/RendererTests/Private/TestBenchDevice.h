#pragma once

#include <ZnRhi/Rhi.h>
#include <ZnRenderer/RenderSystem.h> // MakeGlobalRootSignatureDesc

#include <memory>

namespace zen::test
{
	/**
	* 計測用(DISABLED_ の性能テスト)のデバイス。**D3D12 の検証を切る**。
	* `ValidationLevel::Full` は GPU ベース検証(GBV)を有効にし、シェーダに検査コードが入って数倍遅くなる(髪のラスタで 1.3 倍、
	* 肌の SSS で 3〜7 倍)= 計測の値が本番と違う。合否を見るテストは Full のままでよいが、時間を出すテストは必ずこれで作る。
	* 検証の無いデバイスはエラーを黙って通すので、同じ場面の合否のテスト(Full)を別に持つこと。
	*/
	[[nodiscard]] inline std::unique_ptr<rhi::Device> CreateBenchDevice()
	{
		return rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Disabled,
			.rootSignature = zen::MakeGlobalRootSignatureDesc() });
	}
}
