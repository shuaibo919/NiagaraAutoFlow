#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class FJsonValue;
class UParticleSystem;

namespace VisualEffectAutoFlowCascade
{
	TSharedRef<FJsonObject> Describe(UParticleSystem& System);

	// The caller owns a disposable duplicate in a separate package and discards it on any failure.
	bool Apply(UParticleSystem& Source, UParticleSystem& Candidate, const TArray<TSharedPtr<FJsonValue>>& Operations, FString& Error);
}
