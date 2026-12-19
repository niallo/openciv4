// Tests for NiBillboardNode camera orientation, NiLODNode distance switching,
// NiPSysGravityModifier decay attenuation, and NiGeomMorpherController evaluation.
#include "anim/Animation.h"
#include "core/Math.h"
#include "nif/NifBlocks.h"
#include "nif/NifFile.h"
#include "render/Particles.h"
#include "scene/NifScene.h"

#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

using namespace oc4;

namespace
{
	bool near(float a, float b, float eps = 1e-4f) { return std::abs(a - b) <= eps; }
	bool nearVec(Vec3 a, Vec3 b, float eps = 1e-4f) { return near(a.x, b.x, eps) && near(a.y, b.y, eps) && near(a.z, b.z, eps); }

	float det3(const Mat33& m)
	{
		return m.m[0][0] * (m.m[1][1] * m.m[2][2] - m.m[1][2] * m.m[2][1])
			 - m.m[0][1] * (m.m[1][0] * m.m[2][2] - m.m[1][2] * m.m[2][0])
			 + m.m[0][2] * (m.m[1][0] * m.m[2][1] - m.m[1][1] * m.m[2][0]);
	}

	Vec3 col(const Mat33& m, int c) { return { m.m[0][c], m.m[1][c], m.m[2][c] }; }

