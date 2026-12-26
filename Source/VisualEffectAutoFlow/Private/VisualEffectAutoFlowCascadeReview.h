#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class FJsonValue;
class UParticleSystem;

namespace VisualEffectAutoFlowCascade::ReviewData
{
	using FPlan = TSharedPtr<FJsonObject>;
	using FArray = TArray<TSharedPtr<FJsonValue>>;

	FPlan ReadPlan(const FString& File, FString& System, FString& Error, FString* Serialized = nullptr);
	bool Current(UParticleSystem& Source, const FString& Revision, FString& Error);
	UParticleSystem* Build(UParticleSystem& Source, const FArray& Steps, const FString& PackageName, FString& Error);
	bool Execute(UParticleSystem& Source, const FPlan& Plan, const TSharedPtr<FJsonValue>& Proposal,
		const FString& Action, int32 Frames, FJsonObject& Result, FString& Error);
	bool StoreReview(const FString& Id, const FString& PatchFile, const TSharedRef<FJsonObject>& Patch,
		const FJsonObject& Result, FString& Error);
}
