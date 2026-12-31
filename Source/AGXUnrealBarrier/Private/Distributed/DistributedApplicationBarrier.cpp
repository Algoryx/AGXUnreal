// Copyright 2026, Algoryx Simulation AB.

#include "Distributed/DistributedApplicationBarrier.h"

// AGX Dynamics for Unreal includes.
#include "AGX_LogCategory.h"
#include "BarrierOnly/AGXRefs.h"
#include "BarrierOnly/AGXTypeConversions.h"
#include "Distributed/AGX_DistributedDeadReckoningParameters.h"
#include "Distributed/DistributedBodyState.h"
#include "Distributed/DistributedEventQueue.h"
#include "Distributed/UnrealApplicationLayer.h"
#include "OpenPLX/OpenPLX_Inputs.h"
#include "SimulationBarrier.h"
#include "Utilities/OpenPLXSignalConversions.h"
#include "Utilities/TestUtilities.h"

// Unreal Engine includes.
#include "HAL/PlatformProcess.h"
#include "Misc/ScopeExit.h"

// Standard library includes.
#include <algorithm>
#include <chrono>
#include <future>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

// AGX Dynamics includes.
#include <BeginAGXIncludes.h>
#include <agx/Vec2.h>
#include <agx/Vec3.h>
#include <agxDistributed/AssetId.h>
#include <agxDistributed/Client.h>
#include <agxDistributed/EntityId.h>
#include <agxDistributed/Node.h>
#include <agxDistributed/ScenarioInfo.h>
#include <agxDistributed/SignalValue.h>
#include <agxSDK/Simulation.h>
#include <agxUtil/agxUtil.h>
#if WITH_DEV_AUTOMATION_TESTS
#include <agxDistributed/WorldManager.h>
#endif
#include <EndAGXIncludes.h>

namespace
{
	TOptional<agxDistributed::SignalValue> ConvertControlInputToNative(
		const FOpenPLX_Input& Input, const FAGXDistributedSignalValue& Value)
	{
		return std::visit(
			[&Input](const auto& Payload) -> TOptional<agxDistributed::SignalValue>
			{
				using T = std::decay_t<decltype(Payload)>;
				const auto Converted = [&]
				{
					if constexpr (std::is_same_v<T, double>)
						return FOpenPLXSignalConversions::ConvertRealToPLX(Input, Payload);
					else if constexpr (std::is_same_v<T, int64>)
						return FOpenPLXSignalConversions::ConvertIntegerToPLX(Input, Payload);
					else if constexpr (std::is_same_v<T, bool>)
						return FOpenPLXSignalConversions::ConvertBooleanToPLX(Input, Payload);
					else if constexpr (std::is_same_v<T, FVector2D>)
						return FOpenPLXSignalConversions::ConvertVector2ToPLXValue(Input, Payload);
					else
						return FOpenPLXSignalConversions::ConvertVector3ToPLXValue(Input, Payload);
				}();
				if (!Converted.IsSet())
					return {};
				return agxDistributed::SignalValue(*Converted);
			},
			Value);
	}

	bool DecodeBodyTransforms(const std::vector<uint8_t>& Data, TArray<FTransform>& OutTransforms)
	{
		std::vector<AGX_DistributedBodyState::FBodyState> States;
		if (!AGX_DistributedBodyState::Decode(Data, States))
			return false;
		OutTransforms.Reserve(static_cast<int32>(States.size()));
		for (const auto& State : States)
		{
			const FTransform Transform = Convert(State.Transform);
			if (Transform.ContainsNaN() || !Transform.GetRotation().IsNormalized())
				return false;
			OutTransforms.Add(Transform);
		}
		return true;
	}

	bool FutureReady(std::future_status Status)
	{
		return Status == std::future_status::ready;
	}
}

bool FTestUtilities::DecodeDistributedBodyTransforms(
	const TArray<uint8>& Data, TArray<FTransform>& OutTransforms)
{
	OutTransforms.Reset();
	std::vector<uint8_t> Bytes;
	if (!Data.IsEmpty())
		Bytes.assign(Data.GetData(), Data.GetData() + Data.Num());
	const bool Result = DecodeBodyTransforms(Bytes, OutTransforms);
	if (!Result)
		OutTransforms.Reset();
	return Result;
}

struct FDistributedApplicationBarrier::FImpl
{
	struct FPendingSpawn
	{
		FString AssetPath;
		FGuid RequestId;
		std::future<agxDistributed::EntityId> Future;
	};

	struct FRegisteringAsset
	{
		FString Path;
		EAGX_DistributedAssetType Type;
		std::shared_future<agxDistributed::AssetId> Future;
	};
	struct FPendingRegistration
	{
		FGuid RequestId;
		FString Path;
		std::shared_future<agxDistributed::AssetId> Future;
	};
	struct FPendingLegacySpawn
	{
		FString Path;
		FTransform Transform;
		bool bPossess;
		std::shared_future<agxDistributed::AssetId> Registration;
	};

	std::shared_future<agxDistributed::AssetId> RegisterAsset(
		const FString& Path, EAGX_DistributedAssetType Type)
	{
		const auto NativeType = Convert(Type);
		const auto& Scenario = Native->getScenarioInfo();
		if (const auto Id = Scenario.findAssetId(TCHAR_TO_UTF8(*Path)))
		{
			if (Scenario.getAssetType(*Id) != NativeType)
				throw std::runtime_error("Asset path already registered with a different type.");
			std::promise<agxDistributed::AssetId> Promise;
			Promise.set_value(*Id);
			return Promise.get_future().share();
		}
		for (const auto& Pending : RegisteringAssets)
			if (Pending.Path.Equals(Path, ESearchCase::CaseSensitive) && Pending.Type == Type)
				return Pending.Future;

		// AGX owns the by-value string. Allocate its buffer using the native allocator.
		std::string NativePath = agxUtil::copyContainerMemory(Convert(Path));
		ON_SCOPE_EXIT
		{
			agxUtil::freeContainerMemory(NativePath);
		};
		auto Future = Native->registerAsset(std::move(NativePath), NativeType).share();
		RegisteringAssets.push_back({Path, Type, Future});
		return Future;
	}

	struct FPendingAssignment
	{
		uint64 EntityId;
		bool bRequestedValue;
		std::future<std::pair<agxDistributed::EntityId, bool>> Future;
		FGuid RequestId;
	};

	agx::ref_ptr<FUnrealApplicationLayer> Native;
	FEventQueue Events;
	std::vector<FPendingSpawn> Spawns;
	std::vector<FRegisteringAsset> RegisteringAssets;
	std::vector<FPendingRegistration> Registrations;
	std::vector<FPendingLegacySpawn> LegacySpawns;
	struct FPendingRelease
	{
		FGuid RequestId;
		std::future<bool> Future;
	};
	std::vector<FPendingRelease> Releases;
	std::vector<FPendingAssignment> Possessions;
	std::vector<FPendingAssignment> Authorities;
};

