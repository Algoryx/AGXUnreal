// Copyright 2026, Algoryx Simulation AB.

#include "Import/AGXSimObjectsReader.h"

// AGX Dynamics for Unreal includes.
#include "AGXBarrierFactories.h"
#include "AGX_Check.h"
#include "AGX_LogCategory.h"
#include "BarrierOnly/AGXRefs.h"
#include "BarrierOnly/AGXTypeConversions.h"
#include "BarrierOnly/OpenPLX/OpenPLXRefs.h"
#include "Cable/CableBarrier.h"
#include "Import/SimulationObjectCollection.h"
#include "ObserverFrameBarrier.h"
#include "OpenPLX/OpenPLXMaterialBarrier.h"
#include "RigidBodyBarrier.h"
#include "Sensors/LidarBarrier.h"
#include "Sensors/SensorRef.h"
#include "Shapes/BoxShapeBarrier.h"
#include "Shapes/CapsuleShapeBarrier.h"
#include "Shapes/SphereShapeBarrier.h"
#include "SimulationBarrier.h"
#include "Terrain/TerrainWheelBarrier.h"
#include "Utilities/OpenPLXUtilities.h"
#include "Utilities/PLXUtilitiesInternal.h"

// OpenPLX includes.
#include "BeginAGXIncludes.h"
#include "agxOpenPLX/AgxOpenPlxApi.h"
#include "agxOpenPLX/AllocationUtils.h"
#include "agxOpenPLX/OpenPlxToAgxVisualsMapper.h"
#include "EndAGXIncludes.h"

// AGX Dynamics includes.
#include "BeginAGXIncludes.h"
#include <agx/BallJoint.h>
#include <agxCollide/Geometry.h>
#include <agxCollide/Box.h>
#include <agxCollide/Trimesh.h>
#include <agx/CylindricalJoint.h>
#include <agx/DistanceJoint.h>
#include <agx/Encoding.h>
#include <agx/Hinge.h>
#include <agx/LockJoint.h>
#include <agx/Prismatic.h>
#include <agx/SingleControllerConstraint1DOF.h>
#include <agx/RigidBody.h>
#include <agxCable/Cable.h>
#include <agxSensor/Camera.h>
#include <agxSensor/Environment.h>
#include <agxSensor/IMU.h>
#include <agxSensor/Lidar.h>
#include <agxTerrain/TerrainWheel.h>
#include <agxTerrain/Utils.h>
#include <agxUtil/agxUtil.h>

// In 2.28 including Cable.h causes a preprocessor macro named DEPRECATED to be defined. This
// conflicts with a macro with the same name in Unreal. Undeffing the Unreal one.
/// \todo Remove this #undef once the macro has been removed from AGX Dynamics.
#undef DEPRECATED
#include <agxCable/Cable.h>

#include <agxCollide/Box.h>
#include <agxCollide/Geometry.h>
#include <agxCollide/Trimesh.h>
#include <agxModel/TwoBodyTire.h>
#include <agxModel/UrdfReader.h>
#include <agxSDK/Simulation.h>
#include <agxTerrain/Shovel.h>
#include <agxTerrain/Terrain.h>
#include <agxTerrain/Utils.h>
#include <agxWire/Wire.h>
#include <agxVehicle/ReducedOrderTrackImplementation.h>
#include <agxVehicle/Steering.h>
#include <agxVehicle/Track.h>
#include <agxVehicle/WheelJoint.h>
#include "EndAGXIncludes.h"

// Unreal Engine inludes.
#include "Misc/Paths.h"

// Standard library includes.
#include <memory>
#include <utility>

