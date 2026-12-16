return {
	type = "method",
	description = [[Sets the wind of this weather from `windSpeed` and `windJitterScalar`, and resets the rotation of its clouds. The wind goes into the weather controller's `windVelocityCurrWeather` when this weather is the current weather, and into `windVelocityNextWeather` otherwise. The vanilla weathers call this method every frame. A custom weather without a simulate function also calls it every frame. A custom weather with its own simulate function has wind only when that function calls this method.]],
	arguments = {},
}
