#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class UNiagaraSystem;
class UVisualEffectAutoFlowAsyncPerformance;
namespace VisualEffectAutoFlowReplay { struct FConfig; }
namespace VisualEffectAutoFlowPlan { struct FProposal; }

namespace VisualEffectAutoFlowEvaluation
{
	/** Only a completed review can be evaluated. The comparison never changes the selection for Apply. */
	UVisualEffectAutoFlowAsyncPerformance* Start(UNiagaraSystem* System, const FString& ReviewId, int32 Frames, bool bGpuOnly, bool bNotify,
		TSharedPtr<VisualEffectAutoFlowReplay::FConfig> Replay = nullptr, const VisualEffectAutoFlowPlan::FProposal* Experiment = nullptr);
	bool Publish(const TSharedRef<FJsonObject>& Report, FString& Error);
	TSharedPtr<FJsonObject> Latest(const FString& ReviewId, FString& OutDirectory);
}
