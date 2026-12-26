#include "VisualEffectAutoFlowCandidate.h"

#include "EdGraph/EdGraphNode.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "VisualEffectAutoFlowPatch.h"
#include "VisualEffectAutoFlowReports.h"
#include "VisualEffectAutoFlowToolset_Compiled.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraScript.h"
#include "NiagaraSystem.h"
#include "UObject/MetaData.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"

namespace VisualEffectAutoFlowCandidate
{
	static constexpr TCHAR ReviewKey[] = TEXT("VisualEffectAutoFlow.Candidate.ReviewId");

	static bool Fail(FString& Error, const FString& Message)
	{
		Error = Message;
		return false;
	}

	bool Paths(const FString& ReviewId, FString& PackageName, FString& File, FString& Error)
	{
		Error.Reset();
		FGuid Id;
		if (!IsInGameThread() || ReviewId.Len() != 32 || !FGuid::ParseExact(ReviewId, EGuidFormats::Digits, Id)
			|| !Id.IsValid() || !Id.ToString(EGuidFormats::Digits).Equals(ReviewId, ESearchCase::IgnoreCase))
		{
			return Fail(Error, TEXT("Expected a 32-digit review GUID on the game thread."));
		}
		PackageName = TEXT("/Temp/VisualEffectAutoFlow/") + ReviewId + TEXT("/Candidate");
		File = VisualEffectAutoFlowReports::ReportRoot() / TEXT("Reviews") / ReviewId / TEXT("Candidate.uasset");
		FPaths::NormalizeFilename(File);
		FString Mounted;
		if (!FPaths::CollapseRelativeDirectories(File) || FPaths::IsUnderDirectory(File, FPaths::ProjectContentDir())
			|| (FPackageName::TryConvertFilenameToLongPackageName(File, Mounted) && !Mounted.StartsWith(TEXT("/Temp/"))))
		{
			return Fail(Error, TEXT("Candidate reviews must reside outside mounted content directories."));
		}
		// ReportDirectory is configurable. Reject links and junctions that redirect the fixed review path.
		IPlatformFile& Files = FPlatformFileManager::Get().GetPlatformFile();
		for (FString Part = File; !Part.IsEmpty();)
		{
			if (Files.IsSymlink(*Part) == ESymlinkResult::Symlink)
			{
				return Fail(Error, TEXT("A candidate review path cannot traverse a symbolic link or junction."));
			}
			const FString Parent = FPaths::GetPath(Part);
			if (Parent == Part) { break; }
			Part = Parent;
		}
		return true;
	}

	static bool Ready(UNiagaraSystem& System, FString& Error)
	{
		VisualEffectAutoFlowReports::FinishCompilation(System);
		const auto Result = UVisualEffectAutoFlowToolset_Compiled::EvaluateCompilation(System);
		return Result.bReady || Fail(Error, TEXT("Candidate compilation is ") + Result.Readiness + TEXT(". ")
			+ FString::Join(Result.Diagnostics, TEXT(" ")));
	}

	static bool SameLayout(const UNiagaraSystem& Original, const UNiagaraSystem& Copy)
	{
		const auto& Handles = Original.GetEmitterHandles();
		const auto& Clones = Copy.GetEmitterHandles();
		if (Handles.Num() != Clones.Num() || Original.GetEffectType() != Copy.GetEffectType()
			|| Original.ScratchPadScripts.Num() != Copy.ScratchPadScripts.Num()) { return false; }
		for (int32 I = 0; I < Handles.Num(); ++I)
		{
			if (Handles[I].GetId() != Clones[I].GetId() || Handles[I].GetInstance().Version != Clones[I].GetInstance().Version)
			{
				return false;
			}
		}
		for (UNiagaraScript* Script : Copy.ScratchPadScripts)
		{
			if (!Script || !Script->IsIn(&Copy) || Script->HasAnyFlags(RF_Transient)) { return false; }
		}
		return true;
	}

