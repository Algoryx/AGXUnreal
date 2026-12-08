// Copyright 2026, Algoryx Simulation AB.

#include "Utilities/PLXUtilitiesInternal.h"

// AGX Dynamics for Unreal includes.
#include "AGX_LogCategory.h"
#include "AGX_Check.h"
#include "BarrierOnly/AGXRefs.h"
#include "BarrierOnly/AGXTypeConversions.h"
#include "BarrierOnly/OpenPLX/OpenPLXRefs.h"
#include "BarrierOnly/Vehicle/SteeringRef.h"
#include "Constraints/ConstraintBarrier.h"
#include "ObserverFrameBarrier.h"
#include "OpenPLX/OpenPLXMappingBarriersCollection.h"
#include "Sensors/CameraBarrier.h"
#include "Sensors/CameraOutputColorBarrier.h"
#include "Sensors/IMUBarrier.h"
#include "Sensors/LidarBarrier.h"
#include "Sensors/SensorEnvironmentBarrier.h"
#include "Sensors/SensorRef.h"
#include "SimulationBarrier.h"
#include "Utilities/OpenPLXUtilities.h"
#include "Utilities/PLXControlMetadata.h"
#include "Vehicle/SteeringBarrier.h"

// AGX Dynamics includes.
#include "BeginAGXIncludes.h"
#include <agx/String.h>
#include <agxSDK/Simulation.h>
#include <agxSensor/Camera.h>
#include <agxSensor/IMU.h>
#include <agxSensor/Lidar.h>
#include <agxUtil/agxUtil.h>
#include "EndAGXIncludes.h"

// OpenPLX includes.
#include "BeginAGXIncludes.h"
#include "openplx/AGX/AGX_all.h"
#include "openplx/LoadParams.h"
#include "openplx/LoadResult.h"
#include "openplx/OpenPlxContext.h"
#include "openplx/OpenPlxContextInternal.h"
#include "openplx/OpenPlxCoreApi.h"
#include "agxOpenPLX/AgxMetadata.h"
#include "agxOpenPLX/AgxOpenPlxApi.h"
#include "agxOpenPLX/OpenPlxDriveTrainMapper.h"
#include "agxOpenPLX/OpenPlxSensorsMapper.h"
#include "openplx/Control/Control_all.h"
#include "openplx/DriveTrain/Signals/AutomaticClutchEngagementDurationInput.h"
#include "openplx/DriveTrain/Signals/AutomaticClutchDisengagementDurationInput.h"
#include "openplx/DriveTrain/Signals/TorqueConverterPumpTorqueOutput.h"
#include "openplx/DriveTrain/Signals/TorqueConverterTurbineTorqueOutput.h"
#include "openplx/MachineModeling/MachineModeling_all.h"
#include "openplx/Math/Math_all.h"

#include "openplx/Physics/Physics_all.h"
#include "openplx/Physics/Signals/AngularVelocity1DInput.h"
#include "openplx/Physics/Signals/EnableInteractionInput.h"
#include "openplx/Physics/Signals/Force1DInput.h"
#include "openplx/Physics/Signals/Force1DOutput.h"
#include "openplx/Physics/Signals/ForceRangeInput.h"
#include "openplx/Physics/Signals/ForceRangeOutput.h"
#include "openplx/Physics/Signals/IntInput.h"
#include "openplx/Physics/Signals/LinearVelocity1DInput.h"
#include "openplx/Physics/Signals/MassOutput.h"
#include "openplx/Physics/Signals/Position1DInput.h"
#include "openplx/Physics/Signals/Position1DOutput.h"
#include "openplx/Physics/Signals/RatioOutput.h"
#include "openplx/Physics/Signals/SignalInterface.h"
#include "openplx/Physics/Signals/Torque1DInput.h"
#include "openplx/Physics/Signals/TorqueRangeInput.h"
#include "openplx/Physics/Signals/TorqueRangeOutput.h"
#include "openplx/Physics1D/Physics1D_all.h"
#include "openplx/Physics3D/Physics3D_all.h"
#include "openplx/Physics3D/Signals/AngularVelocity3DInput.h"
#include "openplx/Physics3D/Signals/AngularVelocity3DOutput.h"
#include "openplx/Physics3D/Signals/Force3DOutput.h"
#include "openplx/Physics3D/Signals/LinearVelocity3DOutput.h"
#include "openplx/Physics3D/Signals/Position3DOutput.h"
#include "openplx/Physics3D/Signals/RPYOutput.h"
#include "openplx/Physics3D/Signals/Torque3DInput.h"
#include "openplx/Physics3D/Signals/Torque3DOutput.h"
#include "openplx/Sensors/IMULogic.h"
#include "openplx/Sensors/Signals/CameraCaptureInput.h"
#include "openplx/Sensors/Signals/LidarOutput.h"

