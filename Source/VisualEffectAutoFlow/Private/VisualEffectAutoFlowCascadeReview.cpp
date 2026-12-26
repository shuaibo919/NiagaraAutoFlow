#include "VisualEffectAutoFlowCascadeReview.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "Containers/StringConv.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/PlatformProcess.h"
#include "Hash/Blake3.h"
#include "Misc/App.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Particles/ParticleSystem.h"
#include "Serialization/JsonSerializer.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"
#include "VisualEffectAutoFlowCandidate.h"
#include "VisualEffectAutoFlowCascade.h"
#include "VisualEffectAutoFlowPatchGuard.h"
#include "VisualEffectAutoFlowReports.h"

namespace VisualEffectAutoFlowCascade::ReviewData
{
	static FString Fingerprint(const FString& Text)
	{
		const FTCHARToUTF8 Encoded(*Text, Text.Len());
		return LexToString(FBlake3::HashBuffer(Encoded.Get(), Encoded.Length()));
	}

	static FString Summary(const FJsonObject& Result)
	{
		const FPlan* Measurement = nullptr;
		if (!Result.TryGetObjectField(TEXT("measurement"), Measurement))
		{
			FString Issue;
			return Result.TryGetStringField(TEXT("measurementError"), Issue)
				? TEXT("未取得 CPU 结果。") + Issue : TEXT("未进行 A/B 采样。");
		}
		const auto& Base = (*Measurement)->GetObjectField(TEXT("baseline"));
		const auto& Copy = (*Measurement)->GetObjectField(TEXT("candidate"));
		return FString::Printf(TEXT("LOD 0 · %d 帧 · CPU Tick P95 %.5f → %.5f ms（节省 %+.1f%%）\n")
			TEXT("平均活跃粒子 %.1f → %.1f。未计入渲染与 GPU。"),
			(*Measurement)->GetIntegerField(TEXT("frames")),
			Base->GetObjectField(TEXT("cpuTickMs"))->GetNumberField(TEXT("p95")),
			Copy->GetObjectField(TEXT("cpuTickMs"))->GetNumberField(TEXT("p95")),
			(*Measurement)->GetNumberField(TEXT("savedPercent")),
			Base->GetNumberField(TEXT("meanActiveParticles")), Copy->GetNumberField(TEXT("meanActiveParticles")));
	}

