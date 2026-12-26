#if WITH_DEV_AUTOMATION_TESTS

#include "Dom/JsonObject.h"
#include "Misc/AutomationTest.h"
#include "VisualEffectAutoFlowScreening.h"
#include "VisualEffectAutoFlowSettings.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNAFComparisonScreening, "VisualEffectAutoFlow.Phase4.Screening",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNAFComparisonScreening::RunTest(const FString& Parameters)
{
	auto* Policy = GetMutableDefault<UVisualEffectAutoFlowSettings>();
	TGuardValue<double> Percent(Policy->MinP95GainPercent, 5.0);
	TGuardValue<double> Milliseconds(Policy->MinP95GainMs, 0.05);
	TGuardValue<double> Noise(Policy->TimingNoiseMs, 0.01);
	TGuardValue<double> Visual(Policy->MaxVisualError, 0.03);
	TGuardValue<double> Coverage(Policy->MaxCoverageDelta, 0.01);
	auto Stats = [](double Cost)
	{
		auto Row = MakeShared<FJsonObject>();
		Row->SetNumberField(TEXT("n"), 300);
		Row->SetNumberField(TEXT("p50"), Cost);
		Row->SetNumberField(TEXT("p95"), Cost);
		Row->SetNumberField(TEXT("peak"), Cost);
		Row->SetNumberField(TEXT("sum"), Cost * 300);
		return Row;
	};
	auto Variant = [&](double Total, double Stage)
	{
		auto Row = MakeShared<FJsonObject>();
		Row->SetNumberField(TEXT("activeFrames"), 300);
		Row->SetObjectField(TEXT("instances"), Stats(1));
		Row->SetObjectField(TEXT("gtIncludingConcurrentMs"), Stats(0.2));
		Row->SetObjectField(TEXT("rtMs"), Stats(0.01));
		auto Window = MakeShared<FJsonObject>();
		Window->SetObjectField(TEXT("gpuFrameMs"), Stats(Total));
		Row->SetObjectField(TEXT("window"), Window);
		auto Target = MakeShared<FJsonObject>();
		Target->SetObjectField(TEXT("gpuFrameMs"), Stats(Stage));
		Row->SetObjectField(TEXT("stage"), Target);
		return Row;
	};
	FJsonObject Report;
	Report.SetStringField(TEXT("mode"), TEXT("GpuStage"));
	Report.SetStringField(TEXT("error"), TEXT(""));
	Report.SetStringField(TEXT("visualError"), TEXT(""));
	Report.SetNumberField(TEXT("frames"), 300);
	Report.SetBoolField(TEXT("fullCoverage"), true);
	Report.SetBoolField(TEXT("deterministic"), true);
	Report.SetBoolField(TEXT("hasEffectTypeChange"), false);
	Report.SetObjectField(TEXT("baseline"), Variant(1, 0.6));
	TArray<TSharedPtr<FJsonValue>> Samples;
	for (int32 Tick : { 10, 30, 60 })
	{
		auto Sample = MakeShared<FJsonObject>();
		Sample->SetNumberField(TEXT("tick"), Tick);
		Sample->SetBoolField(TEXT("valid"), true);
		Sample->SetStringField(TEXT("kind"), TEXT("Field"));
		Sample->SetNumberField(TEXT("coverageDelta"), 0);
		Sample->SetNumberField(TEXT("normalizedError"), 0);
		Samples.Add(MakeShared<FJsonValueObject>(Sample));
	}
	Report.SetArrayField(TEXT("visualSamples"), Samples);
	auto Check = [&](const TCHAR* Label, const TCHAR* Expected)
	{
		VisualEffectAutoFlowScreening::Evaluate(Report);
		TestEqual(Label, Report.GetObjectField(TEXT("screening"))->GetStringField(TEXT("decision")), FString(Expected));
	};
	auto Evidence = [&](const TCHAR* Performance, const TCHAR* VisualStatus, bool bRetain)
	{
		const auto& Screening = Report.GetObjectField(TEXT("screening"));
		TestEqual(TEXT("Performance verdict"), Screening->GetStringField(TEXT("performanceStatus")), FString(Performance));
		TestEqual(TEXT("Visual comparability"), Screening->GetStringField(TEXT("visualStatus")), FString(VisualStatus));
		TestEqual(TEXT("Kept for VFX Artist"), Screening->GetBoolField(TEXT("retainForArtist")), bRetain);
	};

	Report.SetObjectField(TEXT("candidate"), Variant(0.95, 0.3));
	Check(TEXT("A faster stage alone and exact threshold gain are insufficient"), TEXT("NoBenefit"));
	Report.SetObjectField(TEXT("candidate"), Variant(1.2, 0.3));
	Check(TEXT("Stage gain cannot hide a slower simulation"), TEXT("Regression"));
	Evidence(TEXT("Regression"), TEXT("WithinTolerance"), false);
	Report.SetObjectField(TEXT("candidate"), Variant(0.8, 0.6));
	Check(TEXT("An unchanged target stage does not veto a faster simulation"), TEXT("RecommendReview"));
	const auto B = Variant(0.8, 0.3);
	Report.SetObjectField(TEXT("candidate"), B);
	Check(TEXT("Both GPU timings improve with matching samples"), TEXT("RecommendReview"));
	Report.SetStringField(TEXT("mode"), TEXT("GpuParticles"));
	Report.SetBoolField(TEXT("stageComparable"), false);
	B->RemoveField(TEXT("stage"));
	Check(TEXT("A valid whole GPU particle window needs no individual stage"), TEXT("RecommendReview"));
	Evidence(TEXT("Gain"), TEXT("WithinTolerance"), true);
	auto Replay = MakeShared<FJsonObject>();
	auto Config = MakeShared<FJsonObject>();
	Config->SetNumberField(TEXT("instances"), 32);
	Replay->SetObjectField(TEXT("config"), Config);
	Report.SetObjectField(TEXT("replay"), Replay);
	Report.GetObjectField(TEXT("baseline"))->SetObjectField(TEXT("instances"), Stats(32));
	B->SetObjectField(TEXT("instances"), Stats(32));
	Check(TEXT("Matched replay load is comparable"), TEXT("RecommendReview"));
	B->GetObjectField(TEXT("instances"))->SetNumberField(TEXT("sum"), 32 * 300 - 1);
	Check(TEXT("One missing instance cannot be credited as a gain"), TEXT("Inconclusive"));
	Report.RemoveField(TEXT("replay"));
	Report.GetObjectField(TEXT("baseline"))->SetObjectField(TEXT("instances"), Stats(1));
	B->SetObjectField(TEXT("instances"), Stats(1));
	Report.SetBoolField(TEXT("stageComparable"), true);
	B->SetObjectField(TEXT("stage"), Variant(0.8, 0.9)->GetObjectField(TEXT("stage")));
	Check(TEXT("A measured particle stage regression is still visible"), TEXT("Regression"));
	B->SetObjectField(TEXT("stage"), Variant(0.8, 0.3)->GetObjectField(TEXT("stage")));
	Report.SetStringField(TEXT("mode"), TEXT("GpuStage"));
	Samples[1]->AsObject()->SetNumberField(TEXT("coverageDelta"), 0.15);
	Check(TEXT("One changed keyframe requires visual review"), TEXT("VisualReview"));
	Evidence(TEXT("Gain"), TEXT("OutOfTolerance"), true);
	Report.SetBoolField(TEXT("deterministic"), false);
	Check(TEXT("A stochastic effect keeps its measured gain despite pixel differences"), TEXT("VisualReview"));
	Evidence(TEXT("Gain"), TEXT("NonDeterministic"), true);
	Report.SetNumberField(TEXT("schemaVersion"), 2);
	const auto Legacy = MakeShared<FJsonObject>();
	Legacy->SetStringField(TEXT("decision"), TEXT("VisualReview"));
	Report.SetObjectField(TEXT("screening"), Legacy);
	VisualEffectAutoFlowScreening::RefreshLegacy(Report);
	Evidence(TEXT("Gain"), TEXT("NonDeterministic"), true);
	TestTrue(TEXT("Re-screening preserves the original verdict"), Report.GetObjectField(TEXT("archivedScreening")).Get() == &Legacy.Get());
	Report.RemoveField(TEXT("archivedScreening"));
	Report.SetBoolField(TEXT("deterministic"), true);
	Report.RemoveField(TEXT("visualSamples"));
	Check(TEXT("Missing images do not invalidate complete timing evidence"), TEXT("VisualReview"));
	Evidence(TEXT("Gain"), TEXT("Missing"), true);
	Report.SetArrayField(TEXT("visualSamples"), Samples);
	B->SetObjectField(TEXT("gtIncludingConcurrentMs"), Stats(0.4));
	Check(TEXT("GT regression takes precedence over visual review"), TEXT("Regression"));

	Report.SetStringField(TEXT("mode"), TEXT("CpuSimulation"));
	Samples[1]->AsObject()->SetNumberField(TEXT("coverageDelta"), 0);
	B->SetObjectField(TEXT("gtIncludingConcurrentMs"), Stats(0.18));
	Check(TEXT("A small baseline with a measurable percentage gain calls for retesting"), TEXT("VisualReview"));
	Evidence(TEXT("PotentialGain"), TEXT("WithinTolerance"), true);
	B->SetObjectField(TEXT("gtIncludingConcurrentMs"), Stats(0.1));
	Policy->TimingNoiseMs = 0.11;
	Check(TEXT("A gain smaller than measured noise is not recommended"), TEXT("NoBenefit"));
	Evidence(TEXT("NoBenefit"), TEXT("WithinTolerance"), false);
	Policy->TimingNoiseMs = 0.01;
	Report.SetBoolField(TEXT("hasEffectTypeChange"), true);
	Check(TEXT("Isolated previews cannot validate a preset"), TEXT("VisualReview"));
	Report.SetBoolField(TEXT("hasEffectTypeChange"), false);
	B->GetObjectField(TEXT("gtIncludingConcurrentMs"))->SetNumberField(TEXT("n"), 299);
	Check(TEXT("An incomplete timing window cannot recommend a candidate"), TEXT("Inconclusive"));
	Evidence(TEXT("Inconclusive"), TEXT("WithinTolerance"), false);
	TestTrue(TEXT("No savings inferred from missing samples"), Report.GetObjectField(TEXT("screening"))->HasTypedField<EJson::Null>(TEXT("savedMs")));
	return true;
}

#endif
