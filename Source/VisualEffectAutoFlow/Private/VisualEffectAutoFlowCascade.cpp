#include "VisualEffectAutoFlowCascade.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Particles/ParticleSystem.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"
#include "VisualEffectAutoFlowCandidate.h"
#include "VisualEffectAutoFlowCascadeMeasure.h"
#include "VisualEffectAutoFlowCascadeOps.h"
#include "VisualEffectAutoFlowCascadeReview.h"
#include "VisualEffectAutoFlowModule.h"
#include "VisualEffectAutoFlowPatchGuard.h"
#include "VisualEffectAutoFlowReports.h"

namespace VisualEffectAutoFlowCascade
{
	namespace ReviewData
	{
		FPlan ReadPlan(const FString& File, FString& System, FString& Error, FString* Serialized)
		{
			FPlan Plan;
			FString Text, Backend, Path, Revision;
			const FArray* Rows = nullptr;
			double Schema = 0;
			// The stored single-proposal patch may have expanded due to indentation and numeric formatting.
			if (IFileManager::Get().FileSize(*File) > (Serialized ? 512 : 256) * 1024 || !FFileHelper::LoadFileToString(Text, *File)
				|| !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Plan) || !Plan
				|| Plan->Values.Num() != 5 || !Plan->TryGetNumberField(TEXT("schemaVersion"), Schema) || Schema != 1
				|| !Plan->TryGetStringField(TEXT("backend"), Backend) || !Backend.Equals(TEXT("Cascade"), ESearchCase::IgnoreCase)
				|| !Plan->TryGetStringField(TEXT("system"), Path) || Path.Len() >= NAME_SIZE || !FPackageName::IsValidObjectPath(Path)
				|| (!System.IsEmpty() && System != Path) || !Plan->TryGetStringField(TEXT("baseRevision"), Revision) || Revision.IsEmpty()
				|| !Plan->TryGetArrayField(TEXT("proposals"), Rows) || Rows->IsEmpty() || Rows->Num() > 8)
			{
				Error = TEXT("Expected a Cascade schema 1 plan (<=256 KiB) for this system with 1-8 proposals.");
				return nullptr;
			}
			TSet<FString> Ids;
			for (const auto& Entry : *Rows)
			{
				FString Id, Reason, Check;
				const FPlan* Row = nullptr;
				const FArray* Ops = nullptr;
				if (!Entry || !Entry->TryGetObject(Row) || !Row || !*Row || (*Row)->Values.Num() != 4
					|| !(*Row)->TryGetStringField(TEXT("id"), Id) || Id.TrimStartAndEnd().IsEmpty() || Id.Len() > 80 || Ids.Contains(Id)
					|| !(*Row)->TryGetStringField(TEXT("reason"), Reason) || Reason.TrimStartAndEnd().IsEmpty()
					|| !(*Row)->TryGetStringField(TEXT("check"), Check) || Check.TrimStartAndEnd().IsEmpty()
					|| !(*Row)->TryGetArrayField(TEXT("operations"), Ops) || Ops->IsEmpty() || Ops->Num() > 64)
				{
					Error = TEXT("Each proposal needs a unique id, reason, check and 1-64 operations.");
					return nullptr;
				}
				Ids.Add(Id);
			}
			System = Path;
			if (Serialized) { *Serialized = MoveTemp(Text); }
			return Plan;
		}

		bool Current(UParticleSystem& Source, const FString& Revision, FString& Error)
		{
			FString Saved;
			if (!VisualEffectAutoFlowPatchGuard::CaptureSaved(Source, {}, Saved, Error)) { return false; }
			if (Saved == Revision) { return true; }
			Error = TEXT("Source or dependencies changed. Prepare a fresh Cascade context.");
			return false;
		}

		UParticleSystem* Build(UParticleSystem& Source, const FArray& Steps, const FString& PackageName, FString& Error)
		{
			UPackage* Package = CreatePackage(*PackageName);
			auto* Copy = DuplicateObject<UParticleSystem>(&Source, Package, TEXT("Candidate"));
			if (!Copy || Copy->GetOuter() != Package) { Error = TEXT("Could not isolate the particle system."); return nullptr; }
			Copy->ClearFlags(RF_Standalone | RF_Transient);
			Copy->SetFlags(RF_Public | RF_Transactional);
			if (!Apply(Source, *Copy, Steps, Error)) { return nullptr; }
			return Copy;
		}