	bool StoreReview(const FString& Id, const FString& PatchFile, const TSharedRef<FJsonObject>& Patch,
		const FJsonObject& Result, FString& Error)
	{
		FString Json;
		auto Evidence = MakeShared<FJsonObject>();
		Evidence->SetStringField(TEXT("reviewId"), Id);
		Evidence->SetStringField(TEXT("summary"), Summary(Result));
		const FPlan* Measurement = nullptr;
		if (Result.TryGetObjectField(TEXT("measurement"), Measurement)) { Evidence->SetObjectField(TEXT("measurement"), *Measurement); }
		if (FJsonSerializer::Serialize(Patch, TJsonWriterFactory<>::Create(&Json)))
		{
			Evidence->SetStringField(TEXT("patchDigest"), Fingerprint(Json));
			// Only a complete review is discoverable by the artist panel.
			const FString Folder = FPaths::GetPath(PatchFile);
			if (VisualEffectAutoFlowReports::WriteJson(Folder / TEXT("evidence.json"), Evidence)
				&& FFileHelper::SaveStringToFile(Json, *PatchFile, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
			{
				return true;
			}
		}
		Error = TEXT("Could not store the Cascade review and its bound patch.");
		return false;
	}

	static FPlan ReadRecord(const FString& File, FString& Text)
	{
		FPlan Row;
		if (IFileManager::Get().FileSize(*File) > 512 * 1024 || IFileManager::Get().IsSymlink(*File)
			|| !FFileHelper::LoadFileToString(Text, *File)
			|| !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Row)) { return nullptr; }
		return Row;
	}

	static FString Destination(const FReview& Review)
	{
		return TEXT("/Game/VisualEffectAutoFlow/Approved/")
			+ FPackageName::ObjectPathToObjectName(Review.System).Left(48) + TEXT("_AF_") + Review.Id.Left(12);
	}

	static FString ObjectPath(const FReview& Review)
	{
		const FString Package = Destination(Review);
		return Package + TEXT(".") + FPackageName::GetLongPackageAssetName(Package);
	}

	static FPlan Snapshot(const FString& File, FReview& Out, FString& Error)
	{
		Out = FReview{};
		Out.Id = FPaths::GetCleanFilename(FPaths::GetPath(File));
		FString Package, Candidate, Text;
		if (!VisualEffectAutoFlowCandidate::Paths(Out.Id, Package, Candidate, Error)) { return nullptr; }
		const FString Folder = FPaths::GetPath(Candidate);
		Out.PatchFile = Folder / TEXT("patch.json");
		if (!FPaths::IsSamePath(File, Out.PatchFile) || IFileManager::Get().IsSymlink(*Out.PatchFile)
			|| IFileManager::Get().FileSize(*Candidate) <= 0)
		{
			Error = TEXT("Select patch.json from a complete local Cascade review.");
			return nullptr;
		}
		auto Plan = ReadPlan(Out.PatchFile, Out.System, Error, &Text);
		if (!Plan) { return nullptr; }
		const auto& Rows = Plan->GetArrayField(TEXT("proposals"));
		if (Rows.Num() != 1) { Error = TEXT("A Cascade review must contain one proposal."); return nullptr; }
		auto Row = Rows[0]->AsObject();
		Out.Proposal = Row->GetStringField(TEXT("id"));
		Out.Reason = Row->GetStringField(TEXT("reason"));
		Out.Check = Row->GetStringField(TEXT("check"));
		FJsonSerializer::Serialize(Row->GetArrayField(TEXT("operations")), TJsonWriterFactory<>::Create(&Out.Operations));

		const FString EvidenceFile = Folder / TEXT("evidence.json");
		const FString PatchDigest = Fingerprint(Text);
		FString EvidenceText, Id, Digest;
		if (IFileManager::Get().FileExists(*EvidenceFile))
		{
			auto Evidence = ReadRecord(EvidenceFile, EvidenceText);
			if (!Evidence || !Evidence->TryGetStringField(TEXT("reviewId"), Id) || Id != Out.Id
				|| !Evidence->TryGetStringField(TEXT("patchDigest"), Digest) || Digest != PatchDigest
				|| !Evidence->TryGetStringField(TEXT("summary"), Out.Measurement))
			{
				Error = TEXT("The review evidence no longer matches the Cascade patch. Generate a fresh review.");
				return nullptr;
			}
		}
		else
		{
			// RC1 patches predate per-review A/B evidence. Always rebuild from the source, never publish the binary.
			Out.Measurement = TEXT("无绑定的 A/B 记录。请核对补丁并预览重建的候选。");
		}
		Out.Fingerprint = Fingerprint(PatchDigest + EvidenceText);
		Out.Status = TEXT("Pending");
		const FString DecisionFile = Folder / TEXT("decision.json");
		if (IFileManager::Get().FileExists(*DecisionFile))
		{
			auto Record = ReadRecord(DecisionFile, Text);
			if (!Record || !Record->TryGetStringField(TEXT("reviewId"), Id) || Id != Out.Id
				|| !Record->TryGetStringField(TEXT("fingerprint"), Digest) || Digest != Out.Fingerprint
				|| !Record->TryGetStringField(TEXT("artist"), Out.Artist)
				|| !Record->TryGetStringField(TEXT("note"), Out.Note)
				|| !Record->TryGetStringField(TEXT("status"), Out.Status)
				|| !Record->TryGetStringField(TEXT("publishedAsset"), Out.PublishedAsset)
				|| !((Out.Status == TEXT("Approved") && Out.PublishedAsset == ObjectPath(Out))
					|| (Out.Status == TEXT("Rejected") && Out.PublishedAsset.IsEmpty())))
			{
				Error = TEXT("Invalid or stale Cascade decision. This review cannot be decided again.");
				return nullptr;
			}
		}
		return Plan;
	}

	static FPlan Verify(const FReview& Review, bool bPending, FString& Error)
	{
		FReview Fresh;
		auto Plan = Snapshot(Review.PatchFile, Fresh, Error);
		if (!Plan) { return nullptr; }
		if (Review.Id != Fresh.Id || Review.Fingerprint != Fresh.Fingerprint || Review.System != Fresh.System
			|| (bPending && (Fresh.Status != TEXT("Pending") || Review.Status != TEXT("Pending"))))
		{
			Error = TEXT("Review changed or already decided. Refresh the Cascade review list.");
			return nullptr;
		}
		return Plan;
	}

	// An artist may inspect a disposable duplicate in Cascade. Neither that editable copy nor a
	// file supplied by the agent is ever used as the source of the published project asset.
	static UParticleSystem* Rebuild(const FPlan& Plan, bool bCandidate, FString& Error)
	{
		const FString Path = Plan->GetStringField(TEXT("system"));
		const FString Revision = Plan->GetStringField(TEXT("baseRevision"));
		TStrongObjectPtr<UParticleSystem> Source(LoadObject<UParticleSystem>(nullptr, *Path));
		if (!Source.IsValid() || Source->GetPathName() != Path) { Error = TEXT("Cascade original not found."); return nullptr; }
		if (!Current(*Source, Revision, Error)) { return nullptr; }
		VisualEffectAutoFlowPatchGuard::FDirtyScope Guard;
		const FString Package = TEXT("/Temp/VisualEffectAutoFlow/") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		auto* Copy = bCandidate
			? Build(*Source, Plan->GetArrayField(TEXT("proposals"))[0]->AsObject()->GetArrayField(TEXT("operations")),
				Package / TEXT("Candidate"), Error)
			: DuplicateObject<UParticleSystem>(Source.Get(), CreatePackage(*(Package / TEXT("Original"))), TEXT("Original"));
		if (!Copy) { if (Error.IsEmpty()) { Error = TEXT("Cannot isolate Cascade preview."); } return nullptr; }
		Copy->ClearFlags(RF_Standalone);
		return Guard.Check(*Source, Error) && Current(*Source, Revision, Error) ? Copy : nullptr;
	}

	static bool Publish(const FReview& Review, UParticleSystem& Rebuilt, const FPlan& Plan,
		const FString& Pending, const FString& Decision, FString& Error)
	{
		const FString PackageName = Destination(Review);
		FString Filename;
		auto& Files = IFileManager::Get();
		if (!FPackageName::IsValidLongPackageName(PackageName)
			|| !FPackageName::TryConvertLongPackageNameToFilename(PackageName, Filename, FPackageName::GetAssetPackageExtension())
			|| !FPaths::IsUnderDirectory(FPaths::ConvertRelativePathToFull(Filename), FPaths::ConvertRelativePathToFull(FPaths::ProjectContentDir()))
			|| FindPackage(nullptr, *PackageName) || FPackageName::DoesPackageExist(PackageName) || Files.FileExists(*Filename))
		{
			Error = TEXT("Cannot publish to a new project package without overwriting existing work: ") + PackageName;
			return false;
		}
		IPlatformFile& Platform = FPlatformFileManager::Get().GetPlatformFile();
		for (FString Path = FPaths::ConvertRelativePathToFull(Filename); !Path.IsEmpty();)
		{
			if (Platform.IsSymlink(*Path) == ESymlinkResult::Symlink)
			{
				Error = TEXT("Cannot publish through a symlink or junction.");
				return false;
			}
			const FString Parent = FPaths::GetPath(Path);
			if (Parent == Path) { break; }
			Path = Parent;
		}

		UPackage* Package = CreatePackage(*PackageName);
		TStrongObjectPtr<UParticleSystem> Output(DuplicateObject<UParticleSystem>(&Rebuilt, Package,
			FName(*FPackageName::GetLongPackageAssetName(PackageName))));
		bool bCommitted = false;
		ON_SCOPE_EXIT
		{
			if (!bCommitted)
			{
				if (Output.IsValid()) { Output->ClearFlags(RF_Standalone | RF_Public); }
				Package->SetDirtyFlag(false);
				Package->Rename(*(TEXT("/Temp/VisualEffectAutoFlow/Failed_") + FGuid::NewGuid().ToString(EGuidFormats::Digits)),
					nullptr, REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty);
			}
		};
		if (!Output.IsValid() || Output->GetPathName() != ObjectPath(Review) || Output->Emitters.Num() != Rebuilt.Emitters.Num())
		{
			Error = TEXT("Could not duplicate the approved Cascade system.");
			return false;
		}
		Output->SetFlags(RF_Public | RF_Standalone | RF_Transactional);
		Output->ClearFlags(RF_Transient);
		FSavePackageArgs Args;
		Args.TopLevelFlags = RF_Public | RF_Standalone;
		if (!Files.MakeDirectory(*FPaths::GetPath(Filename), true) || Files.FileExists(*Filename)
			|| !UPackage::SavePackage(Package, Output.Get(), *Filename, Args))
		{
			Error = TEXT("Could not save the approved Cascade asset: ") + Filename;
			return false;
		}
		// The original and the review must still match after synchronous editor save callbacks.
		auto* Source = FindObject<UParticleSystem>(nullptr, *Review.System);
		if (!Source || !Current(*Source, Plan->GetStringField(TEXT("baseRevision")), Error)
			|| !Verify(Review, true, Error) || Files.FileSize(*Filename) <= 0 || !Files.Move(*Decision, *Pending, false, false, false, true))
		{
			if (Error.IsEmpty()) { Error = TEXT("Could not commit the Cascade decision."); }
			FAssetRegistryModule::AssetDeleted(Output.Get());
			if (!Files.Delete(*Filename)) { Error += TEXT(" Check incomplete output at ") + Filename; }
			return false;
		}
		bCommitted = true;
		FAssetRegistryModule::AssetCreated(Output.Get());
		return true;
	}

	static bool Finalize(const FReview& Review, bool bApprove, const FString& Artist, const FString& Note,
		FString& PublishedAsset, FString& Error)
	{
		PublishedAsset.Reset();
		auto Plan = Verify(Review, true, Error);
		if (!Plan) { return false; }
		if (Note.Len() > 8192) { Error = TEXT("Review note exceeds 8192 characters."); return false; }
		const FString Folder = FPaths::GetPath(Review.PatchFile);
		const FString Decision = Folder / TEXT("decision.json");
		const FString Pending = Folder / TEXT("decision.pending");
		const FString ExpectedAsset = bApprove ? ObjectPath(Review) : FString();
		auto Record = MakeShared<FJsonObject>();
		Record->SetStringField(TEXT("reviewId"), Review.Id);
		Record->SetStringField(TEXT("system"), Review.System);
		Record->SetStringField(TEXT("baseRevision"), Plan->GetStringField(TEXT("baseRevision")));
		Record->SetStringField(TEXT("fingerprint"), Review.Fingerprint);
		Record->SetStringField(TEXT("status"), bApprove ? TEXT("Approved") : TEXT("Rejected"));
		Record->SetStringField(TEXT("artist"), Artist);
		Record->SetStringField(TEXT("note"), Note.TrimStartAndEnd());
		Record->SetStringField(TEXT("decidedUtc"), FDateTime::UtcNow().ToIso8601());
		Record->SetStringField(TEXT("publishedAsset"), ExpectedAsset);
		auto& Files = IFileManager::Get();
		FString Json;
		if (Files.FileExists(*Pending) || !FJsonSerializer::Serialize(Record, TJsonWriterFactory<>::Create(&Json))
			|| !FFileHelper::SaveStringToFile(Json, *Pending, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM,
				&Files, FILEWRITE_NoReplaceExisting))
		{
			Error = TEXT("Review is busy or not writable. Check ") + Pending;
			return false;
		}
		ON_SCOPE_EXIT { if (Files.FileExists(*Pending)) { Files.Delete(*Pending); } };
		if (!Verify(Review, true, Error)) { return false; }
		if (bApprove)
		{
			TStrongObjectPtr<UParticleSystem> Rebuilt(Rebuild(Plan, true, Error));
			if (!Rebuilt.IsValid() || !Publish(Review, *Rebuilt, Plan, Pending, Decision, Error)) { return false; }
			PublishedAsset = ExpectedAsset;
		}
		else if (!Files.Move(*Decision, *Pending, false, false, false, true))
		{
			Error = TEXT("Could not record the Cascade rejection.");
			return false;
		}
		return true;
	}

	static bool Interactive(FString& Error)
	{
		if (IsInGameThread() && GEditor && !GEditor->PlayWorld && !IsRunningCommandlet() && !FApp::IsUnattended()
			&& !GIsRunningUnattendedScript && !FParse::Param(FCommandLine::Get(), TEXT("AutoFlowBatch"))) { return true; }
		Error = TEXT("Cascade review requires an interactive editor outside PIE.");
		return false;
	}
}

namespace VisualEffectAutoFlowCascade
{
	bool LoadReview(const FString& PatchFile, FReview& Out, FString& Error)
	{
		return ReviewData::Snapshot(PatchFile, Out, Error).IsValid();
	}