namespace
{
	void ReadShapes(
		const agxCollide::ShapeRefVector& Shapes, FSimulationObjectCollection& OutSimObjects)
	{
		for (const agxCollide::ShapeRef& Shape : Shapes)
		{
			switch (Shape->getType())
			{
				case agxCollide::Shape::SPHERE:
				{
					agxCollide::Sphere* Sphere {Shape->as<agxCollide::Sphere>()};
					OutSimObjects.GetSphereShapes().Add(
						AGXBarrierFactories::CreateSphereShapeBarrier(Sphere));
					break;
				}
				case agxCollide::Shape::BOX:
				{
					agxCollide::Box* Box {Shape->as<agxCollide::Box>()};
					OutSimObjects.GetBoxShapes().Add(
						AGXBarrierFactories::CreateBoxShapeBarrier(Box));
					break;
				}
				case agxCollide::Shape::CYLINDER:
				{
					agxCollide::Cylinder* Cylinder {Shape->as<agxCollide::Cylinder>()};
					OutSimObjects.GetCylinderShapes().Add(
						AGXBarrierFactories::CreateCylinderShapeBarrier(Cylinder));
					break;
				}
				case agxCollide::Shape::CAPSULE:
				{
					agxCollide::Capsule* Capsule {Shape->as<agxCollide::Capsule>()};
					OutSimObjects.GetCapsuleShapes().Add(
						AGXBarrierFactories::CreateCapsuleShapeBarrier(Capsule));
					break;
				}
				case agxCollide::Shape::TERRAIN_WHEEL:
				{
					// Shape::TERRAIN_WHEEL is not really used publically in AGX API's; its used
					// internally by TerrainWheel and still uses type Cylinder.
					agxCollide::Cylinder* Cylinder {Shape->as<agxCollide::Cylinder>()};
					OutSimObjects.GetCylinderShapes().Add(
						AGXBarrierFactories::CreateCylinderShapeBarrier(Cylinder));
					break;
				}
				case agxCollide::Shape::TRIMESH:
				{
					agxCollide::Trimesh* Trimesh {Shape->as<agxCollide::Trimesh>()};
					if (Trimesh->getNumTriangles() == 0)
					{
						// Skip Trimeshes with no collision data.
						break;
					}

					OutSimObjects.GetTrimeshShapes().Add(
						AGXBarrierFactories::CreateTrimeshShapeBarrier(Trimesh));
					break;
				}
				case agxCollide::Shape::CONVEX:
				{
					// We have no special handling for Convex types, so they are treated as a
					// regular Trimesh since Convex inherits from Trimesh.
					agxCollide::Trimesh* Trimesh {Shape->as<agxCollide::Trimesh>()};
					if (Trimesh->getNumTriangles() == 0)
					{
						// Skip Trimeshes with no collision data.
						break;
					}

					OutSimObjects.GetTrimeshShapes().Add(
						AGXBarrierFactories::CreateTrimeshShapeBarrier(Trimesh));
					break;
				}
				case agxCollide::Shape::GROUP:
				{
					agxCollide::ShapeGroup* Group {Shape->as<agxCollide::ShapeGroup>()};
					ReadShapes(Group->getChildren(), OutSimObjects);
					break;
				}
			}
		}
	}
}

namespace
{
	bool IsRegularBody(agx::RigidBody& Body)
	{
		return !Body.isPowerlineBody() && agxWire::Wire::getWire(&Body) == nullptr &&
			   agxCable::Cable::getCableForBody(&Body) == nullptr &&
			   agxVehicle::Track::get(&Body) == nullptr;
	}

	/**
	 * Several agx::Geometries may use the same agx::Material.
	 */
	void ReadMaterials(
		agxSDK::Simulation& Simulation, FSimulationObjectCollection& OutSimObjects,
		TSet<const agx::Material*>& NonFreeMaterials,
		TSet<const agx::ContactMaterial*>& NonFreeContactMaterials)
	{
		const agxSDK::StringMaterialRefTable& MaterialsTable =
			Simulation.getMaterialManager()->getMaterials();
		OutSimObjects.GetShapeMaterials().Reserve(MaterialsTable.size());
		for (auto& It : MaterialsTable)
		{
			agx::Material* Mat = It.second.get();
			if (NonFreeMaterials.Contains(Mat))
				continue;
			OutSimObjects.GetShapeMaterials().Add(
				AGXBarrierFactories::CreateShapeMaterialBarrier(Mat));
		}

		const agxSDK::MaterialSPairContactMaterialRefTable& ContactMaterialsTable =
			Simulation.getMaterialManager()->getContactMaterials();
		OutSimObjects.GetContactMaterials().Reserve(ContactMaterialsTable.size());
		for (auto& It : ContactMaterialsTable)
		{
			agx::ContactMaterial* ContMat = It.second.get();
			if (NonFreeContactMaterials.Contains(ContMat))
				continue;
			const agx::Material* Material1 = ContMat->getMaterial1();
			const agx::Material* Material2 = ContMat->getMaterial2();
			if ((Material1 != nullptr && NonFreeMaterials.Contains(Material1)) ||
				(Material2 != nullptr && NonFreeMaterials.Contains(Material2)))
			{
				// This is a Contact Material that includes a Material that is internal / "hidden"
				// to some object we won't recreate on the Unreal side. For example a Terrain. Do
				// not create the Contact Material either since there is no way to set the Shape
				// Material reference in the Contact Material to that internal / "hidden" material.
				continue;
			}
			OutSimObjects.GetContactMaterials().Add(
				AGXBarrierFactories::CreateContactMaterialBarrier(ContMat));
		}
	}

