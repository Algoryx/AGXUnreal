// Copyright 2026, Algoryx Simulation AB.

#include "OpenPLX/OpenPLX_SignalHandlerComponent.h"

// AGX Dynamics for Unreal includes.
#include "AGX_LogCategory.h"
#include "AGX_ObserverFrameComponent.h"
#include "AGX_RigidBodyComponent.h"
#include "AGX_Simulation.h"
#include "Constraints/AGX_ConstraintComponent.h"
#include "Import/AGX_ImportContext.h"
#include "Import/AGX_ModelSourceComponent.h"
#include "OpenPLX/OpenPLX_ModelRegistry.h"
#include "OpenPLX/OpenPLX_SignalHandlerInstanceData.h"
#include "OpenPLX/OpenPLX_SignalHandlerNativeAddresses.h"
#include "OpenPLX/OpenPLX_SignalRerouter.h"
#include "OpenPLX/OpenPLXMappingBarriersCollection.h"
#include "Sensors/AGX_CameraSensorComponent.h"
#include "Sensors/AGX_IMUSensorComponent.h"
#include "Sensors/AGX_LidarSensorComponent.h"
#include "Sensors/AGX_SensorEnvironmentSubsystem.h"
#include "Sensors/SensorBarrier.h"
#include "Sensors/SensorEnvironmentBarrier.h"
#include "Utilities/AGX_ObjectUtilities.h"
#include "Utilities/AGX_StringUtilities.h"
#include "Utilities/OpenPLX_Utilities.h"
#include "Utilities/OpenPLXUtilities.h"
#include "Vehicle/AGX_SteeringComponent.h"

// Unreal Engine includes.
#include "Misc/Paths.h"

// Standard library includes.
#include <utility>

UOpenPLX_SignalHandlerComponent::UOpenPLX_SignalHandlerComponent()
{
	PrimaryComponentTick.bCanEverTick = false;
	bWantsInitializeComponent = true;
}

void UOpenPLX_SignalHandlerComponent::SetSignalRerouter(
	std::shared_ptr<FOpenPLX_SignalRerouter> InSignalRerouter)
{
	SignalRerouter = std::move(InSignalRerouter);
}

namespace OpenPLX_SignalHandlerComponent_helpers
{
	template <typename BarrierT, typename ComponentT>
	TArray<BarrierT*> CollectBarriers(AActor* Owner)
	{
		TArray<BarrierT*> Barriers;
		if (Owner == nullptr)
			return Barriers;

		TArray<ComponentT*> ComponentsInThisActor =
			FAGX_ObjectUtilities::Filter<ComponentT>(Owner->GetComponents());
		for (ComponentT* Component : ComponentsInThisActor)
		{
			if (auto CBarrier = Component->GetOrCreateNative())
			{
				if (CBarrier->HasNative())
					Barriers.Add(CBarrier);
			}
		}

		return Barriers;
	}

	TOptional<FString> GetOpenPLXFilePath(AActor* Owner)
	{
		if (Owner == nullptr)
			return {};

		auto ModelSource = Owner->GetComponentByClass<UAGX_ModelSourceComponent>();
		if (ModelSource == nullptr)
			return {};

		return FOpenPLXUtilities::RebuildOpenPLXFilePath(ModelSource->FilePath);
	}

	void LogTypeMismatchWarning(
		const FString& FunctionName, const FString& InputOutputName, const FString& InputOrOutput)
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT(
				"SignalHandlerComponent %s called with %s %s with unexpected %s type. Check the "
				"type used."),
			*FunctionName, *InputOrOutput, *InputOutputName, *InputOrOutput);
	}

	/**
	 * Print a log message if the Signal Handler has not yet been initialized.
	 *
	 * @return true if a log message was printed.
	 */
	bool LogIfNotInitialized(
		const FOpenPLXSignalHandler& SignalHandler, const TCHAR* SendOrReceive,
		const TCHAR* ComponentName, const TCHAR* TypeName, const TCHAR* ControlName,
		const TCHAR* ControlAlias)
	{
		if (SignalHandler.IsInitialized())
			return false;

		UE_LOG(
			LogAGX, Warning,
			TEXT(
				"Signal Handler Component '%s' tried to %s a %s using '%s' ('%s') through "
				"the Control Interface but the Signal Handler has not been initialized."),
			ComponentName, SendOrReceive, TypeName, ControlName, ControlAlias);
		return true;
	}

	bool LogIfNotInitialized(
		const FOpenPLXSignalHandler& SignalHandler, const TCHAR* ComponentName,
		const TCHAR* TypeName, const FOpenPLX_Input& Input)
	{
		return LogIfNotInitialized(
			SignalHandler, ComponentName, TEXT("send"), TypeName, *Input.Name.ToString(),
			*Input.Alias.ToString());
	}

	bool LogIfNotInitialized(
		const FOpenPLXSignalHandler& SignalHandler, const TCHAR* ComponentName,
		const TCHAR* TypeName, const FOpenPLX_Output& Output)
	{
		return LogIfNotInitialized(
			SignalHandler, ComponentName, TEXT("receive"), TypeName, *Output.Name.ToString(),
			*Output.Alias.ToString());
	}
}

