#include "MGEApiLua.h"

#include "MGEIdleApi.h"

#include "TES3Game.h"
#include "TES3WeatherController.h"

#include "NICamera.h"
#include "NIPoint4.h"
#include "NIRenderedTexture.h"

#include "Log.h"
#include "LuaUtil.h"

#include "InstructionStore.h"
#include "ScriptUtil.h"
#include "Stack.h"

namespace mge::lua {

	//
	// CoreInterface
	//

	bool CoreInterface::enabled() {
		return IdleAPI::isRealAPIInUse();
	}

	// The idle API gives the version of the installed MGE XE too, or 0 when there is none.
	sol::object CoreInterface::getVersion(sol::this_state ts) {
		const int packedVersion = api ? api->getMGEVersion() : 0;
		if (packedVersion == 0) {
			return sol::nil;
		}

		// Convert packed version to semver table. MGE XE major version is offset for legacy reasons.
		int ver = packedVersion - 0x40000;
		int major = (ver >> 16) & 0xFF, minor = (ver >> 8) & 0xFF, patch = ver & 0xFF;

		sol::state_view state = ts;
		return state.create_table_with("major", major, "minor", minor, "patch", patch);
	}

	void CoreInterface::loadConfig() {
		if (!api->loadConfig()) {
			throw std::runtime_error("Could not load configuration.");
		}
	}

	void CoreInterface::saveConfig() {
		if (!api->saveConfig()) {
			throw std::runtime_error("Could not save configuration.");
		}
	}
	
	bool CoreInterface::reloadDistantLand() {
		return api->reloadDistantLand();
	}

	// Runs MGE XE's own mwscript log instruction. Without that opcode (no MGE XE), the engine's report of an
	// unknown opcode faults, so the call does nothing.
	void CoreInterface::log(const std::string& message) {
		if (!mwse::InstructionStore::getInstance().isOpcode(mwse::OpCode::MGEOutputDebugString)) {
			return;
		}
		mwse::Stack::getInstance().pushString(message);
		mwse::mwscript::RunOriginalOpCode(nullptr, nullptr, mwse::OpCode::MGEOutputDebugString);
	}

	float CoreInterface::getGUIScale() {
		return api->guiGetScale();
	}

	void CoreInterface::setGUIScale(float value) {
		api->guiSetScale(value);
	}

	LightingMode CoreInterface::getLightingMode() {
		return api->lightingModeGet();
	}

	void CoreInterface::setLightingMode(LightingMode mode) {
		api->lightingModeSet(mode);
	}

	void CoreInterface::saveScreenshot(sol::optional<sol::table> params) {
		const char* path = mwse::lua::getOptionalParam<const char*>(params, "path", nullptr);
		bool captureWithUI = mwse::lua::getOptionalParam<bool>(params, "captureWithUI", false);

		if (!path) {
			throw std::invalid_argument("path argument missing.");
		}

		static_cast<MGEAPIv2*>(api)->saveScreenshot(path, captureWithUI);
	}

	//
	// CameraConfig
	//

	float CameraConfig::getFoV() {
		return api->cameraGetFoV();
	}

	void CameraConfig::setFoV(float fov) {
		api->cameraSetFoV(fov);
	}

	NI::Point3 CameraConfig::getThirdPersonOffset() {
		NI::Point3 offset;
		api->cameraThirdPersonGetOffset(&offset.x);
		return offset;
	}

	void CameraConfig::setThirdPersonOffset(sol::stack_object param) {
		NI::Point3 offset;
		if (!mwse::lua::setVectorFromLua(offset, param)) {
			throw std::invalid_argument("Provided argument is not convertable to a vector3.");
		}

		api->cameraThirdPersonSetOffset(&offset.x);
	}

	bool CameraConfig::getZoomEnabled() {
		return api->zoomGetEnabled();
	}