FDistributedApplicationBarrier::FDistributedApplicationBarrier()
	: Impl(std::make_unique<FImpl>())
{
}

FDistributedApplicationBarrier::~FDistributedApplicationBarrier()
{
	Shutdown();
}

bool FDistributedApplicationBarrier::Initialize(
	FSimulationBarrier& Simulation, const FString& ZenohEndpoint)
{
	if (!Simulation.HasNative() || Impl->Native != nullptr)
		return false;

	try
	{
		agxDistributed::Node::Config Config;
		if (!ZenohEndpoint.IsEmpty())
		{
			const std::string Endpoint(TCHAR_TO_UTF8(*ZenohEndpoint));
			Config.addSetting(std::string("connect/endpoints"), "[\"" + Endpoint + "\"]");
			Config.addSetting(std::string("mode"), std::string("\"client\""));
			Config.addSetting(std::string("scouting/multicast/enabled"), std::string("false"));
		}

		Impl->Native = new FUnrealApplicationLayer(*Simulation.GetNative()->Native, Config);
		return true;
	}
	catch (const std::exception& Error)
	{
		UE_LOG(
			LogAGX, Error, TEXT("AGX Distributed initialization failed: %s"),
			*FString(UTF8_TO_TCHAR(Error.what())));
		return false;
	}
}

void FDistributedApplicationBarrier::SetDeadReckoningParameters(
	const FAGX_DistributedDeadReckoningParameters& Parameters)
{
	check(IsInGameThread());
	if (Impl->Native == nullptr)
		return;

	agxDistributed::Client::DeadReckoningParameters NativeParameters;
	NativeParameters.maxSendInterval = ConvertToAGX(Parameters.MaxSendInterval);
	NativeParameters.positionErrorThreshold =
		ConvertDistanceToAGX(Parameters.PositionErrorThreshold);
	NativeParameters.rotationErrorThreshold = ConvertAngleToAGX(Parameters.RotationErrorThreshold);
	NativeParameters.velocityErrorThreshold =
		ConvertDistanceToAGX(Parameters.VelocityErrorThreshold);
	NativeParameters.angularVelocityErrorThreshold =
		ConvertAngleToAGX(Parameters.AngularVelocityErrorThreshold);
	Impl->Native->setDeadReckoningParameters(NativeParameters);
}

FAGX_DistributedDeadReckoningParameters FDistributedApplicationBarrier::GetDeadReckoningParameters()
	const
{
	check(IsInGameThread());
	if (Impl->Native == nullptr)
		return {};

	const auto NativeParameters = Impl->Native->getDeadReckoningParameters();
	FAGX_DistributedDeadReckoningParameters Parameters;
	Parameters.MaxSendInterval = ConvertToUnreal<double>(NativeParameters.maxSendInterval);
	Parameters.PositionErrorThreshold =
		ConvertDistanceToUnreal<double>(NativeParameters.positionErrorThreshold);
	Parameters.RotationErrorThreshold =
		ConvertAngleToUnreal<double>(NativeParameters.rotationErrorThreshold);
	Parameters.VelocityErrorThreshold =
		ConvertDistanceToUnreal<double>(NativeParameters.velocityErrorThreshold);
	Parameters.AngularVelocityErrorThreshold =
		ConvertAngleToUnreal<double>(NativeParameters.angularVelocityErrorThreshold);
	return Parameters;
}

void FDistributedApplicationBarrier::SetStartCompletedCallback(
	FAGXDistributedStartCompletedCallback Callback)
{
	check(IsInGameThread());
	if (Impl->Native != nullptr)
		Impl->Native->SetStartCompletedCallback(MoveTemp(Callback));
}

void FDistributedApplicationBarrier::SetSpawnEntityCallback(
	FAGXDistributedSpawnEntityCallback Callback)
{
	check(IsInGameThread());
	if (Impl->Native != nullptr)
		Impl->Native->SetSpawnEntityCallback(MoveTemp(Callback));
}

void FDistributedApplicationBarrier::SetRemoveEntityCallback(
	FAGXDistributedRemoveEntityCallback Callback)
{
	check(IsInGameThread());
	if (Impl->Native != nullptr)
		Impl->Native->SetRemoveEntityCallback(MoveTemp(Callback));
}

void FDistributedApplicationBarrier::SetAuthorityChangedCallback(
	FAGXDistributedAuthorityChangedCallback Callback)
{
	check(IsInGameThread());
	if (Impl->Native != nullptr)
		Impl->Native->SetAuthorityChangedCallback(MoveTemp(Callback));
}

void FDistributedApplicationBarrier::SetControlCommandCallback(
	FAGXDistributedControlCommandCallback Callback)
{
	check(IsInGameThread());
	if (Impl->Native != nullptr)
		Impl->Native->SetControlCommandCallback(MoveTemp(Callback));
}

void FDistributedApplicationBarrier::SetApplySignalCallback(
	FAGXDistributedApplySignalCallback Callback)
{
	check(IsInGameThread());
	if (Impl->Native != nullptr)
		Impl->Native->SetApplySignalCallback(MoveTemp(Callback));
}

void FDistributedApplicationBarrier::SetCollectBodiesCallback(
	FAGXDistributedCollectBodiesCallback Callback)
{
	check(IsInGameThread());
	if (Impl->Native != nullptr)
		Impl->Native->SetCollectBodiesCallback(MoveTemp(Callback));
}

void FDistributedApplicationBarrier::SetBodyStateCallback(FAGXDistributedBodyStateCallback Callback)
{
	check(IsInGameThread());
	if (Impl->Native != nullptr)
		Impl->Native->SetBodyStateCallback(MoveTemp(Callback));
}

bool FDistributedApplicationBarrier::TryGetKeyedBodyState(
	uint64 EntityId, FAGXDistributedKeyedBodyState& State) const
{
	check(IsInGameThread());
	return IsReady() && Impl->Native->TryGetKeyedBodyState(agxDistributed::EntityId(EntityId), State);
}

void FDistributedApplicationBarrier::StartAndLoad(const FString& NodeIdentity, int32 StartTimeout)
{
	check(IsInGameThread());
	if (Impl->Native != nullptr)
		Impl->Native->StartAndLoad(NodeIdentity, StartTimeout);
}

void FDistributedApplicationBarrier::SetEnableSimulationSyncronizer(bool bEnable)
{
	check(IsInGameThread());
	if (Impl->Native != nullptr)
		Impl->Native->setEnableSimulationSyncronizer(bEnable);
}

