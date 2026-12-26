#if WITH_DEV_AUTOMATION_TESTS

#include "Dom/JsonObject.h"
#include "Engine/World.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "VisualEffectAutoFlowPatch.h"
#include "VisualEffectAutoFlowSettings.h"
#include "VisualEffectAutoFlowToolset_Patches.h"
#include "VisualEffectAutoFlowToolset_Performance.h"
#include "VisualEffectAutoFlowReports.h"
#include "VisualEffectAutoFlowToolset_Snapshot.h"
#include "NiagaraComponent.h"
#include "NiagaraEffectType.h"
#include "NiagaraSystem.h"
#include "PreviewScene.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNAFOptimizationSchema, "VisualEffectAutoFlow.Optimization.ToolSchema", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNAFOptimizationSchema::RunTest(const FString& Parameters)
{
	UClass* Patches = UVisualEffectAutoFlowToolset_Patches::StaticClass();
	TestNotNull(TEXT("Snapshot reflected"), UVisualEffectAutoFlowToolset_Snapshot::StaticClass()->FindFunctionByName(TEXT("GetSystemSnapshot")));
	TestNotNull(TEXT("Performance capture reflected"), UVisualEffectAutoFlowToolset_Performance::StaticClass()->FindFunctionByName(TEXT("CaptureSystemPerformance")));
	TestNotNull(TEXT("Target enumeration reflected"), Patches->FindFunctionByName(TEXT("DescribePatchTargets")));
	TestNotNull(TEXT("Dry run reflected"), Patches->FindFunctionByName(TEXT("DryRunPatch")));
	TestNull(TEXT("Replay is manual only"), Patches->FindFunctionByName(TEXT("Replay")));

	auto* Result = NewObject<UVisualEffectAutoFlowAsyncPerformance>();
	TestTrue(TEXT("Errors complete the operation"), Result->SetError(TEXT("sample failed")) && Result->bIsComplete);
	TestFalse(TEXT("A later success cannot overwrite the first result"), Result->SetValue(TEXT("{}")));
	TestTrue(TEXT("The failure remains visible"), Result->Error == TEXT("sample failed") && Result->Value.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNAFOptimizationDryRun, "VisualEffectAutoFlow.Optimization.DryRun", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNAFOptimizationDryRun::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UNiagaraSystem> Source;
	for (const TCHAR* Name : {TEXT("NS_AF_EnergyVortex"), TEXT("NS_AF_HelixColumn"), TEXT("NS_AF_PortalBase")})
	{
		const FString Path = FString(TEXT("/Game/Autoflow/Systems/")) + Name;
		if (!FPackageName::DoesPackageExist(Path)) { continue; }
		Source.Reset(LoadObject<UNiagaraSystem>(nullptr, *(Path + TEXT(".") + Name)));
		if (Source.IsValid() && !Source->GetPackage()->IsDirty()) { break; }
		Source.Reset();
	}
	if (!Source.IsValid())
	{
		AddInfo(TEXT("Skipping dry run because no clean Autoflow sample System is available."));
		return true;
	}
	VisualEffectAutoFlowReports::FinishCompilation(*Source);
	UNiagaraEffectType* OriginalType = Source->GetEffectType();
	const FString Revision = FVisualEffectAutoFlowPatch::GetBaseRevision(Source.Get());
	if (!TestFalse(TEXT("Saved baseline has a revision"), Revision.IsEmpty())) { return false; }

	// Never save settings. Restore the project's policy even on early return.
	UVisualEffectAutoFlowSettings* Policy = GetMutableDefault<UVisualEffectAutoFlowSettings>();
	TGuardValue<TArray<FString>> Presets(Policy->ApprovedEffectTypes, {});
	TGuardValue<TArray<FString>> Systems(Policy->EditableScalarSystems, {Source->GetPathName()});
	TGuardValue<TArray<FString>> Modules(Policy->EditableScalarModules, {});
	TGuardValue<float> Ratio(Policy->MinScalarRatio, 0.5f);

	FString Json, Error;
	TSharedPtr<FJsonObject> Description;
	if (!FVisualEffectAutoFlowPatch::Describe(Source.Get(), Json, Error)) { AddError(Error); return false; }
	if (!TestTrue(TEXT("Read target list"), FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Description))) { return false; }
	TestEqual(TEXT("Target revision"), Description->GetStringField(TEXT("baseRevision")), Revision);
	const auto& Targets = Description->GetArrayField(TEXT("targets"));
	if (!TestFalse(TEXT("Effect type target is present"), Targets.IsEmpty())) { return false; }

	auto DryRun = [&](const TSharedPtr<FJsonValue>& Target, const FString& Base)
	{
		Target->AsObject()->SetStringField(TEXT("id"), TEXT("step1"));
		TSharedRef<FJsonObject> Patch = MakeShared<FJsonObject>();
		Patch->SetNumberField(TEXT("schema"), 1);
		Patch->SetStringField(TEXT("asset"), Source->GetPathName());
		Patch->SetStringField(TEXT("baseRevision"), Base);
		Patch->SetArrayField(TEXT("operations"), TArray<TSharedPtr<FJsonValue>>{Target});
		FString Text, Result;
		FJsonSerializer::Serialize(Patch, TJsonWriterFactory<>::Create(&Text));
		return FVisualEffectAutoFlowPatch::DryRun(Source.Get(), Text, Result, Error);
	};

	TStrongObjectPtr<UNiagaraEffectType> Preset;
	for (const TCHAR* Name : {TEXT("NET_Environment_Looping"), TEXT("NET_Gameplay_Looping")})
	{
		const FString Path = FString(TEXT("/Game/NiagaraExamples/EffectTypes/")) + Name;
		if (!FPackageName::DoesPackageExist(Path)) { continue; }
		Preset.Reset(LoadObject<UNiagaraEffectType>(nullptr, *(Path + TEXT(".") + Name)));
		if (Preset.IsValid() && Preset.Get() != OriginalType && !Preset->GetPackage()->IsDirty()) { break; }
		Preset.Reset();
	}
	if (Preset.IsValid())
	{
		const auto& Target = Targets[0];
		TestEqual(TEXT("System target"), Target->AsObject()->GetStringField(TEXT("op")), FString(TEXT("AssignEffectType")));
		Target->AsObject()->SetStringField(TEXT("value"), Preset->GetPathName());
		TestNull(TEXT("Unlisted preset rejected"), DryRun(Target, Revision));
		TestTrue(TEXT("Rejected by preset policy"), Error.StartsWith(TEXT("effect_type_rejected:")));
		Policy->ApprovedEffectTypes.Add(Preset->GetPathName());
		TestNull(TEXT("Stale baseline rejected"), DryRun(Target, Revision + TEXT("0")));
		TestTrue(TEXT("Detected revision conflict"), Error.StartsWith(TEXT("conflict:")));
		UNiagaraSystem* Candidate = DryRun(Target, Revision);
		if (!Candidate) { AddError(Error); return false; }
		TestTrue(TEXT("Only transient copy updated"), Candidate->GetPackage() == GetTransientPackage() && Candidate->GetEffectType() == Preset.Get());
		TestFalse(TEXT("Shared preset still clean"), Preset->GetPackage()->IsDirty());
	}
	else { AddInfo(TEXT("Skipping preset test because no alternate clean example preset is available.")); }

	bool bTriedScalar = false;
	for (const auto& Target : Targets)
	{
		const auto& Entry = Target->AsObject();
		if (Entry->GetStringField(TEXT("op")) != TEXT("SetLocalScalar")) { continue; }
		const float Current = static_cast<float>(Entry->GetObjectField(TEXT("expect"))->GetNumberField(TEXT("value")));
		const float Minimum = static_cast<float>(Entry->GetNumberField(TEXT("minValue")));
		const float Reduced = FMath::Lerp(Minimum, Current, 0.5f);
		if (Reduced <= 0.0f || Reduced >= Current) { continue; }
		bTriedScalar = true;
		Entry->SetNumberField(TEXT("value"), Reduced);
		TestNull(TEXT("Unlisted scalar module rejected"), DryRun(Target, Revision));
		TestTrue(TEXT("Rejected by scalar policy"), Error.StartsWith(TEXT("scalar_rejected:")));
		Policy->EditableScalarModules.Add(Entry->GetStringField(TEXT("modulePath")));
		UNiagaraSystem* Candidate = DryRun(Target, Revision);
		if (!Candidate) { AddError(Error); return false; }
		TestTrue(TEXT("Local scalar passed dry-run readback on a transient copy"), Candidate->GetPackage() == GetTransientPackage());
		break;
	}
	if (!bTriedScalar) { AddInfo(TEXT("No reducible local float in sample.")); }
	TestTrue(TEXT("Original effect type preserved"), Source->GetEffectType() == OriginalType);
	TestFalse(TEXT("Original system still clean"), Source->GetPackage()->IsDirty());
	TestEqual(TEXT("Original baseline preserved"), FVisualEffectAutoFlowPatch::GetBaseRevision(Source.Get()), Revision);
	return true;
}