#include "openplx/DriveTrain/DriveTrain_all.h"
#include "openplx/Robotics/Robotics_all.h"
#include "openplx/Simulation/Simulation_all.h"
#include "openplx/Vehicles/Vehicles_all.h"
#include "openplx/Sensors/Sensors_all.h"
#include "openplx/Terrain/Terrain_all.h"
#include "openplx/Visuals/Visuals_all.h"
#include "openplx/Urdf/Urdf_all.h"
#include "EndAGXIncludes.h"

// Unreal Engine includes.
#include "Misc/Paths.h"

// Standard library includes.
#include <unordered_set>
#include <utility>

namespace PLXUtilities_helpers
{
	std::shared_ptr<openplx::Core::Api::OpenPlxContext> CreatePLXContext(
		std::shared_ptr<agxopenplx::AgxCache> AGXCache)
	{
		const TArray<FString> PLXBundlesPaths = FOpenPLXUtilities::GetBundlePaths();
		std::vector<std::string> BundlePaths = ToStdStringVector(PLXBundlesPaths);
		auto PLXCtx = std::make_shared<openplx::Core::Api::OpenPlxContext>(BundlePaths);

		auto InternalContext = openplx::Core::Api::OpenPlxContextInternal::fromContext(*PLXCtx);
		auto EvalCtx = InternalContext->evaluatorContext().get();

		Math_register_factories(EvalCtx);
		Physics_register_factories(EvalCtx);
		Physics1D_register_factories(EvalCtx);
		Physics3D_register_factories(EvalCtx);
		DriveTrain_register_factories(EvalCtx);
		Robotics_register_factories(EvalCtx);
		Simulation_register_factories(EvalCtx);
		Vehicles_register_factories(EvalCtx);
		Sensors_register_factories(EvalCtx);
		Terrain_register_factories(EvalCtx);
		Visuals_register_factories(EvalCtx);
		MachineModeling_register_factories(EvalCtx);
		Urdf_register_factories(EvalCtx);
		Control_register_factories(EvalCtx);
		AGX_register_factories(EvalCtx);

		agxopenplx::register_plugins(*PLXCtx, AGXCache);
		return PLXCtx;
	}

	openplx::Core::ObjectPtr LoadModelFromFile(
		const std::string& OpenPLXFile, std::shared_ptr<agxopenplx::AgxCache> AGXCache)
	{
		auto Context = CreatePLXContext(AGXCache);
		if (Context == nullptr)
		{
			UE_LOG(LogAGX, Error, TEXT("Error Creating OpenPLX Context"));
			return nullptr;
		}

		openplx::Core::ObjectPtr LoadedModel;
		auto LogErrors = [&]()
		{
			return FPLXUtilitiesInternal::LogErrorsSafe(
				Context->getErrors(), TEXT("LoadModelFromFile got OpenPLX Error: "));
		};

		try
		{
			// withPath moves from its argument, which must be allocated by AGX rather than Unreal.
			const agx::String FilePath = OpenPLXFile;
			std::string FilePathAGXAllocated = agxUtil::copyContainerMemory(FilePath);
			auto Params = openplx::LoadParams().withModelNameAsNamePrefix(true);
			LoadedModel =
				openplx::load(*Context, Params.withPath(std::move(FilePathAGXAllocated))).root();
		}
		catch (const std::runtime_error& Excep)
		{
			UE_LOG(
				LogAGX, Error, TEXT("LoadModelFromFile: Could not read OpenPLX file '%s':\n\n%s"),
				*Convert(OpenPLXFile), UTF8_TO_TCHAR(Excep.what()));
			LogErrors();
			return nullptr;
		}

		if (LogErrors())
			return nullptr;

		return LoadedModel;
	}

	template <typename T>
	std::optional<std::string> FindKeyByObject(
		const std::vector<std::pair<std::string, T>>& Lookup, const T& Object)
	{
		for (const auto& Pair : Lookup)
		{
			if (Pair.second == Object)
				return Pair.first;
		}

		return std::nullopt;
	}
}

openplx::Core::ObjectPtr FPLXUtilitiesInternal::LoadModel(
	const FString& Filename, std::shared_ptr<agxopenplx::AgxCache> AGXCache)
{
	if (!FPaths::FileExists(Filename))
	{
		UE_LOG(
			LogAGX, Warning, TEXT("Could not read OpenPLX file '%s'. The file does not exist."),
			*Filename);
		return nullptr;
	}

	return PLXUtilities_helpers::LoadModelFromFile(Convert(Filename), AGXCache);
}