	void CameraConfig::setZoomEnabled(bool value) {
		api->zoomSetEnabled(value);
	}

	float CameraConfig::getZoom() {
		return api->zoomGetZoom();
	}

	void CameraConfig::setZoom(float value) {
		api->zoomSetZoom(value);
	}

	void CameraConfig::zoomIn(sol::optional<sol::table> params) {
		auto amount = mwse::lua::getOptionalParam<float>(params, "amount", 0.0625f);
		api->zoomIn(amount);
	}

	void CameraConfig::zoomOut(sol::optional<sol::table> params) {
		auto amount = mwse::lua::getOptionalParam<float>(params, "amount", 0.0625f);
		api->zoomOut(amount);
	}

	void CameraConfig::setZoomContinuous(sol::optional<sol::table> params) {
		auto rate = mwse::lua::getOptionalParam<float>(params, "rate", 1.0f);
		auto targetRate = mwse::lua::getOptionalParam<float>(params, "targetRate", rate);
		api->zoomSetZoomContinuous(rate, targetRate);
	}

	void CameraConfig::stopZoom() {
		api->zoomStop();
	}

	bool CameraConfig::getCameraShakeEnabled() {
		return api->cameraShakeGetEnabled();
	}

	void CameraConfig::setCameraShakeEnabled(bool value) {
		api->cameraShakeSetEnabled(value);
	}

	float CameraConfig::getCameraShakeMagnitude() {
		return api->cameraShakeGetMagnitude();
	}

	void CameraConfig::setCameraShakeMagnitude(float value) {
		api->cameraShakeSetMagnitude(value);
	}

	float CameraConfig::getCameraShakeAcceleration() {
		return api->cameraShakeGetAcceleration();
	}

	void CameraConfig::setCameraShakeAcceleration(float value) {
		api->cameraShakeSetAcceleration(value);
	}

	float CameraConfig::getNearRenderDistance() {
		return static_cast<MGEAPIv3*>(api)->nearRenderDistanceGet();
	}

	void CameraConfig::setNearRenderDistance(float distance) {
		static_cast<MGEAPIv3*>(api)->nearRenderDistanceSet(distance);
	}

	namespace {
		// The parts of a view, with the names of mge.render.
		constexpr std::pair<const char*, ViewPart> viewPartNames[] = {
			{ "distantLand", VIEW_PART_DISTANT_LAND },
			{ "distantStatics", VIEW_PART_DISTANT_STATICS },
			{ "grass", VIEW_PART_GRASS },
			{ "distantWater", VIEW_PART_DISTANT_WATER },
			{ "shaders", VIEW_PART_SHADERS },
			{ "glows", VIEW_PART_GLOWS },
		};

		// The flag of a view key that gives a camera's default for every texture it draws into.
		constexpr const char* intoTexturesName = "intoTextures";

		// The kind and the address of a view key: a niRenderedTexture or a niCamera. The flags are
		// nil or a table; with { intoTextures = true } a niCamera names its default for the textures
		// that it draws into, in place of its view into the back buffer.
		bool getViewKey(const sol::object& key, const sol::object& flags, ViewKeyKind& kind, void*& address) {
			bool intoTextures = false;
			if (flags != sol::nil) {
				if (!flags.is<sol::table>()) {
					throw std::invalid_argument("The view key's flags must be a table or nil.");
				}
				for (const auto& [nameObject, valueObject] : flags.as<sol::table>()) {
					if (nameObject.get_type() != sol::type::string || nameObject.as<std::string>() != intoTexturesName) {
						throw std::invalid_argument("The view key's flags know only 'intoTextures'.");
					}
					if (valueObject.get_type() != sol::type::boolean) {
						throw std::invalid_argument("The view key's flag 'intoTextures' must be a boolean.");
					}
					intoTextures = valueObject.as<bool>();
				}
			}

			if (key.is<NI::RenderedTexture*>()) {
				if (intoTextures) {
					throw std::invalid_argument("The view key's flag 'intoTextures' needs a niCamera.");
				}
				kind = ViewKeyKind::RenderedTexture;
				address = key.as<NI::RenderedTexture*>();
			}
			else if (key.is<NI::Camera*>()) {
				kind = intoTextures ? ViewKeyKind::CameraTextures : ViewKeyKind::Camera;
				address = key.as<NI::Camera*>();
			}
			else {
				throw std::invalid_argument("The view key must be a niRenderedTexture or a niCamera.");
			}
			return address != nullptr;
		}
	}

