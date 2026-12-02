// Copyright 2026, Algoryx Simulation AB.

#include "Distributed/DistributedApplicationBarrier.h"

// AGX Dynamics for Unreal includes.
#include "AGX_LogCategory.h"
#include "BarrierOnly/AGXRefs.h"
#include "BarrierOnly/AGXTypeConversions.h"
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
#include <cmath>
#include <cstddef>
#include <cstring>
#include <future>
#include <limits>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

// AGX Dynamics includes.
#include <BeginAGXIncludes.h>
#include <agx/AffineMatrix4x4.h>
#include <agx/Quat.h>
#include <agx/RigidBody.h>
#include <agx/Vec2.h>
#include <agx/Vec3.h>
#include <agxDistributed/Client.h>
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

	constexpr size_t BodyStateHeaderSize = 8 + 3 * 8;
	constexpr size_t BodyStateSize = 3 * 2 + 4 * 2 + 6 * 4;
	constexpr double PositionScale = 1000.0;
	constexpr double RotationScale = 32767.0;
	constexpr double MaxPositionDelta = 32.767;
	constexpr uint16 PositionEscape = 0x8000;

	// Matches examples/agxDistributed/AssemblySerializer.h: uint64 count, three double
	// reference coordinates, then per body: three int16 millimetre deltas, four int16
	// quaternion components and six float velocities, all big-endian. Three 0x8000
	// deltas instead precede three double absolute coordinates for distant bodies.
	bool DecodeBodyTransforms(
		const std::vector<uint8_t>& Data, TArray<FTransform>& OutTransforms,
		TArray<FVector>* OutVelocities = nullptr, TArray<FVector>* OutAngularVelocities = nullptr)
	{
		if (Data.size() < BodyStateHeaderSize)
			return false;

		size_t Offset = 0;
		auto ReadUint64 = [&Data, &Offset]()
		{
			uint64 Value = 0;
			for (int32 Byte = 0; Byte < 8; ++Byte)
				Value = (Value << 8) | Data[Offset++];
			return Value;
		};
		auto ReadDouble = [&ReadUint64]()
		{
			const uint64 Bits = ReadUint64();
			double Value;
			static_assert(sizeof(Value) == sizeof(Bits), "Expected 64-bit doubles");
			std::memcpy(&Value, &Bits, sizeof(Value));
			return Value;
		};
		auto ReadUint16 = [&Data, &Offset]()
		{
			const uint16 Value = static_cast<uint16>(Data[Offset]) << 8 | Data[Offset + 1];
			Offset += 2;
			return Value;
		};
		auto SignedDelta = [](uint16 Value)
		{
			return Value <= MAX_int16 ? static_cast<int32>(Value)
									  : static_cast<int32>(Value) - 65536;
		};

		const uint64 Count = ReadUint64();
		// Bound allocation by the minimum record size without overflowing Count * BodyStateSize.
		if (Count > MAX_int32 || Count > (Data.size() - BodyStateHeaderSize) / BodyStateSize)
			return false;

		agx::Vec3 ReferencePosition;
		for (int32 Axis = 0; Axis < 3; ++Axis)
			ReferencePosition[Axis] = ReadDouble();
		if (!ReferencePosition.isFinite())
			return false;

		OutTransforms.Reserve(static_cast<int32>(Count));
		for (uint64 Body = 0; Body < Count; ++Body)
		{
			if (Data.size() - Offset < BodyStateSize)
				return false;
			uint16 Delta[3];
			for (int32 Axis = 0; Axis < 3; ++Axis)
				Delta[Axis] = ReadUint16();
			agx::Vec3 Position;
			if (Delta[0] == PositionEscape && Delta[1] == PositionEscape &&
				Delta[2] == PositionEscape)
			{
				if (Data.size() - Offset < BodyStateSize - 3 * 2 + 3 * 8)
					return false;
				for (int32 Axis = 0; Axis < 3; ++Axis)
					Position[Axis] = ReadDouble();
			}
			else
			{
				for (int32 Axis = 0; Axis < 3; ++Axis)
				{
					if (Delta[Axis] == PositionEscape)
						return false;
					Position[Axis] =
						ReferencePosition[Axis] + SignedDelta(Delta[Axis]) / PositionScale;
				}
			}
			if (!Position.isFinite())
				return false;
			agx::Quat Rotation;
			for (int32 Component = 0; Component < 4; ++Component)
				Rotation[Component] = SignedDelta(ReadUint16()) / RotationScale;
			const double RotationLength = Rotation.normalize();
			if (!FMath::IsFinite(RotationLength) ||
				RotationLength <= std::numeric_limits<double>::epsilon())
				return false;
			const FTransform Transform = Convert(agx::AffineMatrix4x4(Rotation, Position));
			if (Transform.ContainsNaN() || !Transform.GetRotation().IsNormalized())
				return false;
			OutTransforms.Add(Transform);
			auto ReadVelocity = [&Data, &Offset]()
			{
				agx::Vec3 Value;
				for (int32 Axis = 0; Axis < 3; ++Axis)
				{
					uint32 Bits = 0;
					for (int32 Byte = 0; Byte < 4; ++Byte)
						Bits = (Bits << 8) | Data[Offset++];
					float Component;
					std::memcpy(&Component, &Bits, sizeof(Component));
					Value[Axis] = Component;
				}
				return Value;
			};
			const agx::Vec3 Velocity = ReadVelocity();
			const agx::Vec3 AngularVelocity = ReadVelocity();
			if (!Velocity.isFinite() || !AngularVelocity.isFinite())
				return false;
			if (OutVelocities != nullptr)
				OutVelocities->Add(ConvertDisplacement(Velocity));
			if (OutAngularVelocities != nullptr)
				OutAngularVelocities->Add(ConvertAngularVelocity(AngularVelocity));
		}
		return Offset == Data.size();
	}

	// Inverse of DecodeBodyTransforms. Callers supply bodies in AssemblySerializer's name order.
	// Read native state directly to preserve AGX units and handedness.
	bool EncodeBodyTransforms(
		const TArray<FRigidBodyBarrier>& Bodies, std::vector<uint8_t>& OutData)
	{
		for (const FRigidBodyBarrier& Body : Bodies)
		{
			if (!Body.HasNative())
				return false;
		}
		OutData.clear();
		OutData.reserve(BodyStateHeaderSize + static_cast<size_t>(Bodies.Num()) * BodyStateSize);
		auto WriteUint16 = [&OutData](uint16 Value)
		{
			OutData.push_back(static_cast<uint8_t>(Value >> 8));
			OutData.push_back(static_cast<uint8_t>(Value & 0xff));
		};
		auto WriteUint64 = [&OutData](uint64 Value)
		{
			for (int32 Shift = 56; Shift >= 0; Shift -= 8)
				OutData.push_back(static_cast<uint8_t>((Value >> Shift) & 0xff));
		};
		auto WritePosition = [&WriteUint64](const agx::Vec3& Position)
		{
			for (int32 Axis = 0; Axis < 3; ++Axis)
			{
				const double Value = Position[Axis];
				uint64 Bits;
				static_assert(sizeof(Value) == sizeof(Bits), "Expected 64-bit doubles");
				std::memcpy(&Bits, &Value, sizeof(Bits));
				WriteUint64(Bits);
			}
		};
		WriteUint64(static_cast<uint64>(Bodies.Num()));
		const agx::Vec3 ReferencePosition =
			Bodies.IsEmpty() ? agx::Vec3() : Bodies[0].GetNative()->Native->getPosition();
		if (!ReferencePosition.isFinite())
			return false;
		WritePosition(ReferencePosition);
		for (const FRigidBodyBarrier& Body : Bodies)
		{
			const agx::Vec3 Position = Body.GetNative()->Native->getPosition();
			if (!Position.isFinite())
				return false;
			const agx::Vec3 Delta = Position - ReferencePosition;
			bool bFitsInInt16 = true;
			for (int32 Axis = 0; Axis < 3; ++Axis)
				bFitsInInt16 &= FMath::IsFinite(Delta[Axis]) && Delta[Axis] >= -MaxPositionDelta &&
								Delta[Axis] <= MaxPositionDelta;
			if (bFitsInInt16)
			{
				for (int32 Axis = 0; Axis < 3; ++Axis)
				{
					const int16 Millimetres = static_cast<int16>(std::lround(Delta[Axis] * PositionScale));
					WriteUint16(static_cast<uint16>(Millimetres));
				}
			}
			else
			{
				for (int32 Axis = 0; Axis < 3; ++Axis)
					WriteUint16(PositionEscape);
				WritePosition(Position);
			}
			const agx::Quat Rotation = Body.GetNative()->Native->getRotation();
			for (int32 Component = 0; Component < 4; ++Component)
			{
				if (!FMath::IsFinite(Rotation[Component]))
					return false;
				const double Value =
					std::clamp(static_cast<double>(Rotation[Component]), -1.0, 1.0);
				const int16 Quantized = static_cast<int16>(std::lround(Value * RotationScale));
				WriteUint16(static_cast<uint16>(Quantized));
			}
			auto WriteVelocity = [&OutData](const agx::Vec3& Value)
			{
				for (int32 Axis = 0; Axis < 3; ++Axis)
				{
					const float Component = static_cast<float>(Value[Axis]);
					if (!FMath::IsFinite(Component))
						return false;
					uint32 Bits;
					std::memcpy(&Bits, &Component, sizeof(Bits));
					for (int32 Shift = 24; Shift >= 0; Shift -= 8)
						OutData.push_back(static_cast<uint8_t>(Bits >> Shift));
				}
				return true;
			};
			if (!WriteVelocity(Body.GetNative()->Native->getVelocity()) ||
				!WriteVelocity(Body.GetNative()->Native->getAngularVelocity()))
				return false;
		}
		return true;
	}

	class FUnrealApplicationLayer_Old final : public agxDistributed::Client
	{
	public:
		FUnrealApplicationLayer_Old(
			agxSDK::Simulation& Simulation, const agxDistributed::Node::Config& Config,
			std::shared_ptr<FEventQueue> InEvents)
			: Client(Config)
			, Simulation(Simulation)
			, Events(std::move(InEvents))
		{
		}

		~FUnrealApplicationLayer_Old() override
		{
			closeSession();
		}

		// Unreal owns body creation, safe points and motion control. Use Client rather than
		// AgxApplicationLayer, whose synchronizer requires native entity assemblies.
		std::future<void> startAndLoad(std::string Identity, size_t Timeout)
		{
			AsyncRefPin Pin(this);
			return std::async(
				std::launch::async,
				[this, Identity = std::move(Identity), Timeout, Pin = std::move(Pin)]() mutable
				{
					start(Timeout).get();
					requestMembership(std::move(Identity)).get();
					loadWorld();
					registerControlCallback(
						[this](std::string Key, std::string Action)
						{
							ON_SCOPE_EXIT
							{
								agxUtil::freeContainerMemory(Key);
								agxUtil::freeContainerMemory(Action);
							};

							if (Key == "control/simulation")
							{
								if (Action == "START")
									onSimulationControlMessage(true);
								else if (Action == "STOP" || Action == "PAUSE")
									onSimulationControlMessage(false);
							}
							else if (Key == "control/shutdown")
								onShutdownControlMessage();
						});
					queryControlMessages();
				});
		}

		void shutdownApplicationLayer()
		{
			closeSession();
		}

		void RegisterEntityBodies(uint64 Id, const TArray<FRigidBodyBarrier>& Bodies)
		{
			RegisteredBodies.Add(Id, Bodies);
		}

		void PollEvents(TArray<FAGXDistributedEvent>& OutEvents)
		{
			setLocalSimulationTime(Simulation.getTimeStamp());
			checkForStaleEntityData();
			TArray<FAGXDistributedEvent> Ready;
			Events->Drain(Ready);
			for (const FAGXDistributedEvent& Event : Ready)
			{
				if (Event.Type == EAGXDistributedEventType::SimulationAuthorityChanged &&
					Event.bWasSimulating)
					requestSerializedState(
						agxDistributed::EntityId(Event.EntityId), Event.bAssigned);
				if (Event.Type == EAGXDistributedEventType::SimulationAuthorityChanged &&
					isPossessed(agxDistributed::EntityId(Event.EntityId)))
					if (const auto* Signals = LocalSignals.Find(Event.EntityId))
						for (const auto& Signal : *Signals)
							routeSignal(
								agxDistributed::EntityId(Event.EntityId),
								TCHAR_TO_UTF8(*Signal.Key), Signal.Value);
				if (Event.Type == EAGXDistributedEventType::RemoveEntity)
				{
					RegisteredBodies.Remove(Event.EntityId);
					LocalSignals.Remove(Event.EntityId);
				}
			}
			OutEvents.Append(MoveTemp(Ready));
		}

		void routeSignal(
			agxDistributed::EntityId Id, const std::string& Name,
			const agxDistributed::SignalValue& Value)
		{
			if (!isPossessed(Id))
				return;
			LocalSignals.FindOrAdd(Id.getId()).Add(UTF8_TO_TCHAR(Name.c_str()), Value);
			if (isSimulated(Id))
				applySignal(Id, Name, Value);
			else
			{
				publishControlSignal(Id, Name, Value);
			}
		}

		TArray<uint64> GetSimulatedEntities()
		{
			TArray<uint64> Result;
			auto Entities = getSimulatedEntities();
			for (agxDistributed::EntityId Id : Entities.m_entityIds)
				Result.Add(Id.getId());
			return Result;
		}

		void SendEntityUpdates(const TMap<uint64, TArray<FRigidBodyBarrier>>& EntityBodies)
		{
			setLocalSimulationTime(Simulation.getTimeStamp());
			for (const auto& Entry : EntityBodies)
			{
				RegisterEntityBodies(Entry.Key, Entry.Value);
				if (isSimulated(agxDistributed::EntityId(Entry.Key)))
					requestSerializedState(agxDistributed::EntityId(Entry.Key), true);
			}
		}

		void applySignal(
			agxDistributed::EntityId EntityId, const std::string& Name,
			const agxDistributed::SignalValue& Value)
		{
			// Network callbacks must not access UObjects. Local signals use the same delivery path.
			FAGXDistributedEvent Event;
			Event.Type = EAGXDistributedEventType::ControlSignal;
			Event.EntityId = EntityId.getId();
			Event.SignalName = UTF8_TO_TCHAR(Name.c_str());

			// Keep OpenPLX conventions until the game thread resolves the receiving input type.
			Event.SignalValue = std::visit(
				[](const auto& Payload) -> FAGXDistributedSignalValue
				{
					using T = std::decay_t<decltype(Payload)>;
					if constexpr (std::is_same_v<T, agx::Vec2>)
						return FVector2D(Payload.x(), Payload.y());
					else if constexpr (std::is_same_v<T, agx::Vec3>)
						return FVector(Payload.x(), Payload.y(), Payload.z());
					else if constexpr (std::is_same_v<T, int64_t>)
						return static_cast<int64>(Payload);
					else
						return Payload;
				},
				Value);
			Events->Push(MoveTemp(Event));
		}

	protected:
		bool requestSerializedState(agxDistributed::EntityId Id, bool bAssigned) override
		{
			check(IsInGameThread());
			const auto* Bodies = RegisteredBodies.Find(Id.getId());
			if (Bodies == nullptr || !withEntity(Id, [](const agxDistributed::Entity&) {}))
				return false;
			try
			{
				// Finish encoding with Unreal's allocator before making the native-owned copy.
				std::vector<uint8_t> EncodedData;
				if (!EncodeBodyTransforms(*Bodies, EncodedData))
					return false;

				agxDistributed::EntityData Update;
				ON_SCOPE_EXIT
				{
					// Release any native buffer not consumed by updateEntity, including on
					// exceptions.
					agxUtil::freeContainerMemory(Update.getAssetData());
				};
				Update.getTransform() = agx::AffineMatrix4x4();
				Update.getFlags() = bAssigned ? agxDistributed::EntityData::ASSIGNED_ENTITY : 0;
				// Move the AGX-allocated copy into Update; do not grow its buffer in Unreal.
				Update.getAssetData() = agxUtil::copyContainerMemory(EncodedData);
				return updateEntity(Id, std::move(Update));
			}
			catch (const std::exception& Error)
			{
				UE_LOG(
					LogAGX, Error, TEXT("AGX Distributed failed to serialize entity %llu: %s"),
					Id.getId(), UTF8_TO_TCHAR(Error.what()));
				return false;
			}
		}

		void onSpawnEntity(agxDistributed::EntityId Id) override
		{
			withEntity(
				Id,
				[this, Id](const agxDistributed::Entity& Entity)
				{
					instantiateAsset(
						Id, Entity.getAssetId(), Entity.getEntityData().getTransform());
				});
			onEntityUpdate(Id);
		}

		void onEntityUpdate(agxDistributed::EntityId Id) override
		{
			processIncomingEntityUpdates({Id});
		}

		void onEntitySimulationAuthority(
			agxDistributed::EntityId Id, AuthorityChangeType Change) override
		{
			FAGXDistributedEvent Event;
			Event.Type = EAGXDistributedEventType::SimulationAuthorityChanged;
			Event.EntityId = Id.getId();
			Event.bWasSimulating = Change == AuthorityChangeType::LOST_TO_OTHER ||
								   Change == AuthorityChangeType::LOST_TO_UNASSIGNED;
			Event.bAssigned = Change != AuthorityChangeType::LOST_TO_UNASSIGNED &&
							  Change != AuthorityChangeType::REMOTE_BECAME_UNASSIGNED;
			Events->Push(MoveTemp(Event));
		}

		void onStaleEntityData(agxDistributed::EntityId Id) override
		{
			FAGXDistributedEvent Event;
			Event.Type = EAGXDistributedEventType::StaleEntityState;
			Event.EntityId = Id.getId();
			Events->Push(MoveTemp(Event));
		}

		void onEntityControlSignal(
			agxDistributed::EntityId Id, const std::string& Name,
			const agxDistributed::SignalValue& Value) override
		{
			applySignal(Id, Name, Value);
		}
		void onRemoveEntity(agxDistributed::EntityId Id) override
		{
			FAGXDistributedEvent Event;
			Event.Type = EAGXDistributedEventType::RemoveEntity;
			Event.EntityId = Id.getId();
			Events->Push(MoveTemp(Event));
		}
		void instantiateAsset(
			agxDistributed::EntityId EntityId, agxDistributed::AssetId AssetId,
			agx::AffineMatrix4x4 AssetTransform)
		{
			FAGXDistributedEvent Event;
			Event.Type = EAGXDistributedEventType::SpawnEntity;
			Event.EntityId = EntityId.getId();
			Event.AssetId = AssetId.getId();
			std::string NativePath = getScenarioInfo().getAssetPath(AssetId);
			ON_SCOPE_EXIT
			{
				agxUtil::freeContainerMemory(NativePath);
			};
			Event.AssetPath = Convert(NativePath);
			Event.Transform = Convert(AssetTransform);
			// Spawn events precede the initial update event in the same queue. Actor creation
			// and native body registration happen when the world subsystem drains it.

			UE_LOG(
				LogAGX, Warning,
				TEXT("Unreal Application Layer instantiating asset %s for entity %llu"),
				*Event.AssetPath, static_cast<unsigned long long>(Event.EntityId));

			Events->Push(MoveTemp(Event));
		}

		void processIncomingEntityUpdates(std::vector<agxDistributed::EntityId>&& UpdatedEntities)
		{
			for (const agxDistributed::EntityId Id : UpdatedEntities)
			{
				std::vector<uint8_t> AssetData;
				uint32 Flags = 0;
				const bool Found = withEntity(
					Id,
					[&AssetData, &Flags](const agxDistributed::Entity& Entity)
					{
						AssetData = Entity.getEntityData().getAssetData();
						Flags = Entity.getEntityData().getFlags();
					});
				// Spawn requests may carry no body state yet. Leave the spawn transform intact.
				if (!Found || AssetData.empty())
					continue;

				FAGXDistributedEvent Event;
				Event.Type = EAGXDistributedEventType::EntityUpdate;
				Event.EntityId = Id.getId();
				Event.bAssigned = (Flags & agxDistributed::EntityData::ASSIGNED_ENTITY) != 0;
				if (!DecodeBodyTransforms(
						AssetData, Event.BodyTransforms, &Event.BodyVelocities,
						&Event.BodyAngularVelocities))
				{
					Event.BodyTransforms.Reset();
					Event.Message = TEXT("Invalid AssemblySerializer body transform payload.");
				}
				// Called from middleware callbacks: never touch UObjects here.
				Events->Push(MoveTemp(Event));
			}
		}

		void onSimulationControlMessage(bool bStart)
		{
			setNodeStatus(bStart ? "SIMULATING" : "PAUSED");
			FAGXDistributedEvent Event;
			Event.Type = bStart ? EAGXDistributedEventType::SimulationStart
								: EAGXDistributedEventType::SimulationPause;
			Events->Push(MoveTemp(Event));
		}

		void onShutdownControlMessage()
		{
			FAGXDistributedEvent Event;
			Event.Type = EAGXDistributedEventType::ShutdownRequested;
			Events->Push(MoveTemp(Event));
		}

	private:
		agxSDK::Simulation& Simulation;
		TMap<uint64, TArray<FRigidBodyBarrier>> RegisteredBodies;
		TMap<uint64, TMap<FString, agxDistributed::SignalValue>> LocalSignals;
		std::shared_ptr<FEventQueue> Events;
	};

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
		const auto& Scenario = NativeOld->getScenarioInfo();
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
		auto Future = NativeOld->registerAsset(std::move(NativePath), NativeType).share();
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

	agx::ref_ptr<FUnrealApplicationLayer_Old> NativeOld;
	agx::ref_ptr<FUnrealApplicationLayer> Native;
	std::shared_ptr<FEventQueue> Events {std::make_shared<FEventQueue>()};
	std::future<void> StartFuture;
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
	bool bReady {false};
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
	if (!Simulation.HasNative() || Impl->NativeOld != nullptr)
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

		Impl->NativeOld =
			new FUnrealApplicationLayer_Old(*Simulation.GetNative()->Native, Config, Impl->Events);
		Impl->Native =
			new FUnrealApplicationLayer(*Simulation.GetNative()->Native, Config, Impl->Events);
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