bool FPLXUtilitiesInternal::HasInputs(openplx::Physics3D::System* System)
{
	if (System == nullptr)
		return false;

	return GetNestedObjects<openplx::Physics::Signals::Input>(*System).size() > 0;
}

bool FPLXUtilitiesInternal::HasOutputs(openplx::Physics3D::System* System)
{
	if (System == nullptr)
		return false;

	return GetNestedObjects<openplx::Physics::Signals::Output>(*System).size() > 0;
}

TArray<FOpenPLX_Input> FPLXUtilitiesInternal::GetInputs(openplx::Physics3D::System* System)
{
	using namespace std::literals::string_literals;

	TArray<FOpenPLX_Input> Inputs;
	if (System == nullptr)
		return Inputs;

	std::vector<std::pair<std::string, std::shared_ptr<openplx::Physics::Signals::Input>>>
		SigInterfInputs;
	auto SignalInterfaces = GetNestedObjects<openplx::Physics::Signals::SignalInterface>(*System);
	for (auto SignalInterface : SignalInterfaces)
	{
		if (SignalInterface == nullptr)
			continue;

		for (auto Entry : GetEntries<openplx::Physics::Signals::Input>(*SignalInterface))
			SigInterfInputs.push_back(Entry);
	}

	auto InputsPLX = GetNestedObjects<openplx::Physics::Signals::Input>(*System);
	Inputs.Reserve(InputsPLX.size());
	for (auto& Input : InputsPLX)
	{
		if (Input == nullptr)
			continue;

		auto OptionalAlias = PLXUtilities_helpers::FindKeyByObject(SigInterfInputs, Input);
		const FString Alias = Convert(OptionalAlias.value_or(""s));
		FOpenPLX_Input Imported(
			ConvertStrToName(Input->getName()), FName(*Alias), GetInputType(*Input));
		PLXControlMetadata::Resolve(*Input, Imported);
		Inputs.Add(Imported);
		if (Imported.ValueLayout == EOpenPLX_ValueLayout::Unsupported)
		{
			UE_LOG(
				LogAGX, Warning,
				TEXT("Imported unsupported OpenPLX Input: %s. The Input may not work as expected."),
				*Convert(Input->getName()));
		}
	}
	return Inputs;
}

TArray<FOpenPLX_Output> FPLXUtilitiesInternal::GetOutputs(openplx::Physics3D::System* System)
{
	using namespace std::literals::string_literals;

	TArray<FOpenPLX_Output> Outputs;
	if (System == nullptr)
		return Outputs;

	std::vector<std::pair<std::string, std::shared_ptr<openplx::Physics::Signals::Output>>>
		SigInterfOutputs;
	auto SignalInterfaces = GetNestedObjects<openplx::Physics::Signals::SignalInterface>(*System);
	for (auto SignalInterface : SignalInterfaces)
	{
		if (SignalInterface == nullptr)
			continue;

		for (auto Entry : GetEntries<openplx::Physics::Signals::Output>(*SignalInterface))
			SigInterfOutputs.push_back(Entry);
	}

	auto OutputsPLX = GetNestedObjects<openplx::Physics::Signals::Output>(*System);
	Outputs.Reserve(OutputsPLX.size());
	for (auto& Output : OutputsPLX)
	{
		if (Output == nullptr)
			continue;

		auto OptionalAlias = PLXUtilities_helpers::FindKeyByObject(SigInterfOutputs, Output);
		const FString Alias = Convert(OptionalAlias.value_or(""s));
		FOpenPLX_Output Imported(
			ConvertStrToName(Output->getName()), FName(*Alias), GetOutputType(*Output),
			Output->enabled());
		PLXControlMetadata::Resolve(*Output, Imported);
		Outputs.Add(Imported);
		if (Imported.ValueLayout == EOpenPLX_ValueLayout::Unsupported)
		{
			UE_LOG(
				LogAGX, Warning,
				TEXT("Imported unsupported OpenPLX Output: %s. The Output may not work as "
					 "expected."),
				*Convert(Output->getName()));
		}
	}
	return Outputs;
}

