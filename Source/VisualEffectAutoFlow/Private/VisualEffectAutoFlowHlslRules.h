#pragma once

#include "CoreMinimal.h"

namespace VisualEffectAutoFlowHlslRules
{
	/** Identifies the same proposal even if only comments or whitespace differ. */
	bool TokenKey(const FString& Hlsl, FString& Out, FString& Error);
	/** Propose one local source rewrite. A successful suggestion also passes Validate. */
	bool Suggest(const FString& Body, FString& Replacement, FString& Reason);

	/** Conservative lexical checks for managed module bodies. This is not a sandbox or a proof
	 * of equivalence. The caller must compile an isolated candidate and require human review. */
	bool Validate(const FString& Before, const FString& After, FString& Error);

	/** Algorithm rewrites may change sampling, math and control flow. This lexical preflight
	 * checks loop budgets and existing DI effects. Compilation and review remain mandatory. */
	bool ValidateAlgorithm(const FString& Before, const FString& After, FString& Error);
	bool ValidateInserted(const FString& Body, const TSet<FString>& Outputs, FString& Error);
	bool ValidateMaterial(const FString& Body, FString& Error);
}