	void testBillboards(int& failures)
	{
		const auto check = [&](bool ok, const char* what) {
			if (!ok) { std::printf("FAILED [billboard]: %s\n", what); ++failures; }
		};

		// Camera at (0, -10, 0) looking along +Y, up = +Z.
		scene::CameraView cam;
		cam.position = { 0, -10, 0 };
		cam.forward = { 0, 1, 0 };
		cam.up = { 0, 0, 1 };

		// 1. RigidFaceCamera: +Z faces -cam.forward = (0,-1,0), +Y faces cam.up = (0,0,1), +X = cross(Y,Z) = (-1,0,0)
		{
			scene::Model model;
			scene::Node bb;
			bb.name = "bb_rigid";
			bb.local.translation = { 5, 2, 0 };
			bb.billboard = scene::BillboardMode::RigidFaceCamera;
			model.nodes.push_back(bb);

			scene::Node child;
			child.name = "child";
			child.parent = 0;
			child.local.translation = { 0, 0, 2 }; // 2 units along billboard +Z
			model.nodes.push_back(child);

			const auto world = model.worldTransforms(model.bindLocals(), cam);
			check(nearVec(col(world[0].rotation, 2), { 0, -1, 0 }), "RigidFaceCamera +Z aligns with -cam.forward");
			check(nearVec(col(world[0].rotation, 1), { 0, 0, 1 }), "RigidFaceCamera +Y aligns with cam.up");
			check(near(det3(world[0].rotation), 1.0f), "RigidFaceCamera rotation is right-handed");
			check(nearVec(world[1].translation, { 5, 0, 0 }), "RigidFaceCamera child inherits billboard orientation");
		}

		// 2. AlwaysFaceCamera: billboard faces camera plane (-cam.forward), preserving node's up (local +Y = world +Z here).
		{
			scene::Model model;
			scene::Node bb;
			bb.name = "bb_always";
			bb.local.translation = { 10, 0, 0 };
			bb.local.rotation = toMat33(axisAngle({ 1, 0, 0 }, 1.57079632679f)); // local +Y -> world +Z
			bb.billboard = scene::BillboardMode::AlwaysFaceCamera;
			model.nodes.push_back(bb);

			const auto world = model.worldTransforms(model.bindLocals(), cam);
			check(nearVec(col(world[0].rotation, 2), { 0, -1, 0 }, 1e-3f), "AlwaysFaceCamera +Z aligns with -cam.forward");
			check(nearVec(col(world[0].rotation, 1), { 0, 0, 1 }, 1e-3f), "AlwaysFaceCamera +Y aligns with node up");
			check(near(det3(world[0].rotation), 1.0f, 1e-3f), "AlwaysFaceCamera rotation is right-handed");
		}

		// 3. RotateAboutUp: local +Y is world +Z (rotated 90 deg around X); camera at (0, -10, 5)
		//    Billboard should keep +Y = (0,0,1) and rotate +Z in XY plane toward camera.
		{
			scene::Model model;
			scene::Node bb;
			bb.name = "bb_up";
			bb.local.translation = { 10, 0, 0 };
			// Rotate local +Y to world +Z: Rx(+pi/2) maps (0,1,0) -> (0,0,1)
			bb.local.rotation = toMat33(axisAngle({ 1, 0, 0 }, 1.57079632679f));
			bb.billboard = scene::BillboardMode::RotateAboutUp;
			model.nodes.push_back(bb);

			scene::CameraView highCam = cam;
			highCam.position = { 0, -10, 5 }; // elevated in Z

			const auto world = model.worldTransforms(model.bindLocals(), highCam);
			const Vec3 expectedZ = normalize(Vec3{ -10, -10, 0 }); // projected perpendicular to world +Z
			check(nearVec(col(world[0].rotation, 1), { 0, 0, 1 }, 1e-3f), "RotateAboutUp preserves world up axis");
			check(nearVec(col(world[0].rotation, 2), expectedZ, 1e-3f), "RotateAboutUp faces camera in plane orthogonal to up");
			check(near(det3(world[0].rotation), 1.0f, 1e-3f), "RotateAboutUp rotation is right-handed");
		}

		// 4. RigidFaceCenter and AlwaysFaceCenter face camera position with right-handed frames
		{
			scene::Model model;
			scene::Node n1, n2;
			n1.name = "rc"; n1.local.translation = { 10, 0, 0 }; n1.billboard = scene::BillboardMode::RigidFaceCenter;
			n2.name = "ac"; n2.local.translation = { 3, 5, 0 }; n2.billboard = scene::BillboardMode::AlwaysFaceCenter;
			model.nodes.push_back(n1);
			model.nodes.push_back(n2);

			const auto world = model.worldTransforms(model.bindLocals(), cam);
			check(nearVec(col(world[0].rotation, 2), normalize(cam.position - n1.local.translation)), "RigidFaceCenter +Z faces camera position");
			check(nearVec(col(world[0].rotation, 1), { 0, 0, 1 }), "RigidFaceCenter +Y aligns with cam.up");
			check(near(det3(world[0].rotation), 1.0f), "RigidFaceCenter is right-handed");
			check(nearVec(col(world[1].rotation, 2), normalize(cam.position - n2.local.translation)), "AlwaysFaceCenter +Z faces camera position");
			check(near(det3(world[1].rotation), 1.0f), "AlwaysFaceCenter is right-handed");
		}
	}

