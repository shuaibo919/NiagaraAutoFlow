#if WITH_DEV_AUTOMATION_TESTS

#include "Dom/JsonObject.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "VisualEffectAutoFlowHlsl.h"
#include "VisualEffectAutoFlowHlslRules.h"
#include "VisualEffectAutoFlowPatch.h"
#include "VisualEffectAutoFlowReports.h"
#include "VisualEffectAutoFlowSettings.h"
#include "VisualEffectAutoFlowToolset_Patches.h"
#include "NiagaraScript.h"
#include "NiagaraSystem.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

#if __has_include("NiagaraScriptAuthoringUtilities.h")
namespace VisualEffectAutoFlowGpuStageTests
{
	// Restore policy on any exit, including failure while reopening the candidate for evaluation.
	struct FAlgorithmPilot
	{
		TGuardValue<TArray<FString>> Systems, Modules;
		FString Revision;

		FAlgorithmPilot(UNiagaraSystem* Source, UNiagaraScript* Module)
			: Systems(GetMutableDefault<UVisualEffectAutoFlowSettings>()->EditableHlslSystems, { Source->GetPathName() })
			, Modules(GetMutableDefault<UVisualEffectAutoFlowSettings>()->EditableHlslModules, { Module->GetPathName() })
			, Revision(FVisualEffectAutoFlowPatch::GetBaseRevision(Source)) {}
	};

