#include "VisualEffectAutoFlowPatchGuard.h"

#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Containers/StringConv.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Hash/Blake3.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "NiagaraEffectType.h"
#include "NiagaraScript.h"
#include "NiagaraSystem.h"
#include "Serialization/Archive.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"

namespace VisualEffectAutoFlowPatchGuard
{
	// A guard runs synchronously at preview and approval. Fail closed instead of hashing a partial dependency set.
	static constexpr int32 MaxPackages = 512;
	static constexpr int64 MaxBytes = 256ll * 1024 * 1024;

	static bool Fail(FString& Error, const FString& Reason)
	{
		Error = TEXT("dependency_guard: ") + Reason;
		return false;
	}

	static bool IncludeDependency(IAssetRegistry& Registry, FName Package)
	{
		const FString Name = Package.ToString();
		if (Name.StartsWith(TEXT("/Game/")) || Name.StartsWith(TEXT("/Niagara/"))) { return true; }
		if (!FPackageName::IsValidLongPackageName(Name)) { return false; }

		FString Filename;
		if (FPackageName::TryConvertLongPackageNameToFilename(Name, Filename)
			&& FPaths::IsUnderDirectory(Filename, FPaths::ProjectDir()))
		{
			return true; // Project plugin content.
		}

		// A scalar step can identify a module only by its opaque target ID. Include directly referenced
		// script assets in other mounts as well, independently of the current editor allowlist.
		TArray<FAssetData> Assets;
		Registry.GetAssetsByPackageName(Package, Assets, true, false);
		return Assets.ContainsByPredicate([](const FAssetData& Asset)
		{
			return Asset.AssetClassPath == UNiagaraScript::StaticClass()->GetClassPathName();
		});
	}

