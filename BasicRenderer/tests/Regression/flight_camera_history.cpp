// CPU. A frame's previous matrices are the ones the frame before was rendered with. The scene's camera replaces the renderer's each
// frame, so a change of the field of view must still leave the old projection as the previous one: motion vectors hold the zoom's
// motion only then. In the first frame of a camera, and in none after it without a cut, the previous matrices are the frame's own.
#include "Scene/Views/CameraHistory.h"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace {

using DirectX::XMMATRIX;

bool Control(bool holds, const char* what) {
	std::printf(holds ? "CONTROL ok: %s\n" : "CONTROL BROKEN: %s\n", what);
	return holds;
}

bool Same(const XMMATRIX& a, const XMMATRIX& b) { return std::memcmp(&a, &b, sizeof(XMMATRIX)) == 0; }

XMMATRIX Projection(float fovDegrees) { return DirectX::XMMatrixPerspectiveFovRH(DirectX::XMConvertToRadians(fovDegrees), 1.0f, 100000.0f, 0.1f); }

XMMATRIX Jittered(const XMMATRIX& projection, float jitter) { return DirectX::XMMatrixMultiply(projection, DirectX::XMMatrixTranslation(jitter, 0.0f, 0.0f)); }

// One frame: ingestion takes the scene's camera, then the camera sync gives it the frame's matrices.
void Frame(Components::Camera& camera, float x, float fovDegrees, float jitter) {
	Components::Camera scene{};
	scene.info.unjitteredProjection = Projection(fovDegrees);
	camera = br::render::KeepCameraHistory(scene, camera);
	const XMMATRIX unjittered = camera.info.unjitteredProjection;
	br::render::AdvanceCameraHistory(camera, DirectX::XMMatrixTranslation(-x, 0.0f, 0.0f), DirectX::XMMatrixTranslation(x, 0.0f, 0.0f), unjittered,
		Jittered(unjittered, jitter));
}

// Where a point was on the screen in the frame before, y in NDC.
float PreviousY(const Components::Camera& camera, float viewY, float viewZ) {
	return DirectX::XMVectorGetY(DirectX::XMVector3TransformCoord(DirectX::XMVectorSet(0.0f, viewY, viewZ, 1.0f), camera.info.prevUnjitteredProjection));
}

} // namespace

int main() {
	Components::Camera camera{};
	Frame(camera, 5.0f, 70.0f, 0.01f);
	if (!Control(camera.cut && Same(camera.info.prevView, camera.info.view), "a camera's first frame is a cut that starts where it is")) return 2;
	Frame(camera, 10.0f, 70.0f, 0.02f);
	if (!Control(!camera.cut && Same(camera.info.prevView, DirectX::XMMatrixTranslation(-5.0f, 0.0f, 0.0f))
			&& Same(camera.info.prevJitteredProjection, Jittered(Projection(70.0f), 0.01f)) && Same(camera.info.prevUnjitteredProjection, Projection(70.0f)),
			"a step keeps the frame before's view and projections")) {
		return 2;
	}

	// The zoom from 70 to 60 degrees: a point now at y = 0.5 was at 0.5 * tan(30) / tan(35) = 0.4123.
	Frame(camera, 10.0f, 60.0f, 0.03f);
	if (!Control(Same(camera.info.unjitteredProjection, Projection(60.0f)), "the frame has the new projection")) return 2;
	const float viewY = 10.0f * 0.5f * std::tan(DirectX::XMConvertToRadians(30.0f));
	const float previousY = PreviousY(camera, viewY, -10.0f);
	if (!Same(camera.info.prevUnjitteredProjection, Projection(70.0f)) || std::abs(previousY - 0.4123f) > 0.001f) {
		std::printf("BUG flight-1: expected the point at y = 0.5 to have been at 0.4123 before the zoom, got %.4f\n", previousY);
		return 1;
	}
	if (!Same(camera.info.prevJitteredProjection, Jittered(Projection(70.0f), 0.02f)) || camera.cut) {
		std::printf("BUG flight-1: expected the zoom to keep the previous jittered projection and not to be a cut, got cut %d\n", camera.cut ? 1 : 0);
		return 1;
	}
	// Ingestion again in the same frame (a resize's new depth maps) loses nothing; the next frame has the zoomed projection behind it.
	Components::Camera scene{};
	scene.info.unjitteredProjection = Projection(60.0f);
	camera = br::render::KeepCameraHistory(scene, camera);
	if (!Same(camera.info.prevUnjitteredProjection, Projection(70.0f))) {
		std::printf("BUG flight-1: expected a second ingestion in the frame to keep the previous projection, got another\n");
		return 1;
	}
	Frame(camera, 10.0f, 60.0f, 0.04f);
	if (!Same(camera.info.prevUnjitteredProjection, Projection(60.0f))) {
		std::printf("BUG flight-1: expected the frame after the zoom to have the zoomed projection as its previous one, got another\n");
		return 1;
	}
	std::printf("PASS\n");
	return 0;
}
