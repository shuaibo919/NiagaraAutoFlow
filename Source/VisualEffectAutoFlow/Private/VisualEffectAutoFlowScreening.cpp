#include "VisualEffectAutoFlowScreening.h"

#include "Dom/JsonObject.h"
#include "VisualEffectAutoFlowSettings.h"

namespace VisualEffectAutoFlowScreening
{
	static constexpr int32 MinFrames = 300;

	static const FJsonObject* Child(const FJsonObject* Parent, const TCHAR* Key)
	{
		const TSharedPtr<FJsonObject>* Value = nullptr;
		return Parent && Parent->TryGetObjectField(Key, Value) ? Value->Get() : nullptr;
	}

	static bool Number(const FJsonObject* Row, const TCHAR* Key, double& Out)
	{
		return Row && Row->HasTypedField<EJson::Number>(Key) && Row->TryGetNumberField(Key, Out)
			&& FMath::IsFinite(Out) && Out >= 0;
	}

	static bool Flag(const FJsonObject& Row, const TCHAR* Key, bool& Out)
	{
		return Row.HasTypedField<EJson::Boolean>(Key) && Row.TryGetBoolField(Key, Out);
	}

	// Captures aggregate every active component using this exact asset across all worlds.
	static bool ConstantLoad(const FJsonObject* Row, double Frames, double Expected)
	{
		const auto* Instances = Child(Row, TEXT("instances"));
		double Active, Count, Peak, Sum;
		return Number(Row, TEXT("activeFrames"), Active) && Active == Frames
			&& Number(Instances, TEXT("n"), Count) && Count == Frames
			&& Number(Instances, TEXT("peak"), Peak) && Peak == Expected
			&& Number(Instances, TEXT("sum"), Sum) && Sum == Frames * Expected;
	}

	static bool P95(const FJsonObject* Stats, double Frames, double& Out)
	{
		double Count, Median, Peak, Sum;
		return Number(Stats, TEXT("n"), Count) && Count == Frames
			&& Number(Stats, TEXT("p95"), Out) && Out > 0
			&& Number(Stats, TEXT("p50"), Median) && Median <= Out
			&& Number(Stats, TEXT("peak"), Peak) && Peak >= Out
			&& Number(Stats, TEXT("sum"), Sum) && Sum >= Peak;
	}

	static bool ReadVisuals(const FJsonObject& Report, double& MaxError, double& MaxDelta)
	{
		const TArray<TSharedPtr<FJsonValue>>* Samples = nullptr;
		if (!Report.TryGetArrayField(TEXT("visualSamples"), Samples) || Samples->Num() != 3) { return false; }
		double LastTick = -1;
		FString Kind;
		for (const auto& Entry : *Samples)
		{
			const TSharedPtr<FJsonObject>* Row = nullptr;
			double Error, Delta, Tick;
			bool bValid;
			FString Type;
			if (!Entry || !Entry->TryGetObject(Row) || !Row->IsValid()
				|| !Flag(**Row, TEXT("valid"), bValid) || !bValid
				|| !(*Row)->TryGetStringField(TEXT("kind"), Type) || Type.IsEmpty() || (!Kind.IsEmpty() && Type != Kind)
				|| !Number(Row->Get(), TEXT("tick"), Tick) || Tick <= LastTick
				|| !Number(Row->Get(), TEXT("normalizedError"), Error)
				|| !Number(Row->Get(), TEXT("coverageDelta"), Delta) || Delta > 1)
			{
				return false;
			}
			LastTick = Tick;
			Kind = Type;
			MaxError = FMath::Max(MaxError, Error);
			MaxDelta = FMath::Max(MaxDelta, Delta);
		}
		return true;
	}

