#include "VisualEffectAutoFlowToolset_Patches.h"
#include "VisualEffectAutoFlowCascadeArtist.h"

#include "DesktopPlatformModule.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "IDesktopPlatform.h"
#include "Misc/FileHelper.h"
#include "Misc/MessageDialog.h"
#include "Misc/PackageName.h"
#include "VisualEffectAutoFlowEvaluation.h"
#include "VisualEffectAutoFlowPatch.h"
#include "VisualEffectAutoFlowPatchGuard.h"
#include "VisualEffectAutoFlowPatchList.h"
#include "VisualEffectAutoFlowReviewPanel.h"
#include "VisualEffectAutoFlowAnalysisPanel.h"
#include "VisualEffectAutoFlowStatic.h"
#include "VisualEffectAutoFlowReviewStore.h"
#include "VisualEffectAutoFlowHlsl.h"
#include "VisualEffectAutoFlowReports.h"
#include "VisualEffectAutoFlowToolset_Compiled.h"
#include "NiagaraSystem.h"
#include "ScopedTransaction.h"
#include "Serialization/JsonSerializer.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/AssetEditorToolkitMenuContext.h"
#include "ToolMenus.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/Package.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(VisualEffectAutoFlowToolset_Patches)

#define LOCTEXT_NAMESPACE "VisualEffectAutoFlowPatches"

namespace VisualEffectAutoFlowReview
{
	struct FReview
	{
		TStrongObjectPtr<UNiagaraSystem> Source;
		TStrongObjectPtr<UNiagaraSystem> Candidate;
		FVisualEffectAutoFlowPreview Preview;
		FString Patch;
		FString Receipt;
		VisualEffectAutoFlowPatchGuard::FDirtyScope Guard;
	};

	// Never take an approval flag or a modified receipt from an AI caller. The editor retains
	// the exact input bytes until another successful preview supersedes the current one.
	static TSharedPtr<FReview> Pending;
	static bool bBusy = false;

