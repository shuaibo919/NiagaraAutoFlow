#include "VisualEffectAutoFlowCommandlet.h"

#include "AssetRegistry/ARFilter.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "VisualEffectAutoFlowModule.h"
#include "VisualEffectAutoFlowBatch.h"
#include "VisualEffectAutoFlowCascade.h"
#include "VisualEffectAutoFlowHlsl.h"
#include "VisualEffectAutoFlowPatch.h"
#include "VisualEffectAutoFlowReports.h"
#include "VisualEffectAutoFlowReviewStore.h"
#include "VisualEffectAutoFlowToolset_Compiled.h"
#include "VisualEffectAutoFlowToolset_Snapshot.h"
#include "NiagaraSystem.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/StrongObjectPtr.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(VisualEffectAutoFlowCommandlet)

UVisualEffectAutoFlowCommandlet::UVisualEffectAutoFlowCommandlet()
{
	IsEditor = true;
	IsClient = false;
	IsServer = false;
	LogToConsole = true;
	HelpDescription = TEXT("Optimize existing effects using -FlowAction=Prepare|Generate or -Backend=Cascade -FlowAction=Prepare|DryRun|Generate -System=... -FlowDir=... [-PlanFile=...]. For Run, launch the editor with -AutoFlowBatch instead of -run=VisualEffectAutoFlow. No project assets are written.");
	HelpUsage = TEXT("-run=VisualEffectAutoFlow (-PackagePath=/Game/FX | -System=/Game/FX/NS_X.NS_X) [-IncludeTargets] [-RequireReady] [-PatchFile=... | -VerifyCandidate=GUID]");
}

