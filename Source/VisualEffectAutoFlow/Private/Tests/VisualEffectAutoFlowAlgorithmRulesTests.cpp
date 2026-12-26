#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "VisualEffectAutoFlowHlslRules.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNAFAlgorithmRules, "VisualEffectAutoFlow.Phase5.AlgorithmRules",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNAFAlgorithmRules::RunTest(const FString& Parameters)
{
	using namespace VisualEffectAutoFlowHlslRules;
	FString Error;
	// MeshProjection has two unbraced loops using the same counter name. Only the
	// middle sampling loop can change independently of the Grid write contract.
	const FString Mesh = TEXT(R"(
		int X,Y,NX,NY;
		Grid.ExecutionIndexToGridIndex(X,Y);
		Grid.GetNumCells(NX,NY);
		float F[6];
		[unroll] for(int channel=0;channel<6;channel++)
			Grid.GetPreviousValueAtIndex(X,Y,channel,F[channel]);
		int vertexCount; Mesh.GetVertexCount(vertexCount);
		float source=0.0;
		[loop] for(int sampleIndex=0;sampleIndex<192;sampleIndex++)
		{
			int vertex=(sampleIndex*7919)%max(vertexCount,1);
			float3 position,velocity,normal,bitangent,tangent;
			Mesh.GetVertex(vertex,position,velocity,normal,bitangent,tangent);
			float w=vertexCount>0?exp(-dot(position,position)):0.0;
			source=max(source,w);
		}
		F[2]+=source;
		[unroll] for(int channel=0;channel<6;channel++)
			Grid.SetValueAtIndex(X,Y,channel,F[channel]);
	)");
	const FString Half = Mesh.Replace(TEXT("192"), TEXT("96"));
	TestFalse(TEXT("The local rewrite gate remains strict"), Validate(Mesh, Half, Error));
	if (!TestTrue(TEXT("Changing only the sample budget"), ValidateAlgorithm(Mesh, Half, Error))) { AddError(Error); }
	const FString Changed = Half.Replace(TEXT("sampleIndex*7919"), TEXT("sampleIndex*3571+7"))
		.Replace(TEXT("source=max(source,w);"), TEXT("if(w<0.001) continue; source=mad(w,0.25,source); if(source>1.0) break;"));
	if (!TestTrue(TEXT("Sample sequence, weighted accumulation and early exit"), ValidateAlgorithm(Mesh, Changed, Error))) { AddError(Error); }
	TestTrue(TEXT("Reorder or repeat an existing read"), ValidateAlgorithm(Mesh, Half + TEXT(" Grid.GetNumCells(NX,NY);"), Error));
	TestFalse(TEXT("Cannot add an unknown DI read"), ValidateAlgorithm(Mesh, Half + TEXT(" Grid.GetOther(NX);"), Error));
	TestFalse(TEXT("Cannot switch DI receiver"), ValidateAlgorithm(Mesh, Half.Replace(TEXT("Mesh.GetVertex("), TEXT("Other.GetVertex(")), Error));
	TestFalse(TEXT("Cannot remove a write"), ValidateAlgorithm(Mesh, Half.Replace(TEXT("Grid.SetValueAtIndex(X,Y,channel,F[channel]);"), TEXT(";")), Error));
	TestFalse(TEXT("Cannot change write coordinates"), ValidateAlgorithm(Mesh, Half.Replace(TEXT("SetValueAtIndex(X,"), TEXT("SetValueAtIndex(X+1,")), Error));
	TestFalse(TEXT("Cannot guard a write"), ValidateAlgorithm(Mesh, Half.Replace(TEXT("Grid.Set"), TEXT("if(source>0) Grid.Set")), Error));
	TestFalse(TEXT("Cannot mutate a counter through a DI output"), ValidateAlgorithm(Mesh,
		Half.Replace(TEXT("int vertex="), TEXT("Mesh.GetVertexCount(sampleIndex); int vertex=")), Error));

	const FString Base = TEXT("Value = x;");
	TestFalse(TEXT("Cannot drop a plain output pin"), ValidateAlgorithm(TEXT("Value=x; Other=y;"), Base, Error));
	const FString Loop = TEXT("for(uint i=0u;i<=8u;i+=2u) ");
	if (!TestTrue(TEXT("New nested loops and switch"), ValidateAlgorithm(Base, Loop +
		TEXT("for(int j=0;j<8;++j) { switch(j) { case 0: continue; default: Value += countbits(i); break; } }"), Error))) { AddError(Error); }
	for (const TCHAR* Body : { TEXT("i=0;"), TEXT("++i;"), TEXT("if(x) (i)--;"), TEXT("i.x+=1;"),
		TEXT("if(x) i-=1; else Value++;"), TEXT("sincos(x, i, Value);"), TEXT("for(int i=0;i<2;i++) Value++;") })
	{
		TestFalse(Body, ValidateAlgorithm(Base, Loop + Body, Error));
	}
	for (const TCHAR* Body : {
		TEXT("for(int i=0;i<Limit;i++) Value++;"), TEXT("for(int i=0;i<4097;i++) Value++;"),
		TEXT("for(int i=0;i<2;i+=0) Value++;"), TEXT("for(int i=2147483647;i<=2147483647;i++) Value++;"),
		TEXT("for(int i=0;i<512;i++) if(x) for(int j=0;j<512;j++) Value++;"),
		TEXT("while(x) Value++;"), TEXT("do Value++; while(x);"), TEXT("#define A 1\nValue=A;"),
		TEXT("groupshared int z; Value=z;"), TEXT("RWTexture2D<float> R; R[0]=x;"),
		TEXT("InterlockedAdd(Value,1);"), TEXT("GroupMemoryBarrierWithGroupSync();"),
		TEXT("System.Value=1;"), TEXT("External[0]=x;"), TEXT("Value=Unknown(x);"), TEXT("Value = x; /* unchanged */") })
	{
		TestFalse(Body, ValidateAlgorithm(Base, Body, Error));
		TestFalse(TEXT("Rejection explains the constraint"), Error.IsEmpty());
	}
	return true;
}
#endif