	static void Notify(const FString& Text)
	{
		FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Text), LOCTEXT("Notice", "Visual Effect AutoFlow"));
	}

	static void SetFiles(FVisualEffectAutoFlowPreview& Preview)
	{
		const FString Folder = VisualEffectAutoFlowReviewStore::Directory(Preview.ReviewId);
		Preview.ReportFile = Folder / TEXT("review.json");
		Preview.PatchFile = Folder / TEXT("patch.json");
		Preview.CandidateFile = Folder / TEXT("Candidate.uasset");
	}

	static UVisualEffectAutoFlowAsyncPreview* Start(UNiagaraSystem* System, const FString& PatchJson, bool bFromMenu, const FString& Parent = {}, const FString& Changes = {})
	{
		auto* Result = NewObject<UVisualEffectAutoFlowAsyncPreview>();
		auto Reject = [Result, bFromMenu](const FString& Reason)
		{
			Result->SetError(Reason);
			if (bFromMenu) { Notify(Reason); }
			return Result;
		};
		if (bBusy || UVisualEffectAutoFlowToolset_Patches::IsComparing() || !System || PatchJson.IsEmpty() || PatchJson.Len() > 256 * 1024)
		{
			return Reject(TEXT("Expected an idle preview service, a system and a nonempty patch of at most 256K characters."));
		}
		// A failed retry must not accidentally leave another candidate selected for Apply.
		Pending.Reset();
		const auto Baseline = UVisualEffectAutoFlowToolset_Compiled::EvaluateCompilation(*System);
		if (!Baseline.bReady) { return Reject(TEXT("Baseline compilation: ") + Baseline.Readiness + TEXT(". ") + FString::Join(Baseline.Diagnostics, TEXT(" "))); }
		const TSharedRef<FReview> Job = MakeShared<FReview>();
		Job->Source.Reset(System);
		Job->Preview.ParentReviewId = Parent;
		FString Failure;
		Job->Candidate.Reset(FVisualEffectAutoFlowPatch::DryRun(System, PatchJson, Job->Receipt, Failure));
		if (!Job->Candidate.IsValid()) { return Reject(Failure); }
		bBusy = true;
		Job->Preview.SourcePath = System->GetPathName();
		Job->Preview.CandidatePath = Job->Candidate->GetPathName();
		Job->Preview.ReviewId = FGuid::NewGuid().ToString(EGuidFormats::Digits);
		SetFiles(Job->Preview);
		Job->Candidate->RequestCompile(false);
		UVisualEffectAutoFlowToolset_Compiled::RunWhenCompileComplete(Job->Candidate.Get(),
			[Job, Keep = TStrongObjectPtr<UVisualEffectAutoFlowAsyncPreview>(Result), bFromMenu, Changes](UNiagaraSystem* Live, const FString& WaitError)
		{
			FString Issue = WaitError;
			FVisualEffectAutoFlowPreview& Preview = Job->Preview;
			if (Issue.IsEmpty() && Live && Job->Source.IsValid())
			{
				if (Job->Guard.Check(*Job->Source, Issue))
				{
					VisualEffectAutoFlowReviewStore::Publish(*Job->Source, *Live, Job->Receipt, Preview.ReviewId, Job->Patch, Preview.Summary, Issue, Preview.ParentReviewId, Changes);
				}
			}
			else if (Issue.IsEmpty()) { Issue = TEXT("Preview source is no longer available."); }
			bBusy = false;
			if (!Issue.IsEmpty())
			{
				Keep->SetError(Issue);
				if (bFromMenu) { Notify(Issue); }
				return;
			}
			Pending = Job;
			Keep->SetValue(Preview);
			if (bFromMenu) { Notify(Preview.Summary + TEXT("\n") + Preview.ReportFile); }
		});
		return Result;
	}

	static bool Edit(UNiagaraSystem* System, const FString& Json, const FString& Action, const FString& Id,
		const FString& Operation, FVisualEffectAutoFlowPatchListResult& Out, FString& Error)
	{
		if (!IsValid(System)) { Error = TEXT("invalid_asset: choose a saved System."); return false; }
		FString Draft = Json;
		if (Draft.IsEmpty())
		{
			const auto Root = MakeShared<FJsonObject>();
			Root->SetNumberField(TEXT("schema"), 1);
			Root->SetStringField(TEXT("asset"), System->GetPathName());
			Root->SetStringField(TEXT("baseRevision"), FVisualEffectAutoFlowPatch::GetBaseRevision(System));
			Root->SetArrayField(TEXT("operations"), {});
			FJsonSerializer::Serialize(Root, TJsonWriterFactory<>::Create(&Draft));
		}
		FString Bound, Edited;
		if (!FVisualEffectAutoFlowPatch::Bind(*System, Draft, Bound, Error, true)
			|| !VisualEffectAutoFlowPatchList::Edit(Bound, Action, Id, Operation, Edited, Out.ChangesJson, Error)
			|| !FVisualEffectAutoFlowPatch::Bind(*System, Edited, Out.PatchJson, Error, true))
		{
			Out = {};
			return false;
		}
		return true;
	}

	static UVisualEffectAutoFlowAsyncPreview* Revise(UNiagaraSystem* System, const FString& ReviewId, const FString& Action,
		const FString& Id, const FString& Operation, bool bMenu)
	{
		FString Parent, Issue;
		FVisualEffectAutoFlowPatchListResult Draft;
		if (!VisualEffectAutoFlowReviewStore::Read(ReviewId, Parent, Issue) || !Edit(System, Parent, Action, Id, Operation, Draft, Issue))
		{
			auto* Failure = NewObject<UVisualEffectAutoFlowAsyncPreview>();
			Failure->SetError(Issue);
			if (bMenu) { Notify(Issue); }
			return Failure;
		}
		return Start(System, Draft.PatchJson, bMenu, ReviewId, Draft.ChangesJson);
	}

	static UNiagaraSystem* ResolveReview(const FString& ReviewId)
	{
		if (bBusy || UVisualEffectAutoFlowToolset_Patches::IsComparing() || !GEditor || GEditor->PlayWorld) { Notify(TEXT("Finish preview or PIE first.")); return nullptr; }
		FString Patch, Issue, Path;
		TSharedPtr<FJsonObject> Root;
		if (!VisualEffectAutoFlowReviewStore::Read(ReviewId, Patch, Issue) || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Patch), Root)
			|| !Root || !Root->TryGetStringField(TEXT("asset"), Path) || !Path.StartsWith(TEXT("/Game/")) || !FPackageName::IsValidObjectPath(Path))
		{
			Notify(Issue.IsEmpty() ? TEXT("Invalid review or System path.") : Issue);
			return nullptr;
		}
		auto* System = LoadObject<UNiagaraSystem>(nullptr, *Path);
		if (!System) { Notify(TEXT("Cannot load ") + Path); return nullptr; }
		VisualEffectAutoFlowReports::FinishCompilation(*System);
		return System;
	}

	static void LoadPatch()
	{
		IDesktopPlatform* Desktop = FDesktopPlatformModule::Get();
		if (!Desktop || bBusy) { return; }
		TArray<FString> Files;
		if (!Desktop->OpenFileDialog(nullptr, TEXT("Preview Visual Effect AutoFlow patch"), VisualEffectAutoFlowReports::ReportRoot(),
			FString(), TEXT("JSON patch (*.json)|*.json"), EFileDialogFlags::None, Files) || Files.IsEmpty()) { return; }
		FString Json, Path;
		TSharedPtr<FJsonObject> Payload;
		if (IFileManager::Get().FileSize(*Files[0]) > 256 * 1024 || !FFileHelper::LoadFileToString(Json, *Files[0])
			|| !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Payload) || !Payload
			|| !Payload->TryGetStringField(TEXT("asset"), Path) || !Path.StartsWith(TEXT("/Game/")) || !FPackageName::IsValidObjectPath(Path))
		{
			Notify(TEXT("Select a schema 1 patch with a valid /Game/ System object path."));
			return;
		}
		auto* System = LoadObject<UNiagaraSystem>(nullptr, *Path);
		if (!System) { Notify(TEXT("Could not load ") + Path); return; }
		VisualEffectAutoFlowReports::FinishCompilation(*System);
		Start(System, Json, true);
	}

	static void OpenAnalysis(const FToolMenuContext& Context)
	{
		// System and standalone emitter editors share the Niagara toolkit.
		if (const auto* EditorContext = Context.FindContext<UAssetEditorToolkitMenuContext>())
		{
			for (UObject* Object : EditorContext->GetEditingObjects())
			{
				if (auto* System = Cast<UNiagaraSystem>(Object))
				{
					VisualEffectAutoFlowAnalysisPanel::Open(System);
					return;
				}
			}
		}
		VisualEffectAutoFlowAnalysisPanel::Open(nullptr);
	}

	static void OpenPreview()
	{
		if (!Pending || !GEditor) { return; }
		auto* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
		Editors->OpenEditorForAsset(Pending->Source.Get());
		Editors->OpenEditorForAsset(Pending->Candidate.Get());
	}

	static const FTransaction* LastUndo()
	{
		UTransactor* Buffer = GEditor->Trans;
		const int32 Index = Buffer->GetQueueLength() - Buffer->GetUndoCount() - 1;
		return Index >= 0 ? Buffer->GetTransaction(Index) : nullptr;
	}

	static void Apply()
	{
		const TSharedPtr<FReview> Job = Pending;
		if (!Job || bBusy || UVisualEffectAutoFlowToolset_Patches::IsComparing() || !GEditor || GEditor->PlayWorld || !GEditor->Trans || GEditor->IsTransactionActive()) { return; }
		TGuardValue<bool> Guard(bBusy, true);
		const FVisualEffectAutoFlowPreview& Preview = Job->Preview;
		const FString Details = Job->Patch.Contains(TEXT("\"niagaraGraph\""))
			? TEXT("Inspect the graph actions in patch.json. The entire Niagara proposal will be applied as one undoable change. Original material bindings are retained.\n") + Job->Patch
			: Job->Patch.Contains(TEXT("\"OptimizeHlsl\""))
			? TEXT("Review before.hlsl and candidate.hlsl. This call will use a local scratch copy. All original material bindings are retained. Material experiments cannot be applied.")
			: Job->Patch;
		const FString Prompt = FString::Printf(TEXT("Apply the reviewed patch to %s?\n\n%s\n%s\n\n%s\n\nConfirm visual and performance review first. Only the listed patch is replayed. Preview edits are ignored. The original will remain unsaved."),
			*Preview.SourcePath, *Preview.Summary, *Preview.ReportFile, *Details);
		if (FMessageDialog::Open(EAppMsgType::YesNo, EAppReturnType::No, FText::FromString(Prompt),
			LOCTEXT("ApplyTitle", "Apply Visual Effect AutoFlow patch")) != EAppReturnType::Yes) { return; }
		if (Pending != Job || GEditor->PlayWorld || GEditor->IsTransactionActive() || !Job->Source.IsValid())
		{
			Notify(TEXT("Review context changed. Preview the patch again."));
			return;
		}
		UNiagaraSystem* Source = Job->Source.Get();
		FString Stored, Reason;
		if (!VisualEffectAutoFlowReviewStore::Read(Preview.ReviewId, Stored, Reason) || !Stored.Equals(Job->Patch, ESearchCase::CaseSensitive)
			|| !Job->Candidate.IsValid() || (Job->Candidate->IsAsset() && Job->Candidate->GetPackage()->IsDirty())
			|| !FVisualEffectAutoFlowPatch::Verify(*Job->Candidate, Job->Patch, Reason))
		{
			Notify(Reason.IsEmpty() ? TEXT("Review changed. Preview the original patch again.") : Reason);
			return;
		}
		const FText Title = FText::FromString(TEXT("Visual Effect AutoFlow ") + Preview.ReviewId);
		FString Issue;
		bool bApplied = false;
		{
			FScopedTransaction Transaction(TEXT("VisualEffectAutoFlow"), Title, Source);
			if (!Transaction.IsOutstanding()) { Notify(TEXT("Undo is unavailable. No edits made.")); return; }
			bApplied = FVisualEffectAutoFlowPatch::Replay(Source, Job->Patch, Issue);
			if (bApplied)
			{
				Source->RequestCompile(false);
				VisualEffectAutoFlowReports::FinishCompilation(*Source);
				TArray<FString> Issues;
				bApplied = VisualEffectAutoFlowReports::Validate(*Source, Issues, Issue) && FVisualEffectAutoFlowPatch::Verify(*Source, Job->Patch, Issue);
			}
		}
		Pending.Reset();
		if (!bApplied)
		{
			// A precondition failure may create no transaction. Never undo the user's prior edit.
			const FTransaction* Undo = LastUndo();
			if (Undo && Undo->GetTitle().EqualTo(Title) && Undo->GetPrimaryObject() == Source)
			{
				Issue += GEditor->UndoTransaction(false) ? TEXT("\nThe failed transaction was undone.") : TEXT("\nUndo failed. Do not save. Reload the original.");
			}
			Notify(Issue);
			return;
		}
		Notify(TEXT("Applied as one undoable edit. Inspect the original, then save it manually.\n") + Preview.SourcePath);
	}
}