	bool CameraConfig::setViewOptions(sol::object key, sol::object options, sol::object flags) {
		ViewKeyKind kind;
		void* address;
		if (!getViewKey(key, flags, kind, address)) {
			return false;
		}

		auto v4 = static_cast<MGEAPIv4*>(api);
		if (options == sol::nil) {
			return v4->viewOptionsSet(kind, address, nullptr);
		}
		if (!options.is<sol::table>()) {
			throw std::invalid_argument("The view options must be a table or nil.");
		}

		ViewOptions value = { sizeof(ViewOptions), 0 };
		const sol::table table = options.as<sol::table>();
		for (const auto& [nameObject, valueObject] : table) {
			if (nameObject.get_type() != sol::type::string) {
				throw std::invalid_argument("The view options must have names that are strings.");
			}
			const std::string name = nameObject.as<std::string>();
			const auto part = std::find_if(std::begin(viewPartNames), std::end(viewPartNames), [&](const auto& entry) { return name == entry.first; });
			if (part == std::end(viewPartNames)) {
				throw std::invalid_argument("The view option '" + name + "' is not known.");
			}
			if (valueObject.get_type() != sol::type::boolean) {
				throw std::invalid_argument("The view option '" + name + "' must be a boolean.");
			}
			if (valueObject.as<bool>()) {
				value.parts |= part->second;
			}
		}
		return v4->viewOptionsSet(kind, address, &value);
	}

	sol::object CameraConfig::getViewOptions(sol::object key, sol::object flags, sol::this_state ts) {
		ViewKeyKind kind;
		void* address;
		if (!getViewKey(key, flags, kind, address)) {
			return sol::nil;
		}

		ViewOptions value = { sizeof(ViewOptions), 0 };
		if (!static_cast<MGEAPIv4*>(api)->viewOptionsGet(kind, address, &value)) {
			return sol::nil;
		}

		sol::state_view state(ts);
		sol::table table = state.create_table();
		for (const auto& [name, part] : viewPartNames) {
			table[name] = (value.parts & part) != 0;
		}
		return table;
	}

	//
	// ShadersConfig
	//

	sol::table ShadersConfig::getShaders(sol::this_state ts) {
		sol::state_view state(ts);
		sol::table shaders = state.create_table();

		for (size_t i = 0; true; ++i) {
			auto s = api->shaderListShaders(i);
			if (s) {
				shaders[i + 1] = ShaderHandleLua(s);
			}
			else {
				break;
			}
		}

		return shaders;
	}

	std::string ShadersConfig::debugShaders() {
		std::stringstream out;

		for (size_t i = 0; true; i++) {
			auto s = api->shaderListShaders(i);
			if (s) {
				char line[256];
				std::snprintf(line, sizeof(line), "%p %s\n", s, api->shaderGetName(s));
				out << line;
			}
			else {
				break;
			}
		}

		return out.str();
	}

	sol::optional<ShaderHandleLua> ShadersConfig::findShader(sol::optional<sol::table> params) {
		auto id = mwse::lua::getOptionalParam<const char*>(params, "name", nullptr);
		if (id == nullptr) {
			throw std::invalid_argument("name argument missing.");
		}

		auto handle = api->shaderGetShader(id);
		if (handle) {
			return { handle };
		}

		return {};
	}