bool UOpenPLX_SignalHandlerComponent::GetInput(FName Name, FOpenPLX_Input& OutInput)
{
	FString TrimmedString = Name.ToString().TrimStartAndEnd();
	FName TrimmedName(*TrimmedString);
	if (const FName* FullName = InputAliases.Find(TrimmedName))
	{
		if (const FOpenPLX_Input* Input = Inputs.Find(*FullName))
		{
			OutInput = *Input;
			return true;
		}
	}

	if (const FOpenPLX_Input* Input = Inputs.Find(TrimmedName))
	{
		OutInput = *Input;
		return true;
	}

	UE_LOG(
		LogAGX, Warning,
		TEXT(
			"Signal Handler Component: Cannot find OpenPLX input named '%s'. This input will "
			"not be able to send signals."),
		*Name.ToString());

	OutInput.Name = FName(FString::Printf(TEXT("NOT_FOUND ('%s')"), *Name.ToString()));
	OutInput.Alias = OutInput.Name;

	return false;
}

bool UOpenPLX_SignalHandlerComponent::GetInputFromType(
	EOpenPLX_InputType Type, FName Name, FOpenPLX_Input& OutInput)
{
	FString TrimmedString = Name.ToString().TrimStartAndEnd();
	FName TrimmedName(*TrimmedString);
	if (const FName* FullName = InputAliases.Find(TrimmedName))
	{
		if (const FOpenPLX_Input* Input = Inputs.Find(*FullName))
		{
			if (Input->Type == Type)
			{
				OutInput = *Input;
				return true;
			}
		}
	}

	if (const FOpenPLX_Input* Input = Inputs.Find(TrimmedName))
	{
		if (Input->Type == Type)
		{
			OutInput = *Input;
			return true;
		}
	}

	return false;
}

bool UOpenPLX_SignalHandlerComponent::GetOutput(FName Name, FOpenPLX_Output& OutOutput)
{
	FString TrimmedString = Name.ToString().TrimStartAndEnd();
	FName TrimmedName(*TrimmedString);
	if (const FName* FullName = OutputAliases.Find(TrimmedName))
	{
		if (const FOpenPLX_Output* Output = Outputs.Find(*FullName))
		{
			OutOutput = *Output;
			return true;
		}
	}

	if (const FOpenPLX_Output* Output = Outputs.Find(TrimmedName))
	{
		OutOutput = *Output;
		return true;
	}

	UE_LOG(
		LogAGX, Warning,
		TEXT(
			"Signal Handler Component: Cannot find OpenPLX output named '%s'. This output will "
			"not be able to receive signals."),
		*Name.ToString());

	OutOutput.Name = FName(FString::Printf(TEXT("NOT_FOUND ('%s')"), *Name.ToString()));
	OutOutput.Alias = OutOutput.Name;
	return false;
}

bool UOpenPLX_SignalHandlerComponent::GetOutputFromType(
	EOpenPLX_OutputType Type, FName Name, FOpenPLX_Output& OutOutput)
{
	FString TrimmedString = Name.ToString().TrimStartAndEnd();
	FName TrimmedName(*TrimmedString);
	if (const FName* FullName = OutputAliases.Find(TrimmedName))
	{
		if (const FOpenPLX_Output* Output = Outputs.Find(*FullName))
		{
			if (Output->Type == Type)
			{
				OutOutput = *Output;
				return true;
			}
		}
	}

	if (const FOpenPLX_Output* Output = Outputs.Find(TrimmedName))
	{
		if (Output->Type == Type)
		{
			OutOutput = *Output;
			return true;
		}
	}

	return false;
}