	void ReadTireModels(
		agxSDK::Simulation& Simulation, FSimulationObjectCollection& OutSimObjects,
		TSet<const agx::Constraint*>& NonFreeConstraint)
	{
		const agxSDK::AssemblyHash& Assemblies = Simulation.getAssemblies();

		for (const auto& Assembly : Assemblies)
		{
			agxModel::TwoBodyTire* Tire = dynamic_cast<agxModel::TwoBodyTire*>(Assembly.first);
			if (Tire == nullptr)
			{
				continue;
			}

			if (Tire->getHubRigidBody() == nullptr || Tire->getTireRigidBody() == nullptr)
			{
				UE_LOG(
					LogAGX, Warning,
					TEXT("Tire '%s' is missing Hub or Tire Rigid Body. It will not be imported."),
					*Convert(Tire->getName()));
				continue;
			}

			// Add the Tire owned Hinge to the list of non-free Constraints. These are used later to
			// avoid duplicate imports of those Constraints.
			NonFreeConstraint.Add(Tire->getHinge());

			OutSimObjects.GetTwoBodyTires().Add(
				AGXBarrierFactories::CreateTwoBodyTireBarrier(Tire));
		}
	}

	void ReadRigidBodies(
		agxSDK::Simulation& Simulation, FSimulationObjectCollection& OutSimObjects,
		const TSet<const agx::RigidBody*>& NonFreeBodies)
	{
		agx::RigidBodyRefVector& Bodies {Simulation.getRigidBodies()};
		for (agx::RigidBodyRef& Body : Bodies)
		{
			if (Body == nullptr)
				continue;
			if (!IsRegularBody(*Body))
				continue;
			if (NonFreeBodies.Contains(Body))
			{
				continue;
			}
			OutSimObjects.GetRigidBodies().Add(AGXBarrierFactories::CreateRigidBodyBarrier(Body));
		}
	}

	void ReadTerrainWheels(
		agxSDK::Simulation& Simulation, FSimulationObjectCollection& OutSimObjects)
	{
		agxTerrain::TerrainWheelPtrVector Wheels = agxTerrain::TerrainWheel::findAll(&Simulation);
		for (agxTerrain::TerrainWheel* Wheel : Wheels)
		{
			if (Wheel == nullptr)
				continue;

			OutSimObjects.GetTerrainWheels().Add(
				AGXBarrierFactories::CreateTerrainWheelBarrier(Wheel));
		}
	}

	void ReadTracks(
		agxSDK::Simulation& Simulation, FSimulationObjectCollection& OutSimObjects,
		TSet<const agx::Constraint*>& NonFreeConstraint)
	{
		agxVehicle::TrackPtrVector Tracks = agxVehicle::Track::findAll(&Simulation);

		for (agxVehicle::Track* Track : Tracks)
		{
			if (Track == nullptr || Track->getRoute() == nullptr)
			{
				continue;
			}

			OutSimObjects.GetTracks().Add(AGXBarrierFactories::CreateTrackBarrier(Track));
			const int32 NumNodes = Track->getNumNodes();
			for (int i = 0; i < NumNodes; i++)
			{
				agxVehicle::TrackNode* Node = Track->getNode(i);
				if (Node == nullptr)
					continue;

				if (agx::Constraint* Constraint = Node->getConstraint())
					NonFreeConstraint.Add(Constraint);
			}

			if (auto* ImplBase = Track->getTrackImplementation())
			{
				if (auto ROTI = ImplBase->asSafe<agxVehicle::ReducedOrderTrackImplementation>())
				{
					for (const auto& WheelData : ROTI->getWheelSensorData())
					{
						auto* Prismatic = WheelData->getTrackSegmentData().prismatic.get();
						if (Prismatic != nullptr)
							NonFreeConstraint.Add(Prismatic);
					}
				}
			}
		}
	}

	// Reads all Geometries.
	void ReadGeometries(
		agxSDK::Simulation& Simulation, FSimulationObjectCollection& OutSimObjects,
		TSet<const agxCollide::Geometry*>& NonFreeGeometries)
	{
		auto SkipGeometry = [&](agxCollide::Geometry* G) -> bool
		{
			if (G == nullptr)
				return true;

			auto Body = G->getRigidBody();
			if (Body != nullptr && !IsRegularBody(*Body))
				return true;

			return NonFreeGeometries.Contains(G);
		};

		const agxCollide::GeometryRefVector& Geometries = Simulation.getGeometries();
		for (const agxCollide::GeometryRef& Geometry : Geometries)
		{
			if (SkipGeometry(Geometry))
				continue;

			::ReadShapes(Geometry->getShapes(), OutSimObjects);
		}
	}