	sol::optional<ShaderHandleLua> ShadersConfig::loadShader(sol::optional<sol::table> params) {
		auto id = mwse::lua::getOptionalParam<const char*>(params, "name", nullptr);
		if (id == nullptr) {
			throw std::invalid_argument("name argument missing.");
		}

		auto handle = api->shaderLoad(id);
		if (handle) {
			return { handle };
		}

		return {};
	}

	float ShadersConfig::getHDRReactionSpeed() {
		return api->shaderGetHDRReactionSpeed();
	}

	void ShadersConfig::setHDRReactionSpeed(float speed) {
		api->shaderSetHDRReactionSpeed(speed);
	}

	//
	// WeatherConfig
	//
	sol::table WeatherConfig::getScattering(sol::this_state ts) {
		float inscatter[3], outscatter[3];
		api->weatherScatteringGet(inscatter, outscatter);

		sol::state_view state = ts;
		sol::table in = state.create_table_with(1, inscatter[0], 2, inscatter[1], 3, inscatter[2]);
		sol::table out = state.create_table_with(1, outscatter[0], 2, outscatter[1], 3, outscatter[2]);
		sol::table scattering = state.create_table_with("inscatter", in, "outscatter", out);
		return scattering;
	}

	void WeatherConfig::setScattering(sol::optional<sol::table> params) {
		auto inscatter = mwse::lua::getOptionalParamPoint3(params, "inscatter");
		auto outscatter = mwse::lua::getOptionalParamPoint3(params, "outscatter");

		if (inscatter && outscatter) {
			api->weatherScatteringSet(&inscatter.value().x, &outscatter.value().x);
		}
		else {
			throw std::invalid_argument("inscatter and outscatter must be 3-vectors.");
		}
	}

	sol::table WeatherConfig::getSkylightScattering(sol::this_state ts) {
		float skylight_scatter[4];
		static_cast<MGEAPIv2*>(api)->weatherScatteringSkylightGet(skylight_scatter);

		sol::state_view state = ts;
		sol::table far = state.create_table_with(1, skylight_scatter[0], 2, skylight_scatter[1], 3, skylight_scatter[2]);
		sol::table scattering = state.create_table_with("skylight", far, "mix", skylight_scatter[3]);
		return scattering;
	}

	void WeatherConfig::setSkylightScattering(sol::optional<sol::table> params) {
		auto skylight_scatter = mwse::lua::getOptionalParamPoint3(params, "skylight");
		auto skylight_mix = mwse::lua::getOptionalParam<float>(params, "mix", 0.44f);

		if (skylight_scatter) {
			NI::Point4 v(skylight_scatter.value().x, skylight_scatter.value().y, skylight_scatter.value().z, skylight_mix);
			static_cast<MGEAPIv2*>(api)->weatherScatteringSkylightSet(&v.x);
		}
		else {
			throw std::invalid_argument("skylight must be a 3-vector.");
		}
	}

	sol::table WeatherConfig::getDLFog(int weatherID, sol::this_state ts) {
		float fogDistMult, fogOffset;
		api->weatherDistantFogGet(weatherID, &fogDistMult, &fogOffset);

		sol::state_view state = ts;
		return state.create_table_with("weather", weatherID, "distance", fogDistMult, "offset", fogOffset);
	}

	void WeatherConfig::setDLFog(sol::optional<sol::table> params) {
		auto weatherID = mwse::lua::getOptionalParam<int>(params, "weather", -1);
		auto fogDistMult = mwse::lua::getOptionalParam<float>(params, "distance", -1.0f);
		auto fogOffset = mwse::lua::getOptionalParam<float>(params, "offset", -1.0f);

		if (weatherID < 0) {
			throw std::invalid_argument("weather parameter required.");
		}
		if (fogDistMult < 0) {
			throw std::invalid_argument("distance parameter required.");
		}
		if (fogOffset < 0) {
			throw std::invalid_argument("offset parameter required.");
		}

		api->weatherDistantFogSet(weatherID, fogDistMult, fogOffset);
	}