	class FMeasure : public IAutomationLatentCommand
	{
	public:
		FMeasure(FAutomationTestBase* InTest, UNiagaraSystem* System, UNiagaraScript* Shared, UVisualEffectAutoFlowAsyncPreview* InPreview,
			TSharedPtr<FAlgorithmPilot> InAlgorithm = {})
			: Test(InTest), Source(System), Module(Shared), Preview(InPreview), Algorithm(InAlgorithm)
			, Revision(Algorithm ? Algorithm->Revision : FVisualEffectAutoFlowPatch::GetBaseRevision(System)) {}
		virtual bool Update() override
		{
			if (FPlatformTime::Seconds() - Start > 240) { Test->AddError(TEXT("GPU pilot timed out.")); return true; }
			if (!Preview->bIsComplete) { return false; }
			if (!Preview->Error.IsEmpty()) { Test->AddError(Preview->Error); return true; }
			if (!Pair.IsValid())
			{
				Test->AddInfo(Preview->Value.ReportFile + TEXT(" ") + Preview->Value.Summary);
				FString Path;
				auto* Candidate = UVisualEffectAutoFlowToolset_Patches::FindReviewedCandidate(Source.Get(), Preview->Value.ReviewId, Path);
				if (!Candidate || Candidate->ScratchPadScripts.Num() != Source->ScratchPadScripts.Num() + 1
					|| !Candidate->ScratchPadScripts.Last()->IsIn(Candidate))
				{
					Test->AddError(TEXT("Expected exactly one new local scratch script.")); return true;
				}
				Pair.Reset(Algorithm
					? UVisualEffectAutoFlowToolset_Patches::EvaluateCandidate(Source.Get(), Preview->Value.ReviewId, 300)
					: UVisualEffectAutoFlowToolset_Patches::CompareGpuStagePreview(Source.Get(), Preview->Value.ReviewId, 120));
				return false;
			}
			if (!Pair->bIsComplete) { return false; }
			if (!Pair->Error.IsEmpty()) { Test->AddError(Pair->Error); }
			else
			{
				TSharedPtr<FJsonObject> Report;
				if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Pair->Value), Report) || !Report) { Test->AddError(TEXT("Missing A/B report.")); }
				else
				{
					Test->AddInfo(Report->GetStringField(TEXT("comparisonFile")));
					if (Algorithm)
					{
						Test->TestEqual(TEXT("Evaluated proposed candidate"), Report->GetStringField(TEXT("reviewId")), Preview->Value.ReviewId);
						Test->TestEqual(TEXT("Requested screening window"), Report->GetIntegerField(TEXT("frames")), 300);
						const auto& Screening = Report->GetObjectField(TEXT("screening"));
						for (const TCHAR* Key : { TEXT("performanceStatus"), TEXT("visualStatus") })
						{
							FString Status;
							Test->TestTrue(Key, Screening && Screening->TryGetStringField(Key, Status) && !Status.IsEmpty());
							Test->AddInfo(FString(Key) + TEXT(" ") + Status);
						}
						Test->TestTrue(TEXT("Artist routing reported"), Screening && Screening->HasTypedField<EJson::Boolean>(TEXT("retainForArtist")));
					}
					for (const TCHAR* Key : { TEXT("baseline"), TEXT("candidate") })
					{
						const auto& Row = Report->GetObjectField(Key);
						const auto& Stage = Row->GetObjectField(TEXT("stage"));
						Test->TestEqual(TEXT("Resolved actual stage"), Stage->GetStringField(TEXT("stageName")), FString(TEXT("MeshVertexInput")));
						Test->TestTrue(TEXT("Actual GPU timing"), Stage->HasTypedField<EJson::Object>(TEXT("gpuFrameMs")) && Stage->GetObjectField(TEXT("gpuFrameMs"))->GetNumberField(TEXT("p95")) > 0.0);
						Test->AddInfo(Row->GetStringField(TEXT("capture")));
					}
				}
			}
			Test->TestEqual(TEXT("Source System unchanged"), FVisualEffectAutoFlowPatch::GetBaseRevision(Source.Get()), Revision);
			Test->TestFalse(TEXT("Shared DI module clean"), Module->GetPackage()->IsDirty());
			UVisualEffectAutoFlowToolset_Patches::ClearReview();
			return true;
		}
	private:
		FAutomationTestBase* Test;
		TStrongObjectPtr<UNiagaraSystem> Source;
		TStrongObjectPtr<UNiagaraScript> Module;
		TStrongObjectPtr<UVisualEffectAutoFlowAsyncPreview> Preview;
		TStrongObjectPtr<UVisualEffectAutoFlowAsyncPerformance> Pair;
		TSharedPtr<FAlgorithmPilot> Algorithm;
		FString Revision;
		double Start = FPlatformTime::Seconds();
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNAFGpuStagePilot, "VisualEffectAutoFlow.Optimization.GpuStagePilot", EAutomationTestFlags::EditorContext | EAutomationTestFlags::PerfFilter)
bool FNAFGpuStagePilot::RunTest(const FString& Parameters)
{
	const FString Path = TEXT("/Game/Autoflow/Fluid/Systems/NS_AF_MeshProjection");
	if (!FParse::Param(FCommandLine::Get(), TEXT("AutoFlowGpuPilot")) || !FPackageName::DoesPackageExist(Path))
	{
		AddInfo(TEXT("Requires S1Game fluid fixture and -AutoFlowGpuPilot.")); return true;
	}
	for (const TCHAR* Name : {TEXT("OptimizeModuleHlsl"), TEXT("GetHlslOptimizationTargets"), TEXT("CompareGpuStagePreview")})
	{
		TestNotNull(Name, UVisualEffectAutoFlowToolset_Patches::StaticClass()->FindFunctionByName(FName(Name)));
	}
	auto* Source = LoadObject<UNiagaraSystem>(nullptr, *(Path + TEXT(".NS_AF_MeshProjection")));
	auto* Module = LoadObject<UNiagaraScript>(nullptr, TEXT("/Game/Autoflow/Fluid/Modules/NM_AF_MeshVertexInput.NM_AF_MeshVertexInput"));
	if (!Source || !Module) { AddError(TEXT("Missing MeshProjection fixture.")); return false; }
	VisualEffectAutoFlowReports::FinishCompilation(*Source);
	auto* Policy = GetMutableDefault<UVisualEffectAutoFlowSettings>();
	TGuardValue<TArray<FString>> Systems(Policy->EditableHlslSystems, {Source->GetPathName()});
	TGuardValue<TArray<FString>> Modules(Policy->EditableHlslModules, {});
	const FString List = UVisualEffectAutoFlowToolset_Patches::GetHlslOptimizationTargets(Source);
	TSharedPtr<FJsonObject> Parsed;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(List), Parsed) || !Parsed) { AddError(TEXT("No HLSL targets JSON.")); return false; }
	for (const auto& Item : Parsed->GetArrayField(TEXT("targets")))
	{
		const auto& Row = Item->AsObject();
		if (Row->GetStringField(TEXT("modulePath")) != Module->GetPathName()) { continue; }
		const FString Id = Row->GetStringField(TEXT("targetId"));
		FString Json, Error;
		TestFalse(TEXT("HLSL module not approved"), VisualEffectAutoFlowHlsl::MakePatch(Source, Id, {}, {}, Json, Error));
		Policy->EditableHlslModules.Add(Module->GetPathName());
		TestFalse(TEXT("Stale target refused"), VisualEffectAutoFlowHlsl::MakePatch(Source, Id + TEXT("1"), {}, {}, Json, Error));
		auto* Preview = UVisualEffectAutoFlowToolset_Patches::OptimizeModuleHlsl(Source, Id);
		FAutomationTestFramework::Get().EnqueueLatentCommand(MakeShared<VisualEffectAutoFlowGpuStageTests::FMeasure>(this, Source, Module, Preview));
		return true;
	}
	AddError(TEXT("No MeshVertexInput HLSL call site."));
	return false;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNAFAlgorithmPilot, "VisualEffectAutoFlow.Phase5.AlgorithmPilot", EAutomationTestFlags::EditorContext | EAutomationTestFlags::PerfFilter)