	void testLodSwitching(int& failures)
	{
		const auto check = [&](bool ok, const char* what) {
			if (!ok) { std::printf("FAILED [lod]: %s\n", what); ++failures; }
		};

		// Build a model with an NiLODNode (node 0) and 3 children (nodes 1, 2, 3) + a grandchild (node 4 under child 1).
		scene::Model model;
		scene::Node lod; lod.name = "lod_root"; lod.local.scale = 2.0f;
		scene::Node c0; c0.name = "high"; c0.parent = 0;
		scene::Node c1; c1.name = "mid";  c1.parent = 0;
		scene::Node c2; c2.name = "low";  c2.parent = 0;
		scene::Node gc; gc.name = "mid_sub"; gc.parent = 2;
		model.nodes = { lod, c0, c1, c2, gc };

		scene::LodNode ln;
		ln.node = 0;
		ln.center = { 0, 0, 0 };
		ln.defaultChild = 0;
		ln.children = { 1, 2, 3 };
		ln.levels = {
			{ 1, 0.0f, 10.0f },  // scaled by 2.0 -> [0, 20)
			{ 2, 10.0f, 25.0f }, // scaled by 2.0 -> [20, 50)
			{ 3, 25.0f, 60.0f }, // scaled by 2.0 -> [50, 120)
		};
		model.lodNodes.push_back(ln);

		const auto hidden = model.bindHidden();
		const auto world = model.worldTransforms(model.bindLocals());

		// Without camera: default child (0 -> node 1) visible, others hidden.
		const auto visDefault = model.visibility(hidden);
		check(visDefault[1] == 1 && visDefault[2] == 0 && visDefault[3] == 0 && visDefault[4] == 0,
			"LOD without camera selects defaultChild");

		// Camera at dist = 15 (within [0, 20) -> child 0 = node 1)
		scene::CameraView cam;
		cam.forward = { 0, 1, 0 };
		cam.up = { 0, 0, 1 };
		cam.position = { 0, -15, 0 };
		auto vis = model.visibility(hidden, world, cam);
		check(vis[1] == 1 && vis[2] == 0 && vis[3] == 0 && vis[4] == 0, "LOD selects near child at dist=15 (scale=2)");

		// Camera at dist = 30 (within [20, 50) -> child 1 = node 2, grandchild 4 visible)
		cam.position = { 0, -30, 0 };
		vis = model.visibility(hidden, world, cam);
		check(vis[1] == 0 && vis[2] == 1 && vis[3] == 0 && vis[4] == 1, "LOD selects mid child and its descendant at dist=30");

		// Camera at dist = 80 (within [50, 120) -> child 2 = node 3)
		cam.position = { 0, -80, 0 };
		vis = model.visibility(hidden, world, cam);
		check(vis[1] == 0 && vis[2] == 0 && vis[3] == 1 && vis[4] == 0, "LOD selects far child at dist=80");

		// Camera at dist = 150 (out of all ranges -> all children hidden)
		cam.position = { 0, -150, 0 };
		vis = model.visibility(hidden, world, cam);
		check(vis[1] == 0 && vis[2] == 0 && vis[3] == 0 && vis[4] == 0, "LOD hides all children beyond max far range");
	}