EOpenPLX_InputType FPLXUtilitiesInternal::GetInputType(
	const openplx::Physics::Signals::Input& Input)
{
	using namespace openplx::Physics::Signals;
	using namespace openplx::Physics3D::Signals;
	using namespace openplx::DriveTrain::Signals;
	using namespace openplx::Sensors::Signals;

	if (dynamic_cast<const AutomaticClutchEngagementDurationInput*>(&Input))
	{
		return EOpenPLX_InputType::AutomaticClutchEngagementDurationInput;
	}
	if (dynamic_cast<const AutomaticClutchDisengagementDurationInput*>(&Input))
	{
		return EOpenPLX_InputType::AutomaticClutchDisengagementDurationInput;
	}
	if (dynamic_cast<const DurationInput*>(&Input))
	{
		return EOpenPLX_InputType::DurationInput;
	}
	if (dynamic_cast<const AngleInput*>(&Input))
	{
		return EOpenPLX_InputType::AngleInput;
	}
	if (dynamic_cast<const AngularVelocity1DInput*>(&Input))
	{
		return EOpenPLX_InputType::AngularVelocity1DInput;
	}
	if (dynamic_cast<const FractionInput*>(&Input))
	{
		return EOpenPLX_InputType::FractionInput;
	}
	if (dynamic_cast<const Force1DInput*>(&Input))
	{
		return EOpenPLX_InputType::Force1DInput;
	}
	if (dynamic_cast<const LinearVelocity1DInput*>(&Input))
	{
		return EOpenPLX_InputType::LinearVelocity1DInput;
	}
	if (dynamic_cast<const Position1DInput*>(&Input))
	{
		return EOpenPLX_InputType::Position1DInput;
	}
	if (dynamic_cast<const Torque1DInput*>(&Input))
	{
		return EOpenPLX_InputType::Torque1DInput;
	}
	if (dynamic_cast<const ForceRangeInput*>(&Input))
	{
		return EOpenPLX_InputType::ForceRangeInput;
	}
	if (dynamic_cast<const TorqueRangeInput*>(&Input))
	{
		return EOpenPLX_InputType::TorqueRangeInput;
	}
	if (dynamic_cast<const AngularVelocity3DInput*>(&Input))
	{
		return EOpenPLX_InputType::AngularVelocity3DInput;
	}
	if (dynamic_cast<const LinearVelocity3DInput*>(&Input))
	{
		return EOpenPLX_InputType::LinearVelocity3DInput;
	}
	if (dynamic_cast<const Torque3DInput*>(&Input))
	{
		return EOpenPLX_InputType::Torque3DInput;
	}
	if (dynamic_cast<const IntInput*>(&Input))
	{
		return EOpenPLX_InputType::IntInput;
	}
	if (dynamic_cast<const TorqueConverterLockUpInput*>(&Input))
	{
		return EOpenPLX_InputType::TorqueConverterLockUpInput;
	}
	if (dynamic_cast<const CameraCaptureInput*>(&Input))
	{
		return EOpenPLX_InputType::CameraCaptureInput;
	}
	if (dynamic_cast<const EngageInput*>(&Input))
	{
		return EOpenPLX_InputType::EngageInput;
	}
	if (dynamic_cast<const ActivateInput*>(&Input))
	{
		return EOpenPLX_InputType::ActivateInput;
	}
	if (dynamic_cast<const EnableInteractionInput*>(&Input))
	{
		return EOpenPLX_InputType::EnableInteractionInput;
	}
	if (dynamic_cast<const BoolInput*>(&Input))
	{
		return EOpenPLX_InputType::BoolInput;
	}

	return EOpenPLX_InputType::Unknown;
}