	bool OpenPreview(const FReview& Review, bool bCandidate, FString& Error)
	{
		if (!ReviewData::Interactive(Error)) { return false; }
		auto Plan = ReviewData::Verify(Review, false, Error);
		if (!Plan) { return false; }
		TStrongObjectPtr<UParticleSystem> Copy(ReviewData::Rebuild(Plan, bCandidate, Error));
		if (!Copy.IsValid()) { return false; }
		Copy->SetFlags(RF_Transient);
		auto* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
		if (!Editors || !Editors->OpenEditorForAsset(Copy.Get()))
		{
			Error = TEXT("Unable to open the temporary Cascade preview.");
			return false;
		}
		return true;
	}

	bool Decide(const FReview& Review, bool bApprove, const FString& Note, FString& PublishedAsset, FString& Error)
	{
		PublishedAsset.Reset();
		return ReviewData::Interactive(Error) && ReviewData::Finalize(Review, bApprove,
			FPlatformProcess::UserName(), Note, PublishedAsset, Error);
	}
}

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVisualEffectAutoFlowCascadeReviewTest, "VisualEffectAutoFlow.Cascade.ArtistReview",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVisualEffectAutoFlowCascadeReviewTest::RunTest(const FString& Parameters)
{
	using namespace VisualEffectAutoFlowCascade;
	using namespace VisualEffectAutoFlowCascade::ReviewData;
	if (!FParse::Param(FCommandLine::Get(), TEXT("AutoFlowCascadeReviewPilot")))
	{
		AddInfo(TEXT("Requires -AutoFlowCascadeReviewPilot in a disposable editor project."));
		return true;
	}

	// Only generate new test reviews for the fixed engine fixture. Never consume a user-supplied review ID.
	const FString Path = TEXT("/Engine/Tutorial/SubEditors/TutorialAssets/TutorialParticleSystem.TutorialParticleSystem");
	TStrongObjectPtr<UParticleSystem> Source(LoadObject<UParticleSystem>(nullptr, *Path));
	FString Revision, Error, Asset;
	if (!Source.IsValid() || !VisualEffectAutoFlowPatchGuard::CaptureSaved(*Source, {}, Revision, Error))
	{
		AddError(TEXT("Missing clean Cascade test fixture. ") + Error);
		return false;
	}
	auto Step = MakeShared<FJsonObject>();
	Step->SetStringField(TEXT("op"), TEXT("ScaleSpawnRate"));
	Step->SetNumberField(TEXT("emitterIndex"), 0);
	Step->SetNumberField(TEXT("lodIndex"), 0);
	Step->SetNumberField(TEXT("value"), 0.7);
	auto Row = MakeShared<FJsonObject>();
	Row->SetStringField(TEXT("id"), TEXT("AutomationRate70"));
	Row->SetStringField(TEXT("reason"), TEXT("Exercise the isolated Cascade review lifecycle."));
	Row->SetStringField(TEXT("check"), TEXT("Test only. Not an artist evaluation."));
	Row->SetArrayField(TEXT("operations"), {MakeShared<FJsonValueObject>(Step)});
	auto Proposal = MakeShared<FJsonValueObject>(Row);
	auto Plan = MakeShared<FJsonObject>();
	Plan->SetNumberField(TEXT("schemaVersion"), 1);
	Plan->SetStringField(TEXT("backend"), TEXT("Cascade"));
	Plan->SetStringField(TEXT("system"), Path);
	Plan->SetStringField(TEXT("baseRevision"), Revision);
	Plan->SetArrayField(TEXT("proposals"), {Proposal});
	for (bool bApprove : {false, true})
	{
		FJsonObject Result;
		FReview Review, Stored;
		if (!Execute(*Source, Plan, Proposal, TEXT("Generate"), 300, Result, Error)
			|| !LoadReview(Result.GetStringField(TEXT("patchFile")), Review, Error))
		{
			AddError(TEXT("Failed to build Cascade review. ") + Error);
			return false;
		}
		TestEqual(TEXT("Awaiting artist"), Review.Status, FString(TEXT("Pending")));
		if (FApp::IsUnattended())
		{
			TestFalse(TEXT("Unattended approval blocked"), Decide(Review, true, TEXT(""), Asset, Error));
		}
		FReview Stale = Review;
		Stale.Fingerprint.Reset();
		TestFalse(TEXT("A stale snapshot cannot publish"), Finalize(Stale, true, TEXT("Automation"), TEXT(""), Asset, Error));
		if (!Finalize(Review, bApprove, TEXT("Automation"), TEXT("Test only"), Asset, Error)
			|| !LoadReview(Review.PatchFile, Stored, Error))
		{
			AddError(TEXT("Cascade review failed. ") + Error);
			return false;
		}
		TestEqual(TEXT("Decision persisted"), Stored.Status, FString(bApprove ? TEXT("Approved") : TEXT("Rejected")));
		TestEqual(TEXT("Artist note persisted"), Stored.Note, FString(TEXT("Test only")));
		TestEqual(TEXT("Output matches decision"), Stored.PublishedAsset, Asset);
		const FString Package = Destination(Review);
		FString Filename;
		FPackageName::TryConvertLongPackageNameToFilename(Package, Filename, FPackageName::GetAssetPackageExtension());
		TestEqual(TEXT("Only approvals saved to Content"), IFileManager::Get().FileSize(*Filename) > 0, bApprove);
		if (bApprove)
		{
			auto* Output = LoadObject<UParticleSystem>(nullptr, *Asset);
			TestTrue(TEXT("Independent saved particle system"), Output && Output != Source.Get()
				&& Output->GetPackage()->GetName() == Package && !Output->GetPackage()->IsDirty());
			AddInfo(TEXT("Test-only Cascade publication ") + Asset);
		}
		TestFalse(TEXT("Decision cannot be replaced"), Finalize(Review, true, TEXT("Automation"), TEXT(""), Asset, Error));
		TestTrue(TEXT("Source unchanged"), Current(*Source, Revision, Error));
	}
	return true;
}
#endif