// Optional S1Game pilot. Each variant gets its own ticking preview world. No level asset is opened or saved.
namespace VisualEffectAutoFlowPilot
{
	class FCapturePreview final : public IAutomationLatentCommand
	{
	public:
		FCapturePreview(FAutomationTestBase* InTest, UNiagaraSystem* InSystem, FString InLabel)
			: Test(InTest), System(InSystem), Label(MoveTemp(InLabel)) {}

		virtual bool Update() override
		{
			if (!Scene)
			{
				Scene = MakeUnique<FPreviewScene>(FPreviewScene::ConstructionValues().SetTransactional(false).AllowAudioPlayback(false));
				auto* Component = NewObject<UNiagaraComponent>(GetTransientPackage(), NAME_None, RF_Transient);
				Component->SetAutoActivate(false);
				Component->SetForceSolo(true);
				Component->SetAllowScalability(false);
				Component->SetAsset(System.Get());
				Scene->AddComponent(Component, FTransform::Identity);
				Component->Activate(true);
			}
			Scene->GetWorld()->Tick(LEVELTICK_All, 1.0f / 60.0f);
			if (++Frame < 60) { return false; }
			if (!Result.IsValid())
			{
				Result.Reset(UVisualEffectAutoFlowToolset_Performance::CaptureSystemPerformance(System.Get(), 300, false));
			}
			if (!Result->bIsComplete) { return false; }
			TSharedPtr<FJsonObject> Report;
			if (!Result->Error.IsEmpty()) { Test->AddError(Label + TEXT(" ") + Result->Error); }
			else if (FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Result->Value), Report) && Report)
			{
				Test->TestEqual(TEXT("Captured complete window"), Report->GetNumberField(TEXT("frames")), 300.0);
				Test->AddInfo(Label + TEXT(" ") + Report->GetStringField(TEXT("reportFile")));
			}
			else { Test->AddError(TEXT("No performance report.")); }
			Scene.Reset();
			return true;
		}
	private:
		FAutomationTestBase* Test;
		TStrongObjectPtr<UNiagaraSystem> System;
		FString Label;
		TUniquePtr<FPreviewScene> Scene;
		TStrongObjectPtr<UVisualEffectAutoFlowAsyncPerformance> Result;
		int32 Frame = 0;
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNAFSpawnRatePilot, "VisualEffectAutoFlow.Optimization.SpawnRatePilot", EAutomationTestFlags::EditorContext | EAutomationTestFlags::PerfFilter)
bool FNAFSpawnRatePilot::RunTest(const FString& Parameters)
{
	using namespace VisualEffectAutoFlowPilot;
	const FString Path = TEXT("/Game/Autoflow/Systems/NS_AF_HelixColumn");
	if (!FPackageName::DoesPackageExist(Path) || !FParse::Param(FCommandLine::Get(), TEXT("AutoFlowPilot")))
	{
		AddInfo(TEXT("Requires S1Game HelixColumn sample and -AutoFlowPilot."));
		return true;
	}
	TStrongObjectPtr<UNiagaraSystem> Source(LoadObject<UNiagaraSystem>(nullptr, *(Path + TEXT(".NS_AF_HelixColumn"))));
	if (!Source.IsValid()) { AddError(TEXT("Missing HelixColumn.")); return false; }
	VisualEffectAutoFlowReports::FinishCompilation(*Source);
	UVisualEffectAutoFlowSettings* Policy = GetMutableDefault<UVisualEffectAutoFlowSettings>();
	TGuardValue<TArray<FString>> Systems(Policy->EditableScalarSystems, {Source->GetPathName()});
	TGuardValue<TArray<FString>> Modules(Policy->EditableScalarModules, {TEXT("/Niagara/Modules/Emitter/SpawnRate.SpawnRate")});
	TGuardValue<float> Ratio(Policy->MinScalarRatio, 0.5f);
	FString Json, Error, Receipt, Summary;
	TSharedPtr<FJsonObject> Targets;
	if (!FVisualEffectAutoFlowPatch::Describe(Source.Get(), Json, Error) || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Targets))
	{
		AddError(TEXT("Cannot describe targets. ") + Error);
		return false;
	}
	for (const auto& Entry : Targets->GetArrayField(TEXT("targets")))
	{
		const auto& Target = Entry->AsObject();
		if (!Target->GetBoolField(TEXT("allowed")) || Target->GetStringField(TEXT("op")) != TEXT("SetLocalScalar")
			|| Target->GetStringField(TEXT("input")) != TEXT("Module.SpawnRate")) { continue; }
		const auto Patch = MakeShared<FJsonObject>();
		Patch->SetNumberField(TEXT("schema"), 1);
		Patch->SetStringField(TEXT("asset"), Source->GetPathName());
		Patch->SetStringField(TEXT("baseRevision"), Targets->GetStringField(TEXT("baseRevision")));
		const auto Step = MakeShared<FJsonObject>();
		Step->SetStringField(TEXT("id"), TEXT("spawn-rate"));
		Step->SetStringField(TEXT("op"), TEXT("SetLocalScalar"));
		Step->SetStringField(TEXT("targetId"), Target->GetStringField(TEXT("targetId")));
		Step->SetObjectField(TEXT("expect"), Target->GetObjectField(TEXT("expect")));
		Step->SetNumberField(TEXT("value"), Target->GetObjectField(TEXT("expect"))->GetNumberField(TEXT("value")) * 0.75);
		Patch->SetArrayField(TEXT("operations"), TArray<TSharedPtr<FJsonValue>>{MakeShared<FJsonValueObject>(Step)});
		FJsonSerializer::Serialize(Patch, TJsonWriterFactory<>::Create(&Json));
		TStrongObjectPtr<UNiagaraSystem> Candidate(FVisualEffectAutoFlowPatch::DryRun(Source.Get(), Json, Receipt, Error));
		if (!Candidate.IsValid()) { AddError(Error); return false; }
		Candidate->RequestCompile(false);
		VisualEffectAutoFlowReports::FinishCompilation(*Candidate);
		const FString Id = TEXT("Pilot-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		const FString Directory = VisualEffectAutoFlowReports::ReportRoot() / TEXT("Reviews") / Id;
		if (!VisualEffectAutoFlowReports::Review(*Source, *Candidate, Receipt, Id, Directory / TEXT("review.json"), Summary, Error))
		{
			AddError(Error);
			return false;
		}
		TestTrue(TEXT("Persist pilot patch"), VisualEffectAutoFlowReports::WriteJson(Directory / TEXT("patch.json"), Patch));
		AddInfo(Directory + TEXT(" ") + Summary);
		FAutomationTestFramework::Get().EnqueueLatentCommand(MakeShared<FCapturePreview>(this, Source.Get(), TEXT("Baseline")));
		FAutomationTestFramework::Get().EnqueueLatentCommand(MakeShared<FCapturePreview>(this, Candidate.Get(), TEXT("Candidate")));
		return true;
	}
	AddError(TEXT("The pilot requires a clean local SpawnRate input in HelixColumn."));
	return false;
}

#endif
