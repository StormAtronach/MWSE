return {
	type = "method",
	description = [[Updates the default-supported ambient sound: it starts, stops and sets the volume of the weather's ambient loop sound by the weather's relevance. The vanilla weathers call this method every frame. A custom weather without a simulate function also calls it every frame. A custom weather with its own simulate function plays its ambient loop sound only when that function calls this method.]],
	arguments = {},
}