void FDistributedApplicationBarrier::SetSpawnEntityCallback(
	FAGXDistributedSpawnEntityCallback Callback)
{
	check(IsInGameThread());
	if (Impl->Native != nullptr)
		Impl->Native->SetSpawnEntityCallback(MoveTemp(Callback));
}

void FDistributedApplicationBarrier::StartAndLoad(const FString& NodeIdentity, int32 StartTimeout)
{
	check(IsInGameThread());
	if (Impl->Native == nullptr || Impl->bReady || Impl->StartFuture.valid())
		return;
	try
	{
		Impl->StartFuture = Impl->Native->StartAndLoad(NodeIdentity, StartTimeout);
	}
	catch (const std::exception& Error)
	{
		FAGXDistributedEvent Event;
		Event.Type = EAGXDistributedEventType::StartFailed;
		Event.Message = FString(UTF8_TO_TCHAR(Error.what()));
		Impl->Events->Push(MoveTemp(Event));
	}
}

void FDistributedApplicationBarrier::TriggerAllProcessing()
{
	check(IsInGameThread());
	if (!Impl->bReady || Impl->Native == nullptr)
		return;

	Impl->Native->setLocalSimulationTime(Impl->Native->getSimulation()->getTimeStamp());
	Impl->Native->triggerNewEntitiesProcessing();
	Impl->Native->triggerIncomingEntityUpdatesProcessing();
	Impl->Native->triggerSimulationAuthorityProcessing();
	Impl->Native->triggerStaleDataProcessing();
	Impl->Native->triggerSignalProcessing();
	Impl->Native->triggerControlMessageProcessing();
}