		static UParticleSystem* SaveAndReload(UParticleSystem& Copy, const FString& File, FString& Error)
		{
			UPackage* Package = Copy.GetPackage();
			const FString Name = Package->GetName();
			auto& Files = IFileManager::Get();
			const FString Folder = FPaths::GetPath(File);
			FSavePackageArgs Args;
			Args.TopLevelFlags = RF_Public | RF_Standalone;
			Copy.SetFlags(RF_Standalone);
			if (Files.DirectoryExists(*Folder) || !Files.MakeDirectory(*Folder, true) || Files.FileExists(*File)
				|| !UPackage::SavePackage(Package, &Copy, *File, Args) || Files.FileSize(*File) <= 0)
			{
				Error = TEXT("Could not save the isolated Cascade candidate.");
				return nullptr;
			}
			Copy.ClearFlags(RF_Public | RF_Standalone);
			if (!Package->Rename(*(Name + TEXT("_Staging")), nullptr, REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty))
			{
				Error = TEXT("Cannot release the staging package.");
				return nullptr;
			}
			UPackage* Outer = CreatePackage(*Name);
			UPackage* Loaded = LoadPackage(Outer, *File, LOAD_None);
			auto* System = Loaded && Loaded == Outer ? FindObject<UParticleSystem>(Loaded, TEXT("Candidate")) : nullptr;
			if (!System || System->GetOuter() != Outer || System->Emitters.Num() != Copy.Emitters.Num())
			{
				Error = TEXT("Candidate.uasset did not reload as a matching Cascade system.");
				return nullptr;
			}
			return System;
		}