bool FDistributedApplicationBarrier::GetEnableSimulationSyncronizer() const
{
	check(IsInGameThread());
	return Impl->Native != nullptr && Impl->Native->getEnableSimulationSyncronizer();
}

void FDistributedApplicationBarrier::TriggerAllProcessing()
{
	check(IsInGameThread());
	if (!IsReady())
		return;

	Impl->Native->setLocalSimulationTime(Impl->Native->getSimulation()->getTimeStamp());
	Impl->Native->triggerNewEntitiesProcessing();
	Impl->Native->triggerIncomingEntityUpdatesProcessing();
	Impl->Native->triggerSimulationAuthorityProcessing();
	Impl->Native->triggerStaleDataProcessing();
	Impl->Native->triggerSignalProcessing();
	Impl->Native->triggerTrackStateProcessing();
}

void FDistributedApplicationBarrier::Poll(TArray<FAGXDistributedEvent>& OutEvents)
{
	check(IsInGameThread());
	using namespace std::chrono_literals;
	if (Impl->Native != nullptr)
		Impl->Native->ProcessStartCompletion();
	if (Impl->Native == nullptr)
		return;

	for (auto It = Impl->Registrations.begin(); It != Impl->Registrations.end();)
	{
		if (!FutureReady(It->Future.wait_for(0ms)))
		{
			++It;
			continue;
		}
		FAGXDistributedEvent Event;
		Event.Type = EAGXDistributedEventType::AssetRegistrationResult;
		Event.RequestId = It->RequestId;
		Event.AssetPath = It->Path;
		try
		{
			const auto Id = It->Future.get();
			Event.AssetId = Id.getId();
			Event.bAccepted = Id.isValid();
		}
		catch (const std::exception& Error)
		{
			Event.Message = UTF8_TO_TCHAR(Error.what());
		}
		Impl->Events.Push(MoveTemp(Event));
		It = Impl->Registrations.erase(It);
	}
	for (auto It = Impl->LegacySpawns.begin(); It != Impl->LegacySpawns.end();)
	{
		if (!FutureReady(It->Registration.wait_for(0ms)))
		{
			++It;
			continue;
		}
		try
		{
			It->Registration.get();
			std::string NativePath = agxUtil::copyContainerMemory(Convert(It->Path));
			ON_SCOPE_EXIT
			{
				agxUtil::freeContainerMemory(NativePath);
			};
			Impl->Spawns.push_back(
				{It->Path, FGuid(),
				 Impl->Native->requestEntitySpawn(
					 std::move(NativePath), Convert(It->Transform), "", It->bPossess)});
		}
		catch (const std::exception& Error)
		{
			FAGXDistributedEvent Event;
			Event.Type = EAGXDistributedEventType::SpawnRequestResult;
			Event.AssetPath = It->Path;
			Event.Message = UTF8_TO_TCHAR(Error.what());
			Impl->Events.Push(MoveTemp(Event));
		}
		It = Impl->LegacySpawns.erase(It);
	}
	Impl->RegisteringAssets.erase(
		std::remove_if(
			Impl->RegisteringAssets.begin(), Impl->RegisteringAssets.end(),
			[](const auto& Pending) { return FutureReady(Pending.Future.wait_for(0ms)); }),
		Impl->RegisteringAssets.end());

	for (auto It = Impl->Spawns.begin(); It != Impl->Spawns.end();)
	{
		if (!FutureReady(It->Future.wait_for(0ms)))
		{
			++It;
			continue;
		}
		FAGXDistributedEvent Event;
		Event.Type = EAGXDistributedEventType::SpawnRequestResult;
		Event.AssetPath = It->AssetPath;
		Event.RequestId = It->RequestId;
		try
		{
			const agxDistributed::EntityId Id = It->Future.get();
			Event.EntityId = Id.getId();
			Event.bAccepted = Id.isValid();
		}
		catch (const std::exception& Error)
		{
			Event.Message = FString(UTF8_TO_TCHAR(Error.what()));
		}
		Impl->Events.Push(MoveTemp(Event));
		It = Impl->Spawns.erase(It);
	}

	auto PollAssignments =
		[this](std::vector<FImpl::FPendingAssignment>& Pending, EAGXDistributedEventType Type)
	{
		for (auto It = Pending.begin(); It != Pending.end();)
		{
			if (!FutureReady(It->Future.wait_for(0ms)))
			{
				++It;
				continue;
			}
			FAGXDistributedEvent Event;
			Event.Type = Type;
			Event.EntityId = It->EntityId;
			Event.bRequestedValue = It->bRequestedValue;
			Event.RequestId = It->RequestId;
			Event.Message = It->bRequestedValue ? TEXT("acquire") : TEXT("release");
			try
			{
				Event.bAccepted = It->Future.get().second;
				if (!Event.bAccepted)
					Event.Message = TEXT("World Manager rejected the assignment request.");
			}
			catch (const std::exception& Error)
			{
				Event.Message = FString(UTF8_TO_TCHAR(Error.what()));
			}
			Impl->Events.Push(MoveTemp(Event));
			It = Pending.erase(It);
		}
	};
	for (auto It = Impl->Releases.begin(); It != Impl->Releases.end();)
	{
		if (!FutureReady(It->Future.wait_for(0ms)))
		{
			++It;
			continue;
		}
		FAGXDistributedEvent Event;
		Event.Type = EAGXDistributedEventType::ReleaseInterestResult;
		Event.RequestId = It->RequestId;
		try
		{
			Event.bAccepted = It->Future.get();
		}
		catch (const std::exception& Error)
		{
			Event.Message = UTF8_TO_TCHAR(Error.what());
		}
		Impl->Events.Push(MoveTemp(Event));
		It = Impl->Releases.erase(It);
	}
	PollAssignments(Impl->Possessions, EAGXDistributedEventType::PossessionResult);
	PollAssignments(Impl->Authorities, EAGXDistributedEventType::SimulationAuthorityResult);
	Impl->Events.Drain(OutEvents);

	// Teardown runs outside the simulation step and can release the barrier's native reference.
	const auto Native = Impl->Native;
	Native->ProcessBodyStates();
	Native->triggerRemovedEntitiesProcessing();
	if (Native->IsReady())
		Native->ProcessAuthorityChanges();
	if (Native->IsReady())
		Native->triggerControlMessageProcessing();
}

bool FDistributedApplicationBarrier::IsReady() const
{
	return Impl->Native != nullptr && Impl->Native->IsReady();
}

FString FDistributedApplicationBarrier::GetNodeId() const
{
	if (Impl->Native != nullptr)
		return FString(UTF8_TO_TCHAR(Impl->Native->getNodeId().getId().c_str()));
	return {};
}

