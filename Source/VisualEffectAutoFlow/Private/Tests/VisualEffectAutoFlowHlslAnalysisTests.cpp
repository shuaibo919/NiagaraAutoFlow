#if WITH_DEV_AUTOMATION_TESTS
#include "Dom/JsonObject.h"
#include "Misc/AutomationTest.h"
#include "VisualEffectAutoFlowHlslAnalysis.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNAFStaticHlslAnalysis, "VisualEffectAutoFlow.Phase5.Analysis",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNAFStaticHlslAnalysis::RunTest(const FString& Parameters)
{
	using namespace VisualEffectAutoFlowHlslAnalysis;
	const auto Mesh = Analyze(TEXT(R"(
		[loop] for (int i = 0; i < 192; i++) {
			int v = (i * 7919) % max(vertexCount, 1);
			Mesh.GetVertex(v, p);
			if (p.x > 1e-4) w += exp(-dot(p,p));
		}
	)"));
	if (!TestEqual(TEXT("Literal loop"), Mesh->GetStringField(TEXT("status")), FString(TEXT("Complete")))) { return false; }
	const auto& Counts = Mesh->GetObjectField(TEXT("expandedCounts"));
	TestEqual(TEXT("One source modulo"), Mesh->GetObjectField(TEXT("staticCounts"))->GetNumberField(TEXT("modulo")), 1.0);
	for (const TCHAR* K : {TEXT("modulo"), TEXT("specialMath"), TEXT("branches"), TEXT("diCalls")})
	{
		TestEqual(K, Counts->GetNumberField(K), 192.0);
	}
	TestEqual(TEXT("Mesh access is not a texture lookup"), Counts->GetNumberField(TEXT("textureSamples")), 0.0);
	const auto Nested = Analyze(TEXT(R"(
		#define IGNORE Tex.Sample(s,u)
		float4 Texture2DSample(float2 UV);
		// Tex.Load(idx)
		/* for (;;) { Mesh.GetVertex(0); } */
		for (int a = 4; a > 0; a -= 2)
			[unroll] for (uint b = 0u; b <= 2u; ++b)
				Out.Store(i, Tex.SampleLevel(s,uv,0) + Buff.Load(i));
	)"));
	if (!TestEqual(TEXT("Nested single statements"), Nested->GetIntegerField(TEXT("maxLoopDepth")), 2)) { return false; }
	for (const TCHAR* K : {TEXT("textureSamples"), TEXT("loads"), TEXT("stores")})
	{
		TestEqual(K, Nested->GetObjectField(TEXT("expandedCounts"))->GetNumberField(K), 6.0);
	}
	const auto Dynamic = Analyze(TEXT("for (int i=0;i<N;i++) x += T.Load(i); y = s % 2;"));
	TestTrue(TEXT("Unknown expansion is null"), Dynamic->GetObjectField(TEXT("expandedCounts"))->HasTypedField<EJson::Null>(TEXT("loads")));
	TestEqual(TEXT("Independent work remains measurable"), Dynamic->GetObjectField(TEXT("expandedCounts"))->GetNumberField(TEXT("modulo")), 1.0);
	TestEqual(TEXT("Unsigned wrap does not look bounded"), Analyze(TEXT("for(uint i=5;i>=0;i--) x+=1;"))->GetIntegerField(TEXT("unknownLoopCount")), 1);
	TestEqual(TEXT("Malformed input"), Analyze(TEXT("for ("))->GetStringField(TEXT("status")), FString(TEXT("Unavailable")));
	return true;
}
#endif