EOpenPLX_OutputType FPLXUtilitiesInternal::GetOutputType(
	const openplx::Physics::Signals::Output& Output)
{
	using namespace openplx::Physics::Signals;
	using namespace openplx::Physics3D::Signals;
	using namespace openplx::DriveTrain::Signals;
	using namespace openplx::Sensors::Signals;

	if (dynamic_cast<const AutomaticClutchEngagementDurationOutput*>(&Output))
	{
		return EOpenPLX_OutputType::AutomaticClutchEngagementDurationOutput;
	}
	if (dynamic_cast<const AutomaticClutchDisengagementDurationOutput*>(&Output))
	{
		return EOpenPLX_OutputType::AutomaticClutchDisengagementDurationOutput;
	}
	if (dynamic_cast<const DurationOutput*>(&Output))
	{
		return EOpenPLX_OutputType::DurationOutput;
	}
	if (dynamic_cast<const MateConnector::Acceleration3DOutput*>(&Output))
	{
		return EOpenPLX_OutputType::MateConnectorAcceleration3DOutput;
	}
	if (dynamic_cast<const AngleOutput*>(&Output))
	{
		return EOpenPLX_OutputType::AngleOutput;
	}
	if (dynamic_cast<const MateConnector::AngularAcceleration3DOutput*>(&Output))
	{
		return EOpenPLX_OutputType::MateConnectorAngularAcceleration3DOutput;
	}
	if (dynamic_cast<const MateConnector::AngularVelocity3DOutput*>(&Output))
	{
		return EOpenPLX_OutputType::MateConnectorAngularVelocity3DOutput;
	}
	if (dynamic_cast<const MateConnector::LinearVelocity3DOutput*>(&Output))
	{
		return EOpenPLX_OutputType::MateConnectorLinearVelocity3DOutput;
	}
	if (dynamic_cast<const MateConnector::PositionOutput*>(&Output))
	{
		return EOpenPLX_OutputType::MateConnectorPositionOutput;
	}
	if (dynamic_cast<const MateConnector::RPYOutput*>(&Output))
	{
		return EOpenPLX_OutputType::MateConnectorRPYOutput;
	}
	if (dynamic_cast<const AngularVelocity1DOutput*>(&Output))
	{
		return EOpenPLX_OutputType::AngularVelocity1DOutput;
	}
	if (dynamic_cast<const FractionOutput*>(&Output))
	{
		return EOpenPLX_OutputType::FractionOutput;
	}
	if (dynamic_cast<const Force1DOutput*>(&Output))
	{
		return EOpenPLX_OutputType::Force1DOutput;
	}
	if (dynamic_cast<const LinearVelocity1DOutput*>(&Output))
	{
		return EOpenPLX_OutputType::LinearVelocity1DOutput;
	}
	if (dynamic_cast<const MassOutput*>(&Output))
	{
		return EOpenPLX_OutputType::MassOutput;
	}
	if (dynamic_cast<const Position1DOutput*>(&Output))
	{
		return EOpenPLX_OutputType::Position1DOutput;
	}
	if (dynamic_cast<const Position3DOutput*>(&Output))
	{
		return EOpenPLX_OutputType::Position3DOutput;
	}
	if (dynamic_cast<const RatioOutput*>(&Output))
	{
		return EOpenPLX_OutputType::RatioOutput;
	}
	if (dynamic_cast<const RelativeVelocity1DOutput*>(&Output))
	{
		return EOpenPLX_OutputType::RelativeVelocity1DOutput;
	}
	if (dynamic_cast<const RpmOutput*>(&Output))
	{
		return EOpenPLX_OutputType::RpmOutput;
	}
	if (dynamic_cast<const RPYOutput*>(&Output))
	{
		return EOpenPLX_OutputType::RPYOutput;
	}
	if (dynamic_cast<const openplx::Physics3D::Signals::Torque3DOutput*>(&Output))
	{
		return EOpenPLX_OutputType::Torque3DOutput;
	}
	if (dynamic_cast<const Torque1DOutput*>(&Output))
	{
		return EOpenPLX_OutputType::Torque1DOutput;
	}
	if (dynamic_cast<const TorqueConverterPumpTorqueOutput*>(&Output))
	{
		return EOpenPLX_OutputType::TorqueConverterPumpTorqueOutput;
	}
	if (dynamic_cast<const TorqueConverterTurbineTorqueOutput*>(&Output))
	{
		return EOpenPLX_OutputType::TorqueConverterTurbineTorqueOutput;
	}
	if (dynamic_cast<const ForceRangeOutput*>(&Output))
	{
		return EOpenPLX_OutputType::ForceRangeOutput;
	}
	if (dynamic_cast<const TorqueRangeOutput*>(&Output))
	{
		return EOpenPLX_OutputType::TorqueRangeOutput;
	}
	if (dynamic_cast<const AngularVelocity3DOutput*>(&Output))
	{
		return EOpenPLX_OutputType::AngularVelocity3DOutput;
	}
	if (dynamic_cast<const Force3DOutput*>(&Output))
	{
		return EOpenPLX_OutputType::Force3DOutput;
	}
	if (dynamic_cast<const LinearVelocity3DOutput*>(&Output))
	{
		return EOpenPLX_OutputType::LinearVelocity3DOutput;
	}
	if (dynamic_cast<const IntOutput*>(&Output))
	{
		return EOpenPLX_OutputType::IntOutput;
	}
	if (dynamic_cast<const TorqueConverterLockedUpOutput*>(&Output))
	{
		return EOpenPLX_OutputType::TorqueConverterLockedUpOutput;
	}
	if (dynamic_cast<const EngagedOutput*>(&Output))
	{
		return EOpenPLX_OutputType::EngagedOutput;
	}
	if (dynamic_cast<const ActivatedOutput*>(&Output))
	{
		return EOpenPLX_OutputType::ActivatedOutput;
	}
	if (dynamic_cast<const InteractionEnabledOutput*>(&Output))
	{
		return EOpenPLX_OutputType::InteractionEnabledOutput;
	}
	if (dynamic_cast<const BoolOutput*>(&Output))
	{
		return EOpenPLX_OutputType::BoolOutput;
	}
	if (dynamic_cast<const IMUOutput*>(&Output))
	{
		return EOpenPLX_OutputType::IMUOutput;
	}
	if (dynamic_cast<const LidarOutput*>(&Output))
	{
		return EOpenPLX_OutputType::LidarOutput;
	}
	if (dynamic_cast<const CameraColorOutput*>(&Output))
	{
		return EOpenPLX_OutputType::CameraColorOutput;
	}

	return EOpenPLX_OutputType::Unknown;
}

