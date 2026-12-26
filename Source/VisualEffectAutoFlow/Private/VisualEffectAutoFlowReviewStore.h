#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class FJsonValue;
class UNiagaraSystem;

namespace VisualEffectAutoFlowReviewStore
{
	FString Directory(const FString& ReviewId);
	TArray<TSharedPtr<FJsonObject>> List(const FString& SourcePath = FString());
	bool Read(const FString& ReviewId, FString& OutPatch, FString& Error);
	TArray<TSharedPtr<FJsonValue>> StepResults(const FString& ReviewId);

	/** Finish one compiled preview. The index is published last, so incomplete previews never appear in the list. */
	bool Publish(UNiagaraSystem& Source, UNiagaraSystem& Candidate, const FString& Receipt, const FString& ReviewId,
		FString& OutBoundPatch, FString& Summary, FString& Error, const FString& ParentId, const FString& Changes);
	bool Run(UNiagaraSystem& Source, const FString& PatchJson, FString& OutReviewId, FString& Error,
		const FString& ParentId = FString(), const FString& Changes = FString());

	/** Open just the private package. Does not replay or grant permission to edit the original. */
	UNiagaraSystem* Restore(UNiagaraSystem& Source, const FString& ReviewId, FString& OutBoundPatch, FString& OutReceipt, FString& Error);
}