	void ReadConstraints(
		agxSDK::Simulation& Simulation, FSimulationObjectCollection& OutSimObjects,
		const TSet<const agx::Constraint*>& NonFreeConstraint)
	{
		agx::ConstraintRefSetVector& Constraints = Simulation.getConstraints();
		for (agx::ConstraintRef& Constraint : Constraints)
		{
			if (Constraint == nullptr)
			{
				continue;
			}

			if (NonFreeConstraint.Contains(Constraint.get()))
			{
				// This is a non-free constraint, and will be imported by the thing owning it.
				continue;
			}

			if (Constraint->getNumBodies() == 0)
			{
				continue;
			}

			if (agx::Hinge* Hinge = Constraint->asSafe<agx::Hinge>())
			{
				OutSimObjects.GetHingeConstraints().Add(
					AGXBarrierFactories::CreateHingeBarrier(Hinge));
			}
			else if (agx::Prismatic* Prismatic = Constraint->asSafe<agx::Prismatic>())
			{
				OutSimObjects.GetPrismaticConstraints().Add(
					AGXBarrierFactories::CreatePrismaticBarrier(Prismatic));
			}
			else if (agx::BallJoint* BallJoint = Constraint->asSafe<agx::BallJoint>())
			{
				OutSimObjects.GetBallConstraints().Add(
					AGXBarrierFactories::CreateBallJointBarrier(BallJoint));
			}
			else if (
				agx::CylindricalJoint* CylindricalJoint =
					Constraint->asSafe<agx::CylindricalJoint>())
			{
				OutSimObjects.GetCylindricalConstraints().Add(
					AGXBarrierFactories::CreateCylindricalJointBarrier(CylindricalJoint));
			}
			else if (agx::DistanceJoint* DistanceJoint = Constraint->asSafe<agx::DistanceJoint>())
			{
				OutSimObjects.GetDistanceConstraints().Add(
					AGXBarrierFactories::CreateDistanceJointBarrier(DistanceJoint));
			}
			else if (agx::LockJoint* LockJoint = Constraint->asSafe<agx::LockJoint>())
			{
				OutSimObjects.GetLockConstraints().Add(
					AGXBarrierFactories::CreateLockJointBarrier(LockJoint));
			}
			else if (
				agx::SingleControllerConstraint1DOF* C =
					Constraint->asSafe<agx::SingleControllerConstraint1DOF>())
			{
				OutSimObjects.GetSingleControllerConstraint1DOFs().Add(
					AGXBarrierFactories::CreateSingleControllerConstraint1DOFBarrier(C));
			}
			else if (agxVehicle::Steering* S = Constraint->asSafe<agxVehicle::Steering>())
			{
				OutSimObjects.GetSteerings().Add(AGXBarrierFactories::CreateSteeringBarrier(S));
			}
			else if (agxVehicle::WheelJoint* WJ = Constraint->asSafe<agxVehicle::WheelJoint>())
			{
				OutSimObjects.GetWheelJoints().Add(
					AGXBarrierFactories::CreateWheelJointBarrier(WJ));
			}
		}
	}

	void ReadCollisionGroups(
		agxSDK::Simulation& Simulation, FSimulationObjectCollection& OutSimObjects)
	{
		auto GetCollisionGroupString = [](const agx::Physics::CollisionGroupPtr& Cg) -> FString
		{
			FString Str = Convert(Cg.name());

			// If the CollisionGroup was stored as an Id (uint32), then it will contain no name
			// data.
			if (!Str.IsEmpty())
			{
				return Str;
			}

			return FString::FromInt(Cg.id());
		};

		agxCollide::CollisionGroupManager* CollisionGroupManager =
			Simulation.getSpace()->getCollisionGroupManager();
		agxCollide::CollisionGroupManager::SymmetricCollisionGroupVector DisabledGroupPairs =
			CollisionGroupManager->getDisabledCollisionGroupPairs();

		OutSimObjects.GetDisabledCollisionGroups().Reserve(
			static_cast<int32>(DisabledGroupPairs.size()));
		for (agx::SymmetricPair<agx::Physics::CollisionGroupPtr>& Pair : DisabledGroupPairs)
		{
			FString Group1 = GetCollisionGroupString(Pair.first);
			FString Group2 = GetCollisionGroupString(Pair.second);
			OutSimObjects.GetDisabledCollisionGroups().Add({Group1, Group2});
		}
	}

