#pragma once

#include "CoreMinimal.h"

class UNiagaraSystem;

namespace VisualEffectAutoFlowCandidate
{
	/** Common isolated review path. Reject mounted content and symlink redirects for both backends. */
	bool Paths(const FString& ReviewId, FString& PackageName, FString& File, FString& Error);

	/** Publish a copy of a compiled transient preview. Existing reviews are never overwritten. */
	bool Save(UNiagaraSystem& Source, UNiagaraSystem& Candidate, const FString& ReviewId, FString& OutFile, FString& Error);

	/** Open only a local review's Candidate.uasset. Retain the result for as long as it is needed. */
	UNiagaraSystem* Load(const FString& ReviewId, FString& Error);
}