FVisualEffectAutoFlowPatchListResult UVisualEffectAutoFlowToolset_Patches::EditPatchList(UNiagaraSystem* System, const FString& PatchJson,
	const FString& Action, const FString& StepId, const FString& OperationJson)
{
	FVisualEffectAutoFlowPatchListResult Draft;
	FString Issue;
	if (!VisualEffectAutoFlowReview::Edit(System, PatchJson, Action, StepId, OperationJson, Draft, Issue)) { Error(Issue); }
	return Draft;
}

FString UVisualEffectAutoFlowToolset_Patches::ListPatchCandidates(UNiagaraSystem* System)
{
	if (!ValidateSystem(System)) { return {}; }
	TArray<TSharedPtr<FJsonValue>> Rows;
	for (const auto& Row : VisualEffectAutoFlowReviewStore::List(System->GetPathName())) { Rows.Add(MakeShared<FJsonValueObject>(Row)); }
	FString Json;
	FJsonSerializer::Serialize(Rows, TJsonWriterFactory<>::Create(&Json));
	return Json;
}

FString UVisualEffectAutoFlowToolset_Patches::GetCandidatePatch(UNiagaraSystem* System, const FString& ReviewId)
{
	FString Issue, Patch;
	if (!ValidateSystem(System)) { return {}; }
	if (!VisualEffectAutoFlowReviewStore::Read(ReviewId, Patch, Issue)) { Error(Issue); return {}; }
	TSharedPtr<FJsonObject> Root;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Patch), Root) || !Root || Root->GetStringField(TEXT("asset")) != System->GetPathName())
	{
		Error(TEXT("Review belongs to another System."));
		return {};
	}
	return Patch;
}