	void ReadWires(agxSDK::Simulation& Simulation, FSimulationObjectCollection& OutSimObjects)
	{
		agxWire::WirePtrVector Wires = agxWire::Wire::findAll(&Simulation);
		OutSimObjects.GetWires().Reserve(Wires.size());
		for (agxWire::Wire* Wire : Wires)
		{
			if (Wire == nullptr)
			{
				continue;
			}

			OutSimObjects.GetWires().Add(AGXBarrierFactories::CreateWireBarrier(Wire));
		}
	}

	void ReadCables(
		agxSDK::Simulation& Simulation, FSimulationObjectCollection& OutSimObjects,
		TSet<const agx::Constraint*>& NonFreeConstraint)
	{
		agxCable::CablePtrVector Cables = agxCable::Cable::getAll(&Simulation);
		OutSimObjects.GetCables().Reserve(Cables.size());
		for (agxCable::Cable* Cable : Cables)
		{
			if (Cable == nullptr)
				continue;

			OutSimObjects.GetCables().Add(AGXBarrierFactories::CreateCableBarrier(Cable));

			for (auto C : Cable->getConstraints())
				NonFreeConstraint.Add(C);
		}
	}

	void ReadTerrainMaterials(
		agxSDK::Simulation& Simulation, TSet<const agx::Material*>& NonFreeMaterials,
		TSet<const agx::ContactMaterial*>& NonFreeContactMaterials)
	{
		// Loop through the Terrains and extract the materials.
		agxTerrain::TerrainPtrVector Terrains = agxTerrain::Terrain::findAll(&Simulation);
		for (agxTerrain::Terrain* Terrain : Terrains)
		{
			using EMaterialType = agxTerrain::Terrain::MaterialType;
			NonFreeMaterials.Add(Terrain->getMaterial(EMaterialType::TERRAIN));
			NonFreeMaterials.Add(Terrain->getMaterial(EMaterialType::PARTICLE));
			NonFreeMaterials.Add(Terrain->getMaterial(EMaterialType::AGGREGATE));
			NonFreeContactMaterials.Add(
				Terrain->getContactMaterial(EMaterialType::TERRAIN, EMaterialType::PARTICLE));
			NonFreeContactMaterials.Add(
				Terrain->getContactMaterial(EMaterialType::PARTICLE, EMaterialType::PARTICLE));
			NonFreeContactMaterials.Add(
				Terrain->getContactMaterial(EMaterialType::TERRAIN, EMaterialType::AGGREGATE));
		}
	}