std::string FPLXUtilitiesInternal::BuildBundlePathsString(const TArray<FString>& Paths)
{
	std::string Result;
	for (int32 i = 0; i < Paths.Num(); ++i)
	{
		Result += ToStdString(Paths[i]);
		if (i < Paths.Num() - 1)
		{
			Result += ";";
		}
	}

	return Result;
}

std::unordered_set<openplx::Core::ObjectPtr> FPLXUtilitiesInternal::GetNestedObjectFields(
	openplx::Core::Object& Object)
{
	std::unordered_set<openplx::Core::ObjectPtr> ObjectFields;
	GetNestedObjectFields(Object, ObjectFields);
	return ObjectFields;
}

void FPLXUtilitiesInternal::GetNestedObjectFields(
	openplx::Core::Object& Object, std::unordered_set<openplx::Core::ObjectPtr>& Output)
{
	std::vector<openplx::Core::ObjectPtr> Fields = GetObjectFields(Object);
	for (auto& Field : Fields)
	{
		if (Field == nullptr)
			continue;
		if (Output.find(Field) != Output.end())
			continue;

		Output.insert(Field);
		GetNestedObjectFields(*Field, Output);
	}

	agxopenplx::freeContainerMemory(Fields);
}

std::vector<openplx::Core::ObjectPtr> FPLXUtilitiesInternal::GetObjectFields(
	openplx::Core::Object& Object)
{
	std::vector<openplx::Core::ObjectPtr> Result;
	if (auto System = dynamic_cast<openplx::Physics3D::System*>(&Object))
	{
		// See openplx::Physics3D::System::extractObjectFieldsTo.
		System->extractObjectFieldsTo(Result);
	}

	Object.extractObjectFieldsTo(Result);
	return Result;
}

TArray<FString> FPLXUtilitiesInternal::GetErrorStrings(const openplx::Errors& Errors)
{
	TArray<FString> ErrorStrs;
	std::vector<std::string> ErrorStrsPlx = agxopenplx::get_error_strings(Errors);

	for (auto& Err : ErrorStrsPlx)
	{
		ErrorStrs.Add(Convert(Err));
	}

	agxUtil::freeContainerMemory(ErrorStrsPlx);
	return ErrorStrs;
}

bool FPLXUtilitiesInternal::LogErrorsSafe(
	openplx::Errors&& Errors, const FString& ErrorMessagePostfix)
{
	if (Errors.size() > 0)
	{
		for (auto Err : GetErrorStrings(Errors))
		{
			UE_LOG(LogAGX, Error, TEXT("%s%s"), *ErrorMessagePostfix, *Err);
		}
		agxopenplx::freeContainerMemory(Errors);
		return true;
	}

	return false;
}

