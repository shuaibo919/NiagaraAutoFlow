#if WITH_DEV_AUTOMATION_TESTS

#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/CommandLine.h"
#include "Misc/PackageName.h"
#include "VisualEffectAutoFlowEvaluation.h"
#include "VisualEffectAutoFlowPatch.h"
#include "VisualEffectAutoFlowReports.h"
#include "VisualEffectAutoFlowReviewStore.h"
#include "VisualEffectAutoFlowToolset_Patches.h"
#include "NiagaraSystem.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/StrongObjectPtr.h"

namespace VisualEffectAutoFlowEvaluationTests
{
	class FRun final : public IAutomationLatentCommand
	{
	public:
		FRun(FAutomationTestBase* InTest, const FString& InId) : Test(InTest), Id(InId) {}
		bool Update() override
		{
			if (!Result.IsValid())
			{
				FString Patch, Path, Error;
				TSharedPtr<FJsonObject> Parsed;
				if (!VisualEffectAutoFlowReviewStore::Read(Id, Patch, Error)
					|| !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Patch), Parsed) || !Parsed
					|| !Parsed->TryGetStringField(TEXT("asset"), Path) || !FPackageName::IsValidObjectPath(Path))
				{
					Test->AddError(TEXT("Cannot resolve review ") + Id + TEXT(" ") + Error); return true;
				}
				Source.Reset(LoadObject<UNiagaraSystem>(nullptr, *Path));
				if (!Source.IsValid()) { Test->AddError(TEXT("Missing system ") + Path); return true; }
				VisualEffectAutoFlowReports::FinishCompilation(*Source);
				Revision = FVisualEffectAutoFlowPatch::GetBaseRevision(Source.Get());
				Started = FPlatformTime::Seconds();
				Result.Reset(UVisualEffectAutoFlowToolset_Patches::EvaluateCandidate(Source.Get(), Id, 300));
				return false;
			}
			if (FPlatformTime::Seconds() - Started > 240) { Test->AddError(TEXT("Comparison timed out.")); return true; }
			if (!Result->bIsComplete) { return false; }
			Test->TestEqual(TEXT("Clean unchanged baseline"), FVisualEffectAutoFlowPatch::GetBaseRevision(Source.Get()), Revision);
			if (!Result->Error.IsEmpty()) { Test->AddError(Id + TEXT(" ") + Result->Error); return true; }
			FString Dir;
			const auto Report = VisualEffectAutoFlowEvaluation::Latest(Id, Dir);
			if (!Report) { Test->AddError(TEXT("Paired report not published.")); return true; }
			Test->AddInfo(Report->GetStringField(TEXT("summaryFile")) + TEXT(" ") + Report->GetObjectField(TEXT("screening"))->GetStringField(TEXT("decision")));
			Test->TestTrue(TEXT("Matched complete single-instance sample"), Report->GetBoolField(TEXT("fullCoverage")));
			const auto& Samples = Report->GetArrayField(TEXT("visualSamples"));
			Test->TestEqual(TEXT("Three keyframes"), Samples.Num(), 3);
			for (const auto& Sample : Samples)
			{
				const auto& Item = Sample->AsObject();
				FString Reason;
				Item->TryGetStringField(TEXT("reason"), Reason);
				Test->TestTrue(TEXT("Valid comparison frame ") + Reason, Item->GetBoolField(TEXT("valid")));
				for (const TCHAR* Field : {TEXT("baselinePng"), TEXT("candidatePng"), TEXT("diffPng")})
				{
					FString Name;
					Test->TestTrue(Field, Item->TryGetStringField(Field, Name) && IFileManager::Get().FileSize(*(Dir / Name)) > 0);
				}
			}
			return true;
		}
	private:
		FAutomationTestBase* Test;
		FString Id, Revision;
		TStrongObjectPtr<UNiagaraSystem> Source;
		TStrongObjectPtr<UVisualEffectAutoFlowAsyncPerformance> Result;
		double Started = 0;
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNAFEvaluateStored, "VisualEffectAutoFlow.Phase4.EvaluateStored", EAutomationTestFlags::EditorContext | EAutomationTestFlags::PerfFilter)
bool FNAFEvaluateStored::RunTest(const FString& Parameters)
{
	FString Value;
	if (!FParse::Value(FCommandLine::Get(), TEXT("AutoFlowReviews="), Value))
	{
		AddInfo(TEXT("Provide -AutoFlowReviews=<ReviewId>[+<ReviewId>] for isolated, continuously active candidates.")); return true;
	}
	TArray<FString> Ids;
	Value.ParseIntoArray(Ids, TEXT("+"), true);
	if (Ids.IsEmpty()) { AddError(TEXT("Expected one or more review IDs.")); return false; }
	for (const FString& Id : Ids)
	{
		FAutomationTestFramework::Get().EnqueueLatentCommand(MakeShared<VisualEffectAutoFlowEvaluationTests::FRun>(this, Id));
	}
	return true;
}
#endif