	void ReadShovels(
		agxSDK::Simulation& Simulation, FSimulationObjectCollection& OutSimObjects,
		TSet<const agx::RigidBody*>& NonFreeBodies,
		TSet<const agxCollide::Geometry*>& NonFreeGeometries,
		TSet<const agx::Constraint*>& NonFreeConstraints,
		TSet<const agx::Material*>& NonFreeMaterials,
		TSet<const agx::ContactMaterial*>& NonFreeContactMaterials)
	{
		agxTerrain::ShovelPtrVector Shovels = agxTerrain::Shovel::findAll(&Simulation);
		for (agxTerrain::Shovel* Shovel : Shovels)
		{
			// Shovels contains a bunch of rigid bodies, geometries, and constraints that are
			// internal to the shovel, or rather shovel-terrain pairs, that should not be turned
			// in Actor Components. Add all such objects are fetched and added to the
			// non-free sets.
			NonFreeGeometries.Add(Shovel->getActiveZone()->getGeometry());
			using EExcavationMode = agxTerrain::Shovel::ExcavationMode;
			agxTerrain::ShovelAggregateContactMaterialContainer* MaterialContainer =
				Shovel->getShovelTerrainContactMaterialContainer();
			NonFreeContactMaterials.Add(
				MaterialContainer->getContactMaterial(EExcavationMode::PRIMARY));
			NonFreeContactMaterials.Add(
				MaterialContainer->getContactMaterial(EExcavationMode::DEFORM_BACK));
			NonFreeContactMaterials.Add(
				MaterialContainer->getContactMaterial(EExcavationMode::DEFORM_RIGHT));
			NonFreeContactMaterials.Add(
				MaterialContainer->getContactMaterial(EExcavationMode::DEFORM_LEFT));

			auto ReadAggregate = [&](agxTerrain::SoilParticleAggregate* Aggregate)
			{
				NonFreeBodies.Add(Aggregate->getInnerBody());
				for (const agx::RigidBody* Body : Aggregate->getWedgeBodies(false))
				{
					NonFreeBodies.Add(Body);
				}
				NonFreeConstraints.Add(Aggregate->getInnerWedgeLockJoint());
				for (const agx::Constraint* Lock : Aggregate->getWedgeLockJoints(false))
				{
					NonFreeConstraints.Add(Lock);
				}

				NonFreeMaterials.Add(Aggregate->getMaterial());
			};

			// The primary excavator is accessed through the soil particle aggregate.
			{
				agxTerrain::SoilParticleAggregate* Aggregate = Shovel->getSoilParticleAggregate();
				ReadAggregate(Aggregate);
			}

			// All other excavators are accessed through their respective deform controllers.
			agxTerrain::DeformController* DeformController = Shovel->getDeformController();
			for (EExcavationMode ExcavationMode :
				 {EExcavationMode::DEFORM_BACK, EExcavationMode::DEFORM_LEFT,
				  EExcavationMode::DEFORM_RIGHT})
			{
				// -1 to skip the primary excavation mode.
				const agx::UInt DeformersId = static_cast<agx::UInt>(ExcavationMode) - 1;
				agxTerrain::DeformerCollection* Deformers =
					DeformController->getDeformerCollection(DeformersId);
				agxTerrain::SoilParticleAggregate* Aggregate = Deformers->getAggregate();

				ReadAggregate(Aggregate);

				// In addition to the soil particle aggregate objects, a deformer also has an
				// active zone with a geometry.
				NonFreeGeometries.Add(Deformers->getActiveZone()->getGeometry());

				NonFreeContactMaterials.Add(
					DeformController->getAggregateShovelContactMaterial(DeformersId));
				NonFreeContactMaterials.Add(
					DeformController->getAggregateTerrainContactMaterial(DeformersId));
			}

			// Each shovel holds a bunch of internal convex shapes for each Terrain.
			const agxCollide::GeometryRefVector& InternalGeometries =
				Shovel->getVoxelCollisionGeometries();
			for (const agxCollide::GeometryRef& InternalGeometry : InternalGeometries)
			{
				NonFreeGeometries.Add(InternalGeometry);
			}

			// Each shovel holds a prismatic.
			NonFreeConstraints.Add(Shovel->getPenetrationResistance()->getPenetrationPrismatic());

			// Some shovels may have a teethGeometry.
			if (auto TeethGeom = Shovel->getPenetrationResistance()->getTeethGeometry())
			{
				NonFreeGeometries.Add(TeethGeom);
			}

			agxTerrain::AggregateContactGenerator* ContactGenerator =
				Shovel->getAggregateContactGenerator();
			NonFreeContactMaterials.Add(ContactGenerator->getAggregateShovelContactMaterial());
			NonFreeContactMaterials.Add(ContactGenerator->getAggregateTerrainContactMaterial());

			OutSimObjects.GetShovels().Add(FShovelBarrier(std::make_unique<FShovelRef>(Shovel)));
		}

		agxTerrain::freeContainerMemory(Shovels);
	}

	void ReadObserverFrames(
		agxSDK::Simulation& Simulation, FSimulationObjectCollection& OutSimObjects)
	{
		const agx::ObserverFrameRefSetVector& ObserverFrames = Simulation.getObserverFrames();
		OutSimObjects.GetObserverFrames().Reserve(ObserverFrames.size());
		for (const agx::ObserverFrameRef& ObserverFrame : ObserverFrames)
		{
			if (ObserverFrame->getRigidBody() == nullptr)
				continue;

			OutSimObjects.GetObserverFrames().Add(
				FObserverFrameBarrier(std::make_shared<FObserverFrameRef>(ObserverFrame)));
		}
	}

	void ReadSensors(agxSDK::Simulation& Simulation, FSimulationObjectCollection& OutSimObjects)
	{
		agxSensor::Environment* Env = agxSensor::Environment::get(&Simulation);
		if (Env == nullptr)
			return;

		agxSensor::CameraPtrVector Cameras = agxSensor::Camera::findAll(Env);
		agxSensor::IMUPtrVector IMUs = agxSensor::IMU::findAll(Env);
		agxSensor::LidarPtrVector Lidars = agxSensor::Lidar::findAll(Env);
		OutSimObjects.GetSensors().Reserve(Cameras.size() + IMUs.size() + Lidars.size());

		for (agxSensor::Camera* CameraAGX : Cameras)
		{
			auto StepStride = CameraAGX->findParent<agxSensor::SensorGroupStepStride>();
			OutSimObjects.GetSensors().Emplace(
				std::make_shared<FSensorRef>(CameraAGX),
				std::make_shared<FSensorGroupStepStrideRef>(StepStride));
		}

		for (agxSensor::Lidar* LidarAGX : Lidars)
		{
			auto StepStride = LidarAGX->findParent<agxSensor::SensorGroupStepStride>();
			OutSimObjects.GetSensors().Emplace(
				std::make_shared<FSensorRef>(LidarAGX),
				std::make_shared<FSensorGroupStepStrideRef>(StepStride));
		}

		for (agxSensor::IMU* IMUAGX : IMUs)
		{
			auto StepStride = IMUAGX->findParent<agxSensor::SensorGroupStepStride>();
			OutSimObjects.GetSensors().Emplace(
				std::make_shared<FSensorRef>(IMUAGX),
				std::make_shared<FSensorGroupStepStrideRef>(StepStride));
		}
	}