	static bool AddPatchReferences(const FString& PatchJson, TSet<FName>& Packages, FString& Error)
	{
		TSharedPtr<FJsonObject> Patch;
		const TArray<TSharedPtr<FJsonValue>>* Operations = nullptr;
		if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(PatchJson), Patch) || !Patch
			|| !Patch->TryGetArrayField(TEXT("operations"), Operations))
		{
			return Fail(Error, TEXT("Expected a patch with operations."));
		}

		for (const auto& Value : *Operations)
		{
			const TSharedPtr<FJsonObject>* Step = nullptr;
			const TSharedPtr<FJsonObject>* Expected = nullptr;
			FString Op, Path;
			if (!Value || !Value->TryGetObject(Step) || !(*Step)->TryGetStringField(TEXT("op"), Op))
			{
				return Fail(Error, TEXT("Invalid patch operation."));
			}
			// Replacement dynamic inputs may introduce a script not yet referenced by the saved system.
			if ((*Step)->HasField(TEXT("material"))) { return Fail(Error, TEXT("No material edits in a review patch.")); }
			const TArray<TSharedPtr<FJsonValue>>* Edits = nullptr;
			if ((*Step)->TryGetArrayField(TEXT("niagaraGraph"), Edits))
			{
				for (const auto& Edit : *Edits)
				{
					const TSharedPtr<FJsonObject>* Action = nullptr;
					if (!Edit || !Edit->TryGetObject(Action)) { return Fail(Error, TEXT("Expected a graph action.")); }
					FString Script;
					if (!(*Action)->TryGetStringField(TEXT("dynamicInput"), Script)) { continue; }
					if (Script.Len() >= NAME_SIZE || !FPackageName::IsValidObjectPath(Script) || Script.Contains(TEXT(":")))
					{
						return Fail(Error, TEXT("Invalid dynamic input script path."));
					}
					Packages.Add(FName(*FPackageName::ObjectPathToPackageName(Script)));
				}
			}
			if (Op == TEXT("OptimizeGraph")) { continue; }
			if (Op == TEXT("AssignEffectType"))
			{
				(*Step)->TryGetStringField(TEXT("value"), Path);
			}
			else if (Op == TEXT("OptimizeHlsl") || Op == TEXT("SetLocalScalar"))
			{
				if ((*Step)->TryGetObjectField(TEXT("expect"), Expected))
				{
					(*Expected)->TryGetStringField(TEXT("modulePath"), Path);
				}
				if (Op == TEXT("SetLocalScalar") && Path.IsEmpty() && !(*Step)->TryGetStringField(TEXT("modulePath"), Path))
				{
					continue; // Minimal scalar patches omit the module path. The registry covers it above.
				}
			}
			else { return Fail(Error, TEXT("Unsupported operation: ") + Op); }

			const FString Name = FPackageName::ObjectPathToPackageName(Path);
			if (Name.Len() >= NAME_SIZE || !FPackageName::IsValidObjectPath(Path) || !FPackageName::IsValidLongPackageName(Name))
			{
				return Fail(Error, TEXT("Invalid content asset path for ") + Op);
			}
			Packages.Add(FName(*Name));
		}
		return true;
	}

	bool Capture(UNiagaraSystem& Source, const FString& PatchJson, FString& OutRevision, FString& Error)
	{
		TSet<FName> Packages;
		if (const UNiagaraEffectType* Current = Source.GetEffectType()) { Packages.Add(Current->GetPackage()->GetFName()); }
		if (!AddPatchReferences(PatchJson, Packages, Error)) { return false; }
		return CaptureSaved(Source, MoveTemp(Packages), OutRevision, Error);
	}

	bool CaptureSaved(UObject& Source, TSet<FName> Packages, FString& OutRevision, FString& Error)
	{
		OutRevision.Reset();
		Error.Reset();
		if (!IsInGameThread() || !IsValid(&Source) || !Source.IsAsset() || Source.GetPackage()->IsDirty())
		{
			return Fail(Error, TEXT("Expected a clean saved System on the game thread."));
		}

		const FName SourceName = Source.GetPackage()->GetFName();
		Packages.Add(SourceName);

		IAssetRegistry* Registry = IAssetRegistry::Get();
		if (!Registry) { return Fail(Error, TEXT("Asset registry unavailable.")); }
		if (Registry->IsLoadingAssets()) { Registry->WaitForPackage(SourceName.ToString()); }
		TArray<FName> Dependencies;
		if (!Registry->GetDependencies(SourceName, Dependencies) || Dependencies.IsEmpty())
		{
			return Fail(Error, TEXT("No on-disk dependency data for ") + SourceName.ToString());
		}
		for (FName Dependency : Dependencies)
		{
			if (IncludeDependency(*Registry, Dependency)) { Packages.Add(Dependency); }
		}
		if (Packages.Num() > MaxPackages) { return Fail(Error, TEXT("More than 512 packages in the preview baseline.")); }

		// Package order, JSON property order, policy changes and local mount paths must not change the revision.
		TArray<FName> Ordered = Packages.Array();
		Ordered.Sort(FNameLexicalLess());
		TArray<uint8> Buffer;
		Buffer.SetNumUninitialized(256 * 1024);
		int64 Remaining = MaxBytes;
		FBlake3 Baseline;
		for (FName Package : Ordered)
		{
			const FString Name = Package.ToString();
			const UPackage* Loaded = FindPackage(nullptr, *Name);
			if (Loaded && Loaded->IsDirty()) { return Fail(Error, TEXT("Unsaved changes in ") + Name); }
			FString Filename;
			if (!FPackageName::DoesPackageExist(Name, &Filename)) { return Fail(Error, TEXT("Missing package ") + Name); }
			TUniquePtr<FArchive> File(IFileManager::Get().CreateFileReader(*Filename));
			int64 Bytes = File ? File->TotalSize() : 0;
			if (Bytes <= 0) { return Fail(Error, TEXT("Cannot read package ") + Name); }
			if (Bytes > Remaining) { return Fail(Error, TEXT("Preview baseline exceeds 256 MiB at ") + Name); }
			Remaining -= Bytes;
			FBlake3 Content;
			while (Bytes > 0)
			{
				const int64 Count = FMath::Min<int64>(Bytes, Buffer.Num());
				File->Serialize(Buffer.GetData(), Count);
				if (File->IsError()) { return Fail(Error, TEXT("Read failed for ") + Name); }
				Content.Update(Buffer.GetData(), Count);
				Bytes -= Count;
			}
			const FString LowerName = Name.ToLower();
			const FTCHARToUTF8 Encoded(*LowerName);
			Baseline.Update(Encoded.Get(), Encoded.Length() + 1);
			const FBlake3Hash Digest = Content.Finalize();
			Baseline.Update(Digest.GetBytes(), sizeof(Digest.GetBytes()));
		}
		OutRevision = LexToString(Baseline.Finalize());
		return true;
	}

	static void GatherDirty(TSet<FName>& Out)
	{
		for (TObjectIterator<UPackage> It; It; ++It)
		{
			const UPackage* Package = *It;
			if (!Package->IsDirty() || Package->GetOuter() || Package == GetTransientPackage()
				|| Package->HasAnyFlags(RF_Transient) || Package->HasAnyPackageFlags(PKG_PlayInEditor | PKG_CompiledIn))
			{
				continue;
			}
			// Writable content mounts only. This excludes /Temp/, /Memory/ and /Script/ even for new packages.
			if (FPackageName::IsValidLongPackageName(Package->GetName())) { Out.Add(Package->GetFName()); }
		}
	}

	FDirtyScope::FDirtyScope()
	{
		check(IsInGameThread());
		GatherDirty(InitiallyDirty);
	}

	bool FDirtyScope::Check(const UObject& Source, FString& Error) const
	{
		if (!IsInGameThread() || !IsValid(&Source) || Source.GetPackage()->IsDirty())
		{
			return Fail(Error, TEXT("Preview source unavailable or dirty."));
		}
		TSet<FName> Dirty;
		GatherDirty(Dirty);
		for (FName Package : Dirty)
		{
			if (!InitiallyDirty.Contains(Package)) { return Fail(Error, TEXT("New dirty content package during preview: ") + Package.ToString()); }
		}
		return true;
	}
}