bool FDistributedApplicationBarrier::ResolveAsset(const FString& Path, uint64& OutId) const
{
	if (!IsReady())
		return false;
	auto Id = Impl->Native->getScenarioInfo().findAssetId(TCHAR_TO_UTF8(*Path));
	if (!Id.has_value())
		return false;
	OutId = Id->getId();
	return true;
}

bool FDistributedApplicationBarrier::RegisterAsset(
	const FGuid& RequestId, const FString& Path, EAGX_DistributedAssetType Type)
{
	check(IsInGameThread());
	if (!IsReady() || !RequestId.IsValid() || Path.IsEmpty())
		return false;
	try
	{
		Impl->Registrations.push_back({RequestId, Path, Impl->RegisterAsset(Path, Type)});
	}
	catch (const std::exception& Error)
	{
		FAGXDistributedEvent Event;
		Event.Type = EAGXDistributedEventType::AssetRegistrationResult;
		Event.RequestId = RequestId;
		Event.AssetPath = Path;
		Event.Message = UTF8_TO_TCHAR(Error.what());
		Impl->Events.Push(MoveTemp(Event));
	}
	return true;
}

FString FDistributedApplicationBarrier::GetScenarioId() const
{
	if (!IsReady())
		return {};
	std::string NativeId = Impl->Native->getScenarioInfo().getScenarioId();
	ON_SCOPE_EXIT
	{
		agxUtil::freeContainerMemory(NativeId);
	};
	return Convert(NativeId);
}

bool FDistributedApplicationBarrier::EnsureEntity(
	const FGuid& RequestId, uint64 AssetId, const FTransform& Transform, const FString& ObjectKey)
{
	if (!IsReady())
		return false;
	try
	{
		// AGX destroys these by-value parameters, so their buffers must be allocated there.
		std::string ObjectKeyAGX = agxUtil::copyContainerMemory(Convert(ObjectKey));
		ON_SCOPE_EXIT
		{
			// Also release any buffers left here if an exception prevents ownership transfer.
			agxUtil::freeContainerMemory(ObjectKeyAGX);
		};
		std::string InterestIdAGX = agxUtil::copyContainerMemory(Convert(RequestId.ToString()));
		ON_SCOPE_EXIT
		{
			agxUtil::freeContainerMemory(InterestIdAGX);
		};
		Impl->Spawns.push_back(
			{FString(), RequestId,
			 Impl->Native->ensureEntity(
				 agxDistributed::AssetId(AssetId), Convert(Transform), std::move(ObjectKeyAGX),
				 std::move(InterestIdAGX))});
		return true;
	}
	catch (const std::exception& Error)
	{
		UE_LOG(LogAGX, Error, TEXT("Ensure entity: %s"), UTF8_TO_TCHAR(Error.what()));
	}
	return false;
}

bool FDistributedApplicationBarrier::ReleaseInterest(
	const FGuid& RequestId, const FString& ObjectKey)
{
	if (!IsReady())
		return false;
	try
	{
		// Match EnsureEntity's allocator ownership when releasing the same interest.
		std::string ObjectKeyAGX = agxUtil::copyContainerMemory(Convert(ObjectKey));
		ON_SCOPE_EXIT
		{
			agxUtil::freeContainerMemory(ObjectKeyAGX);
		};
		std::string InterestIdAGX = agxUtil::copyContainerMemory(Convert(RequestId.ToString()));
		ON_SCOPE_EXIT
		{
			agxUtil::freeContainerMemory(InterestIdAGX);
		};
		Impl->Releases.push_back(
			{RequestId, Impl->Native->releaseEntityInterest(
							std::move(ObjectKeyAGX), std::move(InterestIdAGX))});
		return true;
	}
	catch (const std::exception& Error)
	{
		UE_LOG(LogAGX, Error, TEXT("Release interest: %s"), UTF8_TO_TCHAR(Error.what()));
	}
	return false;
}

bool FDistributedApplicationBarrier::RequestSpawn(
	const FString& AssetPath, const FTransform& Transform, bool bPossess)
{
	if (!IsReady() || AssetPath.IsEmpty())
		return false;
	try
	{
		// The legacy string API has no category argument. Preserve a known category;
		// previously unknown assets use the native registration default, Possessable.
		auto Type = EAGX_DistributedAssetType::Possessable;
		const auto& Scenario = Impl->Native->getScenarioInfo();
		if (const auto Id = Scenario.findAssetId(TCHAR_TO_UTF8(*AssetPath)))
			Type = Convert(Scenario.getAssetType(*Id));
		Impl->LegacySpawns.push_back(
			{AssetPath, Transform, bPossess, Impl->RegisterAsset(AssetPath, Type)});
		return true;
	}
	catch (const std::exception& Error)
	{
		UE_LOG(
			LogAGX, Error, TEXT("AGX Distributed spawn request failed: %s"),
			*FString(UTF8_TO_TCHAR(Error.what())));
	}
	return false;
}

bool FDistributedApplicationBarrier::RequestPossession(
	uint64 EntityId, bool bPossess, const FGuid& RequestId)
{
	check(IsInGameThread());
	if (!IsReady() || EntityId == MAX_uint64)
		return false;
	if (std::any_of(
			Impl->Possessions.begin(), Impl->Possessions.end(),
			[EntityId](const auto& Pending) { return Pending.EntityId == EntityId; }) ||
		(!bPossess && !IsPossessed(EntityId)))
		return false;
	try
	{
		Impl->Possessions.push_back(
			{EntityId, bPossess,
			 Impl->Native->requestPossession(agxDistributed::EntityId(EntityId), bPossess),
			 RequestId});
		return true;
	}
	catch (const std::exception& Error)
	{
		UE_LOG(
			LogAGX, Error, TEXT("AGX Distributed possession request failed: %s"),
			*FString(UTF8_TO_TCHAR(Error.what())));
	}
	return false;
}

bool FDistributedApplicationBarrier::IsPossessed(uint64 EntityId) const
{
	check(IsInGameThread());
	return IsReady() && Impl->Native != nullptr && EntityId != MAX_uint64 &&
		   Impl->Native->isPossessed(agxDistributed::EntityId(EntityId));
}

bool FDistributedApplicationBarrier::HasSimulationAuthority(uint64 EntityId) const
{
	check(IsInGameThread());
	return IsReady() && EntityId != MAX_uint64 &&
		   Impl->Native->isSimulated(agxDistributed::EntityId(EntityId));
}