	void Evaluate(FJsonObject& Report)
	{
		auto Result = MakeShared<FJsonObject>();
		Report.SetObjectField(TEXT("screening"), Result);
		for (const TCHAR* Field : { TEXT("baselineP95Ms"), TEXT("candidateP95Ms"), TEXT("savedMs"), TEXT("savedPercent"),
			TEXT("maxVisualError"), TEXT("maxCoverageDelta") })
		{
			Result->SetField(Field, MakeShared<FJsonValueNull>());
		}
		TArray<TSharedPtr<FJsonValue>> Reasons;
		auto Explain = [&Reasons](const FString& Text) { Reasons.Add(MakeShared<FJsonValueString>(Text)); };
		const auto& Settings = *GetDefault<UVisualEffectAutoFlowSettings>();
		const auto Thresholds = MakeShared<FJsonObject>();
		Result->SetObjectField(TEXT("thresholds"), Thresholds);
		Thresholds->SetNumberField(TEXT("minFrames"), MinFrames);
		bool bPolicyValid = true;
		auto Limit = [&](const TCHAR* Key, double Value, double Max = MAX_dbl)
		{
			if (FMath::IsFinite(Value) && Value >= 0 && Value <= Max) { Thresholds->SetNumberField(Key, Value); }
			else { bPolicyValid = false; Thresholds->SetField(Key, MakeShared<FJsonValueNull>()); }
		};
		Limit(TEXT("minP95GainPercent"), Settings.MinP95GainPercent, 100);
		Limit(TEXT("minP95GainMs"), Settings.MinP95GainMs);
		Limit(TEXT("timingNoiseMs"), Settings.TimingNoiseMs);
		const bool bTimingPolicyValid = bPolicyValid;
		bPolicyValid = true;
		Limit(TEXT("maxVisualError"), Settings.MaxVisualError);
		Limit(TEXT("maxCoverageDelta"), Settings.MaxCoverageDelta, 1);
		const bool bVisualPolicyValid = bPolicyValid;
		if (!bTimingPolicyValid) { Explain(TEXT("性能阈值无效，请检查项目设置。")); }
		if (!bVisualPolicyValid) { Explain(TEXT("画面阈值无效，请检查项目设置。")); }

		FString Mode, Error, VisualError;
		Report.TryGetStringField(TEXT("mode"), Mode);
		const bool bParticles = Mode == TEXT("GpuParticles");
		const bool bGpu = Mode == TEXT("GpuStage") || bParticles;
		const bool bCpu = Mode == TEXT("CpuSimulation");
		Result->SetStringField(TEXT("primaryMetric"), bGpu ? TEXT("window.gpuFrameMs") : bCpu ? TEXT("gtIncludingConcurrentMs") : TEXT("Unknown"));
		const auto* A = Child(&Report, TEXT("baseline"));
		const auto* B = Child(&Report, TEXT("candidate"));
		double Frames = 0;
		double Expected = 1;
		const auto* Replay = Child(&Report, TEXT("replay"));
		const bool bLoadValid = !Replay || (bParticles && Number(Child(Replay, TEXT("config")), TEXT("instances"), Expected)
			&& Expected >= 2 && Expected <= 128 && Expected == int32(Expected));
		bool bFull = false, bDeterministic = false, bEffectChange = false;
		const bool bComparable = (bGpu || bCpu) && Number(&Report, TEXT("frames"), Frames) && Frames >= 1
			&& Flag(Report, TEXT("fullCoverage"), bFull) && bFull
			&& Report.TryGetStringField(TEXT("error"), Error) && Error.IsEmpty()
			&& bLoadValid && ConstantLoad(A, Frames, Expected) && ConstantLoad(B, Frames, Expected);
		if (!bComparable) { Explain(TEXT("采样失败、覆盖不完整或实例数量与预设负载不符。")); }
		else if (Frames < MinFrames) { Explain(TEXT("不足 300 帧，数据仅供预览。")); }

		// Compare each channel separately. A shorter target stage can still increase total simulation time.
		bool bRegression = false, bComplete = bComparable, bGain = false, bPotential = false;
		auto Compare = [&](const FJsonObject* Before, const FJsonObject* After, const TCHAR* Label, bool bPrimary)
		{
			if (!bComparable) { return; }
			double Left, Right;
			if (!P95(Before, Frames, Left) || !P95(After, Frames, Right))
			{
				bComplete = false;
				Explain(FString(Label) + TEXT(" P95 无有效完整样本。"));
				return;
			}
			const double Saved = Left - Right;
			const double Percent = Saved / Left * 100;
			if (!FMath::IsFinite(Percent)) { bComplete = false; Explain(FString(Label) + TEXT(" 降幅不可计算。")); return; }
			if (bPrimary)
			{
				Result->SetNumberField(TEXT("baselineP95Ms"), Left);
				Result->SetNumberField(TEXT("candidateP95Ms"), Right);
				Result->SetNumberField(TEXT("savedMs"), Saved);
				Result->SetNumberField(TEXT("savedPercent"), Percent);
			}
			if (!bTimingPolicyValid) { return; }
			// Exclude rounding at the exact threshold (e.g. 1.0 - 0.95).
			const double RelativeMs = Left * (Settings.MinP95GainPercent / 100);
			const double FloorMs = FMath::Max3(Settings.MinP95GainMs, Settings.TimingNoiseMs, RelativeMs) + 1.e-9;
			if (-Saved > FloorMs)
			{
				bRegression = true;
				Explain(FString::Printf(TEXT("%s P95 增加 %.4f ms，超过波动和收益阈值。"), Label, -Saved));
			}
			else if (bPrimary)
			{
				bGain = Saved > FloorMs;
				const bool bAboveNoise = Saved > Settings.TimingNoiseMs + 1.e-9;
				const bool bAbsolute = Settings.MinP95GainMs > 0 && Saved > Settings.MinP95GainMs + 1.e-9;
				const bool bRelative = Settings.MinP95GainPercent > 0 && Saved > RelativeMs + 1.e-9;
				bPotential = !bGain && bAboveNoise && (bRelative || bAbsolute);
				if (bPotential)
				{
					Explain(FString::Printf(TEXT("%s P95 降幅超过噪声和%s阈值，未超过%s阈值，需复测。"), Label,
						bRelative ? TEXT("百分比") : TEXT("绝对值"), bRelative ? TEXT("绝对值") : TEXT("百分比")));
				}
				else if (!bGain) { Explain(FString(Label) + TEXT(" P95 降幅未超过噪声或未达到任一收益阈值。")); }
			}
		};
		Compare(Child(A, TEXT("gtIncludingConcurrentMs")), Child(B, TEXT("gtIncludingConcurrentMs")), TEXT("GT 含并行任务"), bCpu);
		Compare(Child(A, TEXT("rtMs")), Child(B, TEXT("rtMs")), TEXT("RT"), false);
		if (bGpu)
		{
			Compare(Child(Child(A, TEXT("window")), TEXT("gpuFrameMs")), Child(Child(B, TEXT("window")), TEXT("gpuFrameMs")), TEXT("整段 GPU 模拟"), true);
			bool bStageComparable = false;
			if (!bParticles || (Flag(Report, TEXT("stageComparable"), bStageComparable) && bStageComparable))
			{
				Compare(Child(Child(A, TEXT("stage")), TEXT("gpuFrameMs")), Child(Child(B, TEXT("stage")), TEXT("gpuFrameMs")), TEXT("目标 GPU 阶段"), false);
			}
			else { Explain(TEXT("无完整同源的单阶段数据，仅比较全部匹配的 GPU 模拟派发。")); }
		}

		double MaxError = 0, MaxDelta = 0;
		const bool bVisuals = Report.TryGetStringField(TEXT("visualError"), VisualError) && VisualError.IsEmpty()
			&& ReadVisuals(Report, MaxError, MaxDelta);
		if (bVisuals)
		{
			Result->SetNumberField(TEXT("maxVisualError"), MaxError);
			Result->SetNumberField(TEXT("maxCoverageDelta"), MaxDelta);
			// Report spatial evidence separately. No device-independent weights or artistic acceptance thresholds.
			auto Maximum = [&](const TCHAR* Key, const TCHAR* Out)
			{
				double Max = 0;
				for (const auto& Sample : Report.GetArrayField(TEXT("visualSamples")))
				{
					double V;
					if (!Number(Sample->AsObject().Get(), Key, V) || V > 1) { return; }
					Max = FMath::Max(Max, V);
				}
				Result->SetNumberField(Out, Max);
			};
			Maximum(TEXT("distributionError"), TEXT("maxDistributionError"));
			Maximum(TEXT("energyDelta"), TEXT("maxEnergyDelta"));
			Maximum(TEXT("centroidShift"), TEXT("maxCentroidShift"));
			Maximum(TEXT("colorDelta"), TEXT("maxColorDelta"));
		}
		else { Explain(TEXT("缺少三组有效且可比较的关键帧。")); }
		const bool bSeedKnown = Flag(Report, TEXT("deterministic"), bDeterministic);
		const bool bPresetKnown = Flag(Report, TEXT("hasEffectTypeChange"), bEffectChange);
		const bool bVisualDiff = bVisuals && bVisualPolicyValid && (MaxError > Settings.MaxVisualError || MaxDelta > Settings.MaxCoverageDelta);
		if (!bSeedKnown || !bPresetKnown) { Explain(TEXT("缺少确定性或预设变更信息。")); }
		if (bSeedKnown && !bDeterministic) { Explain(TEXT("模拟非确定或随机种子不一致。请多次播放，核对分布、密度和节奏，逐帧差异仅供参考。")); }
		if (bEffectChange) { Explain(TEXT("预设变更需要在真实场景核对剔除及预算行为。")); }
		if (bVisualDiff) { Explain(TEXT("至少一个关键帧的归一化误差或覆盖率变化超限。")); }

		// Keep the timing verdict independent of image capture, seeds and pixel alignment.
		const bool bMeasured = bComplete && bTimingPolicyValid && Frames >= MinFrames;
		const bool bRetain = bMeasured && !bRegression && (bGain || bPotential);
		const bool bAligned = bVisuals && bSeedKnown && bDeterministic && bVisualPolicyValid && !bVisualDiff;
		if (bAligned) { Explain(TEXT("三组同种子关键帧差异均在容差内。")); }
		const TCHAR* Performance = !bMeasured ? TEXT("Inconclusive") : bRegression ? TEXT("Regression")
			: bGain ? TEXT("Gain") : bPotential ? TEXT("PotentialGain") : TEXT("NoBenefit");
		const TCHAR* Visual = !bVisuals ? TEXT("Missing") : !bSeedKnown || !bVisualPolicyValid ? TEXT("Unknown")
			: !bDeterministic ? TEXT("NonDeterministic") : bVisualDiff ? TEXT("OutOfTolerance") : TEXT("WithinTolerance");
		const TCHAR* Decision = Performance;
		const TCHAR* Review = TEXT("未获得足够的性能收益证据。");
		if (bRetain)
		{
			Decision = bGain && bAligned && bPresetKnown && !bEffectChange ? TEXT("RecommendReview") : TEXT("VisualReview");
			Review = bGain ? TEXT("预览性能收益达标。保留候选，由 VFX Artist 结合实机场景验收表现。")
				: TEXT("保留潜在收益候选。请先在目标负载下复测，再由 VFX Artist 权衡性能与表现。");
		}
		else if (!bMeasured) { Review = TEXT("性能数据不足，需补齐采样和设置后复测。"); }
		else if (bRegression) { Review = TEXT("出现性能回退，需先定位增加的开销。"); }

		bool bControl = false;
		if (Report.TryGetBoolField(TEXT("comparisonOnly"), bControl) && bControl)
		{
			Decision = TEXT("ComparisonOnly");
			Review = TEXT("纯材质实验对照。原始材质已保留，Niagara 没有改动，无法转正。");
		}
		Result->SetStringField(TEXT("performanceStatus"), Performance);
		Result->SetStringField(TEXT("visualStatus"), Visual);
		Result->SetBoolField(TEXT("retainForArtist"), bRetain && !bControl);
		Result->SetStringField(TEXT("artistReview"), Review);
		Result->SetStringField(TEXT("decision"), Decision);
		Result->SetArrayField(TEXT("reasons"), MoveTemp(Reasons));
	}

	void RefreshLegacy(FJsonObject& Report)
	{
		double Schema;
		const auto* Prior = Child(&Report, TEXT("screening"));
		if (!Number(&Report, TEXT("schemaVersion"), Schema) || Schema != 2 || !Prior
			|| !Prior->HasTypedField<EJson::String>(TEXT("decision")) || Report.HasField(TEXT("archivedScreening"))
			|| Prior->HasField(TEXT("performanceStatus")) || Prior->HasField(TEXT("visualStatus"))) { return; }

		const auto Archived = Report.GetObjectField(TEXT("screening"));
		Report.SetObjectField(TEXT("archivedScreening"), Archived);
		Evaluate(Report);
		const auto& Current = Report.GetObjectField(TEXT("screening"));
		auto Reasons = Current->GetArrayField(TEXT("reasons"));
		Reasons.Insert(MakeShared<FJsonValueString>(TEXT("旧报告未分别评估性能与画面。按当前阈值重筛历史数据，未重新采样。结论仅适用于当时的资产和依赖版本，磁盘报告保留原结论。")), 0);
		Current->SetArrayField(TEXT("reasons"), MoveTemp(Reasons));
	}
}