UVisualEffectAutoFlowAsyncPreview* UVisualEffectAutoFlowToolset_Patches::ReviseCandidate(UNiagaraSystem* System, const FString& ReviewId,
	const FString& Action, const FString& StepId, const FString& OperationJson)
{
	return VisualEffectAutoFlowReview::Revise(System, ReviewId, Action, StepId, OperationJson, false);
}

void UVisualEffectAutoFlowToolset_Patches::ReviseFromPanel(const FString& ReviewId, const FString& Action, const FString& StepId, const FString& OperationJson)
{
	if (auto* System = VisualEffectAutoFlowReview::ResolveReview(ReviewId))
	{
		VisualEffectAutoFlowReview::Revise(System, ReviewId, Action, StepId, OperationJson, true);
	}
}

bool UVisualEffectAutoFlowToolset_Patches::IsPreviewBusy()
{
	return VisualEffectAutoFlowReview::bBusy;
}

void UVisualEffectAutoFlowToolset_Patches::EvaluateFromPanel(const FString& ReviewId)
{
	if (auto* Source = VisualEffectAutoFlowReview::ResolveReview(ReviewId))
	{
		VisualEffectAutoFlowEvaluation::Start(Source, ReviewId, 300, false, true);
	}
}

void UVisualEffectAutoFlowToolset_Patches::OpenStoredReview(const FString& ReviewId)
{
	using namespace VisualEffectAutoFlowReview;
	auto* Source = ResolveReview(ReviewId);
	if (!Source) { return; }
	TGuardValue<bool> Guard(bBusy, true);
	Pending.Reset();
	const auto Job = MakeShared<FReview>();
	Job->Source.Reset(Source);
	FString Issue;
	Job->Candidate.Reset(VisualEffectAutoFlowReviewStore::Restore(*Source, ReviewId, Job->Patch, Job->Receipt, Issue));
	if (!Job->Candidate.IsValid()) { Notify(Issue); return; }
	Job->Preview.ReviewId = ReviewId;
	Job->Preview.SourcePath = Source->GetPathName();
	Job->Preview.CandidatePath = Job->Candidate->GetPathName();
	SetFiles(Job->Preview);
	for (const auto& Row : VisualEffectAutoFlowReviewStore::List(Source->GetPathName()))
	{
		if (Row->GetStringField(TEXT("reviewId")) == ReviewId)
		{
			Job->Preview.Summary = Row->GetStringField(TEXT("summary"));
			Job->Preview.ParentReviewId = Row->GetStringField(TEXT("parentReviewId"));
			break;
		}
	}
	Pending = Job;
	OpenPreview();
}

