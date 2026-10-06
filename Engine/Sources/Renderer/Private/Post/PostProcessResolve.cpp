#include <ZnRenderer/PostProcess/PostProcessResolve.h>
#include <ZnRenderer/PostProcess/BloomParams.h>
#include <ZnRenderer/PostProcess/DepthOfFieldParams.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnRenderer/PostProcess/LocalExposureParams.h>
#include <ZnRenderer/PostProcess/MotionBlurParams.h>
#include "../Pipeline/PipelineCommon.h" // 開発用 CVar(r.Bloom / r.DOF* / r.MotionBlur* / r.AutoExposure*)はここでだけ読む
#include <algorithm>
#include <vector>

namespace zen
{
	void ResolvePostProcess(const PostProcessResolveInputs& inputs, PostProcessSnapshot& out)
	{
		out.Reset();
		if (inputs.base != nullptr && inputs.base->IsValid())
		{
			out.BlendAll(*inputs.base, 1.0f);
		}
		if (inputs.scene == nullptr)
		{
			return;
		}

		// ---- Volume 群: 効くもの(alpha > 0)だけを (Priority, entityRaw) 昇順に並べ、順に重ねる(逐次補間。重みの正規化ではない)。 ----
		struct Candidate final
		{
			const PostProcessEntityRecord* record;
			float alpha;
		};
		std::vector<Candidate> candidates{};
		candidates.reserve(inputs.scene->Volumes().size());
		for (const PostProcessEntityRecord* record : inputs.scene->Volumes())
		{
			if (record->effectCount == 0)
			{
				continue; // Effect の無い Volume は何も主張しない
			}
			const PostProcessVolumeDesc& volume{ record->volume };
			if (!volume.global && !inputs.hasPosition)
			{
				continue; // カメラ位置の無い view には Local は効かない
			}
			const float spatial{ ComputePostProcessVolumeSpatialWeight(volume, inputs.position) };
			const float alpha{ std::clamp(volume.weight, 0.0f, 1.0f) * spatial };
			if (alpha > 0.0f)
			{
				candidates.push_back(Candidate{ record, alpha });
			}
		}
		std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b)
		{
			if (a.record->volume.priority != b.record->volume.priority)
			{
				return a.record->volume.priority < b.record->volume.priority;
			}
			return a.record->entityRaw < b.record->entityRaw; // 同 Priority の決定的な順(生成順ではなく id 順)
		});
		for (const Candidate& candidate : candidates)
		{
			out.BlendAll(candidate.record->layer, candidate.alpha);
		}

		// ---- カメラ層: この view の出どころ Entity に付いた Effect(Volume より後 = 勝つ)。 ----
		if (inputs.cameraEntityRaw != 0)
		{
			if (const PostProcessEntityRecord* camera{ inputs.scene->Find(inputs.cameraEntityRaw) };
				camera != nullptr && camera->hasCamera && camera->effectCount > 0)
			{
				const float alpha{ std::clamp(camera->cameraWeight, 0.0f, 1.0f) };
				if (alpha > 0.0f)
				{
					out.BlendAll(camera->layer, alpha);
				}
			}
		}
	}

	void ApplyDevelopmentPostProcessOverrides(PostProcessSnapshot& resolved)
	{
		// 開発用 CVar は**ここでだけ**解決結果へ畳む(ノードは IsActive() と per-view のショーフラグしか見ない)。
		// 0 = キル(中立値へ)/ 1 = 設定に従う / 2 = 強制 On(CVar の値)。

		// ---- Bloom: r.Bloom 0 = strength 0(中立)。 ----
		if (GCVarBloom.Get() == 0)
		{
			resolved.Edit<BloomParams>([](BloomParams& bloom) { bloom.strength = 0.0f; });
		}

		// ---- ローカル露出: r.LocalExposure 0 = strength 0(中立)/ 2 = strength 1(contrast・上限は設定のまま)。 ----
		if (const int32_t localExposureMode{ GCVarLocalExposure.Get() }; localExposureMode != 1)
		{
			resolved.Edit<LocalExposureParams>([localExposureMode](LocalExposureParams& localExposure)
			{
				if (localExposureMode == 0) { localExposure.strength = 0.0f; }
				if (localExposureMode == 2) { localExposure.strength = 1.0f; }
			});
		}

		// ---- 被写界深度: r.DOF 0 = amount 0 / 2 = amount 1 + r.DOF.* の光学値。r.DOF.Scatter 0 = 輝点 scatter を切る。 ----
		const int32_t dofMode{ GCVarDof.Get() };
		const bool dofScatterOff{ GCVarDofScatter.Get() == 0 };
		if (dofMode != 1 || dofScatterOff)
		{
			resolved.Edit<DepthOfFieldParams>([dofMode, dofScatterOff](DepthOfFieldParams& dof)
			{
				if (dofMode == 0) { dof.amount = 0.0f; }
				if (dofMode == 2)
				{
					dof.amount = 1.0f;
					dof.focusDistance = GCVarDofFocusDistance.Get();
					dof.fStop = GCVarDofFStop.Get();
					dof.focalLengthMm = GCVarDofFocalLength.Get();
				}
				if (dofScatterOff) { dof.scatterThreshold = 0.0f; }
			});
		}

		// ---- モーションブラー: r.MotionBlur 0 = amount 0 / 2 = amount 1 + r.MotionBlur.Shutter。 ----
		const int32_t motionBlurMode{ GCVarMotionBlur.Get() };
		if (motionBlurMode != 1)
		{
			resolved.Edit<MotionBlurParams>([motionBlurMode](MotionBlurParams& motionBlur)
			{
				if (motionBlurMode == 0) { motionBlur.amount = 0.0f; }
				if (motionBlurMode == 2)
				{
					motionBlur.amount = 1.0f;
					motionBlur.shutterFraction = GCVarMotionBlurShutter.Get();
				}
			});
		}

		// ---- 露出: r.AutoExposure 0 = Manual へ強制(適応を止める。manualEV100 はそのまま)。
		//      r.AutoExposure.Compensation = 開発用の EV 差分を補正へ加える(絶対値で上書きして演出を消さない。Manual でも効く)。 ----
		const bool forceManual{ GCVarAutoExposure.Get() == 0 };
		const float compensation{ GCVarExposureCompensation.Get() };
		if (forceManual || compensation != 0.0f)
		{
			resolved.Edit<ExposureParams>([forceManual, compensation](ExposureParams& exposure)
			{
				if (forceManual) { exposure.mode = ExposureMode::Manual; }
				exposure.compensationEV += compensation;
			});
		}
	}
}
