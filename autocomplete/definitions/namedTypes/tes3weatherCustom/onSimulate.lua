return {
	type = "value",
	description = [[The callback used every frame while the weather is active. Without a callback, the weather calls `updateCloudWind` and `updateAmbientSound` every frame. A callback must call `e.weather:updateCloudWind()` for the weather to have wind, and `e.weather:updateAmbientSound()` to play its ambient loop sound.]],
	readOnly = false,
	valuetype = "fun(e: tes3weatherSimulateEventData)",
}