void FDistributedApplicationBarrier::Poll(TArray<FAGXDistributedEvent>& OutEvents)
{
	// Q: Should std::future cross the Barrier ABI, or should all completions remain here?
	// This first pass keeps futures here and emits copied, Unreal-compatible events.
	using namespace std::chrono_literals;
	if (Impl->StartFuture.valid() && FutureReady(Impl->StartFuture.wait_for(0ms)))
	{
		FAGXDistributedEvent Event;
		try
		{
			Impl->StartFuture.get();
			Impl->bReady = true;
			Event.Type = EAGXDistributedEventType::Started;
			Event.Message = GetNodeId();
		}
		catch (const std::exception& Error)
		{
			Event.Type = EAGXDistributedEventType::StartFailed;
			Event.Message = FString(UTF8_TO_TCHAR(Error.what()));
		}
		Impl->Events->Push(MoveTemp(Event));
	}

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
		Impl->Events->Push(MoveTemp(Event));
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
				 Impl->NativeOld->requestEntitySpawn(
					 std::move(NativePath), Convert(It->Transform), "", It->bPossess)});
		}
		catch (const std::exception& Error)
		{
			FAGXDistributedEvent Event;
			Event.Type = EAGXDistributedEventType::SpawnRequestResult;
			Event.AssetPath = It->Path;
			Event.Message = UTF8_TO_TCHAR(Error.what());
			Impl->Events->Push(MoveTemp(Event));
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
		Impl->Events->Push(MoveTemp(Event));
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
			Impl->Events->Push(MoveTemp(Event));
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
		Impl->Events->Push(MoveTemp(Event));
		It = Impl->Releases.erase(It);
	}
	PollAssignments(Impl->Possessions, EAGXDistributedEventType::PossessionResult);
	PollAssignments(Impl->Authorities, EAGXDistributedEventType::SimulationAuthorityResult);
	if (Impl->bReady && Impl->NativeOld != nullptr)
		Impl->NativeOld->PollEvents(OutEvents);
	else
		Impl->Events->Drain(OutEvents);
}