	sol::table WeatherConfig::getPPLLight(int weatherID, sol::this_state ts) {
		float sunMult, ambMult;
		api->weatherPerPixelLightGet(weatherID, &sunMult, &ambMult);

		sol::state_view state = ts;
		return state.create_table_with("weather", weatherID, "sun", sunMult, "ambient", ambMult);
	}

	void WeatherConfig::setPPLLight(sol::optional<sol::table> params) {
		auto weatherID = mwse::lua::getOptionalParam<int>(params, "weather", -1);
		auto sunMult = mwse::lua::getOptionalParam<float>(params, "sun", -1.0f);
		auto ambMult = mwse::lua::getOptionalParam<float>(params, "ambient", -1.0f);

		if (weatherID < 0) {
			throw std::invalid_argument("weather parameter required.");
		}
		if (sunMult < 0) {
			throw std::invalid_argument("sun parameter required.");
		}
		if (ambMult < 0) {
			throw std::invalid_argument("ambient parameter required.");
		}

		api->weatherPerPixelLightSet(weatherID, sunMult, ambMult);
	}

	sol::table WeatherConfig::getWind(int weatherID, sol::this_state ts) {
		if (weatherID < 0 || weatherID >= TES3::MAX_WEATHER_COUNT) {
			throw std::invalid_argument("valid weather parameter required.");
		}

		// MGE XE has a wind value for the vanilla weathers only. Other weathers get the wind of clear.
		const auto& winds = api->getDistantLandRenderConfig()->Wind;
		const auto windIndex = weatherID < int(std::size(winds)) ? weatherID : int(TES3::WeatherType::Clear);
		float speed = winds[windIndex];
		sol::state_view state = ts;
		return state.create_table_with("weather", weatherID, "speed", speed);
	}

	void WeatherConfig::setWind(sol::optional<sol::table> params) {
		auto weatherID = mwse::lua::getOptionalParam<int>(params, "weather", -1);
		auto speed = mwse::lua::getOptionalParam<float>(params, "speed", -1.0f);

		if (weatherID < 0 || weatherID >= TES3::MAX_WEATHER_COUNT) {
			throw std::invalid_argument("valid weather parameter required.");
		}
		if (speed < 0) {
			throw std::invalid_argument("speed parameter required.");
		}

		auto& winds = api->getDistantLandRenderConfig()->Wind;
		if (weatherID >= int(std::size(winds))) {
			static bool logged = false;
			if (!logged) {
				logged = true;
				mwse::log::getLog() << "mge.weather.setWind: weather " << weatherID << ": MGE XE has no wind value for this weather, and the value is not used. Weathers 10 to 254 use the wind of clear." << std::endl;
			}
			return;
		}

		winds[weatherID] = speed;
	}

	//
	// LegacyInterface
	//

	int LegacyInterface::getScreenHeight() {
		return TES3::Game::get()->windowHeight;
	}

	int LegacyInterface::getScreenWidth() {
		return TES3::Game::get()->windowWidth;
	}

	void LegacyInterface::enableZoom() {
		api->zoomSetEnabled(true);
	}

	void LegacyInterface::disableZoom() {
		api->zoomSetEnabled(false);
	}

	void LegacyInterface::toggleZoom() {
		api->zoomSetEnabled(!api->zoomGetEnabled());
	}

	void LegacyInterface::zoomIn(sol::optional<sol::table> params) {
		auto amount = mwse::lua::getOptionalParam<float>(params, "amount");
		if (amount) {
			api->zoomIn(amount.value());
		}
	}

	void LegacyInterface::zoomOut(sol::optional<sol::table> params) {
		auto amount = mwse::lua::getOptionalParam<float>(params, "amount");
		if (amount) {
			api->zoomOut(amount.value());
		}
	}

