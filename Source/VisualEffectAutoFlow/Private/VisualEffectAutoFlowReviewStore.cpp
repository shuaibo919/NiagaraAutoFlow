#include "VisualEffectAutoFlowReviewStore.h"

#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/SecureHash.h"
#include "VisualEffectAutoFlowCandidate.h"
#include "VisualEffectAutoFlowPatch.h"
#include "VisualEffectAutoFlowPatchGuard.h"
#include "VisualEffectAutoFlowPatchList.h"
#include "VisualEffectAutoFlowReports.h"
#include "NiagaraSystem.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/StrongObjectPtr.h"

namespace VisualEffectAutoFlowReviewStore
{
	static bool ValidId(const FString& Id)
	{
		FGuid Guid;
		return Id.Len() == 32 && FGuid::ParseExact(Id, EGuidFormats::Digits, Guid) && Guid.IsValid();
	}

	FString Directory(const FString& ReviewId)
	{
		return ValidId(ReviewId) ? VisualEffectAutoFlowReports::ReportRoot() / TEXT("Reviews") / ReviewId : FString();
	}

	static FString Digest(const FString& Filename)
	{
		if (IFileManager::Get().FileSize(*Filename) <= 0) { return {}; }
		const auto Hash = FMD5Hash::HashFile(*Filename);
		return Hash.IsValid() ? LexToString(Hash) : FString();
	}

