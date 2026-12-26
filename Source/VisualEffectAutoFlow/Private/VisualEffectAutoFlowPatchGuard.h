#pragma once

#include "CoreMinimal.h"

class UNiagaraSystem;

namespace VisualEffectAutoFlowPatchGuard
{
	/** Hash the saved System and its direct content dependencies without loading referenced assets. Game thread only. */
	bool Capture(UNiagaraSystem& Source, const FString& PatchJson, FString& OutRevision, FString& Error);
	bool CaptureSaved(UObject& Source, TSet<FName> Packages, FString& OutRevision, FString& Error);

	/** Observe dirty packages across an isolated preview. Never clear dirty flags or undo unrelated editor work. */
	struct FDirtyScope
	{
		FDirtyScope();
		bool Check(const UObject& Source, FString& Error) const;

	private:
		TSet<FName> InitiallyDirty;
	};
}