	void LegacyInterface::setZoom(sol::optional<sol::table> params) {
		auto amount = mwse::lua::getOptionalParam<float>(params, "amount");
		if (amount) {
			api->zoomSetZoom(amount.value());
		}
	}

	// A value that is missing or 0 keeps the current one, as the old call did.
	void LegacyInterface::enableCameraShake(sol::optional<sol::table> params) {
		const auto magnitude = mwse::lua::getOptionalParam<float>(params, "magnitude", 0.0f);
		if (magnitude != 0.0f) {
			CameraConfig::setCameraShakeMagnitude(magnitude);
		}

		const auto acceleration = mwse::lua::getOptionalParam<float>(params, "acceleration", 0.0f);
		if (acceleration != 0.0f) {
			CameraConfig::setCameraShakeAcceleration(acceleration);
		}

		CameraConfig::setCameraShakeEnabled(true);
	}

	void LegacyInterface::disableCameraShake() {
		CameraConfig::setCameraShakeEnabled(false);
	}

	void LegacyInterface::setCameraShakeMagnitude(sol::optional<sol::table> params) {
		CameraConfig::setCameraShakeMagnitude(mwse::lua::getOptionalParam<float>(params, "magnitude", 0.0f));
	}

	void LegacyInterface::setCameraShakeAcceleration(sol::optional<sol::table> params) {
		CameraConfig::setCameraShakeAcceleration(mwse::lua::getOptionalParam<float>(params, "acceleration", 0.0f));
	}

	// The screen rotation runs MGE XE's own mwscript instructions, as mge.log does. Without those opcodes (no
	// MGE XE), the engine's report of an unknown opcode faults, so each call does nothing.
	float LegacyInterface::getScreenRotation() {
		if (!mwse::InstructionStore::getInstance().isOpcode(mwse::OpCode::MGEGetScreenRotation)) {
			return 0.0f;
		}
		mwse::mwscript::RunOriginalOpCode(nullptr, nullptr, mwse::OpCode::MGEGetScreenRotation);
		return mwse::Stack::getInstance().popFloat();
	}

	void LegacyInterface::setScreenRotation(sol::optional<sol::table> params) {
		if (!mwse::InstructionStore::getInstance().isOpcode(mwse::OpCode::MGESetScreenRotation)) {
			return;
		}
		mwse::Stack::getInstance().pushFloat(mwse::lua::getOptionalParam<float>(params, "rotation", 0.0f));
		mwse::mwscript::RunOriginalOpCode(nullptr, nullptr, mwse::OpCode::MGESetScreenRotation);
	}

	void LegacyInterface::modScreenRotation(sol::optional<sol::table> params) {
		if (!mwse::InstructionStore::getInstance().isOpcode(mwse::OpCode::MGERotateScreenBy)) {
			return;
		}
		mwse::Stack::getInstance().pushFloat(mwse::lua::getOptionalParam<float>(params, "rotation", 0.0f));
		mwse::mwscript::RunOriginalOpCode(nullptr, nullptr, mwse::OpCode::MGERotateScreenBy);
	}

	// Without a rate the rate is 0, which stops the rotation: the old call put no rate on the stack.
	void LegacyInterface::startScreenRotation(sol::optional<sol::table> params) {
		if (!mwse::InstructionStore::getInstance().isOpcode(mwse::OpCode::MGEScreenSpin)) {
			return;
		}
		mwse::Stack::getInstance().pushFloat(mwse::lua::getOptionalParam<float>(params, "rate", 0.0f));
		mwse::mwscript::RunOriginalOpCode(nullptr, nullptr, mwse::OpCode::MGEScreenSpin);
	}

	void LegacyInterface::stopScreenRotation() {
		if (!mwse::InstructionStore::getInstance().isOpcode(mwse::OpCode::MGEStopSpinSpin)) {
			return;
		}
		mwse::mwscript::RunOriginalOpCode(nullptr, nullptr, mwse::OpCode::MGEStopSpinSpin);
	}