bool UOpenPLX_SignalHandlerComponent::SendReal(
	const FOpenPLX_Input& Input, double Value, bool bConvertUnits)
{
	if (SignalRerouter != nullptr)
		return SignalRerouter->SendReal(GetWorld(), Input, Value, bConvertUnits);
	return ApplyRealLocally(Input, Value, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::ApplyRealLocally(
	const FOpenPLX_Input& Input, double Value, bool bConvertUnits)
{
	check(IsInGameThread());
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (!SignalHandler.IsInitialized())
		return false;
	if (FOpenPLX_Utilities::GetResolvedValueLayout(Input) != EOpenPLX_ValueLayout::Real)
	{
		LogTypeMismatchWarning("ApplyRealLocally", Input.Name.ToString(), "Input");
		return false;
	}
	return SignalHandler.Send(Input, Value, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::SendRealInterface(
	const FOpenPLX_Input& Input, double Value, bool bConvertUnits)
{
	if (SignalRerouter != nullptr)
		return SendReal(Input, Value, bConvertUnits);
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (LogIfNotInitialized(SignalHandler, *GetName(), TEXT("Real"), Input))
		return false;
	return SignalHandler.Send(Input, Value, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::SendRealByName(
	FName NameOrAlias, double Value, bool bConvertUnits)
{
	FOpenPLX_Input Input;
	const bool Found = GetInput(NameOrAlias, Input);
	if (!Found)
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("SendRealByname: Unable to find Input matching Name or Alias '%s'."),
			*NameOrAlias.ToString());
		return false;
	}

	return SendReal(Input, Value, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::ReceiveReal(
	const FOpenPLX_Output& Output, double& OutValue, bool bConvertUnits)
{
	OutValue = {};
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (!SignalHandler.IsInitialized())
		return false;

	if (FOpenPLX_Utilities::GetResolvedValueLayout(Output) != EOpenPLX_ValueLayout::Real)
	{
		LogTypeMismatchWarning("ReceiveReal", Output.Name.ToString(), "Output");
		return false;
	}

	return SignalHandler.Receive(Output, OutValue, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::ReceiveRealInterface(
	const FOpenPLX_Output& Output, double& OutValue, bool bConvertUnits)
{
	OutValue = {};
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (LogIfNotInitialized(SignalHandler, *GetName(), TEXT("Real"), Output))
		return false;
	return SignalHandler.Receive(Output, OutValue, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::ReceiveRealByName(
	FName NameOrAlias, double& Value, bool bConvertUnits)
{
	Value = {};
	FOpenPLX_Output Output;
	const bool Found = GetOutput(NameOrAlias, Output);
	if (!Found)
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("ReceiveRealByName: Unable to find Output matching Name or Alias '%s'."),
			*NameOrAlias.ToString());
		return false;
	}

	return ReceiveReal(Output, Value, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::SendRangeReal(
	const FOpenPLX_Input& Input, FVector2D Value, bool bConvertUnits)
{
	if (SignalRerouter != nullptr)
		return SignalRerouter->SendRangeReal(GetWorld(), Input, Value, bConvertUnits);
	return ApplyRangeRealLocally(Input, Value, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::ApplyRangeRealLocally(
	const FOpenPLX_Input& Input, FVector2D Value, bool bConvertUnits)
{
	check(IsInGameThread());
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (!SignalHandler.IsInitialized())
		return false;
	if (FOpenPLX_Utilities::GetResolvedValueLayout(Input) != EOpenPLX_ValueLayout::RangeReal)
	{
		LogTypeMismatchWarning("ApplyRangeRealLocally", Input.Name.ToString(), "Input");
		return false;
	}
	return SignalHandler.Send(Input, Value, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::SendRangeRealInterface(
	const FOpenPLX_Input& Input, FVector2D Value, bool bConvertUnits)
{
	if (SignalRerouter != nullptr)
		return SendRangeReal(Input, Value, bConvertUnits);
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (LogIfNotInitialized(SignalHandler, *GetName(), TEXT("RangeReal"), Input))
		return false;
	return SignalHandler.Send(Input, Value, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::SendRangeRealByName(
	FName NameOrAlias, FVector2D Value, bool bConvertUnits)
{
	FOpenPLX_Input Input;
	const bool Found = GetInput(NameOrAlias, Input);
	if (!Found)
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("SendRangeRealByName: Unable to find Input matching Name or Alias '%s'."),
			*NameOrAlias.ToString());
		return false;
	}

	return SendRangeReal(Input, Value, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::ReceiveRangeReal(
	const FOpenPLX_Output& Output, FVector2D& OutValue, bool bConvertUnits)
{
	OutValue = {};
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (!SignalHandler.IsInitialized())
		return false;

	if (FOpenPLX_Utilities::GetResolvedValueLayout(Output) != EOpenPLX_ValueLayout::RangeReal)
	{
		LogTypeMismatchWarning("ReceiveRangeReal", Output.Name.ToString(), "Output");
		return false;
	}

	return SignalHandler.Receive(Output, OutValue, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::ReceiveRangeRealInterface(
	const FOpenPLX_Output& Output, FVector2D& OutValue, bool bConvertUnits)
{
	OutValue = {};
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (LogIfNotInitialized(SignalHandler, *GetName(), TEXT("RangeReal"), Output))
		return false;
	return SignalHandler.Receive(Output, OutValue, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::ReceiveRangeRealByName(
	FName NameOrAlias, FVector2D& OutValue, bool bConvertUnits)
{
	OutValue = {};
	FOpenPLX_Output Output;
	const bool Found = GetOutput(NameOrAlias, Output);
	if (!Found)
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("ReceiveRangeRealByName: Unable to find Output matching Name or Alias '%s'."),
			*NameOrAlias.ToString());
		return false;
	}

	return ReceiveRangeReal(Output, OutValue, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::SendVector2(
	const FOpenPLX_Input& Input, FVector2D Value, bool bConvertUnits)
{
	if (SignalRerouter != nullptr)
		return SignalRerouter->SendVector2(GetWorld(), Input, Value, bConvertUnits);
	return ApplyVector2Locally(Input, Value, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::ApplyVector2Locally(
	const FOpenPLX_Input& Input, FVector2D Value, bool bConvertUnits)
{
	check(IsInGameThread());
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (!SignalHandler.IsInitialized())
		return false;
	if (FOpenPLX_Utilities::GetResolvedValueLayout(Input) != EOpenPLX_ValueLayout::Vector2)
	{
		LogTypeMismatchWarning("ApplyVector2Locally", Input.Name.ToString(), "Input");
		return false;
	}
	return SignalHandler.Send(Input, Value, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::SendVector2ByName(
	FName NameOrAlias, FVector2D Value, bool bConvertUnits)
{
	FOpenPLX_Input Input;
	const bool Found = GetInput(NameOrAlias, Input);
	if (!Found)
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("SendVector2ByName: Unable to find Input matching Name or Alias '%s'."),
			*NameOrAlias.ToString());
		return false;
	}

	return SendVector2(Input, Value, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::ReceiveVector2(
	const FOpenPLX_Output& Output, FVector2D& OutValue, bool bConvertUnits)
{
	OutValue = {};
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (!SignalHandler.IsInitialized())
		return false;

	if (FOpenPLX_Utilities::GetResolvedValueLayout(Output) != EOpenPLX_ValueLayout::Vector2)
	{
		LogTypeMismatchWarning("ReceiveVector2", Output.Name.ToString(), "Output");
		return false;
	}

	return SignalHandler.Receive(Output, OutValue, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::ReceiveVector2ByName(
	FName NameOrAlias, FVector2D& OutValue, bool bConvertUnits)
{
	OutValue = {};
	FOpenPLX_Output Output;
	const bool Found = GetOutput(NameOrAlias, Output);
	if (!Found)
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("ReceiveVector2ByName: Unable to find Output matching Name or Alias '%s'."),
			*NameOrAlias.ToString());
		return false;
	}

	return ReceiveVector2(Output, OutValue, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::ReceiveVector2Interface(
	const FOpenPLX_Output& Output, FVector2D& OutValue, bool bConvertUnits)
{
	OutValue = {};
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (LogIfNotInitialized(SignalHandler, *GetName(), TEXT("Vector2"), Output))
		return false;
	return SignalHandler.Receive(Output, OutValue, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::SendVector2Interface(
	const FOpenPLX_Input& Input, FVector2D Value, bool bConvertUnits)
{
	if (SignalRerouter != nullptr)
		return SendVector2(Input, Value, bConvertUnits);
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (LogIfNotInitialized(SignalHandler, *GetName(), TEXT("Vector2"), Input))
		return false;
	return SignalHandler.Send(Input, Value, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::SendVector(
	const FOpenPLX_Input& Input, FVector Value, bool bConvertUnits)
{
	if (SignalRerouter != nullptr)
		return SignalRerouter->SendVector(GetWorld(), Input, Value, bConvertUnits);
	return ApplyVectorLocally(Input, Value, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::ApplyVectorLocally(
	const FOpenPLX_Input& Input, FVector Value, bool bConvertUnits)
{
	check(IsInGameThread());
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (!SignalHandler.IsInitialized())
		return false;
	if (!(FOpenPLX_Utilities::GetResolvedValueLayout(Input) == EOpenPLX_ValueLayout::Vector3 ||
		  FOpenPLX_Utilities::GetResolvedValueLayout(Input) == EOpenPLX_ValueLayout::RPY))
	{
		LogTypeMismatchWarning("ApplyVectorLocally", Input.Name.ToString(), "Input");
		return false;
	}
	return SignalHandler.Send(Input, Value, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::SendVectorInterface(
	const FOpenPLX_Input& Input, FVector Value, bool bConvertUnits)
{
	if (SignalRerouter != nullptr)
		return SendVector(Input, Value, bConvertUnits);
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (LogIfNotInitialized(SignalHandler, *GetName(), TEXT("Vector"), Input))
		return false;
	return SignalHandler.Send(Input, Value, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::SendVectorByName(
	FName NameOrAlias, FVector Value, bool bConvertUnits)
{
	FOpenPLX_Input Input;
	const bool Found = GetInput(NameOrAlias, Input);
	if (!Found)
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("SendVectorByName: Unable to find Input matching Name or Alias '%s'."),
			*NameOrAlias.ToString());
		return false;
	}

	return SendVector(Input, Value, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::ReceiveVector(
	const FOpenPLX_Output& Output, FVector& OutValue, bool bConvertUnits)
{
	OutValue = {};
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (!SignalHandler.IsInitialized())
		return false;

	if (!(FOpenPLX_Utilities::GetResolvedValueLayout(Output) == EOpenPLX_ValueLayout::Vector3 ||
		  FOpenPLX_Utilities::GetResolvedValueLayout(Output) == EOpenPLX_ValueLayout::RPY))
	{
		LogTypeMismatchWarning("ReceiveVector", Output.Name.ToString(), "Output");
		return false;
	}

	return SignalHandler.Receive(Output, OutValue, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::ReceiveVectorInterface(
	const FOpenPLX_Output& Output, FVector& OutValue, bool bConvertUnits)
{
	OutValue = {};
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (LogIfNotInitialized(SignalHandler, *GetName(), TEXT("Vector"), Output))
		return false;
	return SignalHandler.Receive(Output, OutValue, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::ReceiveVectorByName(
	FName NameOrAlias, FVector& OutValue, bool bConvertUnits)
{
	OutValue = {};
	FOpenPLX_Output Output;
	const bool Found = GetOutput(NameOrAlias, Output);
	if (!Found)
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("ReceiveVectorByName: Unable to find Output matching Name or Alias '%s'."),
			*NameOrAlias.ToString());
		return false;
	}

	return ReceiveVector(Output, OutValue, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::SendInteger(
	const FOpenPLX_Input& Input, int64 Value, bool bConvertUnits)
{
	if (SignalRerouter != nullptr)
		return SignalRerouter->SendInteger(GetWorld(), Input, Value, bConvertUnits);
	return ApplyIntegerLocally(Input, Value, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::ApplyIntegerLocally(
	const FOpenPLX_Input& Input, int64 Value, bool bConvertUnits)
{
	check(IsInGameThread());
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (!SignalHandler.IsInitialized())
		return false;
	if (FOpenPLX_Utilities::GetResolvedValueLayout(Input) != EOpenPLX_ValueLayout::Integer)
	{
		LogTypeMismatchWarning("ApplyIntegerLocally", Input.Name.ToString(), "Input");
		return false;
	}
	return SignalHandler.Send(Input, Value, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::SendIntegerInterface(
	const FOpenPLX_Input& Input, int64 Value, bool bConvertUnits)
{
	if (SignalRerouter != nullptr)
		return SendInteger(Input, Value, bConvertUnits);
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (LogIfNotInitialized(SignalHandler, *GetName(), TEXT("Integer"), Input))
		return false;
	return SignalHandler.Send(Input, Value, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::SendIntegerByName(
	FName NameOrAlias, int64 Value, bool bConvertUnits)
{
	FOpenPLX_Input Input;
	const bool Found = GetInput(NameOrAlias, Input);
	if (!Found)
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("SendIntegerByName: Unable to find Input matching Name or Alias '%s'."),
			*NameOrAlias.ToString());
		return false;
	}

	return SendInteger(Input, Value, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::ReceiveInteger(
	const FOpenPLX_Output& Output, int64& OutValue, bool bConvertUnits)
{
	OutValue = {};
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (!SignalHandler.IsInitialized())
		return false;

	if (FOpenPLX_Utilities::GetResolvedValueLayout(Output) != EOpenPLX_ValueLayout::Integer)
	{
		LogTypeMismatchWarning("ReceiveInteger", Output.Name.ToString(), "Output");
		return false;
	}

	return SignalHandler.Receive(Output, OutValue, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::ReceiveIntegerInterface(
	const FOpenPLX_Output& Output, int64& OutValue, bool bConvertUnits)
{
	OutValue = {};
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (LogIfNotInitialized(SignalHandler, *GetName(), TEXT("Integer"), Output))
		return false;
	return SignalHandler.Receive(Output, OutValue, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::ReceiveIntegerByName(
	FName NameOrAlias, int64& OutValue, bool bConvertUnits)
{
	OutValue = {};
	FOpenPLX_Output Output;
	const bool Found = GetOutput(NameOrAlias, Output);
	if (!Found)
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("ReceiveIntegerByName: Unable to find Output matching Name or Alias '%s'."),
			*NameOrAlias.ToString());
		return false;
	}

	return ReceiveInteger(Output, OutValue, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::SendBoolean(
	const FOpenPLX_Input& Input, bool Value, bool bConvertUnits)
{
	if (SignalRerouter != nullptr)
		return SignalRerouter->SendBoolean(GetWorld(), Input, Value, bConvertUnits);
	return ApplyBooleanLocally(Input, Value, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::ApplyBooleanLocally(
	const FOpenPLX_Input& Input, bool Value, bool bConvertUnits)
{
	check(IsInGameThread());
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (!SignalHandler.IsInitialized())
		return false;
	if (FOpenPLX_Utilities::GetResolvedValueLayout(Input) != EOpenPLX_ValueLayout::Boolean)
	{
		LogTypeMismatchWarning("ApplyBooleanLocally", Input.Name.ToString(), "Input");
		return false;
	}
	return SignalHandler.Send(Input, Value, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::SendBooleanInterface(
	const FOpenPLX_Input& Input, bool Value, bool bConvertUnits)
{
	if (SignalRerouter != nullptr)
		return SendBoolean(Input, Value, bConvertUnits);
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (LogIfNotInitialized(SignalHandler, *GetName(), TEXT("Boolean"), Input))
		return false;
	return SignalHandler.Send(Input, Value, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::SendBooleanByName(
	FName NameOrAlias, bool Value, bool bConvertUnits)
{
	FOpenPLX_Input Input;
	const bool Found = GetInput(NameOrAlias, Input);
	if (!Found)
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("SendBooleanByName: Unable to find Input matching Name or Alias '%s'."),
			*NameOrAlias.ToString());
		return false;
	}

	return SendBoolean(Input, Value, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::ReceiveBoolean(
	const FOpenPLX_Output& Output, bool& OutValue, bool bConvertUnits)
{
	OutValue = {};
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (!SignalHandler.IsInitialized())
		return false;

	if (FOpenPLX_Utilities::GetResolvedValueLayout(Output) != EOpenPLX_ValueLayout::Boolean)
	{
		LogTypeMismatchWarning("ReceiveBoolean", Output.Name.ToString(), "Output");
		return false;
	}

	return SignalHandler.Receive(Output, OutValue, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::ReceiveBooleanInterface(
	const FOpenPLX_Output& Output, bool& OutValue, bool bConvertUnits)
{
	OutValue = {};
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (LogIfNotInitialized(SignalHandler, *GetName(), TEXT("Boolean"), Output))
		return false;
	return SignalHandler.Receive(Output, OutValue, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::ReceiveBooleanByName(
	FName NameOrAlias, bool& OutValue, bool bConvertUnits)
{
	OutValue = {};
	FOpenPLX_Output Output;
	const bool Found = GetOutput(NameOrAlias, Output);
	if (!Found)
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("ReceiveBooleanByName: Unable to find Output matching Name or Alias '%s'."),
			*NameOrAlias.ToString());
		return false;
	}

	return ReceiveBoolean(Output, OutValue, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::SendCameraCapture(
	const FOpenPLX_Input& Input, bool Value)
{
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (!SignalHandler.IsInitialized())
		return false;

	if (Input.Type != EOpenPLX_InputType::CameraCaptureInput)
	{
		LogTypeMismatchWarning("SendCameraCapture", Input.Name.ToString(), "Input");
		return false;
	}

	return SignalHandler.Send(Input, Value);
}

bool UOpenPLX_SignalHandlerComponent::SendCameraCaptureByName(FName NameOrAlias, bool Value)
{
	FOpenPLX_Input Input;
	const bool Found = GetInput(NameOrAlias, Input);
	if (!Found)
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("SendCameraCaptureByName: Unable to find Input matching Name or Alias '%s'."),
			*NameOrAlias.ToString());
		return false;
	}

	return SendCameraCapture(Input, Value);
}

bool UOpenPLX_SignalHandlerComponent::ReceiveCameraColorOutput(
	const FOpenPLX_Output& Output, FOpenPLXCameraColorOutputView& OutView)
{
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (!SignalHandler.IsInitialized())
		return false;

	if (!FOpenPLX_Utilities::IsCameraColorOutputType(Output.Type))
	{
		LogTypeMismatchWarning("ReceiveCameraColorOutput", Output.Name.ToString(), "Output");
		return false;
	}

	return SignalHandler.ReceiveCameraColorOutput(Output, OutView);
}

bool UOpenPLX_SignalHandlerComponent::ReceiveCameraColorOutputByName(
	FName NameOrAlias, FOpenPLXCameraColorOutputView& OutView)
{
	FOpenPLX_Output Output;
	const bool Found = GetOutput(NameOrAlias, Output);
	if (!Found)
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT(
				"ReceiveCameraColorOutputByName: Unable to find Output matching Name or Alias "
				"'%s'."),
			*NameOrAlias.ToString());
		return false;
	}

	return ReceiveCameraColorOutput(Output, OutView);
}

bool UOpenPLX_SignalHandlerComponent::ReceiveLidarOutput(
	const FOpenPLX_Output& Output, FOpenPLXLidarOutputView& OutView, bool bConvertUnits)
{
	OutView = {};
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (!SignalHandler.IsInitialized())
		return false;

	if (FOpenPLX_Utilities::GetResolvedValueLayout(Output) != EOpenPLX_ValueLayout::Lidar)
	{
		LogTypeMismatchWarning("ReceiveLidarOutput", Output.Name.ToString(), "Output");
		return false;
	}

	return SignalHandler.ReceiveLidarOutput(Output, OutView, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::ReceiveLidarOutputByName(
	FName NameOrAlias, FOpenPLXLidarOutputView& OutView, bool bConvertUnits)
{
	OutView = {};
	FOpenPLX_Output Output;
	const bool Found = GetOutput(NameOrAlias, Output);
	if (!Found)
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("ReceiveLidarOutputByName: Unable to find Output matching Name or Alias '%s'."),
			*NameOrAlias.ToString());
		return false;
	}

	return ReceiveLidarOutput(Output, OutView, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::ReceiveIMUOutput(
	const FOpenPLX_Output& Output, FOpenPLXIMUOutputView& OutView, bool bConvertUnits)
{
	OutView = {};
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	if (!SignalHandler.IsInitialized())
		return false;

	if (FOpenPLX_Utilities::GetResolvedValueLayout(Output) != EOpenPLX_ValueLayout::IMU)
	{
		LogTypeMismatchWarning("ReceiveIMUOutput", Output.Name.ToString(), "Output");
		return false;
	}

	return SignalHandler.ReceiveIMUOutput(Output, OutView, bConvertUnits);
}

bool UOpenPLX_SignalHandlerComponent::ReceiveIMUOutputByName(
	FName NameOrAlias, FOpenPLXIMUOutputView& OutView, bool bConvertUnits)
{
	OutView = {};
	FOpenPLX_Output Output;
	const bool Found = GetOutput(NameOrAlias, Output);
	if (!Found)
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT("ReceiveIMUOutputByName: Unable to find Output matching Name or Alias '%s'."),
			*NameOrAlias.ToString());
		return false;
	}

	return ReceiveIMUOutput(Output, OutView, bConvertUnits);
}

UOpenPLX_SignalHandlerComponent::FOnInitializing& UOpenPLX_SignalHandlerComponent::OnInitializing()
{
	static FOnInitializing Event;
	return Event;
}

void UOpenPLX_SignalHandlerComponent::InitializeComponent()
{
	Super::InitializeComponent();
	OnInitializing().Broadcast(*this);
}

void UOpenPLX_SignalHandlerComponent::BeginPlay()
{
	using namespace OpenPLX_SignalHandlerComponent_helpers;
	Super::BeginPlay();

	if (SignalHandler.IsInitialized() || GIsReconstructingBlueprintInstances)
		return;

	auto PLXFile = GetOpenPLXFilePath(GetOwner());
	if (!PLXFile.IsSet())
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT(
				"UOpenPLX_SignalHandlerComponent '%s' in '%s' was unable to get OpenPLX file path "
				"from UAGX_ModelSourceComponent. OpenPLX Signals will not work properly."),
			*GetName(), *GetLabelSafe(GetOwner()));
		return;
	}

	auto Sim = UAGX_Simulation::GetFrom(this);
	auto SimulationBarrier = Sim != nullptr ? Sim->GetNative() : nullptr;
	if (SimulationBarrier == nullptr)
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT(
				"OpenPLX Signal Hander Component in '%s' was unable to get the native AGX "
				"Simulation. Signal handling may not work."),
			*GetLabelSafe(GetOwner()));
		return;
	}

	auto PLXModelRegistry = UOpenPLX_ModelRegistry::GetFrom(GetWorld());
	auto PLXModelRegistryBarrier =
		PLXModelRegistry != nullptr ? PLXModelRegistry->GetNative() : nullptr;
	if (PLXModelRegistryBarrier == nullptr)
	{
		UE_LOG(
			LogAGX, Warning,
			TEXT(
				"OpenPLX Signal Hander Component in '%s' was unable to get the model registry "
				"barrier object. Signal handling may not work."),
			*GetLabelSafe(GetOwner()));
		return;
	}

	// Collect all relevant AGX objects in the same AActor as us.
	FOpenPLXMappingBarriersCollection Barriers;
	Barriers.Constraints =
		CollectBarriers<FConstraintBarrier, UAGX_ConstraintComponent>(GetOwner());
	Barriers.Bodies = CollectBarriers<FRigidBodyBarrier, UAGX_RigidBodyComponent>(GetOwner());
	Barriers.Cameras = CollectBarriers<FSensorBarrier, UAGX_CameraSensorComponent>(GetOwner());
	Barriers.ObserverFrames =
		CollectBarriers<FObserverFrameBarrier, UAGX_ObserverFrameComponent>(GetOwner());
	Barriers.IMUs = CollectBarriers<FSensorBarrier, UAGX_IMUSensorComponent>(GetOwner());
	Barriers.Lidars = CollectBarriers<FSensorBarrier, UAGX_LidarSensorComponent>(GetOwner());
	Barriers.Steerings =
		CollectBarriers<FSteeringBarrier, UAGX_SteeringComponent>(GetOwner());
	auto Env = UAGX_SensorEnvironmentSubsystem::GetFrom(this);

	// Initialize SignalHandler in Barrier module.
	SignalHandler.Init(*PLXFile, *SimulationBarrier, Env->GetNative(), *PLXModelRegistryBarrier, Barriers);
}

void UOpenPLX_SignalHandlerComponent::EndPlay(const EEndPlayReason::Type Reason)
{
	Super::EndPlay(Reason);
	if (!GIsReconstructingBlueprintInstances)
		SignalHandler.ReleaseNatives();
}

TStructOnScope<FActorComponentInstanceData>
UOpenPLX_SignalHandlerComponent::GetComponentInstanceData() const
{
	return MakeStructOnScope<FActorComponentInstanceData, FOpenPLX_SignalHandlerInstanceData>(
		*this);
}

void UOpenPLX_SignalHandlerComponent::CopyFrom(
	const TArray<FOpenPLX_Input>& InInputs, TArray<FOpenPLX_Output> InOutputs,
	FAGX_ImportContext* Context)
{
	for (const auto& Input : InInputs)
	{
		Inputs.Add(Input.Name, Input);
		if (!Input.Alias.IsNone())
			InputAliases.Add(Input.Alias, Input.Name);
	}

	for (const auto& Output : InOutputs)
	{
		Outputs.Add(Output.Name, Output);
		if (!Output.Alias.IsNone())
			OutputAliases.Add(Output.Alias, Output.Name);
	}

	if (Context != nullptr)
	{
		AGX_CHECK(Context->SignalHandler == nullptr);
		Context->SignalHandler = this;
	}
}

void UOpenPLX_SignalHandlerComponent::SetNativeAddresses(
	const FOpenPLX_SignalHandlerNativeAddresses& Addresses)
{
	SignalHandler.SetNativeAddresses(Addresses);
}

FOpenPLX_SignalHandlerNativeAddresses UOpenPLX_SignalHandlerComponent::GetNativeAddresses() const
{
	return SignalHandler.GetNativeAddresses();
}