bool FDistributedApplicationBarrier::IsReady() const
{
	return Impl->bReady;
}

FString FDistributedApplicationBarrier::GetNodeId() const
{
	if (Impl->NativeOld != nullptr)
		return FString(UTF8_TO_TCHAR(Impl->NativeOld->getNodeId().getId().c_str()));
	return {};
}

bool FDistributedApplicationBarrier::ResolveAsset(const FString& Path, uint64& OutId) const
{
	if (!IsReady())
		return false;
	auto Id = Impl->NativeOld->getScenarioInfo().findAssetId(TCHAR_TO_UTF8(*Path));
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
		Impl->Events->Push(MoveTemp(Event));
	}
	return true;
}

FString FDistributedApplicationBarrier::GetScenarioId() const
{
	if (!IsReady())
		return {};
	std::string NativeId = Impl->NativeOld->getScenarioInfo().getScenarioId();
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
			 Impl->NativeOld->ensureEntity(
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
			{RequestId, Impl->NativeOld->releaseEntityInterest(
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
		const auto& Scenario = Impl->NativeOld->getScenarioInfo();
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
			 Impl->NativeOld->agxDistributed::Client::requestPossession(
				 agxDistributed::EntityId(EntityId), bPossess),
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
	return IsReady() && Impl->NativeOld != nullptr && EntityId != MAX_uint64 &&
		   Impl->NativeOld->isPossessed(agxDistributed::EntityId(EntityId));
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
			 Impl->NativeOld->agxDistributed::Client::requestSimulationAuthority(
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
		Impl->NativeOld->routeSignal(
			agxDistributed::EntityId(EntityId), std::string(TCHAR_TO_UTF8(*Input.Name.ToString())),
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
	if (!IsReady() || Impl->NativeOld == nullptr)
		return {};
	return Impl->NativeOld->GetSimulatedEntities();
}

void FDistributedApplicationBarrier::RegisterEntityBodies(
	uint64 EntityId, const TArray<FRigidBodyBarrier>& Bodies)
{
	check(IsInGameThread());
	if (IsReady() && Impl->NativeOld != nullptr)
		Impl->NativeOld->RegisterEntityBodies(EntityId, Bodies);
}

void FDistributedApplicationBarrier::SendEntityUpdates(
	const TMap<uint64, TArray<FRigidBodyBarrier>>& EntityBodies)
{
	check(IsInGameThread());
	if (IsReady() && Impl->NativeOld != nullptr)
		Impl->NativeOld->SendEntityUpdates(EntityBodies);
}

void FDistributedApplicationBarrier::Shutdown()
{
	if (Impl->Native != nullptr)
	{
		Impl->Native->SetSpawnEntityCallback(FAGXDistributedSpawnEntityCallback());
		Impl->Native->shutdownApplicationLayer();
		Impl->Native = nullptr;
	}
	Impl->bReady = false;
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
	const auto Id = Impl->NativeOld->findWorldObject(TCHAR_TO_UTF8(*ObjectKey));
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
	try
	{
		FSimulationBarrier SimulationA, SimulationB;
		SimulationA.AllocateNative();
		SimulationB.AllocateNative();
		agxDistributed::Node::Config Config;
		Config.addSetting("mode", "\"peer\"");
		Config.addSetting("listen/endpoints", "[\"tcp/127.0.0.1:17591\"]");
		Config.addSetting("scouting/multicast/enabled", "false");
		agxDistributed::ScenarioInfo Scenario;
		Scenario.addAssetPath("Car.openplx");
		agx::ref_ptr<agxDistributed::WorldManager> Manager =
			new agxDistributed::WorldManager(Scenario, Config);
		Manager->start();
		FDistributedApplicationBarrier A, B;
		if (!A.Initialize(SimulationA, TEXT("tcp/127.0.0.1:17591")) ||
			!B.Initialize(SimulationB, TEXT("tcp/127.0.0.1:17591")))
			throw std::runtime_error("State test initialization failed");
		A.StartAndLoad(5);
		B.StartAndLoad(5);
		TArray<FAGXDistributedEvent> EventsA, EventsB;
		auto WaitFor = [&](auto Predicate)
		{
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
			while (std::chrono::steady_clock::now() < Deadline)
			{
				A.Poll(EventsA);
				B.Poll(EventsB);
				if (Predicate())
					return;
				FPlatformProcess::Sleep(0.005f);
			}
			throw std::runtime_error("Timed out waiting for distributed entity state/authority");
		};
		auto Require = [](bool Condition, const char* Message)
		{
			if (!Condition)
				throw std::runtime_error(Message);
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
				return Id != MAX_uint64 &&
					   EventsB.ContainsByPredicate(
						   [&](const auto& Event)
						   {
							   return Event.Type == EAGXDistributedEventType::SpawnEntity &&
									  Event.EntityId == Id;
						   });
			});
		FRigidBodyBarrier BodyA, BodyB;
		BodyA.AllocateNative();
		BodyB.AllocateNative();
		BodyA.SetPosition(FVector(100, -200, 300));
		BodyA.SetVelocity(FVector(400, -500, 600));
		BodyA.SetAngularVelocity(FVector(10, -20, 30));
		// Independent wire assertion: AGX velocity (4, 5, 6) m/s as big-endian floats.
		std::vector<uint8_t> Wire;
		Require(
			EncodeBodyTransforms({BodyA}, Wire) && Wire.size() == 70 && Wire[7] == 1,
			"Encoded body layout differs");
		const uint8_t ExpectedPosition[] = {0x3f, 0xf0, 0, 0, 0, 0, 0, 0, // 1
											0x40, 0x00, 0, 0, 0, 0, 0, 0, // 2
											0x40, 0x08, 0, 0, 0, 0, 0, 0}; // 3
		Require(
			std::memcmp(Wire.data() + 8, ExpectedPosition, sizeof(ExpectedPosition)) == 0,
			"Encoded reference position differs from AssemblySerializer");
		const uint8_t ExpectedPose[] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x7f, 0xff};
		Require(
			std::memcmp(Wire.data() + 32, ExpectedPose, sizeof(ExpectedPose)) == 0,
			"Encoded position deltas or quaternion differ from AssemblySerializer");
		const uint8_t ExpectedVelocity[] = {0x40, 0x80, 0, 0, 0x40, 0xa0, 0, 0, 0x40, 0xc0, 0, 0};
		Require(
			std::memcmp(Wire.data() + 46, ExpectedVelocity, sizeof(ExpectedVelocity)) == 0,
			"Encoded velocity byte order differs from AssemblySerializer");
		BodyB.SetPosition(FVector(0, -250, 300));
		Require(
			EncodeBodyTransforms({BodyA, BodyB}, Wire) && Wire.size() == 108,
			"Encoded two-body layout differs");
		const uint8_t ExpectedDelta[] = {0xfc, 0x18, 0x01, 0xf4, 0, 0};
		Require(
			std::memcmp(Wire.data() + 70, ExpectedDelta, sizeof(ExpectedDelta)) == 0,
			"Encoded signed millimetre deltas differ from AssemblySerializer");
		BodyB.SetPosition(FVector(6400, -200, 300));
		Require(
			EncodeBodyTransforms({BodyA, BodyB}, Wire) && Wire.size() == 132,
			"Encoded escaped position layout differs");
		const uint8_t ExpectedEscape[] = {0x80, 0, 0x80, 0, 0x80, 0, 0x40, 0x50, 0, 0, 0, 0, 0, 0};
		Require(
			std::memcmp(Wire.data() + 70, ExpectedEscape, sizeof(ExpectedEscape)) == 0,
			"Encoded absolute position differs from AssemblySerializer");
		A.RegisterEntityBodies(Id, {BodyA});
		B.RegisterEntityBodies(Id, {BodyB});
		Require(A.RequestSimulationAuthority(Id, true), "Authority submission failed");
		WaitFor([&] { return A.GetSimulatedEntities().Contains(Id); });
		WaitFor(
			[&]
			{
				return EventsB.ContainsByPredicate(
					[&](const auto& Event)
					{
						return Event.Type == EAGXDistributedEventType::SimulationAuthorityChanged &&
							   Event.EntityId == Id;
					});
			});
		EventsA.Reset();
		EventsB.Reset();
		// Input possession on B must be independent of simulation authority on A.
		const FGuid PossessionRequestId = FGuid::NewGuid();
		Require(B.RequestPossession(Id, true, PossessionRequestId), "Possession submission failed");
		Require(!B.RequestPossession(Id, true), "Overlapping possession request was accepted");
		auto HasPossessionResult =
			[&](const TArray<FAGXDistributedEvent>& Events, bool bPossess, bool bAccepted)
		{
			return Events.ContainsByPredicate(
				[&](const auto& Event)
				{
					return Event.Type == EAGXDistributedEventType::PossessionResult &&
						   Event.EntityId == Id && Event.bRequestedValue == bPossess &&
						   Event.bAccepted == bAccepted;
				});
		};
		WaitFor([&] { return HasPossessionResult(EventsB, true, true) && B.IsPossessed(Id); });
		Require(
			EventsB.ContainsByPredicate(
				[&](const auto& Event)
				{
					return Event.Type == EAGXDistributedEventType::PossessionResult &&
						   Event.RequestId == PossessionRequestId && Event.bAccepted;
				}),
			"Possession completion lost its request ID");
		Require(A.RequestPossession(Id, true), "Competing possession submission failed");
		WaitFor([&] { return HasPossessionResult(EventsA, true, false); });
		Require(
			!A.IsPossessed(Id) && !A.RequestPossession(Id, false),
			"Non-possessor could release another node's control");
		Require(
			A.GetSimulatedEntities().Contains(Id) && !B.GetSimulatedEntities().Contains(Id),
			"Possession changed simulation authority");
		Require(B.RequestPossession(Id, false), "Possession release submission failed");
		WaitFor([&] { return HasPossessionResult(EventsB, false, true) && !B.IsPossessed(Id); });
		EventsA.Reset();
		EventsB.Reset();
		A.SendEntityUpdates({{Id, {BodyA}}});
		FAGXDistributedEvent State;
		auto FindState = [&](bool bAssigned)
		{
			for (const auto& Event : EventsB)
				if (Event.Type == EAGXDistributedEventType::EntityUpdate && Event.EntityId == Id &&
					Event.bAssigned == bAssigned)
				{
					State = Event;
					return true;
				}
			return false;
		};
		WaitFor([&] { return FindState(true); });
		Require(
			State.Message.IsEmpty() && State.BodyTransforms.Num() == 1 &&
				State.BodyVelocities.Num() == 1 && State.BodyAngularVelocities.Num() == 1,
			"Invalid body state payload");
		Require(
			State.BodyTransforms[0].GetTranslation().Equals(FVector(100, -200, 300)),
			"Body transform conversion differs");
		Require(
			State.BodyVelocities[0].Equals(FVector(400, -500, 600), 0.001),
			"Linear velocity conversion differs");
		Require(
			State.BodyAngularVelocities[0].Equals(FVector(10, -20, 30), 0.001),
			"Angular velocity conversion differs");
		EventsB.Reset();
		Require(A.RequestSimulationAuthority(Id, false), "Release submission failed");
		WaitFor([&] { return !A.GetSimulatedEntities().Contains(Id) && FindState(false); });
		EventsA.Reset();
		Require(B.RequestSimulationAuthority(Id, true), "Transfer acquisition failed");
		WaitFor(
			[&]
			{
				return B.GetSimulatedEntities().Contains(Id) &&
					   EventsA.ContainsByPredicate(
						   [&](const auto& Event)
						   {
							   return Event.Type ==
										  EAGXDistributedEventType::SimulationAuthorityChanged &&
									  Event.EntityId == Id;
						   });
			});
		// No updates arrive from B: simulation time advancing beyond the native timeout must stop
		// prediction.
		SimulationA.GetNative()->Native->setTimeStamp(10);
		WaitFor(
			[&]
			{
				return EventsA.ContainsByPredicate(
					[&](const auto& Event)
					{
						return Event.Type == EAGXDistributedEventType::StaleEntityState &&
							   Event.EntityId == Id;
					});
			});
		Require(A.ReleaseInterest(Request, TEXT("state-test")), "Removal submission failed");
		WaitFor(
			[&]
			{
				return EventsB.ContainsByPredicate(
					[&](const auto& Event)
					{
						return Event.Type == EAGXDistributedEventType::RemoveEntity &&
							   Event.EntityId == Id;
					});
			});
		A.Shutdown();
		B.Shutdown();
		return true;
	}
	catch (const std::exception& Error)
	{
		OutError = UTF8_TO_TCHAR(Error.what());
		return false;
	}
}
#endif

#if WITH_DEV_AUTOMATION_TESTS
bool FTestUtilities::TestDistributedControlMessages(FString& OutError)
{
	try
	{
		FSimulationBarrier Simulation;
		Simulation.AllocateNative();
		const double InitialTime = Simulation.GetTimeStamp();
		agxDistributed::Node::Config Config;
		Config.addSetting("mode", "\"peer\"");
		Config.addSetting("listen/endpoints", "[\"tcp/127.0.0.1:17590\"]");
		Config.addSetting("scouting/multicast/enabled", "false");
		agx::ref_ptr<agxDistributed::WorldManager> Manager =
			new agxDistributed::WorldManager(agxDistributed::ScenarioInfo(), Config);
		Manager->start();

		auto PublisherConfig = zenoh::Config::create_default();
		PublisherConfig.insert_json5("mode", "\"client\"");
		PublisherConfig.insert_json5("connect/endpoints", "[\"tcp/127.0.0.1:17590\"]");
		PublisherConfig.insert_json5("scouting/multicast/enabled", "false");
		auto Publisher = zenoh::Session::open(std::move(PublisherConfig));
		FDistributedApplicationBarrier Client;
		if (!Client.Initialize(Simulation, TEXT("tcp/127.0.0.1:17590")))
			throw std::runtime_error("Control test client initialization failed");
		Client.StartAndLoad(5);
		auto WaitFor = [](FDistributedApplicationBarrier& Barrier,
						  TArray<FAGXDistributedEvent>& Pending, EAGXDistributedEventType Type)
		{
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
			while (std::chrono::steady_clock::now() < Deadline)
			{
				Barrier.Poll(Pending);
				const int32 Index = Pending.IndexOfByPredicate(
					[Type](const FAGXDistributedEvent& Event) { return Event.Type == Type; });
				if (Index != INDEX_NONE)
				{
					Pending.RemoveAt(Index);
					return;
				}
				FPlatformProcess::Sleep(0.005f);
			}
			throw std::runtime_error(
				"Timed out waiting for a control event from world-tick polling without a physics "
				"step");
		};
		TArray<FAGXDistributedEvent> Pending;
		WaitFor(Client, Pending, EAGXDistributedEventType::Started);
		auto Command = [&](const char* Action, EAGXDistributedEventType Expected)
		{
			Publisher.put(zenoh::KeyExpr("control/simulation"), zenoh::Bytes(Action));
			WaitFor(Client, Pending, Expected);
		};
		Command("START", EAGXDistributedEventType::SimulationStart);
		Command("STOP", EAGXDistributedEventType::SimulationPause);
		Command("START", EAGXDistributedEventType::SimulationStart);
		Command("PAUSE", EAGXDistributedEventType::SimulationPause);
		Command("START", EAGXDistributedEventType::SimulationStart);

		// A second client must also dispatch the cached START while physics is paused.
		FDistributedApplicationBarrier LateClient;
		if (!LateClient.Initialize(Simulation, TEXT("tcp/127.0.0.1:17590")))
			throw std::runtime_error("Late control test client initialization failed");
		LateClient.StartAndLoad(5);
		TArray<FAGXDistributedEvent> LatePending;
		WaitFor(LateClient, LatePending, EAGXDistributedEventType::Started);
		WaitFor(LateClient, LatePending, EAGXDistributedEventType::SimulationStart);
		Command("STOP", EAGXDistributedEventType::SimulationPause);
		WaitFor(LateClient, LatePending, EAGXDistributedEventType::SimulationPause);
		Publisher.put(zenoh::KeyExpr("control/shutdown"), zenoh::Bytes(""));
		WaitFor(Client, Pending, EAGXDistributedEventType::ShutdownRequested);
		WaitFor(LateClient, LatePending, EAGXDistributedEventType::ShutdownRequested);
		if (Simulation.GetTimeStamp() != InitialTime)
			throw std::runtime_error("Control test unexpectedly advanced physics time");
		return true;
	}
	catch (const std::exception& Error)
	{
		OutError = UTF8_TO_TCHAR(Error.what());
		return false;
	}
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
			A.StartAndLoad(5);
			B.StartAndLoad(5);
			TArray<FAGXDistributedEvent> EventsA, EventsB;
			auto WaitFor = [&](auto Predicate)
			{
				const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
				while (std::chrono::steady_clock::now() < Deadline)
				{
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
			uint64 Id = MAX_uint64;
			WaitFor(
				[&]
				{
					for (const auto& Event : EventsA)
						if (Event.Type == EAGXDistributedEventType::SpawnRequestResult &&
							Event.RequestId == Request && Event.bAccepted)
							Id = Event.EntityId;
					return Id != MAX_uint64 &&
						   EventsB.ContainsByPredicate(
							   [&](const auto& Event)
							   {
								   return Event.Type == EAGXDistributedEventType::SpawnEntity &&
										  Event.EntityId == Id;
							   });
				});
			A.RegisterEntityBodies(Id, {});
			B.RegisterEntityBodies(Id, {});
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
			auto Matches = [&](const TArray<FAGXDistributedEvent>& Events)
			{
				for (const auto& Signal : Signals)
					if (!Events.ContainsByPredicate(
							[&](const auto& Event)
							{
								if (Event.Type != EAGXDistributedEventType::ControlSignal ||
									Event.EntityId != Id || Event.SignalName != Signal.Key ||
									!ValuesMatch(Event.SignalValue, Signal.Value.Native))
									return false;
								const FName Name(*Signal.Key);
								const FOpenPLX_Input Input(Name, Name, Signal.Value.Type);
								const auto Unreal =
									FDistributedApplicationBarrier::ConvertIncomingSignal(
										Input, Event.SignalValue);
								return Unreal.IsSet() && ValuesMatch(*Unreal, Signal.Value.Unreal);
							}))
						return false;
				return true;
			};
			EventsA.Reset();
			Send();
			WaitFor([&] { return Matches(EventsA); });

			EventsB.Reset();
			Require(A.RequestSimulationAuthority(Id, false), "Authority release failed");
			WaitFor([&] { return !A.GetSimulatedEntities().Contains(Id); });
			Require(B.RequestSimulationAuthority(Id, true), "Remote authority request failed");
			WaitFor([&] { return B.GetSimulatedEntities().Contains(Id) && Matches(EventsB); });
			EventsB.Reset();
			Send();
			WaitFor([&] { return Matches(EventsB); });

			EventsA.Reset();
			Require(B.RequestSimulationAuthority(Id, false), "Remote release failed");
			WaitFor([&] { return !B.GetSimulatedEntities().Contains(Id); });
			Require(A.RequestSimulationAuthority(Id, true), "Local reacquisition failed");
			WaitFor([&] { return A.GetSimulatedEntities().Contains(Id) && Matches(EventsA); });
			A.Shutdown();
			B.Shutdown();
			return true;
		},
		OutError);
}
#endif