	void ReadAll(agxSDK::Simulation& Simulation, FSimulationObjectCollection& OutSimObjects)
	{
		// These contain objects that are not free-standing but owned by something else and will
		// be created by that something else. Should not result in Actor Components in the imported
		// Actor or Blueprint, or new Assets in the Content Browser.
		TSet<const agx::RigidBody*> NonFreeBodies;
		TSet<const agxCollide::Geometry*> NonFreeGeometries;
		TSet<const agx::Constraint*> NonFreeConstraints;
		TSet<const agx::Material*> NonFreeMaterials;
		TSet<const agx::ContactMaterial*> NonFreeContactMaterials;

		OutSimObjects.GetSimulation() = std::make_shared<FSimulationBarrier>(
			AGXBarrierFactories::CreateSimulationBarrier(&Simulation));
		ReadTireModels(Simulation, OutSimObjects, NonFreeConstraints);
		ReadTerrainMaterials(Simulation, NonFreeMaterials, NonFreeContactMaterials);
		ReadShovels(
			Simulation, OutSimObjects, NonFreeBodies, NonFreeGeometries, NonFreeConstraints,
			NonFreeMaterials, NonFreeContactMaterials);
		ReadMaterials(Simulation, OutSimObjects, NonFreeMaterials, NonFreeContactMaterials);
		ReadGeometries(Simulation, OutSimObjects, NonFreeGeometries);
		ReadRigidBodies(Simulation, OutSimObjects, NonFreeBodies);
		ReadTerrainWheels(Simulation, OutSimObjects);
		ReadTracks(Simulation, OutSimObjects, NonFreeConstraints);
		ReadCables(Simulation, OutSimObjects, NonFreeConstraints);
		ReadConstraints(Simulation, OutSimObjects, NonFreeConstraints);
		ReadCollisionGroups(Simulation, OutSimObjects);
		ReadWires(Simulation, OutSimObjects);
		ReadObserverFrames(Simulation, OutSimObjects);
		ReadSensors(Simulation, OutSimObjects);
	}

	void ReadOpenPLXMaterials(
		agxopenplx::LoadResult& Result, FSimulationObjectCollection& OutSimObjects)
	{
		auto VisualsMapper = Result.toAgxVisualsMapper();
		if (VisualsMapper == nullptr)
			return;

		auto MaterialOverrides = std::make_shared<FOpenPLXMaterialOverridesRef>();
		MaterialOverrides->Context = Result.context();

		const auto& MappedMaterials = VisualsMapper->getMappedMaterials();
		MaterialOverrides->Materials.Reserve(static_cast<int32>(MappedMaterials.size()));

		for (const auto& Pair : MappedMaterials)
		{
			const std::shared_ptr<openplx::Physics::Optics::Material>& OpenPLXMaterial = Pair.first;
			const agxCollide::RenderMaterialRef& RenderMaterial = Pair.second;
			if (OpenPLXMaterial == nullptr || RenderMaterial == nullptr)
				continue;

			const FGuid RenderMaterialGuid = Convert(RenderMaterial->getUuid());
			MaterialOverrides->Materials.Add(
				RenderMaterialGuid,
				FOpenPLXMaterialBarrier(std::make_shared<FOpenPLXMaterialRef>(
					OpenPLXMaterial, MaterialOverrides->Context)));
		}

		OutSimObjects.GetPLXMaterialOverrides() =
			FOpenPLXMaterialOverrides(std::move(MaterialOverrides));
	}
}