	void testGravityDecay(int& failures)
	{
		const auto check = [&](bool ok, const char* what) {
			if (!ok) { std::printf("FAILED [particles]: %s\n", what); ++failures; }
		};

		// Helper to simulate a single particle spawned at `spawnPos` with gravity at origin.
		// Measures particle position displacement after a burst + 1 step of dt=0.1s.
		const auto measureStep = [](bool point, float decay, Vec3 spawnPos) -> Vec3 {
			scene::Model model;
			scene::Node root; root.name = "root";
			scene::Node emitter; emitter.name = "emitter"; emitter.parent = 0; emitter.local.translation = spawnPos;
			scene::Node grav; grav.name = "grav"; grav.parent = 0; grav.local.translation = { 0, 0, 0 };
			model.nodes = { root, emitter, grav };

			scene::ParticleSystem ps;
			ps.node = 0;
			ps.emitterNode = 1;
			ps.worldSpace = true;
			ps.maxParticles = 1;
			ps.shape = scene::ParticleSystem::Shape::Point;
			ps.speed = 0;
			ps.lifeSpan = 10.0f;
			ps.birthRate = 100.0f; // spawns 1 particle on first update
			ps.start = 0;
			ps.stop = 10;
			scene::ParticleSystem::Gravity g;
			g.node = 2;
			g.strength = 10.0f;
			g.decay = decay;
			g.axis = { 0, 0, -1 };
			g.point = point;
			ps.gravity.push_back(g);
			model.particles.push_back(ps);

			const auto world = model.worldTransforms(model.bindLocals());
			const auto vis = model.visibility(model.bindHidden());

			render::Particles particles(model);
			// Step 1: spawns particle at spawnPos with velocity 0.
			particles.update(model, 0.1f, world, vis);
			// Step 2: applies gravity over dt = 0.1s and integrates position += velocity * dt.
			particles.update(model, 0.1f, world, vis);

			std::vector<scene::Vertex> verts;
			particles.quads(0, world, { 1, 0, 0 }, { 0, 1, 0 }, verts);
			if (verts.size() < 6)
				return {};
			// Quad vertices: 0,1,2 and 0,2,3 -> corners 0 and 2 are diagonally opposite.
			const Vec3 center = (verts[0].position + verts[2].position) * 0.5f;
			return center - spawnPos;
		};

		// Planar gravity: axis = (0, 0, -1), strength = 10, dt = 0.1 -> v = -1.0, disp = -0.1 when decay = 0.
		const Vec3 planarNoDecay = measureStep(false, 0.0f, { 0, 0, 5 });
		check(nearVec(planarNoDecay, { 0, 0, -0.1f }, 1e-4f), "planar gravity with decay=0 gives full acceleration");

		// Planar gravity at z=5 with decay=0.2 -> attenuation = exp(-1.0)
		const Vec3 planarDecay = measureStep(false, 0.2f, { 0, 0, 5 });
		check(nearVec(planarDecay, { 0, 0, -0.1f * std::exp(-1.0f) }, 1e-4f), "planar gravity attenuates by exp(-decay * planeDist)");

		// Planar gravity at x=10, z=0 -> perpendicular plane distance is 0, so attenuation = 1.0 even with decay > 0!
		const Vec3 planarOnPlane = measureStep(false, 0.5f, { 10, 0, 0 });
		check(nearVec(planarOnPlane, { 0, 0, -0.1f }, 1e-4f), "planar gravity decay uses perpendicular plane distance");

		// Spherical gravity: spawn at (5, 0, 0), gravity at origin -> pull = (-1, 0, 0)
		const Vec3 pointNoDecay = measureStep(true, 0.0f, { 5, 0, 0 });
		check(nearVec(pointNoDecay, { -0.1f, 0, 0 }, 1e-4f), "spherical gravity with decay=0 gives full acceleration");

		const Vec3 pointDecay = measureStep(true, 0.4f, { 5, 0, 0 });
		check(nearVec(pointDecay, { -0.1f * std::exp(-2.0f), 0, 0 }, 1e-4f), "spherical gravity attenuates by exp(-decay * radialDist)");
	}

