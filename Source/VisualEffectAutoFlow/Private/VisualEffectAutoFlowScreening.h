#pragma once

class FJsonObject;

namespace VisualEffectAutoFlowScreening
{
	/** Rate timing evidence and visual comparability separately. retainForArtist only flags a review, never approval or asset changes. */
	void Evaluate(FJsonObject& Report);

	/** Reinterpret a verified 1.4 report in memory only. The original verdict remains in archivedScreening. */
	void RefreshLegacy(FJsonObject& Report);
}