bool FAGXSimObjectsReader::ReadAGXArchive(
	const FString& Filename, FSimulationObjectCollection& OutSimObjects)
{
	agxSDK::SimulationRef Simulation {new agxSDK::Simulation()};
	try
	{
		size_t NumRead = Simulation->read(Convert(Filename));
		if (NumRead == 0)
		{
			UE_LOG(LogAGX, Error, TEXT("Could not read .agx file '%s'."), *Filename);
			return false;
		}
	}
	catch (const std::runtime_error& Error)
	{
		UE_LOG(
			LogAGX, Error, TEXT("Could not read .agx file '%s':\n\n%hs"), *Filename, Error.what());
		return false;
	}

	::ReadAll(*Simulation, OutSimObjects);
	return true;
}

AGXUNREALBARRIER_API bool FAGXSimObjectsReader::ReadUrdf(
	const FString& UrdfFilePath, const FString& UrdfPackagePath, const TArray<double>& InInitJoints,
	FSimulationObjectCollection& OutSimObjects)
{
	agx::RealVector* InitJointsPtr = nullptr;
	agx::RealVector InitJoints;
	if (InInitJoints.Num() > 0)
	{
		InitJointsPtr = &InitJoints;
		for (const auto V : InInitJoints)
			InitJoints.push_back(ConvertAngleToAGX(V));
	}

	agxModel::UrdfReader::Settings UrdfSettings(
		/*fixToWorld*/ false, /*disableLinkedBodies*/ false, /*mergeKinematicLinks*/ false);
	agxSDK::AssemblyRef Model = agxModel::UrdfReader::read(
		Convert(UrdfFilePath), Convert(UrdfPackagePath), InitJointsPtr, UrdfSettings);

	if (Model == nullptr)
	{
		UE_LOG(
			LogAGX, Error,
			TEXT("Could not read URDF file '%s'. The Log category LogAGXDynamics may include more "
				 "details."),
			*UrdfFilePath);
		return false;
	}

	agxSDK::SimulationRef Simulation {new agxSDK::Simulation()};
	Simulation->add(Model);
	::ReadAll(*Simulation, OutSimObjects);

	return true;
}

bool FAGXSimObjectsReader::ReadOpenPLXFile(
	const FString& Filename, FSimulationObjectCollection& OutSimObjects)
{
	agxSDK::SimulationRef Simulation {new agxSDK::Simulation()};

	const std::vector<std::string> BundlePaths =
		ToStdStringVector(FOpenPLXUtilities::GetBundlePaths());

	// This Uuid is randomly generated, and should never be changed. By seeding the load-call below
	// with the same Uuid, we get consistent Uuid's on the AGX objects, by design.
	const agx::String Uuid = "47de4303-16ef-408d-baf5-1c86f0fe4473";

	// withUuidv5 below move from the argument, causing crashes when the
	// string is destroyed inside AGX if allocated in Unreal.
	agx::String UuidAgxAllocated = agxUtil::copyContainerMemory(Uuid);
	agxopenplx::OptParams Params = agxopenplx::OptParams()
									   .withModelNameAsNamePrefix(true)
									   .withUuidv5(std::move(UuidAgxAllocated))
									   .withMapVisuals(true)
									   .withSkipDefaultBundles()
									   .withBundlePaths(BundlePaths);
	agxopenplx::LoadResult Result;
	auto LogErrors = [&]()
	{
		return FPLXUtilitiesInternal::LogErrorsSafe(
			Result.errors(), TEXT("ReadOpenPLXFile got OpenPLX Error: "));
	};

	try
	{
		Result = agxopenplx::load_from_file(Simulation, Convert(Filename), Params);
	}
	catch (const std::runtime_error& Excep)
	{
		UE_LOG(
			LogAGX, Error, TEXT("ReadOpenPLXFile: Could not read OpenPLX file '%s':\n\n%s"),
			*Filename, UTF8_TO_TCHAR(Excep.what()));
		LogErrors();
		return false;
	}

	if (LogErrors())
		return false;

	agxSDK::AssemblyRef AssemblyAGX = Result.assembly();
	Simulation->add(AssemblyAGX);
	::ReadAll(*Simulation, OutSimObjects);
	::ReadOpenPLXMaterials(Result, OutSimObjects);

	// Read OpenPLX inputs.
	auto System = std::dynamic_pointer_cast<openplx::Physics3D::System>(Result.scene());
	OutSimObjects.GetOpenPLXInputs() = FPLXUtilitiesInternal::GetInputs(System.get());
	OutSimObjects.GetOpenPLXOutputs() = FPLXUtilitiesInternal::GetOutputs(System.get());

	std::string SceneNamePLX = Result.scene()->getTypeName();
	OutSimObjects.SetModelName(Convert(SceneNamePLX));
	agxUtil::freeContainerMemory(SceneNamePLX);

	return true;
}
