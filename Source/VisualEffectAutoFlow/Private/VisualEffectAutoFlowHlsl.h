#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class UNiagaraSystem;
namespace VisualEffectAutoFlowPlan { struct FProposal; }

namespace VisualEffectAutoFlowHlsl
{
	/** Temporary permission for isolated previews. Only the CLI host constructs this from its own arguments. */
	struct FPreviewScope
	{
		FPreviewScope(const FString& InSystem, const TArray<FString>& InModules, const TArray<FString>& InMaterials = {}, bool bInGraph = false);
		~FPreviewScope();
		FPreviewScope(const FPreviewScope&) = delete;
		FPreviewScope& operator=(const FPreviewScope&) = delete;
		const FString System;
		const TArray<FString> Modules;
		const TArray<FString> Materials;
		const bool bGraph;
	private:
		const FPreviewScope* Previous;
	};

	/** The target identity covers the saved System, module, body, emitter version, usage and call site. */
	bool CanEditGraph(const FString& Path, UNiagaraSystem& Target);
	bool MakeProposal(UNiagaraSystem& System, VisualEffectAutoFlowPlan::FProposal& Proposal, FString& OutJson);
	bool IsParticleCall(UNiagaraSystem& System, const FString& TargetId);
	bool Describe(UNiagaraSystem* System, const FString& TargetId, FString& OutJson, FString& Error, bool bAllDetails = false);
	bool MakePatch(UNiagaraSystem* System, const FString& TargetId, const FString& Optimized, const FString& Reason, FString& OutJson, FString& Error,
		const FString* AlgorithmCheck = nullptr, VisualEffectAutoFlowPlan::FProposal* Probe = nullptr);
	UNiagaraSystem* MakeProbe(UNiagaraSystem& Final, const VisualEffectAutoFlowPlan::FProposal& Probe, FString& Error);
	bool CheckOriginal(UNiagaraSystem& Final, const VisualEffectAutoFlowPlan::FProposal& Probe, FString& Error);
	bool ApplyLocalCopy(UNiagaraSystem& System, const FString& SourcePath, const FString& BaseRevision, const FJsonObject& Operation, FString& Error);
	bool VerifyLocalCopy(UNiagaraSystem& System, const FJsonObject& Operation);
}
