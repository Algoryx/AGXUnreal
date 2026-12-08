// Copyright 2026, Algoryx Simulation AB.

// AGX Dynamics for Unreal includes.
#include "AgxAutomationCommon.h"
#include "Import/AGX_ImportContext.h"
#include "Materials/AGX_ContactMaterial.h"
#include "Materials/AGX_ShapeMaterial.h"
#include "Materials/ContactMaterialBarrier.h"
#include "Materials/ShapeMaterialBarrier.h"
#include "Utilities/AGX_ImportRuntimeUtilities.h"

// Unreal Engine includes.
#include "Misc/AutomationTest.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

BEGIN_DEFINE_SPEC(
	FAGX_ImportRuntimeUtilitiesSpec, "AGXUnreal.Spec.ImportRuntimeUtilities",
	AgxAutomationCommon::DefaultTestFlags)
END_DEFINE_SPEC(FAGX_ImportRuntimeUtilitiesSpec)

void FAGX_ImportRuntimeUtilitiesSpec::Define()
{
	It("removes model prefixes before deriving contact material names",
	   [this]()
	   {
		   FShapeMaterialBarrier Box;
		   Box.AllocateNative(TEXT("Scene.BoxMaterial"));
		   FShapeMaterialBarrier Ground;
		   Ground.AllocateNative(TEXT("Scene.GroundMaterial"));
		   FContactMaterialBarrier NativeContact;
		   NativeContact.AllocateNative(&Box, &Ground);

		   FAGX_ImportContext Context;
		   Context.Outer = CreatePackage(nullptr);
		   Context.RootModelName = TEXT("Scene");

		   UAGX_ContactMaterial* Contact = NewObject<UAGX_ContactMaterial>(Context.Outer);
		   Contact->CopyFrom(NativeContact, &Context);

		   if (!TestNotNull(TEXT("Box material"), Contact->Material1) ||
			   !TestNotNull(TEXT("Ground material"), Contact->Material2))
			   return;

		   TestEqual(
			   TEXT("Box material name"), Contact->Material1->GetName(),
			   FString(TEXT("BoxMaterial")));
		   TestEqual(
			   TEXT("Ground material name"), Contact->Material2->GetName(),
			   FString(TEXT("GroundMaterial")));
		   TestEqual(
			   TEXT("Contact material name"), Contact->GetName(),
			   FString(TEXT("CM_BoxMaterial_GroundMaterial")));
		   TestEqual(
			   TEXT("Native material name"), Box.GetName(), FString(TEXT("Scene.BoxMaterial")));
	   });

	It("preserves explicit material names that only share the model name's initial characters",
	   [this]()
	   {
		   FShapeMaterialBarrier NativeMaterial;
		   NativeMaterial.AllocateNative(TEXT("SceneMaterial"));

		   FAGX_ImportContext Context;
		   Context.Outer = CreatePackage(nullptr);
		   Context.RootModelName = TEXT("Scene");

		   UAGX_ShapeMaterial* Material =
			   FAGX_ImportRuntimeUtilities::GetOrCreateShapeMaterial(NativeMaterial, &Context);
		   if (!TestNotNull(TEXT("Material"), Material))
			   return;

		   TestEqual(
			   TEXT("Explicit material name"), Material->GetName(), FString(TEXT("SceneMaterial")));
	   });
}