	bool Save(UNiagaraSystem& Source, UNiagaraSystem& Candidate, const FString& ReviewId, FString& OutFile, FString& Error)
	{
		OutFile.Reset();
		FString PackageName, File;
		if (!Paths(ReviewId, PackageName, File, Error)) { return false; }
		IFileManager& Files = IFileManager::Get();
		if (Files.FileExists(*File) || FindPackage(nullptr, *PackageName))
		{
			return Fail(Error, TEXT("A candidate already exists for this review."));
		}
		const FString Revision = FVisualEffectAutoFlowPatch::GetBaseRevision(&Source);
		if (Revision.IsEmpty() || Candidate.GetOuter() != GetTransientPackage() || !Candidate.HasAnyFlags(RF_Transient))
		{
			return Fail(Error, TEXT("Expected a clean saved source and a separate transient preview."));
		}
		if (!Ready(Candidate, Error)) { return false; }

		// Keep the disk package independent of both the source asset and the in-memory review.
		UPackage* Package = CreatePackage(*PackageName);
		TMap<UObject*, UObject*> Duplicates;
		auto Params = InitStaticDuplicateObjectParams(&Candidate, Package, TEXT("Candidate"));
		Params.CreatedObjects = &Duplicates;
		TStrongObjectPtr<UNiagaraSystem> Copy(Cast<UNiagaraSystem>(StaticDuplicateObjectEx(Params)));
		ON_SCOPE_EXIT
		{
			// Release the package name so Load also reads from disk in this process.
			if (Copy.IsValid()) { Copy->ClearFlags(RF_Public | RF_Standalone); }
			Package->SetDirtyFlag(false);
			Package->Rename(*(PackageName + TEXT("_Staging_") + FGuid::NewGuid().ToString(EGuidFormats::Digits)), nullptr,
				REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty);
		};
		if (!Copy.IsValid() || Copy->GetOuter() != Package || !SameLayout(Candidate, *Copy))
		{
			return Fail(Error, TEXT("Candidate duplication changed emitter identity, effect type or scratch script ownership."));
		}
		Copy->ClearFlags(RF_Transient);
		Copy->SetFlags(RF_Public | RF_Standalone | RF_Transactional);
		for (const auto& Pair : Duplicates)
		{
			if (!Pair.Key->IsIn(&Candidate) || !Pair.Value->IsIn(Copy.Get())) { continue; }
			if (const auto* Node = Cast<UEdGraphNode>(Pair.Key))
			{
				const auto* Other = Cast<UEdGraphNode>(Pair.Value);
				if (!Other || Other->NodeGuid != Node->NodeGuid) { return Fail(Error, TEXT("Candidate node identity changed.")); }
			}
			// Managed definitions are package metadata on the graph; FluidDI stores its marker on the script.
			FMetaData::CopyMetadata(Pair.Key, Pair.Value);
		}
		Package->GetMetaData().SetValue(Copy.Get(), ReviewKey, *ReviewId);
		Copy->RequestCompile(false);
		if (!Ready(*Copy, Error)) { return false; }

		const FString Folder = FPaths::GetPath(File);
		const FString Staged = Folder / (TEXT("Candidate_") + FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".uasset"));
		FSavePackageArgs Args;
		Args.TopLevelFlags = RF_Public | RF_Standalone;
		if (!Files.MakeDirectory(*Folder, true) || Files.FileExists(*Staged))
		{
			return Fail(Error, TEXT("Cannot create the candidate staging file."));
		}
		ON_SCOPE_EXIT { if (Files.FileExists(*Staged)) { Files.Delete(*Staged); } };
		if (!UPackage::SavePackage(Package, Copy.Get(), *Staged, Args) || Files.FileSize(*Staged) <= 0)
		{
			return Fail(Error, TEXT("Failed to serialize the candidate package."));
		}
		if (Revision != FVisualEffectAutoFlowPatch::GetBaseRevision(&Source))
		{
			return Fail(Error, TEXT("Source changed while saving the candidate."));
		}
		if (Files.FileExists(*File) || !Files.Move(*File, *Staged, false, false, false, true))
		{
			return Fail(Error, TEXT("Cannot publish Candidate.uasset without overwriting an existing file."));
		}
		OutFile = File;
		return true;
	}

	UNiagaraSystem* Load(const FString& ReviewId, FString& Error)
	{
		FString PackageName, File;
		if (!Paths(ReviewId, PackageName, File, Error)) { return nullptr; }
		if (IFileManager::Get().FileSize(*File) <= 0)
		{
			Error = TEXT("This review has no saved Candidate.uasset.");
			return nullptr;
		}

		// Saved is not a mounted content root. Supply the original package name explicitly.
		UPackage* Outer = CreatePackage(*PackageName);
		if (Outer->IsDirty()) { Error = TEXT("The open candidate has unsaved changes."); return nullptr; }
		UPackage* Loaded = LoadPackage(Outer, *File, LOAD_None);
		auto* System = Loaded && Loaded == Outer ? FindObject<UNiagaraSystem>(Loaded, TEXT("Candidate")) : nullptr;
		if (!System || System->GetOuter() != Outer || System->HasAnyFlags(RF_Transient)
			|| FString(Loaded->GetMetaData().GetValue(System, ReviewKey)) != ReviewId)
		{
			Error = TEXT("Could not load a Niagara candidate belonging to this review.");
			return nullptr;
		}
		System->RequestCompile(false);
		return Ready(*System, Error) ? System : nullptr;
	}
}