bool FDistributedApplicationBarrier::RequestSimulationAuthority(
	uint64 EntityId, bool bSimulate, const FGuid& RequestId)
{
	check(IsInGameThread());
	if (!IsReady() || EntityId == MAX_uint64)
		return false;
	if (std::any_of(
			Impl->Authorities.begin(), Impl->Authorities.end(),
			[EntityId](const auto& Pending) { return Pending.EntityId == EntityId; }))
		return false;
	try
	{
		Impl->Authorities.push_back(
			{EntityId, bSimulate,
			 Impl->Native->requestSimulationAuthority(
				 agxDistributed::EntityId(EntityId), bSimulate),
			 RequestId});
		return true;
	}
	catch (const std::exception& Error)
	{
		UE_LOG(
			LogAGX, Error, TEXT("AGX Distributed authority request failed: %s"),
			*FString(UTF8_TO_TCHAR(Error.what())));
	}
	return false;
}

bool FDistributedApplicationBarrier::RouteSignal(
	uint64 EntityId, const FOpenPLX_Input& Input, const FAGXDistributedSignalValue& Value)
{
	check(IsInGameThread());
	if (!IsReady() || EntityId == MAX_uint64 || Input.Name.IsNone())
		return false;
	try
	{
		const auto NativeValue = ConvertControlInputToNative(Input, Value);
		if (!NativeValue.IsSet())
			return false;
		const std::string Name(TCHAR_TO_UTF8(*Input.Name.ToString()));
		std::visit(
			[this, EntityId, &Name](const auto& Payload)
			{ Impl->Native->routeSignal(agxDistributed::EntityId(EntityId), Name, Payload); },
			*NativeValue);
		return true;
	}
	catch (const std::exception& Error)
	{
		UE_LOG(
			LogAGX, Error, TEXT("AGX Distributed signal routing failed: %s"),
			*FString(UTF8_TO_TCHAR(Error.what())));
	}
	return false;
}

TOptional<FAGXDistributedSignalValue> FDistributedApplicationBarrier::ConvertIncomingSignal(
	const FOpenPLX_Input& Input, const FAGXDistributedSignalValue& Value)
{
	return std::visit(
		[&Input](const auto& Payload) -> TOptional<FAGXDistributedSignalValue>
		{
			using T = std::decay_t<decltype(Payload)>;
			const auto Converted = [&]
			{
				if constexpr (std::is_same_v<T, double>)
					return FOpenPLXSignalConversions::ConvertRealInputToUnreal(Input, Payload);
				else if constexpr (std::is_same_v<T, int64>)
					return FOpenPLXSignalConversions::ConvertIntegerInputToUnreal(
						Input, static_cast<int64_t>(Payload));
				else if constexpr (std::is_same_v<T, bool>)
					return FOpenPLXSignalConversions::ConvertBooleanInputToUnreal(Input, Payload);
				else if constexpr (std::is_same_v<T, FVector2D>)
					return FOpenPLXSignalConversions::ConvertVector2InputToUnreal(
						Input, agx::Vec2(Payload.X, Payload.Y));
				else
					return FOpenPLXSignalConversions::ConvertVector3InputToUnreal(
						Input, agx::Vec3(Payload.X, Payload.Y, Payload.Z));
			}();
			if (!Converted.IsSet())
				return {};
			return FAGXDistributedSignalValue(*Converted);
		},
		Value);
}

TArray<uint64> FDistributedApplicationBarrier::GetSimulatedEntities() const
{
	check(IsInGameThread());
	if (!IsReady() || Impl->Native == nullptr)
		return {};
	return Impl->Native->GetSimulatedEntities();
}

void FDistributedApplicationBarrier::Shutdown()
{
	if (Impl->Native != nullptr)
	{
		Impl->Native->SetSpawnEntityCallback(FAGXDistributedSpawnEntityCallback());
		Impl->Native->SetRemoveEntityCallback(FAGXDistributedRemoveEntityCallback());
		Impl->Native->SetAuthorityChangedCallback(FAGXDistributedAuthorityChangedCallback());
		Impl->Native->SetControlCommandCallback(FAGXDistributedControlCommandCallback());
		Impl->Native->SetApplySignalCallback(FAGXDistributedApplySignalCallback());
		Impl->Native->SetCollectBodiesCallback(FAGXDistributedCollectBodiesCallback());
		Impl->Native->SetBodyStateCallback(FAGXDistributedBodyStateCallback());
		Impl->Native->Shutdown();
		Impl->Native = nullptr;
	}
	Impl->Spawns.clear();
	Impl->Registrations.clear();
	Impl->RegisteringAssets.clear();
	Impl->LegacySpawns.clear();
	Impl->Releases.clear();
	Impl->Possessions.clear();
	Impl->Authorities.clear();
}

bool FDistributedApplicationBarrier::FindWorldObject(
	const FString& ObjectKey, uint64& OutEntityId) const
{
	if (!IsReady())
		return false;
	const auto Id = Impl->Native->findWorldObject(TCHAR_TO_UTF8(*ObjectKey));
	if (!Id.has_value())
		return false;
	OutEntityId = Id->getId();
	return true;
}

#if WITH_DEV_AUTOMATION_TESTS
bool FTestUtilities::WithDistributedTestManager(
	uint16 Port, TFunctionRef<bool()> Test, FString& OutError, bool bEmptyCatalog)
{
	try
	{
		FSimulationBarrier Simulation;
		Simulation.AllocateNative();
		agxDistributed::Node::Config Config;
		Config.addSetting("mode", "\"peer\"");
		Config.addSetting("listen/endpoints", "[\"tcp/127.0.0.1:" + std::to_string(Port) + "\"]");
		Config.addSetting("scouting/multicast/enabled", "false");
		agxDistributed::ScenarioInfo Scenario;
		// Exercise native string ownership beyond the standard library's small-string buffer.
		std::string ScenarioId = agxUtil::copyContainerMemory(
			Convert(FString(TEXT("AGXUnrealDistributedAutomationScenario"))));
		ON_SCOPE_EXIT
		{
			agxUtil::freeContainerMemory(ScenarioId);
		};
		Scenario.setScenarioId(std::move(ScenarioId));
		if (!bEmptyCatalog)
			Scenario.addAssetPath("Car.openplx");
		agx::ref_ptr<agxDistributed::WorldManager> Manager =
			new agxDistributed::WorldManager(Scenario, Config);
		Manager->start();
		return Test();
	}
	catch (const std::exception& Error)
	{
		OutError = UTF8_TO_TCHAR(Error.what());
		return false;
	}
}