		bool Execute(UParticleSystem& Source, const FPlan& Plan, const TSharedPtr<FJsonValue>& Proposal,
			const FString& Action, int32 Frames, FJsonObject& Result, FString& Error)
		{
			VisualEffectAutoFlowPatchGuard::FDirtyScope Guard;
			const FString Revision = Plan->GetStringField(TEXT("baseRevision"));
			const FString Id = FGuid::NewGuid().ToString(EGuidFormats::Digits);
			FString PackageName, File;
			if (!VisualEffectAutoFlowCandidate::Paths(Id, PackageName, File, Error)) { return false; }
			TStrongObjectPtr<UParticleSystem> Copy(Build(Source, Proposal->AsObject()->GetArrayField(TEXT("operations")), PackageName, Error));
			if (!Copy.IsValid() || !Guard.Check(Source, Error) || !Current(Source, Revision, Error)) { return false; }
			if (Action == TEXT("DryRun"))
			{
				Result.SetObjectField(TEXT("after"), Describe(*Copy));
				return true;
			}
			TStrongObjectPtr<UParticleSystem> Loaded(SaveAndReload(*Copy, File, Error));
			if (!Loaded.IsValid() || !Guard.Check(Source, Error) || !Current(Source, Revision, Error)) { return false; }
			auto Patch = MakeShared<FJsonObject>();
			Patch->Values = Plan->Values;
			Patch->SetArrayField(TEXT("proposals"), FArray{Proposal});
			const FString PatchFile = FPaths::GetPath(File) / TEXT("patch.json");
			Result.SetObjectField(TEXT("after"), Describe(*Loaded));
			FString Issue;
			if (Action == TEXT("Run"))
			{
				auto Measurement = MakeShared<FJsonObject>();
				if (Measure(Source, *Loaded, Frames, *Measurement, Issue))
				{
					Result.SetObjectField(TEXT("measurement"), Measurement);
				}
				else { Result.SetStringField(TEXT("measurementError"), Issue); }
			}
			if (!Guard.Check(Source, Error) || !Current(Source, Revision, Error)
				|| !StoreReview(Id, PatchFile, Patch, Result, Error)) { return false; }
			Result.SetStringField(TEXT("reviewId"), Id);
			Result.SetStringField(TEXT("candidateFile"), File);
			Result.SetStringField(TEXT("patchFile"), PatchFile);
			if (!Issue.IsEmpty()) { Error = TEXT("Candidate saved. A/B unavailable: ") + Issue; return false; }
			return true;
		}
	}

	int32 Commandlet(const FString& Params)
	{
		using namespace ReviewData;
		TArray<FString> Tokens, Switches;
		FCommandLine::Parse(*Params, Tokens, Switches);
		const auto Arg = [&Switches](const FString& Key)
		{
			for (const auto& Param : Switches)
			{
				if (Param.StartsWith(Key + TEXT("="))) { return Param.Mid(Key.Len() + 1).TrimQuotes(); }
			}
			return FString();
		};
		const FString Action = Arg(TEXT("FlowAction"));
		FString Path = Arg(TEXT("System"));
		FString Directory = Arg(TEXT("FlowDir"));
		const bool bPrepare = Action == TEXT("Prepare");
		const bool bRun = Action == TEXT("Run");
		int32 Frames = 300;
		const FString FrameCount = Arg(TEXT("Frames"));
		if ((!bPrepare && !bRun && Action != TEXT("Generate") && Action != TEXT("DryRun"))
			|| (bRun == IsRunningCommandlet()) || !FPackageName::IsValidObjectPath(Path) || Directory.IsEmpty()
			|| FPaths::IsRelative(Directory) || !FPaths::CollapseRelativeDirectories(Directory)
			|| FPaths::IsUnderDirectory(Directory, FPaths::ConvertRelativePathToFull(FPaths::ProjectContentDir()))
			|| (!FrameCount.IsEmpty() && !LexTryParseString(Frames, *FrameCount)) || Frames < 300 || Frames > 600
			|| !IFileManager::Get().MakeDirectory(*Directory, true))
		{
			UE_LOG(LogVisualEffectAutoFlow, Error, TEXT("Cascade needs a saved System, an absolute FlowDir and a supported action. Run uses -AutoFlowBatch (300-600 frames)."));
			return 2;
		}
		const FString File = Directory / (bPrepare ? TEXT("context.json") : TEXT("manifest.json"));
		if (IFileManager::Get().FileExists(*File))
		{
			UE_LOG(LogVisualEffectAutoFlow, Error, TEXT("Refusing to overwrite %s"), *File);
			return 2;
		}

		FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get().SearchAllAssets(true);
		TStrongObjectPtr<UParticleSystem> Source(LoadObject<UParticleSystem>(nullptr, *Path));
		FString Revision, Error;
		auto Result = MakeShared<FJsonObject>();
		Result->SetNumberField(TEXT("schemaVersion"), 1);
		Result->SetStringField(TEXT("backend"), TEXT("Cascade"));
		Result->SetStringField(TEXT("action"), Action);
		Result->SetStringField(TEXT("approval"), TEXT("VFXArtistRequired"));
		Result->SetStringField(TEXT("system"), Path);
		if (!Source.IsValid() || Source->GetPathName() != Path)
		{
			Error = TEXT("Expected a saved Cascade ParticleSystem. Check backend, asset path and redirectors.");
		}
		else if (VisualEffectAutoFlowPatchGuard::CaptureSaved(*Source, {}, Revision, Error))
		{
			Result->SetStringField(TEXT("baseRevision"), Revision);
			const auto Context = Describe(*Source);
			if (bPrepare)
			{
				Result->Values.Append(Context->Values);
			}
			else
			{
				Result->SetObjectField(TEXT("before"), Context);
				if (bRun) { Result->SetNumberField(TEXT("frames"), Frames); }
				auto Plan = ReadPlan(Arg(TEXT("PlanFile")), Path, Error);
				if (Plan && Plan->GetStringField(TEXT("baseRevision")) != Revision)
				{
					Error = TEXT("Stale Cascade plan. Refresh the context and inspect the changes.");
				}
				else if (Plan)
				{
					FArray Rows;
					int32 Failed = 0;
					for (const auto& Proposal : Plan->GetArrayField(TEXT("proposals")))
					{
						auto Row = MakeShared<FJsonObject>();
						Row->Values = Proposal->AsObject()->Values;
						FString Issue;
						const bool bOk = Execute(*Source, Plan, Proposal, Action, Frames, *Row, Issue);
						Row->SetBoolField(TEXT("ok"), bOk);
						Row->SetStringField(TEXT("error"), Issue);
						Rows.Add(MakeShared<FJsonValueObject>(Row));
						if (!bOk) { ++Failed; UE_LOG(LogVisualEffectAutoFlow, Warning, TEXT("%s"), *Issue); }
					}
					Result->SetArrayField(TEXT("candidates"), Rows);
					Result->SetNumberField(TEXT("failedCount"), Failed);
					if (Failed) { Error = TEXT("Some proposals did not complete. Check individual results."); }
				}
			}
		}
		Result->SetBoolField(TEXT("ok"), Error.IsEmpty());
		Result->SetStringField(TEXT("error"), Error);
		if (!VisualEffectAutoFlowReports::WriteJson(File, Result)) { return 3; }
		UE_LOG(LogVisualEffectAutoFlow, Display, TEXT("Cascade %s: %s %s"), *Action, *File, *Error);
		return Error.IsEmpty() ? 0 : 1;
	}

}