	static TSharedPtr<FJsonObject> ReadJson(const FString& Filename)
	{
		FString Json;
		TSharedPtr<FJsonObject> Result;
		if (!FFileHelper::LoadFileToString(Json, *Filename)
			|| !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Result)) { return {}; }
		return Result;
	}

	static TSharedPtr<FJsonObject> Index(const FString& Id)
	{
		if (!ValidId(Id)) { return {}; }
		auto Row = ReadJson(Directory(Id) / TEXT("index.json"));
		FString Value;
		if (!Row || !Row->TryGetStringField(TEXT("reviewId"), Value) || Value != Id || !Row->HasTypedField<EJson::Number>(TEXT("stepCount"))) { return {}; }
		for (const TCHAR* Key : { TEXT("asset"), TEXT("createdUtc"), TEXT("summary"), TEXT("parentReviewId"), TEXT("patchDigest"), TEXT("reviewDigest"), TEXT("candidateDigest") })
		{
			if (!Row->HasTypedField<EJson::String>(Key)) { return {}; }
		}
		return Row;
	}

	TArray<TSharedPtr<FJsonObject>> List(const FString& SourcePath)
	{
		TArray<FString> Ids;
		const FString Root = VisualEffectAutoFlowReports::ReportRoot() / TEXT("Reviews");
		IFileManager::Get().FindFiles(Ids, *(Root / TEXT("*")), false, true);
		TArray<TSharedPtr<FJsonObject>> Rows;
		for (const FString& Id : Ids)
		{
			const auto Row = Index(Id);
			if (Row && (SourcePath.IsEmpty() || Row->GetStringField(TEXT("asset")) == SourcePath)) { Rows.Add(Row); }
		}
		Rows.Sort([](const TSharedPtr<FJsonObject>& A, const TSharedPtr<FJsonObject>& B)
		{
			return A->GetStringField(TEXT("createdUtc")) > B->GetStringField(TEXT("createdUtc"));
		});
		return Rows;
	}

	bool Read(const FString& ReviewId, FString& OutPatch, FString& Error)
	{
		OutPatch.Reset();
		const auto Row = Index(ReviewId);
		if (!Row) { Error = TEXT("unknown_review: expected an existing completed review ID."); return false; }
		const FString File = Directory(ReviewId) / TEXT("patch.json");
		if (Row->HasField(TEXT("materialDigest")))
		{
			Error = TEXT("Legacy material candidate is read-only. Generate a new Niagara-only review.");
			return false;
		}
		if (Row->GetStringField(TEXT("patchDigest")).IsEmpty() || Digest(File) != Row->GetStringField(TEXT("patchDigest"))
			|| !FFileHelper::LoadFileToString(OutPatch, *File))
		{
			Error = TEXT("conflict: stored patch missing or changed. Rebuild from a clean baseline.");
			return false;
		}
		FString Canonical;
		return VisualEffectAutoFlowPatchList::ValidateForRun(OutPatch, Canonical, Error);
	}

	TArray<TSharedPtr<FJsonValue>> StepResults(const FString& ReviewId)
	{
		const auto Row = Index(ReviewId);
		if (!Row) { return {}; }
		const FString File = Directory(ReviewId) / TEXT("review.json");
		if (Digest(File) != Row->GetStringField(TEXT("reviewDigest"))) { return {}; }
		const auto Report = ReadJson(File);
		const TSharedPtr<FJsonObject>* Receipt = nullptr;
		const TArray<TSharedPtr<FJsonValue>>* Results = nullptr;
		if (!Report || !Report->TryGetObjectField(TEXT("receipt"), Receipt)
			|| !(*Receipt)->TryGetArrayField(TEXT("stepResults"), Results)) { return {}; }
		return *Results;
	}

	bool Publish(UNiagaraSystem& Source, UNiagaraSystem& Candidate, const FString& Receipt, const FString& ReviewId,
		FString& OutBoundPatch, FString& Summary, FString& Error, const FString& ParentId, const FString& Changes)
	{
		const FString Folder = Directory(ReviewId);
		if (Folder.IsEmpty() || IFileManager::Get().DirectoryExists(*Folder))
		{
			Error = TEXT("store_error: invalid or occupied review directory."); return false;
		}
		TSharedPtr<FJsonObject> Applied, Edit;
		if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Receipt), Applied) || !Applied
			|| !Applied->HasField(TEXT("dependencyRevision")) || !Applied->HasField(TEXT("stepResults")))
		{
			Error = TEXT("store_error: missing bound execution receipt."); return false;
		}
		if (!ParentId.IsEmpty())
		{
			const auto Parent = Index(ParentId);
			if (!Parent || Parent->GetStringField(TEXT("asset")) != Source.GetPathName()
				|| Parent->GetStringField(TEXT("baseRevision")) != Applied->GetStringField(TEXT("baseRevision"))
				|| !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Changes), Edit) || !Edit)
			{
				Error = TEXT("conflict: invalid parent review or edit record."); return false;
			}
		}
		const FString ReviewFile = Folder / TEXT("review.json");
		const FString PatchFile = Folder / TEXT("patch.json");
		VisualEffectAutoFlowPatchGuard::FDirtyScope Guard;
		if (!VisualEffectAutoFlowReports::Review(Source, Candidate, Receipt, ReviewId, ReviewFile, Summary, Error)) { return false; }
		if (!FVisualEffectAutoFlowPatch::Bind(Source, Receipt, OutBoundPatch, Error)) { return false; }
		if (!FFileHelper::SaveStringToFile(OutBoundPatch, *PatchFile, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			Error = TEXT("store_error: cannot write the canonical patch."); return false;
		}
		FString File;
		if (!VisualEffectAutoFlowCandidate::Save(Source, Candidate, ReviewId, File, Error) || !Guard.Check(Source, Error)) { return false; }

		const auto Record = MakeShared<FJsonObject>();
		Record->SetNumberField(TEXT("schema"), 1);
		Record->SetStringField(TEXT("reviewId"), ReviewId);
		Record->SetStringField(TEXT("parentReviewId"), ParentId);
		if (Edit) { Record->SetObjectField(TEXT("edit"), Edit); }
		Record->SetStringField(TEXT("createdUtc"), FDateTime::UtcNow().ToIso8601());
		Record->SetStringField(TEXT("asset"), Source.GetPathName());
		Record->SetStringField(TEXT("baseRevision"), Applied->GetStringField(TEXT("baseRevision")));
		Record->SetStringField(TEXT("dependencyRevision"), Applied->GetStringField(TEXT("dependencyRevision")));
		const auto& Steps = Applied->GetArrayField(TEXT("operations"));
		const bool bControl = Steps.Num() == 1 && !Steps[0]->AsObject()->HasField(TEXT("niagaraGraph")) && Steps[0]->AsObject()->GetStringField(TEXT("op")) == TEXT("OptimizeHlsl")
			&& Steps[0]->AsObject()->GetStringField(TEXT("value")).Equals(
				Steps[0]->AsObject()->GetObjectField(TEXT("expect"))->GetStringField(TEXT("hlsl")), ESearchCase::CaseSensitive);
		Record->SetBoolField(TEXT("comparisonOnly"), bControl);
		Record->SetStringField(TEXT("summary"), Summary);
		Record->SetStringField(TEXT("candidateFile"), TEXT("Candidate.uasset"));
		Record->SetNumberField(TEXT("stepCount"), Applied->GetArrayField(TEXT("operations")).Num());
		Record->SetStringField(TEXT("status"), bControl ? TEXT("ComparisonOnly") : TEXT("AwaitingHumanReview"));
		const FString PatchDigest = Digest(PatchFile), ReportDigest = Digest(ReviewFile), CandidateDigest = Digest(File);
		if (PatchDigest.IsEmpty() || ReportDigest.IsEmpty() || CandidateDigest.IsEmpty())
		{
			Error = TEXT("store_error: incomplete candidate files."); return false;
		}
		Record->SetStringField(TEXT("patchDigest"), PatchDigest);
		Record->SetStringField(TEXT("reviewDigest"), ReportDigest);
		Record->SetStringField(TEXT("candidateDigest"), CandidateDigest);
		const FString Staged = Folder / TEXT("index.tmp");
		if (!VisualEffectAutoFlowReports::WriteJson(Staged, Record)
			|| !IFileManager::Get().Move(*(Folder / TEXT("index.json")), *Staged, false))
		{
			Error = TEXT("store_error: cannot publish review index."); return false;
		}
		return true;
	}

	bool Run(UNiagaraSystem& Source, const FString& PatchJson, FString& OutReviewId, FString& Error, const FString& ParentId, const FString& Changes)
	{
		OutReviewId.Reset();
		FString Receipt, Bound, Summary;
		TStrongObjectPtr<UNiagaraSystem> Candidate(FVisualEffectAutoFlowPatch::DryRun(&Source, PatchJson, Receipt, Error));
		if (!Candidate.IsValid()) { return false; }
		Candidate->RequestCompile(false);
		VisualEffectAutoFlowReports::FinishCompilation(*Candidate);
		const FString Id = FGuid::NewGuid().ToString(EGuidFormats::Digits);
		if (!Publish(Source, *Candidate, Receipt, Id, Bound, Summary, Error, ParentId, Changes)) { return false; }
		OutReviewId = Id;
		return true;
	}

	UNiagaraSystem* Restore(UNiagaraSystem& Source, const FString& ReviewId, FString& OutBoundPatch, FString& OutReceipt, FString& Error)
	{
		OutReceipt.Reset();
		FString Patch;
		if (!Read(ReviewId, Patch, Error) || !FVisualEffectAutoFlowPatch::Bind(Source, Patch, OutBoundPatch, Error)) { return nullptr; }
		const auto Row = Index(ReviewId);
		const FString Folder = Directory(ReviewId);
		const FString ReportFile = Folder / TEXT("review.json");
		if (!Row || Row->GetStringField(TEXT("asset")) != Source.GetPathName()
			|| Digest(ReportFile) != Row->GetStringField(TEXT("reviewDigest"))
			|| Digest(Folder / TEXT("Candidate.uasset")) != Row->GetStringField(TEXT("candidateDigest")))
		{
			Error = TEXT("conflict: stored report or candidate changed."); return nullptr;
		}
		const auto Report = ReadJson(ReportFile);
		const TSharedPtr<FJsonObject>* Receipt = nullptr;
		FString Canonical;
		if (!Report || !Report->GetBoolField(TEXT("eligibleForReview")) || !Report->TryGetObjectField(TEXT("receipt"), Receipt)
			|| !FJsonSerializer::Serialize(Receipt->ToSharedRef(), TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&OutReceipt))
			|| !VisualEffectAutoFlowPatchList::ValidateForRun(OutReceipt, Canonical, Error)
			|| !Canonical.Equals(OutBoundPatch, ESearchCase::CaseSensitive))
		{
			Error = TEXT("conflict: review and stored patch no longer agree."); return nullptr;
		}
		VisualEffectAutoFlowPatchGuard::FDirtyScope Guard;
		TStrongObjectPtr<UNiagaraSystem> Candidate(VisualEffectAutoFlowCandidate::Load(ReviewId, Error));
		if (!Candidate.IsValid() || !FVisualEffectAutoFlowPatch::Verify(*Candidate, OutBoundPatch, Error) || !Guard.Check(Source, Error)) { return nullptr; }
		return Candidate.Get();
	}
}
