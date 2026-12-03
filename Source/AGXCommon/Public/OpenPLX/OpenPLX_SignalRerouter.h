// Copyright 2026, Algoryx Simulation AB.

#pragma once

// AGX Dynamics for Unreal includes.
#include "OpenPLX/OpenPLX_Inputs.h"

// Unreal Engine includes.
#include "CoreMinimal.h"

class UWorld;

/**
 * Base class for rerouting outgoing OpenPLX signals to another destination.
 *
 * Inputs are resolved descriptors. With bConvertUnits true, values use Unreal units and coordinate
 * conventions. False passes model values unchanged. Implementations handle destination-specific
 * conversion and may reject unsupported conversion modes.
 * Each Send function returns true if the signal was accepted for rerouting, false otherwise.
 */
class AGXCOMMON_API FOpenPLX_SignalRerouter
{
public:
	FOpenPLX_SignalRerouter();
	FOpenPLX_SignalRerouter(const FOpenPLX_SignalRerouter& Other);
	FOpenPLX_SignalRerouter& operator=(const FOpenPLX_SignalRerouter& Other);
	virtual ~FOpenPLX_SignalRerouter();

	/** Reroute a Real signal. */
	virtual bool SendReal(
		UWorld* World, const FOpenPLX_Input& Input, double Value, bool bConvertUnits = true) = 0;

	/** Reroute a Real Range signal, with lower and upper bounds in X and Y. */
	virtual bool SendRangeReal(
		UWorld* World, const FOpenPLX_Input& Input, FVector2D Value, bool bConvertUnits = true) = 0;

	/** Reroute a Vector2 signal. */
	virtual bool SendVector2(
		UWorld* World, const FOpenPLX_Input& Input, FVector2D Value, bool bConvertUnits = true) = 0;

	/** Reroute a Vector signal. */
	virtual bool SendVector(
		UWorld* World, const FOpenPLX_Input& Input, FVector Value, bool bConvertUnits = true) = 0;

	/** Reroute an Integer signal. */
	virtual bool SendInteger(
		UWorld* World, const FOpenPLX_Input& Input, int64 Value, bool bConvertUnits = true) = 0;

	/** Reroute a Boolean signal. */
	virtual bool SendBoolean(
		UWorld* World, const FOpenPLX_Input& Input, bool Value, bool bConvertUnits = true) = 0;
};
