#pragma once

#include "CoreMinimal.h"

/** Pure schema-1 transformations. No asset loading, permissions checks or graph changes. */
namespace VisualEffectAutoFlowPatchList
{
	/**
	 * Validate accepts an empty list or an unedited DescribePatchTargets result.
	 * Append/Replace take one operation object. Its id may be supplied via StepId.
	 * Replace preserves StepId. Remove also drops all transitive dependents.
	 * MoveBefore takes the raw destination id in OperationJson, or an empty string for the end.
	 * Failed edits clear both outputs. Successful edits discard the old dependencyRevision.
	 */
	bool Edit(const FString& PatchJson, const FString& Action, const FString& StepId, const FString& OperationJson,
		FString& OutPatchJson, FString& OutChangesJson, FString& Error);

	/** Requires a nonempty list and baseline. The caller separately checks live assets and policy. */
	bool ValidateForRun(const FString& PatchJson, FString& CanonicalJson, FString& Error);
}