bool FTestUtilities::TestDistributedEntityState(FString& OutError)
{
	return WithDistributedTestManager(
		17591,
		[&]
		{
			auto Require = [](bool Condition, const char* Message)
			{
				if (!Condition)
					throw std::runtime_error(Message);
			};
			FSimulationBarrier SimulationA, SimulationB;
			SimulationA.AllocateNative();
			SimulationB.AllocateNative();
			SimulationA.SetUniformGravity(FVector::ZeroVector);
			SimulationB.SetUniformGravity(FVector::ZeroVector);
			FRigidBodyBarrier BodyA, BodyB;
			BodyA.AllocateNative();
			BodyB.AllocateNative();
			Require(SimulationA.Add(BodyA) && SimulationB.Add(BodyB), "Could not add test bodies");
			FDistributedApplicationBarrier A, B;
			Require(
				A.Initialize(SimulationA, TEXT("tcp/127.0.0.1:17591")) &&
					B.Initialize(SimulationB, TEXT("tcp/127.0.0.1:17591")),
				"State test initialization failed");
			TSet<uint64> SpawnedA, SpawnedB;
			auto BindSpawn = [&](FDistributedApplicationBarrier& Barrier, FRigidBodyBarrier& Body,
								 TSet<uint64>& Spawned)
			{
				Barrier.SetSpawnEntityCallback(
					FAGXDistributedSpawnEntityCallback::CreateLambda(
						[&Body, &Spawned, &Require](const FAGXDistributedEvent& Event)
						{
							Require(IsInGameThread(), "Spawn callback ran off the game thread");
							Spawned.Add(Event.EntityId);
							FAGXDistributedSpawnEntityResult Result;
							Result.bSucceeded = true;
							Result.Bodies.Add(Body);
							return Result;
						}));
			};
			BindSpawn(A, BodyA, SpawnedA);
			BindSpawn(B, BodyB, SpawnedB);
			TSet<uint64> RemovedB;
			B.SetRemoveEntityCallback(
				FAGXDistributedRemoveEntityCallback::CreateLambda(
					[&RemovedB, &Require](uint64 EntityId)
					{
						Require(IsInGameThread(), "Remove callback ran off the game thread");
						RemovedB.Add(EntityId);
					}));
			A.StartAndLoad(FString(), 5);
			B.StartAndLoad(FString(), 5);
			TArray<FAGXDistributedEvent> EventsA, EventsB;
			auto WaitFor = [&](auto Predicate)
			{
				const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
				while (std::chrono::steady_clock::now() < Deadline)
				{
					A.TriggerAllProcessing();
					B.TriggerAllProcessing();
					A.Poll(EventsA);
					B.Poll(EventsB);
					if (Predicate())
						return;
					FPlatformProcess::Sleep(0.005f);
				}
				throw std::runtime_error(
					"Timed out waiting for distributed entity state/authority");
			};
			WaitFor([&] { return A.IsReady() && B.IsReady(); });
			const FGuid Request = FGuid::NewGuid();
			Require(
				A.EnsureEntity(Request, 0, FTransform::Identity, TEXT("state-test")),
				"Ensure submission failed");
			uint64 Id = MAX_uint64;
			WaitFor(
				[&]
				{
					for (const auto& Event : EventsA)
						if (Event.Type == EAGXDistributedEventType::SpawnRequestResult &&
							Event.RequestId == Request && Event.bAccepted)
							Id = Event.EntityId;
					return Id != MAX_uint64 && SpawnedA.Contains(Id) && SpawnedB.Contains(Id);
				});
			Require(A.RequestSimulationAuthority(Id, true), "Authority submission failed");
			WaitFor(
				[&]
				{
					return A.GetSimulatedEntities().Contains(Id) &&
						   BodyA.GetMotionControl() == EAGX_MotionControl::MC_DYNAMICS &&
						   BodyB.GetMotionControl() == EAGX_MotionControl::MC_KINEMATICS;
				});
			const FGuid PossessionRequest = FGuid::NewGuid();
			Require(
				B.RequestPossession(Id, true, PossessionRequest), "Possession submission failed");
			Require(!B.RequestPossession(Id, true), "Overlapping possession request was accepted");
			WaitFor(
				[&]
				{
					return B.IsPossessed(Id) &&
						   EventsB.ContainsByPredicate(
							   [&](const auto& Event)
							   {
								   return Event.Type ==
											  EAGXDistributedEventType::PossessionResult &&
										  Event.RequestId == PossessionRequest && Event.bAccepted;
							   });
				});
			Require(
				A.GetSimulatedEntities().Contains(Id) && !B.GetSimulatedEntities().Contains(Id),
				"Possession changed simulation authority");
			Require(A.RequestPossession(Id, true), "Competing possession submission failed");
			WaitFor(
				[&]
				{
					return EventsA.ContainsByPredicate(
						[&](const auto& Event)
						{
							return Event.Type == EAGXDistributedEventType::PossessionResult &&
								   Event.EntityId == Id && !Event.bAccepted;
						});
				});
			Require(
				!A.IsPossessed(Id) && !A.RequestPossession(Id, false),
				"Non-possessor could release another node's control");
			Require(B.RequestPossession(Id, false), "Possession release submission failed");
			WaitFor([&] { return !B.IsPossessed(Id); });

			BodyA.SetPosition(FVector(100, -200, 300));
			BodyA.SetVelocity(FVector(400, -500, 600));
			BodyA.SetAngularVelocity(FVector(10, -20, 30));
			A.SetEnableSimulationSyncronizer(true);
			SimulationA.Step();
			A.SetEnableSimulationSyncronizer(false);
			WaitFor(
				[&]
				{
					return BodyB.GetPosition().Equals(BodyA.GetPosition(), 0.1) &&
						   BodyB.GetVelocity().Equals(BodyA.GetVelocity(), 0.001) &&
						   BodyB.GetAngularVelocity().Equals(BodyA.GetAngularVelocity(), 0.001);
				});
			const FVector FinalPosition = BodyA.GetPosition();
			Require(A.RequestSimulationAuthority(Id, false), "Authority release submission failed");
			WaitFor(
				[&]
				{
					return !A.GetSimulatedEntities().Contains(Id) &&
						   BodyB.GetPosition().Equals(FinalPosition, 0.1) &&
						   BodyB.GetVelocity().IsNearlyZero() &&
						   BodyB.GetAngularVelocity().IsNearlyZero();
				});
			Require(B.RequestSimulationAuthority(Id, true), "Authority transfer failed");
			WaitFor(
				[&]
				{
					return B.GetSimulatedEntities().Contains(Id) &&
						   BodyB.GetMotionControl() == EAGX_MotionControl::MC_DYNAMICS &&
						   BodyA.GetMotionControl() == EAGX_MotionControl::MC_KINEMATICS;
				});
			BodyB.SetVelocity(FVector(100, 0, 0));
			B.SetEnableSimulationSyncronizer(true);
			SimulationB.Step();
			B.SetEnableSimulationSyncronizer(false);
			WaitFor([&] { return BodyA.GetVelocity().Equals(BodyB.GetVelocity(), 0.001); });
			SimulationA.SetTimeStamp(10);
			WaitFor([&] { return BodyA.GetVelocity().IsNearlyZero(); });
			Require(A.ReleaseInterest(Request, TEXT("state-test")), "Removal submission failed");
			WaitFor([&] { return RemovedB.Contains(Id); });
			return true;
		},
		OutError);
}
#endif