	ShaderHandle LegacyInterface::findShader(sol::optional<sol::table> params) {
		auto shaderName = mwse::lua::getOptionalParam<const char*>(params, "shader", nullptr);
		if (shaderName == nullptr) {
			return nullptr;
		}

		return api->shaderGetShader(shaderName);
	}

	void LegacyInterface::enableShader(sol::optional<sol::table> params) {
		auto shader = findShader(params);
		if (shader) {
			api->shaderSetEnabled(shader, true);
		}
	}

	void LegacyInterface::disableShader(sol::optional<sol::table> params) {
		auto shader = findShader(params);
		if (shader) {
			api->shaderSetEnabled(shader, false);
		}
	}

	void LegacyInterface::setShaderFloat(sol::optional<sol::table> params) {
		auto shader = findShader(params);
		auto variable = mwse::lua::getOptionalParam<const char*>(params, "variable", nullptr);
		auto value = mwse::lua::getOptionalParam<float>(params, "value", 0.0f);

		if (shader && variable) {
			api->shaderSetFloat(shader, variable, value);
		}
	}

	void LegacyInterface::setShaderLong(sol::optional<sol::table> params) {
		auto shader = findShader(params);
		auto variable = mwse::lua::getOptionalParam<const char*>(params, "variable", nullptr);
		auto value = mwse::lua::getOptionalParam<int>(params, "value", 0);

		if (shader && variable) {
			api->shaderSetInt(shader, variable, value);
		}
	}

	bool LegacyInterface::setShaderVector4(sol::optional<sol::table> params) {
		auto shader = findShader(params);
		auto variable = mwse::lua::getOptionalParam<const char*>(params, "variable", nullptr);
		auto values = mwse::lua::getOptionalParam<sol::table>(params, "value", sol::nil);
		if (!shader || !variable || values == sol::nil || values.size() != 4) {
			return false;
		}

		float vector[4];
		for (size_t i = 0; i < 4; ++i) {
			vector[i] = values[i + 1];
		}
		return api->shaderSetVector(shader, variable, vector, 4);
	}

	std::tuple<float, float> LegacyInterface::getWeatherDLFog(int weatherID) {
		float fogDistMult, fogOffset;
		api->weatherDistantFogGet(weatherID, &fogDistMult, &fogOffset);
		return std::make_tuple(fogDistMult, fogOffset);
	}

	void LegacyInterface::setWeatherDLFog(int weatherID, float fogDistMult, float fogOffset) {
		api->weatherDistantFogSet(weatherID, fogDistMult, fogOffset);
	}

	std::tuple<float, float> LegacyInterface::getWeatherPPLLight(int weatherID) {
		float sunMult, ambMult;
		api->weatherPerPixelLightGet(weatherID, &sunMult, &ambMult);
		return std::make_tuple(sunMult, ambMult);
	}

	void LegacyInterface::setWeatherPPLLight(int weatherID, float sunMult, float ambMult) {
		api->weatherPerPixelLightSet(weatherID, sunMult, ambMult);
	}

	// MWSE does not call MGE XE's HUD, so the 15 HUD names do nothing. Each returns what the old table's name
	// returns when it does nothing. The first call in a session writes one warning to MWSE.log.
	void LegacyInterface::clearHUD() {
		warnHUDOnce();
	}

	bool LegacyInterface::ignoreHUD(sol::optional<sol::table> params) {
		warnHUDOnce();
		return false;
	}

	void LegacyInterface::warnHUDOnce() {
		static bool warned = false;
		if (warned) {
			return;
		}
		warned = true;

		mwse::lua::logStackTrace("WARNING: The mge HUD functions (mge.loadHUD and the 14 other HUD names) do nothing. MWSE does not call MGE XE's HUD.");
	}
}