agxSDK::AssemblyRef FPLXUtilitiesInternal::MapRuntimeObjects(
	std::shared_ptr<openplx::Physics3D::System> System, FSimulationBarrier& Simulation,
	const FOpenPLXMappingBarriersCollection& Barriers)
{
	AGX_CHECK(System != nullptr);
	AGX_CHECK(Simulation.HasNative());
	if (System == nullptr)
	{
		UE_LOG(LogAGX, Warning, TEXT("MapRuntimeObjects: Got nullptr System."));
		return nullptr;
	}

	agxSDK::AssemblyRef Assembly = new agxSDK::Assembly();

	for (FRigidBodyBarrier* Body : Barriers.Bodies)
	{
		AGX_CHECK(Body->HasNative());
		auto BodyAGX = Body->GetNative()->Native;
		Assembly->add(BodyAGX);
	}

	// Wee need to keep track of Constraints already handled, because the DriveTrainMapper below may
	// create new Constraints that we need to add to the Simulation (and Assembly).
	agx::ConstraintRefSetVector OldConstraintsAGX;
	for (FConstraintBarrier* Constraint : Barriers.Constraints)
	{
		AGX_CHECK(Constraint->HasNative());
		auto ConstraintAGX = Constraint->GetNative()->Native;
		Assembly->add(ConstraintAGX);
		OldConstraintsAGX.push_back(ConstraintAGX);
	}

	for (FObserverFrameBarrier* Frame : Barriers.ObserverFrames)
	{
		AGX_CHECK(Frame->HasNative());
		auto FrameAGX = Frame->GetNative()->Native;
		Assembly->add(FrameAGX);
	}

	for (FSteeringBarrier* Steering : Barriers.Steerings)
	{
		AGX_CHECK(Steering->HasNative());
		auto SteeringAGX = Steering->GetNative()->Native;
		Assembly->add(SteeringAGX);
	}

	// Map DriveTrain.
	auto ErrorReporter = std::make_shared<openplx::ErrorReporter>();

	auto AgxObjectMap = agxopenplx::AgxObjectMap::create(
		Assembly, nullptr, nullptr, nullptr, agxopenplx::AgxObjectMapMode::Name);

	// The DriveTrainMapper will create the DriveTrain object if the model contains one, and may
	// also create new Constraints, which can be fetched via DriveTrainMapper.getMappedConstraints()
	// (handled below). It does not create other things that we have to add explicitly to the
	// Assembly or Simulation.
	agxopenplx::OpenPlxDriveTrainMapper DriveTrainMapper(ErrorReporter, AgxObjectMap);
	agxPowerLine::PowerLineRef PowerLine =
		DriveTrainMapper.mapDriveTrainIntoPowerLine(System, Simulation.GetTimeStep());

	if (ErrorReporter->getErrorCount() > 0)
	{
		for (auto Err : FPLXUtilitiesInternal::GetErrorStrings(ErrorReporter->getErrors()))
		{
			UE_LOG(LogAGX, Error, TEXT("MapRuntimeObjects got error: %s"), *Err);
		}
	}

	if (PowerLine != nullptr)
	{
		Assembly->add(PowerLine);
		Simulation.GetNative()->Native->add(PowerLine);
	}

	for (auto& [Object, Constraint] : DriveTrainMapper.getMappedConstraints())
	{
		if (Constraint != nullptr && !OldConstraintsAGX.contains(Constraint.get()))
		{
			Simulation.GetNative()->Native->add(Constraint.get());
			Assembly->add(Constraint.get());
		}
	}

	return Assembly;
}