	void testMorphController(int& failures)
	{
		const auto check = [&](bool ok, const char* what) {
			if (!ok) { std::printf("FAILED [morph]: %s\n", what); ++failures; }
		};

		// Build a synthetic nif::File with a morphed mesh + embedded NiGeomMorpherController
		// and a separate KF nif::File with an NiControllerSequence targeting "Smile" and "1".
		auto nifFile = std::make_shared<nif::File>();
		auto addBlock = [](nif::File& f, std::unique_ptr<nif::NiObject> obj, std::string type) -> nif::Ref {
			nif::Ref idx = int32_t(f.blocks.size());
			const uint16_t typeIdx = uint16_t(f.header.blockTypes.size());
			f.header.blockTypes.push_back(std::move(type));
			f.header.blockTypeIndex.push_back(typeIdx);
			f.blocks.push_back(std::move(obj));
			return idx;
		};

		// Block 0: NiTriShapeData (2 vertices)
		auto geoData = std::make_unique<nif::NiTriShapeData>();
		geoData->vertices = { { 0, 0, 0 }, { 1, 0, 0 } };
		geoData->triangles = { { 0, 1, 0 } };
		const nif::Ref rGeoData = addBlock(*nifFile, std::move(geoData), "NiTriShapeData");

		// Block 1: NiMorphData (relativeTargets = 1, base + "Smile" + "Blink")
		auto morphData = std::make_unique<nif::NiMorphData>();
		morphData->relativeTargets = 1;
		morphData->morphs.push_back({ "Base", {}, 1.0f, { { 0, 0, 0 }, { 1, 0, 0 } } });
		morphData->morphs.push_back({ "Smile", {}, 0.0f, { { 0, 2, 0 }, { 0, 4, 0 } } });
		morphData->morphs.push_back({ "Blink", {}, 0.0f, { { 0, 0, -1 }, { 0, 0, -2 } } });
		const nif::Ref rMorphData = addBlock(*nifFile, std::move(morphData), "NiMorphData");

		// Block 2 & 3: embedded NiFloatData + NiFloatInterpolator for Smile (0 -> 1 over t in [0, 1])
		auto embFloatData = std::make_unique<nif::NiFloatData>();
		embFloatData->data.interpolation = nif::KeyType::Linear;
		embFloatData->data.keys = { { 0.0f, 0.0f }, { 1.0f, 1.0f } };
		const nif::Ref rEmbFloatData = addBlock(*nifFile, std::move(embFloatData), "NiFloatData");

		auto embInterp0 = std::make_unique<nif::NiFloatInterpolator>();
		embInterp0->value = 1.0f;
		const nif::Ref rEmbInterp0 = addBlock(*nifFile, std::move(embInterp0), "NiFloatInterpolator");

		auto embInterp1 = std::make_unique<nif::NiFloatInterpolator>();
		embInterp1->value = 0.0f;
		embInterp1->data = rEmbFloatData;
		const nif::Ref rEmbInterp1 = addBlock(*nifFile, std::move(embInterp1), "NiFloatInterpolator");

		// Block 5: NiGeomMorpherController
		auto morphCtrl = std::make_unique<nif::NiGeomMorpherController>();
		morphCtrl->startTime = 0.0f;
		morphCtrl->stopTime = 1.0f;
		morphCtrl->frequency = 1.0f;
		morphCtrl->data = rMorphData;
		morphCtrl->interpolators = { rEmbInterp0, rEmbInterp1 };
		const nif::Ref rMorphCtrl = addBlock(*nifFile, std::move(morphCtrl), "NiGeomMorpherController");

		// Block 6: NiTriShape ("Head")
		auto shape = std::make_unique<nif::NiTriShape>();
		shape->name = "Head";
		shape->data = rGeoData;
		shape->controller = rMorphCtrl;
		const nif::Ref rShape = addBlock(*nifFile, std::move(shape), "NiTriShape");
		nifFile->roots = { rShape };

		scene::Model model = scene::buildModel(*nifFile);
		check(model.items.size() == 1, "model built 1 morphed DrawItem");
		check(model.items[0].morphRelative && model.items[0].morphTargets.size() == 3, "DrawItem extracted 3 relative morph targets");

		// Test embedded sequence evaluation
		anim::Sequence embedded = anim::Sequence::embedded(nifFile, model);
		check(embedded.morphChannels() == 2, "embedded sequence found 2 morph channels");
		anim::Pose pose = anim::Pose::bind(model);
		embedded.apply(0.5f, pose);
		std::vector<Vec3> pos;
		check(anim::animatedMorphPositions(model.items[0], 0, pose, pos), "animatedMorphPositions succeeded");
		check(pos.size() == 2 && nearVec(pos[0], { 0, 1, 0 }) && nearVec(pos[1], { 1, 2, 0 }),
			"embedded relative morph at t=0.5 blends 50% Smile delta");

		// Test KF Sequence::bind with NiStringPalette targeting "Smile" and "Blink"
		auto kfFile = std::make_shared<nif::File>();

		auto palette = std::make_unique<nif::NiStringPalette>();
		// Offsets: "Head\0" (0), "NiGeomMorpherController\0" (5), "Smile\0" (29), "2\0" (35)
		palette->palette = std::string("Head\0NiGeomMorpherController\0Smile\0" "2\0", 37);
		const nif::Ref rPalette = addBlock(*kfFile, std::move(palette), "NiStringPalette");

		auto kfSmile = std::make_unique<nif::NiFloatInterpolator>();
		kfSmile->value = 0.25f;
		const nif::Ref rKfSmile = addBlock(*kfFile, std::move(kfSmile), "NiFloatInterpolator");

		auto kfBlink = std::make_unique<nif::NiFloatInterpolator>();
		kfBlink->value = 0.5f;
		const nif::Ref rKfBlink = addBlock(*kfFile, std::move(kfBlink), "NiFloatInterpolator");

		auto seqBlock = std::make_unique<nif::NiControllerSequence>();
		seqBlock->name = "Talk";
		seqBlock->startTime = 0.0f;
		seqBlock->stopTime = 1.0f;
		seqBlock->stringPalette = rPalette;
		{
			nif::NiControllerSequence::ControlledBlock cb;
			cb.interpolator = rKfSmile;
			cb.nodeNameOffset = 0;
			cb.controllerTypeOffset = 5;
			cb.interpolatorIdOffset = 29; // "Smile"
			seqBlock->controlledBlocks.push_back(cb);
		}
		{
			nif::NiControllerSequence::ControlledBlock cb;
			cb.interpolator = rKfBlink;
			cb.nodeNameOffset = 0;
			cb.controllerTypeOffset = 5;
			cb.interpolatorIdOffset = 35; // numeric index "2" -> Blink
			seqBlock->controlledBlocks.push_back(cb);
		}
		const nif::Ref rSeq = addBlock(*kfFile, std::move(seqBlock), "NiControllerSequence");
		kfFile->roots = { rSeq };

		anim::Sequence kfSeq = anim::Sequence::bind(kfFile, 0, model);
		check(kfSeq.morphChannels() == 2, "KF sequence bound 2 morph channels (by name and index)");

		anim::Pose poseA = anim::Pose::bind(model);
		anim::Pose poseB = anim::Pose::bind(model);
		kfSeq.apply(0.0f, poseB);
		check(anim::animatedMorphPositions(model.items[0], 0, poseB, pos), "KF morph evaluation succeeded");
		// Smile=0.25 -> (0, 0.5, 0) / (0, 1.0, 0); Blink=0.5 -> (0, 0, -0.5) / (0, 0, -1.0)
		check(nearVec(pos[0], { 0, 0.5f, -0.5f }) && nearVec(pos[1], { 1, 1.0f, -1.0f }),
			"KF relative morph combines Smile=0.25 and Blink=0.5");

		// Pose blending linearly interpolates morphWeights
		anim::Pose mid = anim::blend(poseA, poseB, 0.5f);
		check(anim::animatedMorphPositions(model.items[0], 0, mid, pos), "blended morph evaluation succeeded");
		check(nearVec(pos[0], { 0, 0.25f, -0.25f }) && nearVec(pos[1], { 1, 0.5f, -0.5f }),
			"Pose::blend linearly interpolates morph weights");

		// Absolute morph targets (morphRelative == false): sum(w_k * target_k)
		scene::DrawItem absItem;
		absItem.vertices.resize(2);
		absItem.morphRelative = false;
		absItem.morphTargets = {
			{ "A", 0.0f, { { 0, 0, 0 }, { 2, 0, 0 } } },
			{ "B", 0.0f, { { 4, 2, 0 }, { 6, 4, 0 } } },
		};
		const float absWeights[2] = { 0.25f, 0.75f };
		check(absItem.evaluateMorphs(absWeights, pos), "absolute morph evaluation succeeded");
		check(nearVec(pos[0], { 3.0f, 1.5f, 0.0f }) && nearVec(pos[1], { 5.0f, 3.0f, 0.0f }),
			"absolute morph computes weighted sum of targets");
	}
}

int main()
{
	int failures = 0;
	testBillboards(failures);
	testLodSwitching(failures);
	testGravityDecay(failures);
	testMorphController(failures);
	if (!failures)
		std::puts("nif_billboard_lod_morph_test: all passed");
	return failures ? 1 : 0;
}
