#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class UNiagaraSystem;

namespace VisualEffectAutoFlowReports
{
	FString ReportRoot();
	bool WriteJson(const FString& Filename, const TSharedRef<FJsonObject>& Data);
	void FinishCompilation(UNiagaraSystem& System);
	bool Validate(UNiagaraSystem& System, TArray<FString>& Issues, FString& Error);

	/** Validates the isolated copy after compilation. Never attaches a validation view model to the original. */
	bool Review(UNiagaraSystem& Source, UNiagaraSystem& Candidate, const FString& AppliedJson,
		const FString& ReviewId, const FString& Filename, FString& Summary, FString& Error);
}
