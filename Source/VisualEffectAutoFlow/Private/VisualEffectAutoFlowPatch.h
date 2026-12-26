#pragma once

#include "CoreMinimal.h"

class UNiagaraSystem;

/** Editor-only patch service. Nothing here saves a package or writes a shared module. */
class FVisualEffectAutoFlowPatch
{
public:
	/** Empty if there is no clean, saved baseline. */
	static FString GetBaseRevision(const UNiagaraSystem* System);

	/** Enumerate local float candidates even without permissions. The host owns the allowlists. */
	static bool Describe(UNiagaraSystem* System, FString& OutTargetsJson, FString& OutError);

	/** Normalize the patch and bind it to the saved System and the current dependency revisions. */
	static bool Bind(UNiagaraSystem& Source, const FString& Json, FString& Bound, FString& Error, bool bAllowEmpty = false);

	/** Re-resolve every edited target after compiling, saving or loading a candidate. */
	static bool Verify(UNiagaraSystem& Candidate, const FString& PatchJson, FString& Error);

	/** Returns an unsaved transient duplicate. Caller must retain it during async compilation and review. */
	static UNiagaraSystem* DryRun(UNiagaraSystem* System, const FString& PatchJson, FString& OutResultJson, FString& OutError);

	/** Manual approval path only, inside the editor's undo transaction after a successful dry run. */
	static bool Replay(UNiagaraSystem* System, const FString& PatchJson, FString& OutError);
};
