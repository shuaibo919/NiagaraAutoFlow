#pragma once

#include "CoreMinimal.h"

namespace VisualEffectAutoFlowCascade
{
	int32 Commandlet(const FString& Params);

	/** Snapshot of a local review. All actions verify this snapshot before replaying the bound patch. */
	struct FReview
	{
		FString Id, PatchFile, System, Proposal, Reason, Check, Operations, Measurement;
		FString Fingerprint, Status, Artist, Note, PublishedAsset;
	};

	/** Read only local review metadata. Does not load any assets. */
	bool LoadReview(const FString& PatchFile, FReview& Out, FString& Error);
	/** Both the original and the candidate are previewed as disposable copies. */
	bool OpenPreview(const FReview& Review, bool bCandidate, FString& Error);
	/** Interactive editor only. A positive decision publishes a separate project asset. */
	bool Decide(const FReview& Review, bool bApprove, const FString& Note, FString& PublishedAsset, FString& Error);
}