void FPLXUtilitiesInternal::MapSensorOutput(
	std::shared_ptr<openplx::Physics3D::System> System,
	const FOpenPLXMappingBarriersCollection& Barriers,
	std::shared_ptr<agxopenplx::AgxMetadata> Metadata,
	FOpenPLXSignalHandlerRuntimeData& RuntimeData)
{
	if (Barriers.Cameras.Num() == 0 && Barriers.Lidars.Num() == 0 && Barriers.IMUs.Num() == 0)
		return;

	auto ErrorReporter = std::make_shared<openplx::ErrorReporter>();
	auto SensorMapper = std::make_shared<agxopenplx::OpenPlxSensorsMapper>(ErrorReporter, Metadata);

	// Cameras.
	auto CamerasPLX = GetNestedObjects<openplx::Sensors::CameraLogic>(*System);
	for (const auto& CameraPLX : CamerasPLX)
	{
		const FString Name = Convert(CameraPLX->getName());
		auto SensorBarrier = Barriers.Cameras.FindByPredicate(
			[&Name](FSensorBarrier* B) { return B != nullptr && B->GetName().Equals(Name); });
		if (SensorBarrier == nullptr)
		{
			UE_LOG(
				LogAGX, Warning,
				TEXT("Unable to map outputs for Camera '%s', could not find a matching AGX "
					 "Camera with that Import Name."),
				*Name);
			continue;
		}

		AGX_CHECK(FCameraBarrier::IsCamera(**SensorBarrier));
		FCameraBarrier* CameraBarrier = static_cast<FCameraBarrier*>(*SensorBarrier);
		agxSensor::CameraRef CameraAGX =
			dynamic_cast<agxSensor::Camera*>(CameraBarrier->GetNative()->Native.get());

		if (CameraAGX == nullptr)
		{
			UE_LOG(
				LogAGX, Warning,
				TEXT("Unable to map outputs for Camera '%s', could not get a valid AGX Camera "
					 "object."),
				*Name);
			continue;
		}

		auto CameraMetaData = agxopenplx::OpenPlxSensorsMapper::createCameraMetadata();
		Metadata->registerMetadata(CameraAGX, CameraMetaData);
		SensorMapper->mapCameraLogicOutputs(CameraPLX, CameraAGX);

		for (const auto& CameraColorOutputPair : CameraMetaData->color_output_mapping)
		{
			const openplx::Sensors::Signals::CameraColorOutput* CameraColorOutputPLX =
				CameraColorOutputPair.first;
			const agxSensor::CameraColorOutputRef& CameraColorOutputAGX =
				CameraColorOutputPair.second;
			if (CameraColorOutputAGX == nullptr)
				continue;

			RuntimeData.CameraColorOutputs.insert_or_assign(
				CameraColorOutputPLX, CameraColorOutputAGX);

			FCameraOutputColorBarrier OutputBarrier(
				std::make_shared<FCameraOutputRef>(CameraColorOutputAGX.get()));
			OutputBarrier.RegisterWithBackend(*CameraBarrier);
		}
	}

	// Lidars.
	auto LidarsPLX = GetNestedObjects<openplx::Sensors::PulsedLidarLogic>(*System);
	for (const auto& LidarPLX : LidarsPLX)
	{
		const FString Name = Convert(LidarPLX->getName());
		auto SensorBarrier = Barriers.Lidars.FindByPredicate(
			[&Name](FSensorBarrier* B) { return B != nullptr && B->GetName().Equals(Name); });
		if (SensorBarrier == nullptr)
		{
			UE_LOG(
				LogAGX, Warning,
				TEXT("Unable to map outputs for Lidar '%s', could not find a matching AGX Lidar "
					 "with that Import Name."),
				*Name);
			continue;
		}

		AGX_CHECK(FLidarBarrier::IsLidar(**SensorBarrier));
		FLidarBarrier* LidarBarrier = static_cast<FLidarBarrier*>(*SensorBarrier);
		agxSensor::LidarRef LidarAGX =
			dynamic_cast<agxSensor::Lidar*>(LidarBarrier->GetNative()->Native.get());

		if (LidarAGX == nullptr)
		{
			UE_LOG(
				LogAGX, Warning,
				TEXT("Unable to map outputs for Lidar '%s', could not get a valid AGX Lidar "
					 "object."),
				*Name);
			continue;
		}

		auto LidarMetaData = agxopenplx::OpenPlxSensorsMapper::createLidarMetadata();
		Metadata->registerMetadata(LidarAGX, LidarMetaData);
		SensorMapper->mapLidarLogicOutputs(LidarPLX, LidarAGX);
	}

	// IMUs.
	auto IMUsPLX = GetNestedObjects<openplx::Sensors::IMULogic>(*System);
	for (const auto& IMUPLX : IMUsPLX)
	{
		const FString Name = Convert(IMUPLX->getName());
		auto SensorBarrier = Barriers.IMUs.FindByPredicate(
			[&Name](FSensorBarrier* B) { return B != nullptr && B->GetName().Equals(Name); });
		if (SensorBarrier == nullptr)
		{
			UE_LOG(
				LogAGX, Warning,
				TEXT("Unable to map outputs for IMU '%s', could not find a matching AGX IMU "
					 "with that Import Name."),
				*Name);
			continue;
		}

		AGX_CHECK(FIMUBarrier::IsIMU(**SensorBarrier));
		FIMUBarrier* IMUBarrier = static_cast<FIMUBarrier*>(*SensorBarrier);
		agxSensor::IMURef IMUAGX =
			dynamic_cast<agxSensor::IMU*>(IMUBarrier->GetNative()->Native.get());

		if (IMUAGX == nullptr)
		{
			UE_LOG(
				LogAGX, Warning,
				TEXT("Unable to map outputs for IMU '%s', could not get a valid AGX IMU object."),
				*Name);
			continue;
		}

		auto IMUMetaData = agxopenplx::OpenPlxSensorsMapper::createIMUMetadata();
		Metadata->registerMetadata(IMUAGX, IMUMetaData);
		SensorMapper->mapIMULogicOutputs(IMUPLX, IMUAGX);
	}

	if (ErrorReporter->getErrorCount() > 0)
	{
		for (auto Err : FPLXUtilitiesInternal::GetErrorStrings(ErrorReporter->getErrors()))
		{
			UE_LOG(LogAGX, Warning, TEXT("MapSensorOutputs got error: %s"), *Err);
		}
	}
}

std::string FPLXUtilitiesInternal::GetDefaultPowerLineName()
{
	return "OpenPlxPowerLine";
}
