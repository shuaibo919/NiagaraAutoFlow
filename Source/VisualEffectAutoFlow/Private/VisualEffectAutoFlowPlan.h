#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class FJsonValue;

namespace VisualEffectAutoFlowPlan
{
	struct FProposal
	{
		FString Id, TargetId, Hlsl, Reason, Check, ReviewId, ParentReviewId, Error;
		TArray<TSharedPtr<FJsonValue>> Graph;
		bool IsGraphOnly() const { return TargetId == TEXT("NiagaraGraph"); }
		FString MaterialPath, MaterialHlsl;
		TSharedPtr<FJsonObject> MaterialGraph;
		FString MaterialRevision, ProbeEmitter, PlanMd5;
		bool bControl = false;
	};

	/** Structural failures reject the envelope. A rejected body only blocks that candidate. */
	bool Parse(const FString& Json, const FString& System, const FString& Revision, TArray<FProposal>& Out, FString& Error);
}
