#pragma once

#include "VisualEffectAutoFlowToolset.h"

#include "VisualEffectAutoFlowToolset_Snapshot.generated.h"

class FJsonObject;

/** Read-only Niagara diagnostics shared by the editor tools and unattended audits. */
UCLASS(BlueprintType, Hidden)
class UVisualEffectAutoFlowToolset_Snapshot : public UVisualEffectAutoFlowToolset
{
	GENERATED_BODY()

public:
	/**
	 * Returns a versioned JSON snapshot of system and emitter graphs, compiled data, scalability and static findings.
	 * Does not compile or save. Check compilation.readiness and limitations before interpreting cached data.
	 * @param System The Niagara System to inspect.
	 */
	UFUNCTION(Category = "Snapshot")
	static FString GetSystemSnapshot(UNiagaraSystem* System);

	/** Game thread only. A commandlet may wait for an existing compile before calling this. */
	static TSharedRef<FJsonObject> BuildSnapshot(UNiagaraSystem& System);
};
