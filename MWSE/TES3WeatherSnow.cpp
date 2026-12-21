#include "TES3WeatherSnow.h"

#include "TES3WeatherController.h"

namespace TES3 {
	void WeatherSnow::simulate(float transitionScalar, float deltaTime) {
		const auto nextWindSpeed = updateWind(1.0f);
		if (!controller) {
			updateAmbientSound(transitionScalar);
			return;
		}

		controller->setSnowCulled(transitionScalar < snowThreshold || controller->underwaterPitchbendState);
		updatePrecipitationParticles(5, transitionScalar, deltaTime, snowRadius, snowHeightMin, snowHeightMax, snowEntranceSpeed);
		controller->updateNodeMaterialAlpha(controller->sgSnowRoot, getPrecipitationBlend(5, transitionScalar));

		setPrecipitationTilt(nextWindSpeed, 1.0f);

		updateAmbientSound(transitionScalar);
	}
}