int32 UVisualEffectAutoFlowCommandlet::Main(const FString& Params)
{
	FString Backend;
	if (FParse::Value(*Params, TEXT("Backend="), Backend))
	{
		if (Backend.Equals(TEXT("Cascade"), ESearchCase::IgnoreCase))
		{
			return VisualEffectAutoFlowCascade::Commandlet(Params);
		}
		if (!Backend.Equals(TEXT("Niagara"), ESearchCase::IgnoreCase))
		{
			UE_LOG(LogVisualEffectAutoFlow, Error, TEXT("Unknown backend. Expected Niagara or Cascade."));
			return 2;
		}
	}
	if (FParse::Param(*Params, TEXT("AutoFlowBatch")) || Params.Contains(TEXT("FlowAction=")))
	{
		return VisualEffectAutoFlowBatch::Commandlet(Params);
	}
	using namespace VisualEffectAutoFlowReports;
	FString PackagePath, ObjectPath, PatchFile, PatchJson, VerifyId;
	FParse::Value(*Params, TEXT("PackagePath="), PackagePath);
	FParse::Value(*Params, TEXT("System="), ObjectPath);
	FParse::Value(*Params, TEXT("PatchFile="), PatchFile);
	FParse::Value(*Params, TEXT("VerifyCandidate="), VerifyId);
	const bool bTargets = FParse::Param(*Params, TEXT("IncludeTargets"));
	const bool bRequireReady = FParse::Param(*Params, TEXT("RequireReady")) || !PatchFile.IsEmpty() || !VerifyId.IsEmpty();
	if (PackagePath.IsEmpty() == ObjectPath.IsEmpty() || (!PatchFile.IsEmpty() && !VerifyId.IsEmpty())
		|| ((!PatchFile.IsEmpty() || !VerifyId.IsEmpty()) && ObjectPath.IsEmpty())
		|| (!PackagePath.IsEmpty() && !FPackageName::IsValidLongPackageName(PackagePath, true))
		|| (!ObjectPath.IsEmpty() && !FPackageName::IsValidObjectPath(ObjectPath)))
	{
		UE_LOG(LogVisualEffectAutoFlow, Error, TEXT("%s"), *HelpUsage);
		return 2;
	}
	if (!PatchFile.IsEmpty() && (IFileManager::Get().FileSize(*PatchFile) > 256 * 1024
		|| !FFileHelper::LoadFileToString(PatchJson, *PatchFile) || PatchJson.TrimStartAndEnd().IsEmpty()))
	{
		UE_LOG(LogVisualEffectAutoFlow, Error, TEXT("Patch must be a readable, nonempty JSON file up to 256 KiB."));
		return 2;
	}

	auto& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	Registry.SearchAllAssets(true);
	FARFilter Filter;
	Filter.ClassPaths.Add(UNiagaraSystem::StaticClass()->GetClassPathName());
	if (ObjectPath.IsEmpty())
	{
		Filter.PackagePaths.Add(FName(*PackagePath));
		Filter.bRecursivePaths = true;
	}
	else
	{
		Filter.SoftObjectPaths.Add(FSoftObjectPath(ObjectPath));
	}
	TArray<FAssetData> Assets;
	Registry.GetAssets(Filter, Assets);
	Assets.Sort([](const FAssetData& A, const FAssetData& B) { return A.GetSoftObjectPath().ToString() < B.GetSoftObjectPath().ToString(); });
	const FString RunId = FDateTime::UtcNow().ToString(TEXT("%Y%m%d-%H%M%S-")) + FGuid::NewGuid().ToString(EGuidFormats::Digits).Left(10);
	const FString Directory = ReportRoot() / TEXT("Snapshots") / RunId;
	const auto Manifest = MakeShared<FJsonObject>();
	Manifest->SetNumberField(TEXT("schemaVersion"), 1);
	Manifest->SetStringField(TEXT("runId"), RunId);
	Manifest->SetStringField(TEXT("scope"), ObjectPath.IsEmpty() ? PackagePath : ObjectPath);
	Manifest->SetBoolField(TEXT("requireReady"), bRequireReady);
	Manifest->SetNumberField(TEXT("discovered"), Assets.Num());
	TArray<TSharedPtr<FJsonValue>> Rows;
	int32 Failed = 0;
	for (const FAssetData& Asset : Assets)
	{
		const auto Row = MakeShared<FJsonObject>();
		Row->SetStringField(TEXT("systemPath"), Asset.GetSoftObjectPath().ToString());
		Rows.Add(MakeShared<FJsonValueObject>(Row));
		FString Error;
		TStrongObjectPtr<UNiagaraSystem> Source(Cast<UNiagaraSystem>(Asset.GetAsset()));
		if (!Source.IsValid())
		{
			Error = TEXT("Failed to load System.");
		}
		else
		{
			FinishCompilation(*Source);
			const auto State = UVisualEffectAutoFlowToolset_Compiled::EvaluateCompilation(*Source);
			Row->SetStringField(TEXT("readiness"), State.Readiness);
			Row->SetBoolField(TEXT("ready"), State.bReady);
			const auto Snapshot = UVisualEffectAutoFlowToolset_Snapshot::BuildSnapshot(*Source);
			Snapshot->SetStringField(TEXT("runId"), RunId);
			Row->SetStringField(TEXT("baseRevision"), Snapshot->GetStringField(TEXT("baseRevision")));
			if (bTargets)
			{
				FString Targets;
				TSharedPtr<FJsonObject> Parsed;
				if (FVisualEffectAutoFlowPatch::Describe(Source.Get(), Targets, Error)
					&& FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Targets), Parsed) && Parsed)
				{
					Snapshot->SetObjectField(TEXT("patchTargets"), Parsed);
					if (!Snapshot->GetStringField(TEXT("baseRevision")).IsEmpty())
					{
						FString Hlsl;
						TSharedPtr<FJsonObject> Calls;
						if (VisualEffectAutoFlowHlsl::Describe(Source.Get(), {}, Hlsl, Error)
							&& FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Hlsl), Calls) && Calls)
						{
							Snapshot->SetArrayField(TEXT("hlslTargets"), Calls->GetArrayField(TEXT("targets")));
						}
						else if (Error.IsEmpty()) { Error = TEXT("Could not export HLSL targets."); }
					}
				}
				else if (Error.IsEmpty()) { Error = TEXT("Could not export patch targets."); }
			}
			const FString Name = FString::Printf(TEXT("%04d-%s.json"), Rows.Num(), *Asset.AssetName.ToString());
			if (WriteJson(Directory / Name, Snapshot)) { Row->SetStringField(TEXT("snapshot"), Name); }
			else { Error = TEXT("Could not write snapshot."); }
			if (Error.IsEmpty() && (State.bHasErrors || (bRequireReady && !State.bReady)))
			{
				Error = TEXT("Compilation status: ") + State.Readiness;
			}
			if (Error.IsEmpty() && !PatchFile.IsEmpty())
			{
				FString ReviewId;
				if (VisualEffectAutoFlowReviewStore::Run(*Source, PatchJson, ReviewId, Error))
				{
					const FString Folder = VisualEffectAutoFlowReviewStore::Directory(ReviewId);
					Row->SetStringField(TEXT("reviewId"), ReviewId);
					Row->SetStringField(TEXT("review"), Folder / TEXT("review.json"));
					Row->SetStringField(TEXT("candidate"), Folder / TEXT("Candidate.uasset"));
				}
				else if (Error.IsEmpty()) { Error = TEXT("Patch was rejected."); }
			}
			if (Error.IsEmpty() && !VerifyId.IsEmpty())
			{
				FString Bound, Receipt;
				TStrongObjectPtr<UNiagaraSystem> Stored(VisualEffectAutoFlowReviewStore::Restore(*Source, VerifyId, Bound, Receipt, Error));
				if (Stored.IsValid())
				{
					Row->SetStringField(TEXT("verifiedReviewId"), VerifyId);
					Row->SetStringField(TEXT("verifiedCandidate"), Stored->GetPathName());
					UE_LOG(LogVisualEffectAutoFlow, Display, TEXT("Reopened and verified %s"), *Stored->GetPathName());
				}
				else if (Error.IsEmpty()) { Error = TEXT("Failed to verify candidate."); }
			}
		}
		Row->SetBoolField(TEXT("ok"), Error.IsEmpty());
		if (!Error.IsEmpty())
		{
			++Failed;
			Row->SetStringField(TEXT("error"), Error);
			UE_LOG(LogVisualEffectAutoFlow, Error, TEXT("%s: %s"), *Asset.AssetName.ToString(), *Error);
		}
		Source.Reset();
		if (Rows.Num() % 64 == 0) { CollectGarbage(RF_NoFlags); }
	}
	Manifest->SetArrayField(TEXT("systems"), Rows);
	Manifest->SetNumberField(TEXT("failed"), Failed);
	Manifest->SetBoolField(TEXT("ok"), Failed == 0 && !Rows.IsEmpty());
	const FString ManifestPath = Directory / TEXT("manifest.json");
	if (!WriteJson(ManifestPath, Manifest))
	{
		UE_LOG(LogVisualEffectAutoFlow, Error, TEXT("Failed to write %s"), *ManifestPath);
		return 3;
	}
	UE_LOG(LogVisualEffectAutoFlow, Display, TEXT("Discovered %d systems, %d failed. Manifest: %s"), Assets.Num(), Failed, *ManifestPath);
	if (Rows.IsEmpty()) { UE_LOG(LogVisualEffectAutoFlow, Error, TEXT("No Niagara systems matched the requested scope.")); }
	return Failed == 0 && !Rows.IsEmpty() ? 0 : 1;
}