bool FNAFAlgorithmPilot::RunTest(const FString& Parameters)
{
	using namespace VisualEffectAutoFlowGpuStageTests;
	using FTools = UVisualEffectAutoFlowToolset_Patches;
	const FString Path = TEXT("/Game/Autoflow/Fluid/Systems/NS_AF_MeshProjection");
	if (!FParse::Param(FCommandLine::Get(), TEXT("AutoFlowGpuPilot")) || !FPackageName::DoesPackageExist(Path))
	{
		AddInfo(TEXT("Requires S1Game fluid fixture and -AutoFlowGpuPilot.")); return true;
	}
	auto* Source = LoadObject<UNiagaraSystem>(nullptr, *(Path + TEXT(".NS_AF_MeshProjection")));
	auto* Module = LoadObject<UNiagaraScript>(nullptr, TEXT("/Game/Autoflow/Fluid/Modules/NM_AF_MeshVertexInput.NM_AF_MeshVertexInput"));
	if (!Source || !Module) { AddError(TEXT("Missing MeshProjection fixture.")); return false; }
	VisualEffectAutoFlowReports::FinishCompilation(*Source);
	const auto Pilot = MakeShared<FAlgorithmPilot>(Source, Module);

	auto ReadJson = [](const FString& Json)
	{
		TSharedPtr<FJsonObject> Result;
		FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Result);
		return Result;
	};
	const auto Audit = ReadJson(FTools::AnalyzeSystemHlsl(Source));
	if (!Audit || !Audit->GetArrayField(TEXT("sources")).ContainsByPredicate([Module](const TSharedPtr<FJsonValue>& Item)
	{
		const auto& Row = Item->AsObject();
		return Row->GetStringField(TEXT("kind")) == TEXT("CustomHlsl") && Row->GetStringField(TEXT("modulePath")) == Module->GetPathName()
			&& Row->HasTypedField<EJson::Object>(TEXT("analysis"))
			&& Row->GetObjectField(TEXT("analysis"))->HasTypedField<EJson::Object>(TEXT("expandedCounts"));
	}))
	{
		AddError(TEXT("Missing MeshVertexInput static analysis.")); return false;
	}

	const auto Targets = ReadJson(FTools::GetHlslOptimizationTargets(Source));
	if (!Targets) { AddError(TEXT("Missing HLSL targets.")); return false; }
	FString Id;
	for (const auto& Item : Targets->GetArrayField(TEXT("targets")))
	{
		const auto& Row = Item->AsObject();
		if (Row->GetStringField(TEXT("modulePath")) == Module->GetPathName() && Row->GetBoolField(TEXT("allowed")))
		{
			Id = Row->GetStringField(TEXT("targetId"));
			break;
		}
	}
	if (Id.IsEmpty()) { AddError(TEXT("Missing editable MeshVertexInput call.")); return false; }
	const auto Detail = ReadJson(FTools::GetHlslOptimizationTargets(Source, Id));
	if (!Detail || Detail->GetArrayField(TEXT("targets")).Num() != 1) { AddError(TEXT("Expected one call site.")); return false; }
	const auto& Target = Detail->GetArrayField(TEXT("targets"))[0]->AsObject();
	if (!Target->HasField(TEXT("pins")) || !Target->HasTypedField<EJson::Object>(TEXT("analysis"))
		|| !Target->GetObjectField(TEXT("analysis"))->HasTypedField<EJson::Object>(TEXT("expandedCounts")))
	{
		AddError(TEXT("Missing pin or analysis context.")); return false;
	}
	const auto& Counts = Target->GetObjectField(TEXT("analysis"))->GetObjectField(TEXT("expandedCounts"));
	TestEqual(TEXT("Original per-vertex remainders"), Counts->GetIntegerField(TEXT("modulo")), 192);

	// Keep one sample per consecutive pair (0,3,4,7,...). Vary parity across pairs, never across frames.
	const FString Before = Target->GetStringField(TEXT("hlsl"));
	FString After = Before;
	if (After.ReplaceInline(TEXT("sampleIndex<192"), TEXT("sampleIndex<96"), ESearchCase::CaseSensitive) != 1
		|| After.ReplaceInline(TEXT("sampleIndex*7919"), TEXT("(2*sampleIndex+(sampleIndex&1))*7919"), ESearchCase::CaseSensitive) != 1)
	{
		AddError(TEXT("Unexpected MeshVertexInput fixture.")); return false;
	}
	FString Error;
	TestFalse(TEXT("Conservative rewrite rejects a new sampling algorithm"), VisualEffectAutoFlowHlslRules::Validate(Before, After, Error));
	auto* Preview = FTools::ProposeHlslAlgorithm(Source, Id, After,
		TEXT("Reduce vertex reads from 192 to 96 by alternating the selected member of each pair across the full sample sequence."),
		TEXT("Inspect the projection silhouette, sparse edges and front depth in motion. Fewer samples may leave holes or cause flicker."));
	FAutomationTestFramework::Get().EnqueueLatentCommand(MakeShared<FMeasure>(this, Source, Module, Preview, Pilot));
	return true;
}