FString UVisualEffectAutoFlowToolset_Patches::DescribePatchTargets(UNiagaraSystem* System)
{
	FString Json, Issue;
	if (!FVisualEffectAutoFlowPatch::Describe(System, Json, Issue)) { Error(Issue); }
	return Json;
}

FString UVisualEffectAutoFlowToolset_Patches::AnalyzeSystemHlsl(UNiagaraSystem* System, bool bIncludeCustomSource)
{
	FString Json, Issue;
	const auto Report = VisualEffectAutoFlowStatic::Run(System, Issue, bIncludeCustomSource);
	if (!Report) { Error(Issue); return {}; }
	FJsonSerializer::Serialize(Report.ToSharedRef(), TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Json));
	return Json;
}

FString UVisualEffectAutoFlowToolset_Patches::AnalyzeHlsl(const FString& Hlsl, const FString& Baseline)
{
	FString Json;
	const auto Analysis = VisualEffectAutoFlowStatic::Compare(Hlsl, Baseline);
	FJsonSerializer::Serialize(Analysis, TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Json));
	return Json;
}

FString UVisualEffectAutoFlowToolset_Patches::GetHlslOptimizationTargets(UNiagaraSystem* System, const FString& TargetId)
{
	FString Json, Issue;
	if (!VisualEffectAutoFlowHlsl::Describe(System, TargetId, Json, Issue)) { Error(Issue); }
	return Json;
}

UVisualEffectAutoFlowAsyncPreview* UVisualEffectAutoFlowToolset_Patches::OptimizeModuleHlsl(UNiagaraSystem* System, const FString& TargetId, const FString& OptimizedHlsl, const FString& Reason)
{
	FString Json, Issue;
	if (!VisualEffectAutoFlowHlsl::MakePatch(System, TargetId, OptimizedHlsl, Reason, Json, Issue))
	{
		auto* Result = NewObject<UVisualEffectAutoFlowAsyncPreview>();
		Result->SetError(Issue);
		return Result;
	}
	return DryRunPatch(System, Json);
}

UVisualEffectAutoFlowAsyncPreview* UVisualEffectAutoFlowToolset_Patches::ProposeHlslAlgorithm(UNiagaraSystem* System,
	const FString& TargetId, const FString& Hlsl, const FString& Reason, const FString& AcceptanceCheck)
{
	FString Json, Issue;
	if (!VisualEffectAutoFlowHlsl::MakePatch(System, TargetId, Hlsl, Reason, Json, Issue, &AcceptanceCheck))
	{
		auto* Result = NewObject<UVisualEffectAutoFlowAsyncPreview>();
		Result->SetError(Issue);
		return Result;
	}
	return DryRunPatch(System, Json);
}

