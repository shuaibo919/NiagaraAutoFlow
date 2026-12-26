#if WITH_DEV_AUTOMATION_TESTS

#include "Dom/JsonObject.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "VisualEffectAutoFlowPatch.h"
#include "VisualEffectAutoFlowPatchList.h"
#include "VisualEffectAutoFlowReports.h"
#include "VisualEffectAutoFlowReviewStore.h"
#include "VisualEffectAutoFlowSettings.h"
#include "NiagaraEffectType.h"
#include "NiagaraSystem.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace VisualEffectAutoFlowCandidateTests
{
	static constexpr TCHAR SpawnModule[] = TEXT("/Niagara/Modules/Emitter/SpawnRate.SpawnRate");
	static constexpr TCHAR HelixModule[] = TEXT("/Game/Autoflow/Modules/NM_AF_DoubleHelix.NM_AF_DoubleHelix");

	struct FInputs
	{
		TSharedPtr<FJsonObject> Effect, Spawn, Radius;

		bool Read(UNiagaraSystem& System, FString& Error)
		{
			VisualEffectAutoFlowReports::FinishCompilation(System);
			FString Json;
			TSharedPtr<FJsonObject> Root;
			if (!FVisualEffectAutoFlowPatch::Describe(&System, Json, Error)) { return false; }
			if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Root) || !Root)
			{
				Error = TEXT("Invalid HelixColumn target JSON."); return false;
			}
			for (const auto& Entry : Root->GetArrayField(TEXT("targets")))
			{
				const auto& Row = Entry->AsObject();
				if (Row->GetStringField(TEXT("op")) == TEXT("AssignEffectType")) { Effect = Row; continue; }
				if (Row->GetStringField(TEXT("op")) != TEXT("SetLocalScalar")) { continue; }
				const FString Input = Row->GetStringField(TEXT("input"));
				const FString Module = Row->GetStringField(TEXT("modulePath"));
				if (Module == SpawnModule && Input == TEXT("Module.SpawnRate")) { Spawn = Row; }
				if (Module == HelixModule && Input == TEXT("Module.Radius")) { Radius = Row; }
			}
			if (!Effect || !Spawn || !Radius) { Error = TEXT("Missing HelixColumn effect, spawn rate or radius target."); return false; }
			return true;
		}

		double SpawnRate() const { return Spawn->GetObjectField(TEXT("expect"))->GetNumberField(TEXT("value")); }
		double HelixRadius() const { return Radius->GetObjectField(TEXT("expect"))->GetNumberField(TEXT("value")); }
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNAFCandidatePilot, "VisualEffectAutoFlow.Phase3.Candidate", EAutomationTestFlags::EditorContext | EAutomationTestFlags::PerfFilter)
bool FNAFCandidatePilot::RunTest(const FString& Parameters)
{
	using namespace VisualEffectAutoFlowCandidateTests;
	const FString Path = TEXT("/Game/Autoflow/Systems/NS_AF_HelixColumn");
	const FString TypePath = TEXT("/Game/NiagaraExamples/EffectTypes/NET_Environment_Looping");
	if (!FParse::Param(FCommandLine::Get(), TEXT("AutoFlowCandidatePilot"))
		|| !FPackageName::DoesPackageExist(Path) || !FPackageName::DoesPackageExist(TypePath))
	{
		AddInfo(TEXT("Requires S1Game HelixColumn, the looping effect preset and -AutoFlowCandidatePilot.")); return true;
	}
	TStrongObjectPtr<UNiagaraSystem> Source(LoadObject<UNiagaraSystem>(nullptr, *(Path + TEXT(".NS_AF_HelixColumn"))));
	TStrongObjectPtr<UNiagaraEffectType> Preset(LoadObject<UNiagaraEffectType>(nullptr, *(TypePath + TEXT(".NET_Environment_Looping"))));
	if (!Source.IsValid() || !Preset.IsValid()) { AddError(TEXT("Cannot load candidate pilot assets.")); return false; }
	VisualEffectAutoFlowReports::FinishCompilation(*Source);
	UNiagaraEffectType* OriginalType = Source->GetEffectType();
	const FString Revision = FVisualEffectAutoFlowPatch::GetBaseRevision(Source.Get());
	if (Revision.IsEmpty() || OriginalType == Preset.Get()) { AddError(TEXT("Expected the clean, original HelixColumn fixture.")); return false; }

	auto* Policy = GetMutableDefault<UVisualEffectAutoFlowSettings>();
	TGuardValue<TArray<FString>> Types(Policy->ApprovedEffectTypes, {Preset->GetPathName()});
	TGuardValue<TArray<FString>> Systems(Policy->EditableScalarSystems, {Source->GetPathName()});
	TGuardValue<TArray<FString>> Modules(Policy->EditableScalarModules, {SpawnModule, HelixModule});
	TGuardValue<float> Ratio(Policy->MinScalarRatio, 0.5f);

	FInputs Original;
	FString Error;
	if (!Original.Read(*Source, Error)) { AddError(Error); return false; }
	if (!TestEqual(TEXT("Baseline spawn rate"), Original.SpawnRate(), 240.0)
		|| !TestEqual(TEXT("Baseline radius"), Original.HelixRadius(), 75.0)) { return false; }
	Original.Effect->SetStringField(TEXT("id"), TEXT("assignment"));
	Original.Effect->SetStringField(TEXT("value"), Preset->GetPathName());
	Original.Spawn->SetStringField(TEXT("id"), TEXT("spawn"));
	Original.Spawn->SetNumberField(TEXT("value"), 180.0);
	Original.Spawn->SetArrayField(TEXT("dependsOn"), {MakeShared<FJsonValueString>(TEXT("assignment"))});
	Original.Radius->SetStringField(TEXT("id"), TEXT("radius"));
	Original.Radius->SetNumberField(TEXT("value"), 60.0);
	const auto Patch = MakeShared<FJsonObject>();
	Patch->SetNumberField(TEXT("schema"), 1);
	Patch->SetStringField(TEXT("asset"), Source->GetPathName());
	Patch->SetStringField(TEXT("baseRevision"), Revision);
	Patch->SetArrayField(TEXT("operations"), {MakeShared<FJsonValueObject>(Original.Effect),
		MakeShared<FJsonValueObject>(Original.Spawn), MakeShared<FJsonValueObject>(Original.Radius)});

	FString Json, FirstId, Bound, Receipt;
	if (!FJsonSerializer::Serialize(Patch, TJsonWriterFactory<>::Create(&Json))
		|| !VisualEffectAutoFlowReviewStore::Run(*Source, Json, FirstId, Error))
	{
		AddError(TEXT("Failed to publish the first candidate. ") + Error); return false;
	}
	auto CheckReview = [&](const FString& ReviewId, UNiagaraEffectType* ExpectedType, double ExpectedSpawn)
	{
		AddInfo(TEXT("Candidate review ") + ReviewId + TEXT(" in ") + VisualEffectAutoFlowReports::ReportRoot() / TEXT("Reviews") / ReviewId);
		TStrongObjectPtr<UNiagaraSystem> Loaded(VisualEffectAutoFlowReviewStore::Restore(*Source, ReviewId, Bound, Receipt, Error));
		if (!Loaded.IsValid()) { AddError(TEXT("Could not restore candidate. ") + Error); return false; }
		FInputs Values;
		if (!Values.Read(*Loaded, Error)) { AddError(Error); return false; }
		TestEqual(TEXT("Separate review package"), Loaded->GetPackage()->GetName(), TEXT("/Temp/VisualEffectAutoFlow/") + ReviewId + TEXT("/Candidate"));
		TestEqual(TEXT("Restored effect type"), Loaded->GetEffectType(), ExpectedType);
		TestEqual(TEXT("Restored spawn rate"), Values.SpawnRate(), ExpectedSpawn);
		TestEqual(TEXT("Independent radius edit persisted"), Values.HelixRadius(), 60.0);
		TestEqual(TEXT("Source package still clean and unchanged"), FVisualEffectAutoFlowPatch::GetBaseRevision(Source.Get()), Revision);
		return true;
	};
	if (!CheckReview(FirstId, Preset.Get(), 180.0)) { return false; }

	FString Reduced, Changes, SecondId;
	if (!VisualEffectAutoFlowPatchList::Edit(Bound, TEXT("Remove"), TEXT("assignment"), {}, Reduced, Changes, Error))
	{
		AddError(Error); return false;
	}
	TSharedPtr<FJsonObject> Delta;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Changes), Delta) || !Delta)
	{
		AddError(TEXT("Missing dependency edit result.")); return false;
	}
	const auto& Invalidated = Delta->GetArrayField(TEXT("invalidatedIds"));
	const auto& Order = Delta->GetArrayField(TEXT("order"));
	TestTrue(TEXT("Cascade invalidates spawn"), Invalidated.Num() == 1 && Invalidated[0]->AsString() == TEXT("spawn"));
	TestTrue(TEXT("Only radius survives"), Order.Num() == 1 && Order[0]->AsString() == TEXT("radius"));
	if (!VisualEffectAutoFlowReviewStore::Run(*Source, Reduced, SecondId, Error, FirstId, Changes))
	{
		AddError(TEXT("Failed to publish the reduced candidate. ") + Error); return false;
	}
	TestTrue(TEXT("Separate child review"), SecondId != FirstId);
	if (!CheckReview(SecondId, OriginalType, 240.0)) { return false; }
	FInputs Unchanged;
	if (!Unchanged.Read(*Source, Error)) { AddError(Error); return false; }
	TestEqual(TEXT("Original effect type"), Source->GetEffectType(), OriginalType);
	TestEqual(TEXT("Original spawn rate"), Unchanged.SpawnRate(), 240.0);
	TestEqual(TEXT("Original radius"), Unchanged.HelixRadius(), 75.0);
	TestFalse(TEXT("Shared effect preset clean"), Preset->GetPackage()->IsDirty());
	return true;
}

#endif