#if WITH_DEV_AUTOMATION_TESTS
bool FTestUtilities::TestDistributedControlMessages(FString& OutError)
{
	return WithDistributedTestManager(
		17590,
		[&]
		{
			auto Require = [](bool Condition, const char* Message)
			{
				if (!Condition)
					throw std::runtime_error(Message);
			};
			FSimulationBarrier Simulation;
			Simulation.AllocateNative();
			const double InitialTime = Simulation.GetTimeStamp();
			auto PublisherConfig = zenoh::Config::create_default();
			PublisherConfig.insert_json5("mode", "\"client\"");
			PublisherConfig.insert_json5("connect/endpoints", "[\"tcp/127.0.0.1:17590\"]");
			PublisherConfig.insert_json5("scouting/multicast/enabled", "false");
			auto Publisher = zenoh::Session::open(std::move(PublisherConfig));
			FDistributedApplicationBarrier Client, LateClient;
			using ECommand = EAGXDistributedControlCommand;
			TArray<ECommand> Commands, LateCommands;
			TArray<FAGXDistributedEvent> Events, LateEvents;
			bool bPolling = false;
			auto BindCommands =
				[&](FDistributedApplicationBarrier& Barrier, TArray<ECommand>& Received)
			{
				Barrier.SetControlCommandCallback(
					FAGXDistributedControlCommandCallback::CreateLambda(
						[&Barrier, &Received, &bPolling, &Require](ECommand Command)
						{
							Require(
								IsInGameThread() && bPolling,
								"Control command was not delivered during game-thread Poll");
							Received.Add(Command);
							if (Command == ECommand::Shutdown)
							{
								Require(Barrier.IsReady(), "Shutdown command ran after teardown");
								Barrier.Shutdown();
							}
						}));
			};
			Require(
				Client.Initialize(Simulation, TEXT("tcp/127.0.0.1:17590")),
				"Control test client initialization failed");
			BindCommands(Client, Commands);
			Client.StartAndLoad(FString(), 5);
			auto WaitFor = [&](auto Predicate)
			{
				const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
				while (std::chrono::steady_clock::now() < Deadline)
				{
					Client.TriggerAllProcessing();
					LateClient.TriggerAllProcessing();
					bPolling = true;
					Client.Poll(Events);
					LateClient.Poll(LateEvents);
					bPolling = false;
					if (Predicate())
						return;
					FPlatformProcess::Sleep(0.005f);
				}
				throw std::runtime_error(
					"Timed out waiting for distributed controls without a physics step");
			};
			WaitFor([&] { return Client.IsReady(); });
			auto Command = [&](const char* Action, ECommand Expected)
			{
				const int32 Previous = Commands.Num();
				Publisher.put(zenoh::KeyExpr("control/simulation"), zenoh::Bytes(Action));
				WaitFor([&] { return Commands.Num() > Previous; });
				Require(Commands.Last() == Expected, "Simulation command value differs");
			};
			Command("START", ECommand::Start);
			Command("STOP", ECommand::Stop);
			Command("START", ECommand::Start);
			Command("PAUSE", ECommand::Pause);
			Command("START", ECommand::Start);
			Require(
				LateClient.Initialize(Simulation, TEXT("tcp/127.0.0.1:17590")),
				"Late control client initialization failed");
			BindCommands(LateClient, LateCommands);
			LateClient.StartAndLoad(FString(), 5);
			WaitFor(
				[&]
				{
					return LateClient.IsReady() && !LateCommands.IsEmpty() &&
						   LateCommands.Last() == ECommand::Start;
				});
			const int32 PreviousLate = LateCommands.Num();
			Command("STOP", ECommand::Stop);
			WaitFor(
				[&]
				{
					return LateCommands.Num() > PreviousLate &&
						   LateCommands.Last() == ECommand::Stop;
				});
			Publisher.put(zenoh::KeyExpr("control/shutdown"), zenoh::Bytes(""));
			WaitFor(
				[&]
				{
					return Commands.Last() == ECommand::Shutdown &&
						   LateCommands.Last() == ECommand::Shutdown;
				});
			Require(
				!Client.IsReady() && !LateClient.IsReady(), "Shutdown callback did not tear down");
			Require(
				Simulation.GetTimeStamp() == InitialTime,
				"Control test unexpectedly advanced physics time");
			return true;
		},
		OutError, true);
}
#endif