UNiagaraSystem* UVisualEffectAutoFlowToolset_Patches::FindReviewedCandidate(UNiagaraSystem* Source, const FString& ReviewId, FString& ReportPath, FString* Receipt)
{
	const auto& Job = VisualEffectAutoFlowReview::Pending;
	if (!Job || Job->Source.Get() != Source || Job->Preview.ReviewId != ReviewId || VisualEffectAutoFlowReview::bBusy) { return nullptr; }
	ReportPath = Job->Preview.ReportFile;
	if (Receipt) { *Receipt = Job->Receipt; }
	return Job->Candidate.Get();
}

UVisualEffectAutoFlowAsyncPreview* UVisualEffectAutoFlowToolset_Patches::DryRunPatch(UNiagaraSystem* System, const FString& PatchJson)
{
	return VisualEffectAutoFlowReview::Start(System, PatchJson, false);
}

void UVisualEffectAutoFlowToolset_Patches::ClearReview()
{
	VisualEffectAutoFlowReview::Pending.Reset();
}

void UVisualEffectAutoFlowToolset_Patches::RegisterReviewMenus()
{
	using namespace VisualEffectAutoFlowReview;
	const FToolMenuOwner MenuOwner(UVisualEffectAutoFlowToolset_Patches::StaticClass());
	FToolMenuOwnerScoped Owner(MenuOwner);
	const auto AddAutoFlowMenu = [MenuOwner](FName ToolsMenu) -> FToolMenuSection&
	{
		return UToolMenus::Get()->ExtendMenu(ToolsMenu)
			->AddSubMenu(MenuOwner, "VisualEffectAutoFlow", "VisualEffectAutoFlow", LOCTEXT("Section", "Visual Effect AutoFlow"))
			->AddSection("Actions");
	};

	auto& Menu = AddAutoFlowMenu("AssetEditor.Niagara.MainMenu.Tools");
	const FCanExecuteAction Ready = FCanExecuteAction::CreateLambda([] { return Pending.IsValid() && !bBusy && !IsComparing() && GEditor && !GEditor->PlayWorld; });
	Menu.AddMenuEntry("NAFStatic", LOCTEXT("StaticAnalysis", "Static analysis..."), LOCTEXT("StaticTip", "Inspect Niagara audit findings and HLSL hotspots without running a preview."), FSlateIcon(),
		FToolUIAction(FToolMenuExecuteAction::CreateStatic(&OpenAnalysis)));
	Menu.AddMenuEntry("NAFReviews", LOCTEXT("Reviews", "Patch lists and candidates..."), LOCTEXT("ReviewsTip", "Inspect saved candidates, reopen, reorder or remove steps."), FSlateIcon(),
		FUIAction(FExecuteAction::CreateStatic(&VisualEffectAutoFlowReviewPanel::Open)));
	Menu.AddMenuEntry("NAFLoad", LOCTEXT("Load", "Preview Niagara patch file..."), LOCTEXT("LoadTip", "Validate a JSON patch on a transient copy."), FSlateIcon(),
		FUIAction(FExecuteAction::CreateStatic(&LoadPatch)));
	Menu.AddMenuEntry("NAFPreview", LOCTEXT("Preview", "Open original and candidate"), LOCTEXT("PreviewTip", "Compare the last successful preview in Niagara."), FSlateIcon(),
		FUIAction(FExecuteAction::CreateStatic(&OpenPreview), Ready));
	Menu.AddMenuEntry("NAFApply", LOCTEXT("Apply", "Review and apply Niagara patch..."), LOCTEXT("ApplyTip", "Inspect the patch before applying an unsaved edit."), FSlateIcon(),
		FUIAction(FExecuteAction::CreateStatic(&Apply), Ready));
	Menu.AddMenuEntry("NAFDiscard", LOCTEXT("Discard", "Discard Niagara patch"), LOCTEXT("DiscardTip", "Forget the current preview without changing the original."), FSlateIcon(),
		FUIAction(FExecuteAction::CreateStatic(&ClearReview), Ready));

	auto& CascadeMenu = AddAutoFlowMenu("AssetEditor.Cascade.MainMenu.Tools");
	CascadeMenu.AddMenuEntry("VAFCascadeReviews", LOCTEXT("CascadeReviews", "Review Cascade candidates..."),
		LOCTEXT("CascadeReviewsTip", "Compare original and candidate previews, inspect measurements, and approve or reject a separate asset."), FSlateIcon(),
		FUIAction(FExecuteAction::CreateStatic(&VisualEffectAutoFlowCascadeArtist::Open)));
}

#undef LOCTEXT_NAMESPACE