#endif // NiagaraEditor fluid bridge

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNAFHlslGuard, "VisualEffectAutoFlow.Optimization.HlslPatch", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNAFHlslGuard::RunTest(const FString& Parameters)
{
	FString Error;
	const FString Original = TEXT("float a = sin(t); Grid.SetValueAtIndex(x,y,0,a);");
	TestFalse(TEXT("Refuse DI removal"), VisualEffectAutoFlowHlslRules::Validate(Original, TEXT("float a = cos(t);"), Error));
	TestFalse(TEXT("Refuse preprocessor"), VisualEffectAutoFlowHlslRules::Validate(Original, TEXT("#define A 1\n") + Original, Error));
	TestFalse(TEXT("Refuse unbounded loop"), VisualEffectAutoFlowHlslRules::Validate(Original, TEXT("while (true) {} ") + Original, Error));
	return true;
}

#if __has_include("NiagaraScriptAuthoringUtilities.h")
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "VisualEffectAutoFlowToolset_Compiled.h"
#include "NiagaraScriptAuthoringUtilities.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNAFManagedHlsl, "VisualEffectAutoFlow.Optimization.ManagedHlsl", EAutomationTestFlags::EditorContext | EAutomationTestFlags::PerfFilter)
bool FNAFManagedHlsl::RunTest(const FString& Parameters)
{
	const FString Path = TEXT("/Game/Autoflow/Systems/NS_AF_EnergyVortex");
	if (!FParse::Param(FCommandLine::Get(), TEXT("AutoFlowGpuPilot")) || !FPackageName::DoesPackageExist(Path))
	{
		AddInfo(TEXT("Requires S1Game EnergyVortex fixture and -AutoFlowGpuPilot.")); return true;
	}
	TStrongObjectPtr<UNiagaraSystem> Source(LoadObject<UNiagaraSystem>(nullptr, *(Path + TEXT(".NS_AF_EnergyVortex"))));
	TStrongObjectPtr<UNiagaraScript> Module(LoadObject<UNiagaraScript>(nullptr, TEXT("/Game/Autoflow/Modules/NM_AF_DoubleHelix.NM_AF_DoubleHelix")));
	if (!Source.IsValid() || !Module.IsValid()) { AddError(TEXT("Missing EnergyVortex or DoubleHelix.")); return false; }
	VisualEffectAutoFlowReports::FinishCompilation(*Source);
	const FString Revision = FVisualEffectAutoFlowPatch::GetBaseRevision(Source.Get());
	const int32 ScratchCount = Source->ScratchPadScripts.Num();
	auto* Policy = GetMutableDefault<UVisualEffectAutoFlowSettings>();
	TGuardValue<TArray<FString>> Systems(Policy->EditableHlslSystems, {Source->GetPathName()});
	TGuardValue<TArray<FString>> Modules(Policy->EditableHlslModules, {Module->GetPathName()});

	const FString List = UVisualEffectAutoFlowToolset_Patches::GetHlslOptimizationTargets(Source.Get());
	TSharedPtr<FJsonObject> Targets;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(List), Targets) || !Targets)
	{
		AddError(TEXT("No managed HLSL targets JSON.")); return false;
	}
	FString TargetId;
	for (const auto& Value : Targets->GetArrayField(TEXT("targets")))
	{
		const auto& Row = Value->AsObject();
		if (Row->GetStringField(TEXT("modulePath")) == Module->GetPathName()
			&& Row->GetStringField(TEXT("kind")) == TEXT("ManagedModule")
			&& Row->GetStringField(TEXT("usage")) == TEXT("ParticleUpdateScript") && Row->GetBoolField(TEXT("allowed")))
		{
			TargetId = Row->GetStringField(TEXT("targetId"));
			break;
		}
	}
	if (TargetId.IsEmpty()) { AddError(TEXT("No editable DoubleHelix particle update call.")); return false; }
	const FString Detail = UVisualEffectAutoFlowToolset_Patches::GetHlslOptimizationTargets(Source.Get(), TargetId);
	TSharedPtr<FJsonObject> Selected;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Detail), Selected) || !Selected || Selected->GetArrayField(TEXT("targets")).Num() != 1)
	{
		AddError(TEXT("Expected one DoubleHelix call site.")); return false;
	}
	const auto& Target = Selected->GetArrayField(TEXT("targets"))[0]->AsObject();
	const FString EmitterId = Target->GetStringField(TEXT("emitterHandleId"));
	const FString Before = Target->GetStringField(TEXT("hlsl"));
	const FString Expression = TEXT("max(0.05, 1.0 + PulseAmplitude * pulse)");
	FString After = Before;
	const int32 Declaration = Before.Find(TEXT("float breathingRadius ="), ESearchCase::CaseSensitive);
	if (Declaration == INDEX_NONE || Before.Contains(TEXT("nafPulseScale")) || Before.Find(Expression, ESearchCase::CaseSensitive) <= Declaration
		|| After.ReplaceInline(*Expression, TEXT("nafPulseScale"), ESearchCase::CaseSensitive) != 2)
	{
		AddError(TEXT("DoubleHelix no longer matches the two pulse-scale uses.")); return false;
	}
	After.InsertAt(Declaration, TEXT("float nafPulseScale = ") + Expression + (Before.Contains(TEXT("\r\n")) ? TEXT(";\r\n") : TEXT(";\n")));

	FString Patch, Receipt, Error;
	const FString Reason = TEXT("Reuse the identical pulse scale for breathing radius and RGB intensity.");
	if (!VisualEffectAutoFlowHlsl::MakePatch(Source.Get(), TargetId, After, Reason, Patch, Error)) { AddError(Error); return false; }
	TStrongObjectPtr<UNiagaraSystem> Candidate(FVisualEffectAutoFlowPatch::DryRun(Source.Get(), Patch, Receipt, Error));
	if (!Candidate.IsValid()) { AddError(Error); return false; }
	Candidate->RequestCompile(true);
	VisualEffectAutoFlowReports::FinishCompilation(*Candidate);
	const auto Compilation = UVisualEffectAutoFlowToolset_Compiled::EvaluateCompilation(*Candidate);
	TestTrue(TEXT("Target emitter GPU executable ready"), Compilation.bReady && Compilation.Scripts.ContainsByPredicate(
		[&EmitterId](const FVisualEffectAutoFlowScriptCompiledInfo& Slot)
		{
			return Slot.EmitterHandleId == EmitterId && Slot.bRequired && Slot.bIsGPUScript && Slot.Readiness == TEXT("Ready");
		}));

	const FString ReviewId = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString Folder = VisualEffectAutoFlowReports::ReportRoot() / TEXT("Reviews") / ReviewId;
	FString Summary;
	const bool bReviewed = VisualEffectAutoFlowReports::Review(*Source, *Candidate, Receipt, ReviewId, Folder / TEXT("review.json"), Summary, Error);
	if (!bReviewed) { AddError(Error); }
	AddInfo(Folder + TEXT(" ") + Summary);
	TestTrue(TEXT("Replayable patch saved"), FFileHelper::SaveStringToFile(Patch, *(Folder / TEXT("patch.json")), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM));
	FNiagaraModuleAuthoringDefinition Definition;
	TestTrue(TEXT("Only the local copy contains the proposed HLSL"), Candidate->ScratchPadScripts.Num() == ScratchCount + 1
		&& Candidate->ScratchPadScripts.Last() && Candidate->ScratchPadScripts.Last()->IsIn(Candidate.Get())
		&& FNiagaraScriptAuthoringUtilities::GetModuleDefinition(Candidate->ScratchPadScripts.Last(), Definition, Error) && Definition.Hlsl == After);
	TestEqual(TEXT("Source System unchanged"), FVisualEffectAutoFlowPatch::GetBaseRevision(Source.Get()), Revision);
	TestEqual(TEXT("No local script added to source"), Source->ScratchPadScripts.Num(), ScratchCount);
	TestFalse(TEXT("Shared DoubleHelix package clean"), Module->GetPackage()->IsDirty());
	TestTrue(TEXT("Shared DoubleHelix HLSL unchanged"), FNiagaraScriptAuthoringUtilities::GetModuleDefinition(Module.Get(), Definition, Error) && Definition.Hlsl == Before);
	return bReviewed;
}
#endif // NiagaraEditor managed module bridge

#endif