#if WITH_DEV_AUTOMATION_TESTS
bool FTestUtilities::TestDistributedSignals(FString& OutError)
{
	return WithDistributedTestManager(
		17592,
		[&]
		{
			FSimulationBarrier SimulationA, SimulationB;
			SimulationA.AllocateNative();
			SimulationB.AllocateNative();
			FDistributedApplicationBarrier A, B;
			auto Require = [](bool Condition, const char* Message)
			{
				if (!Condition)
					throw std::runtime_error(Message);
			};
			Require(
				A.Initialize(SimulationA, TEXT("tcp/127.0.0.1:17592")),
				"Client A initialization failed");
			Require(
				B.Initialize(SimulationB, TEXT("tcp/127.0.0.1:17592")),
				"Client B initialization failed");
			uint64 Id = MAX_uint64;
			TSet<uint64> SpawnedA, SpawnedB;
			TMap<FName, FAGXDistributedSignalValue> ReceivedA, ReceivedB;
			auto BindCallbacks = [&](FDistributedApplicationBarrier& Barrier, TSet<uint64>& Spawned,
									 TMap<FName, FAGXDistributedSignalValue>& Received)
			{
				Barrier.SetSpawnEntityCallback(
					FAGXDistributedSpawnEntityCallback::CreateLambda(
						[&Spawned](const FAGXDistributedEvent& Event)
						{
							Spawned.Add(Event.EntityId);
							FAGXDistributedSpawnEntityResult Result;
							Result.bSucceeded = true;
							return Result;
						}));
				Barrier.SetApplySignalCallback(
					FAGXDistributedApplySignalCallback::CreateLambda(
						[&Received, &Id, &Require](
							uint64 EntityId, FName Name, const FAGXDistributedSignalValue& Value)
						{
							Require(
								IsInGameThread() && EntityId == Id,
								"Signal callback thread or entity differs");
							Received.Add(Name, Value);
						}));
			};
			BindCallbacks(A, SpawnedA, ReceivedA);
			BindCallbacks(B, SpawnedB, ReceivedB);
			A.StartAndLoad(FString(), 5);
			B.StartAndLoad(FString(), 5);
			TArray<FAGXDistributedEvent> EventsA, EventsB;
			auto WaitFor = [&](auto Predicate)
			{
				const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
				while (std::chrono::steady_clock::now() < Deadline)
				{
					A.TriggerAllProcessing();
					B.TriggerAllProcessing();
					A.Poll(EventsA);
					B.Poll(EventsB);
					if (Predicate())
						return;
					FPlatformProcess::Sleep(0.005f);
				}
				throw std::runtime_error("Timed out waiting for typed distributed signal delivery");
			};
			WaitFor([&] { return A.IsReady() && B.IsReady(); });
			const FGuid Request = FGuid::NewGuid();
			Require(
				A.EnsureEntity(Request, 0, FTransform::Identity, TEXT("typed-signals")),
				"Ensure failed");
			WaitFor(
				[&]
				{
					for (const auto& Event : EventsA)
						if (Event.Type == EAGXDistributedEventType::SpawnRequestResult &&
							Event.RequestId == Request && Event.bAccepted)
							Id = Event.EntityId;
					return Id != MAX_uint64 && SpawnedA.Contains(Id) && SpawnedB.Contains(Id);
				});
			Require(A.RequestPossession(Id, true), "Possession submission failed");
			Require(A.RequestSimulationAuthority(Id, true), "Authority submission failed");
			WaitFor([&] { return A.IsPossessed(Id) && A.GetSimulatedEntities().Contains(Id); });

			constexpr double Pi = 3.14159265358979323846;
			struct FSignalCase
			{
				EOpenPLX_InputType Type;
				FAGXDistributedSignalValue Unreal;
				FAGXDistributedSignalValue Native;
			};
			const TMap<FString, FSignalCase> Signals = {
				{TEXT("throttle"), {EOpenPLX_InputType::FractionInput, 0.375, 0.375}},
				{TEXT("gear"), {EOpenPLX_InputType::IntInput, int64(-3), int64(-3)}},
				{TEXT("integer_max"),
				 {EOpenPLX_InputType::IntInput, int64(MAX_int64), int64(MAX_int64)}},
				{TEXT("integer_min"),
				 {EOpenPLX_InputType::IntInput, int64(MIN_int64), int64(MIN_int64)}},
				{TEXT("enabled"), {EOpenPLX_InputType::EnableInteractionInput, true, true}},
				{TEXT("disabled"), {EOpenPLX_InputType::BoolInput, false, false}},
				{TEXT("range"),
				 {EOpenPLX_InputType::ForceRangeInput, FVector2D(-123.5, 987.25),
				  FVector2D(-123.5, 987.25)}},
				{TEXT("torque_range"),
				 {EOpenPLX_InputType::TorqueRangeInput, FVector2D(-25, 75), FVector2D(-25, 75)}},
				{TEXT("vector"),
				 {EOpenPLX_InputType::LinearVelocity3DInput, FVector(100, -200, 300),
				  FVector(1, 2, 3)}},
				{TEXT("angle"), {EOpenPLX_InputType::AngleInput, 180.0, Pi}},
				{TEXT("angular_velocity"),
				 {EOpenPLX_InputType::AngularVelocity1DInput, -90.0, -Pi / 2.0}},
				{TEXT("position"), {EOpenPLX_InputType::Position1DInput, 250.0, 2.5}},
				{TEXT("linear_velocity"),
				 {EOpenPLX_InputType::LinearVelocity1DInput, -125.0, -1.25}},
				{TEXT("angular_vector"),
				 {EOpenPLX_InputType::AngularVelocity3DInput, FVector(180, 90, -45),
				  FVector(Pi, -Pi / 2.0, Pi / 4.0)}},
				{TEXT("torque_vector"),
				 {EOpenPLX_InputType::Torque3DInput, FVector(10, -20, 30), FVector(10, 20, -30)}}};
			auto ValuesMatch = [](const FAGXDistributedSignalValue& Actual,
								  const FAGXDistributedSignalValue& Expected)
			{
				return std::visit(
					[&Actual](const auto& Payload)
					{
						using T = std::decay_t<decltype(Payload)>;
						const T* Found = std::get_if<T>(&Actual);
						if (Found == nullptr)
							return false;
						if constexpr (std::is_same_v<T, double>)
							return FMath::IsNearlyEqual(*Found, Payload, 1.e-10);
						else if constexpr (
							std::is_same_v<T, FVector> || std::is_same_v<T, FVector2D>)
							return Found->Equals(Payload, 1.e-10);
						else
							return *Found == Payload;
					},
					Expected);
			};
			auto Send = [&]
			{
				for (const auto& Signal : Signals)
				{
					const FName Name(*Signal.Key);
					const FOpenPLX_Input Input(Name, Name, Signal.Value.Type);
					Require(
						A.RouteSignal(Id, Input, Signal.Value.Unreal), "Signal submission failed");
				}
			};
			auto Matches = [&](const TMap<FName, FAGXDistributedSignalValue>& Received)
			{
				for (const auto& Signal : Signals)
				{
					const FName Name(*Signal.Key);
					const auto* Actual = Received.Find(Name);
					if (Actual == nullptr || !ValuesMatch(*Actual, Signal.Value.Native))
						return false;
					const FOpenPLX_Input Input(Name, Name, Signal.Value.Type);
					const auto Unreal =
						FDistributedApplicationBarrier::ConvertIncomingSignal(Input, *Actual);
					if (!Unreal.IsSet() || !ValuesMatch(*Unreal, Signal.Value.Unreal))
						return false;
				}
				return true;
			};
			ReceivedA.Reset();
			Send();
			Require(ReceivedA.IsEmpty(), "Local signal bypassed native safe-point processing");
			WaitFor([&] { return Matches(ReceivedA); });

			ReceivedB.Reset();
			Require(A.RequestSimulationAuthority(Id, false), "Authority release failed");
			WaitFor([&] { return !A.GetSimulatedEntities().Contains(Id); });
			Require(B.RequestSimulationAuthority(Id, true), "Remote authority request failed");
			WaitFor([&] { return B.GetSimulatedEntities().Contains(Id) && Matches(ReceivedB); });
			ReceivedB.Reset();
			Send();
			WaitFor([&] { return Matches(ReceivedB); });

			ReceivedA.Reset();
			Require(B.RequestSimulationAuthority(Id, false), "Remote release failed");
			WaitFor([&] { return !B.GetSimulatedEntities().Contains(Id); });
			Require(A.RequestSimulationAuthority(Id, true), "Local reacquisition failed");
			WaitFor([&] { return A.GetSimulatedEntities().Contains(Id) && Matches(ReceivedA); });
			A.Shutdown();
			B.Shutdown();
			return true;
		},
		OutError);
}
#endif
